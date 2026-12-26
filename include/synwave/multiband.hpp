// =============================================================================
// SYNWAVE - include/synwave/multiband.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

// A copy of include/synwave/multiband.hpp of SYNWAVE-ENCODER, where it is kept: change it there first.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "synwave/dsp.hpp"
#include "synwave/processor_settings.hpp"

namespace synwave::encoder {

constexpr double kProcessorInputRateHz = 48000.0;

struct Stereo {
    double left = 0.0;
    double right = 0.0;
};

// Five bands with fourth-order Linkwitz-Riley crossovers, split one after another. The lower bands go through the all-pass of
// every later crossover, so the sum of the five bands is an all-pass: flat in level.
class Crossover {
public:
    explicit Crossover(const std::array<double, kBands - 1>& hz) { tune(hz); }

    void tune(const std::array<double, kBands - 1>& hz) {
        using dsp::Biquad;
        for (std::size_t i = 0; i < kBands - 1; ++i) {
            const Biquad low = Biquad::low_pass(hz[i], dsp::kButterworthQ, kProcessorInputRateHz);
            const Biquad high = Biquad::high_pass(hz[i], dsp::kButterworthQ, kProcessorInputRateHz);
            const Biquad all = Biquad::all_pass(hz[i], dsp::kButterworthQ, kProcessorInputRateHz);
            for (std::size_t stage = 0; stage < 2; ++stage) {
                low_[i][stage].retune(low);
                high_[i][stage].retune(high);
            }
            for (std::size_t band = 0; band < i; ++band) {
                all_[band][i].retune(all);
            }
        }
    }

    std::array<double, kBands> process(double x) {
        std::array<double, kBands> band{};
        for (std::size_t i = 0; i < kBands - 1; ++i) {
            band[i] = low_[i][1].process(low_[i][0].process(x));
            x = high_[i][1].process(high_[i][0].process(x));
        }
        band[kBands - 1] = x;
        for (std::size_t b = 0; b + 1 < kBands; ++b) {
            for (std::size_t i = b + 1; i < kBands - 1; ++i) {
                band[b] = all_[b][i].process(band[b]);
            }
        }
        return band;
    }

private:
    std::array<std::array<dsp::Biquad, 2>, kBands - 1> low_{};
    std::array<std::array<dsp::Biquad, 2>, kBands - 1> high_{};
    std::array<std::array<dsp::Biquad, kBands - 1>, kBands> all_{};
};

// Input conditioning: non-finite values become silence and are counted, the channels are swapped if asked, then the low cut
// and the input gain. It is part of both the full and the minimal chain.
class InputStage {
public:
    InputStage(const ProcessorPreset& preset, bool swap) : swap_(swap) { apply(preset); }

    void apply(const ProcessorPreset& preset) {
        const dsp::Biquad cut = dsp::Biquad::high_pass(preset.low_cut_hz, dsp::kButterworthQ, kProcessorInputRateHz);
        cut_left_.retune(cut);
        cut_right_.retune(cut);
        gain_ = dsp::db_to_linear(preset.input_gain_db);
    }

