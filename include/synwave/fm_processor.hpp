// =============================================================================
// SYNWAVE - include/synwave/fm_processor.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

// A copy of include/synwave/fm_processor.hpp of SYNWAVE-ENCODER, where it is kept: change it there first.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "synwave/dsp.hpp"
#include "synwave/multiband.hpp"
#include "synwave/preemphasis.hpp"
#include "synwave/processor_settings.hpp"

namespace synwave::encoder {

constexpr double kProcessorOutputRateHz = 192000.0;

enum class ChainMode { Full, Minimal };

// What the processor measured since the previous reading.
struct ProcessorMeters {
    double input_peak = 0.0;
    double output_peak = 0.0;
    double agc_gain_db = 0.0;
    std::array<double, kBands> band_reduction_db{};  // largest compressor reduction
    std::array<double, kBands> band_agc_gain_db{};   // of each band now; 0 while its AGC is off
    double hf_reduction_db = 0.0;                    // largest reduction of the pre-emphasis boost, at most 60 dB
    double clip_percent = 0.0;                       // share of output samples that the clipper touched
    double cpu_load = 0.0;                           // last value reported by the host
    unsigned long long bad_samples = 0;              // non-finite input values, since the start
    ChainMode mode = ChainMode::Full;
    bool cpu_alarm = false;
};

// Pre-emphasis, limiter of the boost, clipper with 15 kHz filter and overshoot correction, and a final peak limiter, at
// 192 kHz. No sample leaves above the ceiling. The minimal chain uses it too, so audio never goes out unlimited.
class CeilingStage {
public:
    static constexpr std::size_t kTaps = 255;
    static constexpr int kCorrections = 2;

    explicit CeilingStage(const ProcessorStation& s)
        : ceiling_(s.ceiling),
          hf_release_(dsp::smoothing(s.hf_release_ms, kProcessorOutputRateHz)),
          channel_{Channel(s), Channel(s)},
          limiter_(static_cast<std::size_t>(std::lround(s.peak_lookahead_ms * kProcessorOutputRateHz / 1000.0)), 30.0, kProcessorOutputRateHz) {}

    Stereo process(Stereo x) {
        double flat[2] = {x.left, x.right};
        double boost[2];
        double gain = 1.0;
        for (int c = 0; c < 2; ++c) {
            boost[c] = channel_[static_cast<std::size_t>(c)].emphasis.process(flat[c]) - flat[c];
            const double total = flat[c] + boost[c];
            // Only the boost is turned down, and only as far as it takes to bring the sum back to the ceiling.
            if (std::fabs(total) > ceiling_ && std::fabs(boost[c]) > 0.0) {
                const double room = (total > 0.0 ? ceiling_ - flat[c] : -ceiling_ - flat[c]) / boost[c];
                gain = std::min(gain, std::clamp(room, 0.0, 1.0));
            }
        }
        hf_gain_ = gain < hf_gain_ ? gain : hf_gain_ + hf_release_ * (gain - hf_gain_);
        double out[2];
        bool clipped = false;
        for (int c = 0; c < 2; ++c) {
            Channel& ch = channel_[static_cast<std::size_t>(c)];
            const double emphasised = flat[c] + hf_gain_ * boost[c];
            clipped = clipped || std::fabs(emphasised) > ceiling_;
            double y = ch.filter[0].process(std::clamp(emphasised, -ceiling_, ceiling_));
            for (std::size_t k = 1; k <= kCorrections; ++k) {
                // What the filter pushed over the ceiling, filtered so that the correction stays in band.
                const double over = y - std::clamp(y, -ceiling_, ceiling_);
                y = ch.align[k - 1].process(y) - ch.filter[k].process(over);
            }
            out[c] = y;
        }
        clipped_ = clipped;
        limiter_.process(out[0], out[1], ceiling_);
        return {out[0], out[1]};
    }

