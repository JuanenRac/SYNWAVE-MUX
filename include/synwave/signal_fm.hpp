// =============================================================================
// SYNWAVE - include/synwave/signal_fm.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "synwave/async_resampler.hpp"
#include "synwave/drift_loop.hpp"
#include "synwave/fm_area.hpp"
#include "synwave/fm_processor.hpp"
#include "synwave/mpx.hpp"
#include "synwave/mpx_power.hpp"

// FM signal engine: stereo audio at the rate of its source in, blocks of 5 ms of composite (MPX) out through the shared
// area. Stages: asynchronous resampling to 48 kHz, gain, pre-emphasis and a ceiling, a 15 kHz low-pass with the change to
// 192 kHz, the composite with pilot and RDS, and scaling to 32 bits. The power of the composite is measured (ITU-R BS.412)
// and, only when turned on, the gain of the audio keeps it at or below 0 dBr; the pilot and RDS are never scaled.
// With audio_processor (off unless asked for) the multiband processor of SYNWAVE-ENCODER takes the place of the stages from
// pre-emphasis to the change to 192 kHz. It does not arm anything, knows no RF power or frequency and talks to no hardware.

namespace synwave::mux {

struct SignalFmConfig {
    double preemphasis_us = 50.0;  // 0 (off), 50 or 75
    double input_gain_db = 0.0;
    double buffer_ms = 20.0;       // level the input buffer is held at
    bool mpx_power_control = false;  // keeps the multiplex power at or below 0 dBr with the gain of the audio
    bool audio_processor = false;    // the multiband processor between the input gain and the composite
    encoder::ProcessorStation station;  // of the processor; its pre-emphasis is always preemphasis_us above
    encoder::ProcessorPreset preset;    // its sound
};

constexpr double kMinBufferMs = 10.0;
constexpr double kMaxBufferMs = 500.0;

inline std::string validate(const SignalFmConfig& c) {
    if (c.preemphasis_us != 0.0 && c.preemphasis_us != 50.0 && c.preemphasis_us != 75.0) {
        return "preemphasis_us must be 0, 50 or 75";
    }
    if (!(c.input_gain_db >= -60.0 && c.input_gain_db <= 12.0)) {
        return "input_gain_db must be between -60 and 12";
    }
    if (!(c.buffer_ms >= kMinBufferMs && c.buffer_ms <= kMaxBufferMs)) {
        return "buffer_ms must be between 10 and 500";
    }
    if (c.audio_processor) {
        std::string problem = encoder::validate(c.station);
        if (problem.empty()) {
            problem = encoder::validate(c.preset);
        }
        if (!problem.empty()) {
            return "audio processor: " + problem;
        }
    }
    return std::string();
}

// Where the engine takes its audio from when it does not take it from push_audio(): the input bank (input_bank.hpp).
class BlockFeed {
public:
    virtual ~BlockFeed() = default;
    virtual bool ready() = 0;                       // enough is waiting to start a chain
    virtual void next_block(float* stereo) = 0;     // 240 interleaved frames at 48 kHz, never blocks
    virtual bool exhausted() const { return false; }  // nothing to play for too long: the chain ends and is held
};

class SignalFm {
public:
    static constexpr double kAudioRate = 48000.0;
    static constexpr double kMpxRate = 192000.0;
    static constexpr std::size_t kAudioBlock = 240;  // 5 ms at 48 kHz
    static constexpr std::uint64_t kStartLead = kTimeUnitsPerSecond * 60 / 1000;
    static constexpr std::uint64_t kPrerollLimit = 2 * kTimeUnitsPerSecond;
    static constexpr std::uint64_t kRestartWindow = 60 * kTimeUnitsPerSecond;
    static constexpr int kRestartLimit = 3;
    static constexpr int kStopBlocks = 10;  // 50 ms of fade

    // Throws std::invalid_argument on unusable settings. The composite rate of `mpx` must be 192 kHz.
    SignalFm(const SignalFmConfig& config, const MpxConfig& mpx, double source_rate_hz, FmArea area)
        : config_(checked(config, mpx, source_rate_hz)),
          mpx_(mpx),
          area_(area),
          source_rate_(source_rate_hz),
          to_audio_(2, source_rate_hz, kAudioRate, capacity(source_rate_hz)),
          to_mpx_(2, kAudioRate, kMpxRate, 4 * kAudioBlock, 17000.0),
          loop_(config.buffer_ms),
          power_(kMpxRate, mpx.max_deviation_hz / 1000.0) {
        power_control_.enable(config_.mpx_power_control);
        gain_ = std::pow(10.0, config_.input_gain_db / 20.0);
        if (config_.preemphasis_us != 0.0) {
            emphasis_ = std::exp(-1.0 / (kAudioRate * config_.preemphasis_us * 1e-6));
        }
        const std::array<float, 2 * AsyncResampler::kHalf> silence{};
        to_mpx_.push(silence.data(), AsyncResampler::kHalf);  // the look-ahead of the second filter
        new_processor();
    }