    Stereo process(double left, double right) {
        const auto clean = [this](double v) {
            if (!std::isfinite(v)) {
                ++bad_samples_;
                return 0.0;
            }
            return std::clamp(v, -8.0, 8.0);
        };
        Stereo in{clean(left), clean(right)};
        if (swap_) {
            std::swap(in.left, in.right);
        }
        return {cut_left_.process(in.left) * gain_, cut_right_.process(in.right) * gain_};
    }
    unsigned long long bad_samples() const { return bad_samples_; }

private:
    dsp::Biquad cut_left_;
    dsp::Biquad cut_right_;
    double gain_ = 1.0;
    bool swap_ = false;
    unsigned long long bad_samples_ = 0;
};

// Phase rotator, slow level control, five bands with compressor and look-ahead limiter each, and the mix, at 48 kHz. Each
// band can also have a slow level control of its own (band_agc, off unless asked for).
// Both channels always get the same gain, so the stereo image does not move. It is a value: a copy continues from the same
// state, which is how a change of preset is faded without a restart.
class Multiband {
public:
    Multiband(const ProcessorPreset& preset, std::size_t lookahead)
        : split_left_(preset.crossover_hz), split_right_(preset.crossover_hz),
          limiter_{dsp::PeakLimiter(lookahead, 80.0, kProcessorInputRateHz), dsp::PeakLimiter(lookahead, 80.0, kProcessorInputRateHz),
                   dsp::PeakLimiter(lookahead, 80.0, kProcessorInputRateHz), dsp::PeakLimiter(lookahead, 80.0, kProcessorInputRateHz),
                   dsp::PeakLimiter(lookahead, 80.0, kProcessorInputRateHz)} {
        apply(preset);
    }

    void apply(const ProcessorPreset& preset) {
        p_ = preset;
        split_left_.tune(p_.crossover_hz);
        split_right_.tune(p_.crossover_hz);
        const dsp::Biquad turn = dsp::Biquad::all_pass(200.0, 0.5, kProcessorInputRateHz);
        for (std::size_t i = 0; i < rotator_left_.size(); ++i) {
            rotator_left_[i].retune(turn);
            rotator_right_[i].retune(turn);
        }
        for (std::size_t b = 0; b < kBands; ++b) {
            attack_[b] = dsp::smoothing(p_.attack_ms[b], kProcessorInputRateHz);
            release_[b] = dsp::smoothing(p_.release_ms[b], kProcessorInputRateHz);
            gain_[b] = dsp::db_to_linear(p_.band_gain_db[b]);
            ceiling_[b] = dsp::db_to_linear(p_.band_ceiling_db[b]);
            limiter_[b].set_release(p_.release_ms[b], kProcessorInputRateHz);
            if (!p_.band_agc) {
                band_agc_db_[b] = 0.0;
                band_power_[b] = 0.0;
                band_quick_[b] = 0.0;
            }
        }
    }

    Stereo process(Stereo x) {
        if (p_.phase_rotator) {
            for (std::size_t i = 0; i < rotator_left_.size(); ++i) {
                x.left = rotator_left_[i].process(x.left);
                x.right = rotator_right_[i].process(x.right);
            }
        }
        level_control(x);
        std::array<double, kBands> left = split_left_.process(x.left);
        std::array<double, kBands> right = split_right_.process(x.right);
        Stereo out;
        for (std::size_t b = 0; b < kBands; ++b) {
            if (p_.band_agc) {
                band_level_control(b, left[b], right[b]);
            }
            const double peak = std::max(std::fabs(left[b]), std::fabs(right[b]));
            envelope_[b] += (peak > envelope_[b] ? attack_[b] : release_[b]) * (peak - envelope_[b]);
            envelope_[b] = envelope_[b] < 1e-30 ? 0.0 : envelope_[b];
            const double over = dsp::linear_to_db(envelope_[b]) - p_.threshold_db[b];
            reduction_db_[b] = p_.multiband_compressor && over > 0.0 ? over * (1.0 - 1.0 / p_.ratio) : 0.0;
            const double compress = reduction_db_[b] > 0.0 ? dsp::db_to_linear(-reduction_db_[b]) : 1.0;
            left[b] *= compress;
            right[b] *= compress;
            // Switched off, the limiter only delays, so the latency does not change.
            limiter_[b].process(left[b], right[b], p_.band_limiters ? ceiling_[b] : kNoCeiling);
            out.left += left[b] * gain_[b];
            out.right += right[b] * gain_[b];
        }
        return out;
    }

    double agc_gain_db() const { return agc_db_; }
    double reduction_db(std::size_t band) const { return reduction_db_[band]; }
    double band_agc_gain_db(std::size_t band) const { return band_agc_db_[band]; }

private:
    static constexpr double kNoCeiling = 1e30;