    double hf_gain() const { return hf_gain_; }
    bool clipped() const { return clipped_; }
    std::size_t delay() const { return (kCorrections + 1) * (kTaps / 2) + limiter_.delay(); }

private:
    struct Channel {
        Preemphasis emphasis;
        std::vector<dsp::SymmetricFir> filter;
        std::vector<dsp::Delay> align;
        explicit Channel(const ProcessorStation& s)
            : emphasis(s.preemphasis_us, s.preemphasis_pole_us, kProcessorOutputRateHz),
              filter(kCorrections + 1, dsp::SymmetricFir(dsp::kaiser_low_pass(kTaps, 16800.0, kProcessorOutputRateHz, 8.0))),
              align(kCorrections, dsp::Delay(kTaps / 2)) {}
    };
    double ceiling_;
    double hf_release_;
    std::array<Channel, 2> channel_;
    dsp::PeakLimiter limiter_;
    double hf_gain_ = 1.0;
    bool clipped_ = false;
};

// The FM audio processor of one station: clean stereo audio at 48 kHz in, processed audio with pre-emphasis at 192 kHz out,
// both interleaved left/right, four output frames for every input frame. It is for FM only: DAB+ does not go through it.
// Latency is fixed (latency_ms()) and the same in the full and in the minimal chain. Not thread safe.
class FmProcessor {
public:
    explicit FmProcessor(const ProcessorStation& station = ProcessorStation(), const ProcessorPreset& preset = ProcessorPreset())
        : station_(checked(station)), preset_(checked(preset)), input_(preset_, station_.swap_channels),
          band_(preset_, lookahead()), minimal_{dsp::Delay(lookahead()), dsp::Delay(lookahead())}, output_(station_),
          drive_(dsp::db_to_linear(preset_.drive_db)), fade_length_(samples(station_.crossfade_ms / 1000.0)),
          recover_length_(samples(station_.cpu_recover_s)) {}

    const ProcessorPreset& preset() const { return preset_; }
    ChainMode mode() const { return mode_; }
    bool fading() const { return fade_left_ != 0; }
    double latency_ms() const {
        return 1000.0 * (static_cast<double>(lookahead()) / kProcessorInputRateHz +
                         static_cast<double>(dsp::Upsampler4::delay() + output_.delay()) / kProcessorOutputRateHz);
    }

    // Changes the sound on air with a crossfade. A preset that does not pass the checks is refused and the current one stays.
    // A change asked for during a fade starts when that fade ends; only the last one asked for is kept.
    std::string set_preset(const ProcessorPreset& preset) {
        const std::string problem = validate(preset);
        if (!problem.empty()) {
            return problem;
        }
        pending_ = preset;
        start_pending();
        return std::string();
    }

    // For the control of multiplex power that comes after this processor: it may only turn the output down.
    bool set_output_gain_db(double db) {
        if (!detail::between(db, -24.0, 0.0)) {
            return false;
        }
        output_target_ = dsp::db_to_linear(db);
        return true;
    }

    // The host reports the share of the available time that the processing used (1 = all of it). A value that is not a finite
    // number counts as overload.
    void report_load(double load) {
        load_ = load;
        if (!(load < station_.cpu_high)) {
            alarm_ = true;
            calm_ = 0;
            switch_mode(ChainMode::Minimal);
        } else if (load > station_.cpu_low) {
            calm_ = 0;
        }
    }

    // Appends the processed audio to `out`. False, with nothing done, when `size` is odd.
    bool process(const float* input, std::size_t size, std::vector<float>& out) {
        if (size % 2 != 0 || (size != 0 && input == nullptr)) {
            return false;
        }
        out.reserve(out.size() + size * dsp::Upsampler4::kFactor);
        for (std::size_t n = 0; n < size; n += 2) {
            frame(input[n], input[n + 1], out);
        }
        return true;
    }

    // False until 100 ms of audio have passed since the previous reading (at most ten readings a second).
    bool take_meters(ProcessorMeters& meters) {
        if (metered_ < static_cast<unsigned long long>(kProcessorInputRateHz / 10.0)) {
            return false;
        }
        meters_.clip_percent = 100.0 * static_cast<double>(clips_) / static_cast<double>(metered_ * dsp::Upsampler4::kFactor);
        meters_.agc_gain_db = mode_ == ChainMode::Full ? band_.agc_gain_db() : 0.0;
        for (std::size_t b = 0; b < kBands; ++b) {
            meters_.band_agc_gain_db[b] = mode_ == ChainMode::Full ? band_.band_agc_gain_db(b) : 0.0;
        }
        meters_.cpu_load = load_;
        meters_.bad_samples = input_.bad_samples();
        meters_.mode = mode_;
        meters_.cpu_alarm = alarm_;
        meters = meters_;
        meters_ = ProcessorMeters();
        metered_ = 0;
        clips_ = 0;
        return true;
    }

private:
    static const ProcessorStation& checked(const ProcessorStation& s) {
        const std::string problem = validate(s);
        if (!problem.empty()) {
            throw std::invalid_argument(problem);
        }
        return s;
    }
    static const ProcessorPreset& checked(const ProcessorPreset& p) {
        const std::string problem = validate(p);
        if (!problem.empty()) {
            throw std::invalid_argument(problem);
        }
        return p;
    }
    static unsigned long long samples(double seconds) { return static_cast<unsigned long long>(std::llround(seconds * kProcessorInputRateHz)); }
    std::size_t lookahead() const { return static_cast<std::size_t>(std::lround(station_.band_lookahead_ms * kProcessorInputRateHz / 1000.0)); }