    // Audio from a bank of inputs instead of push_audio(). The bank follows the clock of its sources itself. It must
    // outlive the engine.
    void set_feed(BlockFeed* feed) { feed_ = feed; }

    // Interleaved left and right frames of the source. Returns how many were taken: the rest does not fit.
    std::size_t push_audio(const float* stereo, std::size_t frames) { return to_audio_.push(stereo, frames); }

    void start() {
        if (state_ == EngineState::Idle || state_ == EngineState::Error || state_ == EngineState::Held) {
            held_ = false;
            restarts_.clear();
            preroll_since_known_ = false;
            new_processor();  // nothing of the audio before is left in its delay lines
            set_state(EngineState::Preroll);
        }
    }

    // Fades the audio out and ends the chain of blocks.
    void stop() {
        if (state_ == EngineState::Run) {
            stop_blocks_ = kStopBlocks;
            set_state(EngineState::Stopping);
        } else if (state_ == EngineState::Preroll) {
            set_state(EngineState::Idle);
        }
    }

    // One tick: reads the state of the link and makes the blocks that are due. The chain is kept 60 ms ahead of the time of
    // the link, so the source is consumed at the rate of its sample clock. `now_ns` is the clock the link stamps its time with.
    void step(std::uint64_t now_ns) {
        LinkStatus link;
        if (!area_.read_link(link) || link.time_now == 0) {
            return;
        }
        const std::uint64_t since = now_ns > link.monotonic_ns ? now_ns - link.monotonic_ns : 0;
        const std::uint64_t now = link.time_now + static_cast<std::uint64_t>(static_cast<double>(since) * 1e-9 * static_cast<double>(kTimeUnitsPerSecond));
        if (state_ == EngineState::Run && (link.cnt_late != seen_late_ || link.cnt_empty != seen_empty_ ||
                                          link.time_epoch != seen_epoch_ || link.state == LinkState::Restart)) {
            restart(now);
        }
        seen_late_ = link.cnt_late;
        seen_empty_ = link.cnt_empty;
        seen_epoch_ = link.time_epoch;
        if (state_ == EngineState::Preroll) {
            if (!preroll_since_known_) {
                preroll_since_known_ = true;
                preroll_since_ = now;
            }
            const bool filled = feed_ != nullptr ? feed_->ready() : waiting_ms() >= config_.buffer_ms + 5.0;
            if (!filled && now - preroll_since_ < kPrerollLimit) {
                return;
            }
            start_block_ = true;
            next_time_ = now + kStartLead;
            set_state(EngineState::Run);
        }
        if (state_ == EngineState::Run && feed_ != nullptr && feed_->exhausted()) {
            stop();
            held_ = true;  // only a new start() leaves the held state
        }
        while ((state_ == EngineState::Run || state_ == EngineState::Stopping) && !area_.full() && next_time_ <= now + kStartLead) {
            make_block();
        }
    }

    EngineState state() const { return state_; }
    double waiting_ms() const { return to_audio_.waiting_frames() / source_rate_ * 1000.0; }
    double trim_ppm() const { return loop_.ppm(); }
    bool drift_alarm() const { return loop_.drift_alarm(); }
    std::uint64_t blocks() const { return blocks_; }
    std::uint64_t underruns() const { return underruns_; }
    std::uint64_t ceiling_hits() const { return ceiling_hits_; }
    std::uint64_t restarts() const { return restart_count_; }
    double peak_deviation_hz() const { return peak_deviation_hz_; }
    double mpx_power_dbr() const { return power_.power_dbr(); }          // over the last 60 s; -120 before 100 ms
    double mpx_gain_db() const { return power_control_.gain_db(); }      // of the audio; 0 while the control is off
    bool processing() const { return processor_.has_value(); }
    double processor_latency_ms() const { return processor_ ? processor_->latency_ms() : 0.0; }
    // The meters of the audio processor over the run: the largest peaks, reductions and share of clipped samples, and the
    // gains of the level controls as they were last read. All zero while it is off or before 100 ms of audio.
    const encoder::ProcessorMeters& processor_meters() const { return meters_; }