    // The same rule as level_control(), for one band: frozen under the gate, linked channels, bounded gain.
    void band_level_control(std::size_t b, double& left, double& right) {
        const double square = (left * left + right * right) / 2.0;
        band_power_[b] += power_step_ * (square - band_power_[b]);
        band_quick_[b] += quick_step_ * (square - band_quick_[b]);
        band_power_[b] = band_power_[b] < 1e-30 ? 0.0 : band_power_[b];
        band_quick_[b] = band_quick_[b] < 1e-30 ? 0.0 : band_quick_[b];
        const double level = 10.0 * std::log10(std::max(band_power_[b], 1e-20));
        if (level > p_.band_agc_gate_dbfs && 10.0 * std::log10(std::max(band_quick_[b], 1e-20)) > p_.band_agc_gate_dbfs) {
            const double wanted = std::clamp(p_.band_agc_target_dbfs[b] - level, -p_.band_agc_range_db, p_.band_agc_range_db);
            band_agc_db_[b] += std::clamp(wanted - band_agc_db_[b], -p_.band_agc_down_db_per_s / kProcessorInputRateHz,
                                          p_.band_agc_up_db_per_s / kProcessorInputRateHz);
        }
        band_agc_db_[b] = std::clamp(band_agc_db_[b], -p_.band_agc_range_db, p_.band_agc_range_db);
        const double gain = dsp::db_to_linear(band_agc_db_[b]);
        left *= gain;
        right *= gain;
    }

    void level_control(Stereo& x) {
        if (!p_.agc_enabled) {
            agc_db_ = 0.0;
            return;
        }
        const double square = (x.left * x.left + x.right * x.right) / 2.0;
        power_ += power_step_ * (square - power_);
        quick_ += quick_step_ * (square - quick_);
        power_ = power_ < 1e-30 ? 0.0 : power_;
        quick_ = quick_ < 1e-30 ? 0.0 : quick_;
        // Frozen while either measure is under the gate, so that neither silence nor its beginning raises the noise.
        const double level = 10.0 * std::log10(std::max(power_, 1e-20));
        if (level > p_.agc_gate_dbfs && 10.0 * std::log10(std::max(quick_, 1e-20)) > p_.agc_gate_dbfs) {
            const double wanted = std::clamp(p_.agc_target_dbfs - level, -p_.agc_range_db, p_.agc_range_db);
            agc_db_ += std::clamp(wanted - agc_db_, -p_.agc_down_db_per_s / kProcessorInputRateHz, p_.agc_up_db_per_s / kProcessorInputRateHz);
        }
        agc_db_ = std::clamp(agc_db_, -p_.agc_range_db, p_.agc_range_db);
        const double gain = dsp::db_to_linear(agc_db_);
        x.left *= gain;
        x.right *= gain;
    }

    ProcessorPreset p_;
    std::array<dsp::Biquad, 4> rotator_left_{};
    std::array<dsp::Biquad, 4> rotator_right_{};
    Crossover split_left_;
    Crossover split_right_;
    std::array<dsp::PeakLimiter, kBands> limiter_;
    std::array<double, kBands> attack_{};
    std::array<double, kBands> release_{};
    std::array<double, kBands> gain_{};
    std::array<double, kBands> ceiling_{};
    std::array<double, kBands> envelope_{};
    std::array<double, kBands> reduction_db_{};
    std::array<double, kBands> band_agc_db_{};
    std::array<double, kBands> band_power_{};
    std::array<double, kBands> band_quick_{};
    double agc_db_ = 0.0;
    double power_ = 0.0;
    double quick_ = 0.0;
    double power_step_ = dsp::smoothing(300.0, kProcessorInputRateHz);
    double quick_step_ = dsp::smoothing(20.0, kProcessorInputRateHz);
};

}  // namespace synwave::encoder