    void start_pending() {
        if (fade_left_ != 0 || !pending_) {
            return;
        }
        old_band_ = band_;  // same state: the two chains differ only in their settings
        old_drive_ = drive_;
        old_mode_ = mode_;
        preset_ = *pending_;
        pending_.reset();
        band_.apply(preset_);
        input_.apply(preset_);
        drive_ = dsp::db_to_linear(preset_.drive_db);
        fade_left_ = fade_length_;
    }

    // The chain that is left is computed for the length of the fade, then dropped.
    void switch_mode(ChainMode mode) {
        if (mode == mode_) {
            return;
        }
        old_drive_ = drive_;
        old_mode_ = mode_;
        mode_ = mode;
        if (mode == ChainMode::Full) {
            band_ = Multiband(preset_, lookahead());
            old_band_.reset();
        } else {
            old_band_ = band_;
        }
        fade_left_ = fade_length_;
    }

    void frame(float left, float right, std::vector<float>& out) {
        ++metered_;
        const Stereo in = input_.process(left, right);
        const double in_peak = std::max(std::fabs(static_cast<double>(left)), std::fabs(static_cast<double>(right)));
        if (std::isfinite(in_peak)) {
            meters_.input_peak = std::max(meters_.input_peak, in_peak);
        }
        const Stereo plain{minimal_[0].process(in.left), minimal_[1].process(in.right)};
        Stereo mix = plain;
        if (mode_ == ChainMode::Full) {
            mix = band_.process(in);
            for (std::size_t b = 0; b < kBands; ++b) {
                meters_.band_reduction_db[b] = std::max(meters_.band_reduction_db[b], band_.reduction_db(b));
            }
        }
        mix = {mix.left * drive_, mix.right * drive_};
        if (fade_left_ != 0) {
            const double weight = static_cast<double>(fade_left_) / static_cast<double>(fade_length_);
            Stereo old = old_mode_ == ChainMode::Full && old_band_ ? old_band_->process(in) : plain;
            old = {old.left * old_drive_, old.right * old_drive_};
            mix = {mix.left + weight * (old.left - mix.left), mix.right + weight * (old.right - mix.right)};
            if (--fade_left_ == 0) {
                old_band_.reset();
            }
        }

        std::array<double, dsp::Upsampler4::kFactor> high_left{};
        std::array<double, dsp::Upsampler4::kFactor> high_right{};
        up_[0].process(mix.left, high_left);
        up_[1].process(mix.right, high_right);
        for (std::size_t i = 0; i < dsp::Upsampler4::kFactor; ++i) {
            output_gain_ += output_step_ * (output_target_ - output_gain_);
            const Stereo y = output_.process({high_left[i], high_right[i]});
            const float l = static_cast<float>(y.left * output_gain_);
            const float r = static_cast<float>(y.right * output_gain_);
            out.push_back(l);
            out.push_back(r);
            meters_.output_peak = std::max({meters_.output_peak, std::fabs(static_cast<double>(l)), std::fabs(static_cast<double>(r))});
            meters_.hf_reduction_db = std::max(meters_.hf_reduction_db, -dsp::linear_to_db(std::max(output_.hf_gain(), 0.001)));
            clips_ += output_.clipped() ? 1U : 0U;
        }

        if (mode_ == ChainMode::Minimal && load_ <= station_.cpu_low) {
            if (++calm_ >= recover_length_) {
                alarm_ = false;
                calm_ = 0;
                switch_mode(ChainMode::Full);
            }
        }
        start_pending();
    }

    ProcessorStation station_;
    ProcessorPreset preset_;
    InputStage input_;
    Multiband band_;
    std::optional<Multiband> old_band_;
    std::array<dsp::Delay, 2> minimal_;
    std::array<dsp::Upsampler4, 2> up_{};
    CeilingStage output_;
    std::optional<ProcessorPreset> pending_;
    double drive_;
    double old_drive_ = 1.0;
    ChainMode mode_ = ChainMode::Full;
    ChainMode old_mode_ = ChainMode::Full;
    unsigned long long fade_length_;
    unsigned long long fade_left_ = 0;
    unsigned long long recover_length_;
    unsigned long long calm_ = 0;
    double load_ = 0.0;
    bool alarm_ = false;
    double output_gain_ = 1.0;
    double output_target_ = 1.0;
    double output_step_ = dsp::smoothing(10.0, kProcessorOutputRateHz);
    ProcessorMeters meters_;
    unsigned long long metered_ = 0;
    unsigned long long clips_ = 0;
};

}  // namespace synwave::encoder