    // New RDS content without moving the pilot phase.
    std::string update_rds(const MpxConfig& content) { return mpx_.update_rds(content); }

private:
    static SignalFmConfig checked(const SignalFmConfig& config, const MpxConfig& mpx, double source_rate_hz) {
        std::string problem = validate(config);
        if (problem.empty()) {
            problem = validate(mpx);
        }
        if (problem.empty() && mpx.sample_rate_hz != kMpxRate) {
            problem = "sample_rate_hz of the composite must be 192000";
        }
        if (problem.empty() && !(source_rate_hz >= 8000.0 && source_rate_hz <= 192000.0)) {
            problem = "the source rate must be between 8000 and 192000 Hz";
        }
        if (!problem.empty()) {
            throw std::invalid_argument(problem);
        }
        return config;
    }

    void new_processor() {
        if (!config_.audio_processor) {
            return;
        }
        encoder::ProcessorStation station = config_.station;
        station.preemphasis_us = config_.preemphasis_us;
        bad_before_ = meters_.bad_samples;
        processor_.emplace(station, config_.preset);
        processed_.reserve(2 * kFmBlockSamples);
    }

    void read_meters() {
        encoder::ProcessorMeters now;
        if (!processor_->take_meters(now)) {
            return;
        }
        now.input_peak = std::max(now.input_peak, meters_.input_peak);
        now.output_peak = std::max(now.output_peak, meters_.output_peak);
        now.hf_reduction_db = std::max(now.hf_reduction_db, meters_.hf_reduction_db);
        now.clip_percent = std::max(now.clip_percent, meters_.clip_percent);
        for (std::size_t b = 0; b < encoder::kBands; ++b) {
            now.band_reduction_db[b] = std::max(now.band_reduction_db[b], meters_.band_reduction_db[b]);
        }
        now.bad_samples += bad_before_;
        meters_ = now;
    }

    static std::size_t capacity(double source_rate_hz) {
        return static_cast<std::size_t>(source_rate_hz * (2.0 * kMaxBufferMs) / 1000.0);
    }

    void set_state(EngineState state) {
        state_ = state;
        area_.set_engine_state(state);
    }

    // The chain of blocks broke: a new one starts, unless it keeps breaking.
    void restart(std::uint64_t now) {
        ++restart_count_;
        restarts_.push_back(now);
        while (!restarts_.empty() && now - restarts_.front() > kRestartWindow) {
            restarts_.pop_front();
        }
        if (restarts_.size() >= static_cast<std::size_t>(kRestartLimit)) {
            set_state(EngineState::Error);
            return;
        }
        start_block_ = true;
        next_time_ = now + kStartLead;
    }

    void follow_level() {
        level_sum_ += waiting_ms();
        if (++level_count_ == 20) {  // 20 blocks are 0.1 s
            to_audio_.set_trim_ppm(loop_.update(level_sum_ / 20.0));
            level_sum_ = 0.0;
            level_count_ = 0;
        }
    }

    // The level of sample n of a block of `length` samples: 1, or a ramp to 0 over the blocks of a stop.
    double fade_at(std::size_t n, std::size_t length) const {
        if (state_ != EngineState::Stopping) {
            return 1.0;
        }
        const double done = static_cast<double>((kStopBlocks - stop_blocks_) * static_cast<int>(length) + static_cast<int>(n));
        return 1.0 - done / static_cast<double>(kStopBlocks * static_cast<int>(length) - 1);
    }

    // 5 ms through the processor: 48 kHz in, 192 kHz with pre-emphasis and under its ceiling out. The fade of a stop is
    // applied to what comes out, so that the level controls do not work against it.
    void process_block(std::array<float, 2 * kAudioBlock>& audio, std::array<float, 2 * kFmBlockSamples>& wide) {
        for (float& v : audio) {
            v = static_cast<float>(static_cast<double>(v) * gain_);  // the processor counts and silences what is not a number
        }
        processed_.clear();
        processor_->process(audio.data(), audio.size(), processed_);
        for (std::size_t n = 0; n < kFmBlockSamples; ++n) {
            const float fade = static_cast<float>(fade_at(n, kFmBlockSamples));
            wide[2 * n] = processed_[2 * n] * fade;
            wide[2 * n + 1] = processed_[2 * n + 1] * fade;
        }
        read_meters();
    }

