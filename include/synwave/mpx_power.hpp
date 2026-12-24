// =============================================================================
// SYNWAVE - include/synwave/mpx_power.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>

// A copy of include/synwave/mpx_power.hpp of SYNWAVE-MEDIA, where it is kept: change it there first.

namespace synwave::media {

// The power of an FM multiplex after ITU-R BS.412: the mean of the squared deviation over a sliding window of 60 s,
// relative to that of a sine of 19 kHz peak (0 dBr). A sample of 1.0 is `max_deviation_khz`. It is measured in chunks of
// 100 ms; while less than 60 s have passed the mean is that of what there is.
class MpxPowerMeter {
public:
    static constexpr std::size_t kChunks = 600;
    static constexpr double kReferenceMeanSquare = 19.0 * 19.0 / 2.0;  // kHz squared

    explicit MpxPowerMeter(double rate_hz = 192000.0, double max_deviation_khz = 75.0)
        : per_chunk_(static_cast<std::size_t>(rate_hz / 10.0)), scale_(max_deviation_khz) {}

    // True when this sample completed a chunk, so the figures changed.
    bool push(float sample) {
        const double deviation = std::isfinite(sample) ? static_cast<double>(sample) * scale_ : 0.0;
        sum_ += deviation * deviation;
        peak_now_ = std::max(peak_now_, std::fabs(deviation));
        if (++count_ < per_chunk_) {
            return false;
        }
        chunks_.push_back({sum_ / static_cast<double>(count_), peak_now_});
        total_ += chunks_.back().mean_square;
        if (chunks_.size() > kChunks) {
            total_ -= chunks_.front().mean_square;
            chunks_.pop_front();
        }
        sum_ = 0.0;
        peak_now_ = 0.0;
        count_ = 0;
        return true;
    }

    // In dBr; -120 before the first chunk or in silence.
    double power_dbr() const {
        if (chunks_.empty()) {
            return -120.0;
        }
        const double mean = std::max(total_, 0.0) / static_cast<double>(chunks_.size());
        return std::max(-120.0, 10.0 * std::log10(mean / kReferenceMeanSquare + 1e-12));
    }

    // The same figure for the last 3 s only: what the multiplex is doing now.
    double recent_dbr() const {
        const std::size_t count = std::min<std::size_t>(chunks_.size(), 30);
        double sum = 0.0;
        for (std::size_t n = chunks_.size() - count; n < chunks_.size(); ++n) {
            sum += chunks_[n].mean_square;
        }
        return count == 0 ? -120.0 : std::max(-120.0, 10.0 * std::log10(sum / static_cast<double>(count) / kReferenceMeanSquare + 1e-12));
    }

    // The largest deviation in the window, in kHz.
    double peak_khz() const {
        double peak = 0.0;
        for (const Chunk& chunk : chunks_) {
            peak = std::max(peak, chunk.peak);
        }
        return peak;
    }

private:
    struct Chunk {
        double mean_square;
        double peak;
    };
    std::size_t per_chunk_;
    double scale_;
    std::deque<Chunk> chunks_;
    double sum_ = 0.0;
    double total_ = 0.0;
    double peak_now_ = 0.0;
    std::size_t count_ = 0;
};

// The gain of the programme audio that keeps the power at or below 0 dBr. It is called once for each chunk of the meter:
// it takes the gain down by 0.5 dB a second while the 60 s figure is above -0.2 dBr, gives it back by 0.1 dB a second while
// both the 60 s figure and the last 3 s are below -0.5 dBr (the window answers slowly: without the second condition the
// gain would swing past the limit), and never goes above 0 dB. It is off until enabled. Only the audio is to be scaled, never the pilot or RDS.
class MpxPowerControl {
public:
    void enable(bool on) {
        enabled_ = on;
        if (!on) {
            gain_db_ = 0.0;
        }
    }

    double update(double power_dbr, double recent_dbr) {
        if (enabled_) {
            if (power_dbr > -0.2) {
                gain_db_ -= 0.05;
            } else if (power_dbr < -0.5 && recent_dbr < -0.5) {
                gain_db_ += 0.01;
            }
            gain_db_ = std::clamp(gain_db_, -30.0, 0.0);
        }
        return gain_db_;
    }

    bool enabled() const { return enabled_; }
    double gain_db() const { return gain_db_; }
    float gain() const { return static_cast<float>(std::pow(10.0, gain_db_ / 20.0)); }

private:
    bool enabled_ = false;
    double gain_db_ = 0.0;
};

}  // namespace synwave::media