    void make_block() {
        std::array<float, 2 * kAudioBlock> audio{};
        if (feed_ != nullptr) {
            feed_->next_block(audio.data());
        } else if (to_audio_.read(audio.data(), kAudioBlock) < kAudioBlock && state_ == EngineState::Run) {
            ++underruns_;  // the rest stays silent
        }
        std::array<float, 2 * kFmBlockSamples> wide{};
        if (processor_) {
            process_block(audio, wide);
        } else {
            for (std::size_t n = 0; n < kAudioBlock; ++n) {
                const double fade = fade_at(n, kAudioBlock);
                for (std::size_t c = 0; c < 2; ++c) {
                    const double raw = static_cast<double>(audio[2 * n + c]);
                    const double x = std::isfinite(raw) ? raw * gain_ : 0.0;
                    double y = (x - emphasis_ * previous_[c]) / (1.0 - emphasis_);
                    previous_[c] = x;
                    if (std::fabs(y) > 1.0) {
                        ++ceiling_hits_;
                        y = y > 0.0 ? 1.0 : -1.0;
                    }
                    audio[2 * n + c] = static_cast<float>(y * fade);
                }
            }
            to_mpx_.push(audio.data(), kAudioBlock);
            to_mpx_.read(wide.data(), kFmBlockSamples);
        }

        std::array<std::int32_t, kFmBlockSamples> block{};
        const double scale = mpx_.config().max_deviation_hz / kFullScaleDeviationHz * 2147483648.0;
        for (std::size_t n = 0; n < kFmBlockSamples; ++n) {
            const double gain = power_control_.gain();  // 1 while the control is off; of the audio only
            const double sample = mpx_.process(static_cast<double>(wide[2 * n]) * gain, static_cast<double>(wide[2 * n + 1]) * gain);
            if (power_.push(static_cast<float>(sample))) {
                power_control_.update(power_.power_dbr(), power_.recent_dbr());
            }
            peak_deviation_hz_ = std::max(peak_deviation_hz_, std::fabs(mpx_.deviation_hz(sample)));
            block[n] = static_cast<std::int32_t>(std::llround(std::clamp(sample * scale, -2147483648.0, 2147483647.0)));
        }

        QueueItem item;
        item.length = static_cast<std::uint32_t>(kFmBlockBytes);
        item.format = kFormatFmMpx;
        item.sequence = sequence_++;
        item.generation = area_.generation();
        item.emit_time = next_time_;
        if (start_block_) {
            item.flags |= kFlagStart;
            start_block_ = false;
        }
        if (state_ == EngineState::Stopping && --stop_blocks_ == 0) {
            item.flags |= kFlagEnd;
        }
        area_.put(item, block.data());
        next_time_ += kTimeUnitsPerBlock;
        ++blocks_;
        if ((item.flags & kFlagEnd) != 0) {
            set_state(held_ ? EngineState::Held : EngineState::Idle);
        } else if (feed_ == nullptr) {
            follow_level();
        }
    }

    SignalFmConfig config_;
    BlockFeed* feed_ = nullptr;
    bool held_ = false;
    MpxEncoder mpx_;
    FmArea area_;
    double source_rate_;
    AsyncResampler to_audio_;
    AsyncResampler to_mpx_;
    DriftLoop loop_;
    media::MpxPowerMeter power_;
    media::MpxPowerControl power_control_;
    std::optional<encoder::FmProcessor> processor_;
    std::vector<float> processed_;
    encoder::ProcessorMeters meters_;
    unsigned long long bad_before_ = 0;  // non-finite samples counted by the processors of earlier starts
    EngineState state_ = EngineState::Idle;
    std::deque<std::uint64_t> restarts_;
    std::array<double, 2> previous_{};
    double gain_ = 1.0;
    double emphasis_ = 0.0;
    double level_sum_ = 0.0;
    double peak_deviation_hz_ = 0.0;
    std::uint64_t next_time_ = 0;
    std::uint64_t preroll_since_ = 0;
    std::uint64_t blocks_ = 0;
    std::uint64_t underruns_ = 0;
    std::uint64_t ceiling_hits_ = 0;
    std::uint64_t restart_count_ = 0;
    std::uint32_t sequence_ = 0;
    std::uint32_t seen_late_ = 0;
    std::uint32_t seen_empty_ = 0;
    std::uint32_t seen_epoch_ = 0;
    int level_count_ = 0;
    int stop_blocks_ = 0;
    bool start_block_ = false;
    bool preroll_since_known_ = false;
};

}  // namespace synwave::mux
