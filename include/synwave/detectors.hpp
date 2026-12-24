// =============================================================================
// SYNWAVE - include/synwave/detectors.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Watch on one stereo input, in windows of 100 ms of the samples as they arrive (before any resampling, so that repeated
// content stays bit for bit the same): silence, frozen audio and opposite phase of the channels.

namespace synwave::mux {

struct DetectorRules {
    double silence_dbfs = -50.0;  // both channels below this
    double silence_s = 10.0;
    double sound_dbfs = -47.0;  // one channel above this
    double sound_s = 1.0;
    double frozen_s = 5.0;
    double phase_limit = -0.8;
    double phase_clear = -0.5;
    double phase_s = 30.0;
};

class Detectors {
public:
    explicit Detectors(const DetectorRules& rules = DetectorRules(), double rate_hz = 48000.0)
        : rules_(rules), window_(std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(rate_hz / 10.0)))) {}

    bool silent() const { return silent_; }
    bool frozen() const { return frozen_; }
    bool opposite_phase() const { return phase_; }  // only a warning
    double level_dbfs() const { return level_; }    // louder channel, last window
    double correlation() const { return correlation_; }

    void push(const float* stereo, std::size_t frames) {
        for (std::size_t n = 0; n < frames; ++n) {
            const double l = static_cast<double>(stereo[2 * n]);
            const double r = static_cast<double>(stereo[2 * n + 1]);
            if (count_ == 0) {
                first_[0] = l;
                first_[1] = r;
                constant_ = true;
                digest_ = 1469598103934665603ULL;
            }
            ll_ += l * l;
            rr_ += r * r;
            lr_ += l * r;
            constant_ = constant_ && std::fabs(l - first_[0]) < 1e-6 && std::fabs(r - first_[1]) < 1e-6;
            std::uint32_t bits[2];
            std::memcpy(bits, &stereo[2 * n], sizeof(bits));
            digest_ = (digest_ ^ bits[0]) * 1099511628211ULL;
            digest_ = (digest_ ^ bits[1]) * 1099511628211ULL;
            if (++count_ == window_) {
                close_window();
            }
        }
    }

private:
    static int windows(double seconds) { return std::max(1, static_cast<int>(std::lround(seconds * 10.0))); }

    void close_window() {
        const double power = std::max(ll_, rr_) / static_cast<double>(window_);
        level_ = power > 1e-20 ? 10.0 * std::log10(power) : -200.0;
        quiet_count_ = level_ < rules_.silence_dbfs ? quiet_count_ + 1 : 0;
        loud_count_ = level_ > rules_.sound_dbfs ? loud_count_ + 1 : 0;
        if (quiet_count_ >= windows(rules_.silence_s)) {
            silent_ = true;
        } else if (loud_count_ >= windows(rules_.sound_s)) {
            silent_ = false;
        }

        // Exact digital silence is silence, not frozen audio.
        const bool zero = constant_ && first_[0] == 0.0 && first_[1] == 0.0;
        const bool same = !zero && (constant_ || (seen_ && digest_ == previous_digest_));
        same_count_ = same ? same_count_ + 1 : 0;
        if (same_count_ >= windows(rules_.frozen_s)) {
            frozen_ = true;
        } else if (!same) {
            frozen_ = false;
        }
        previous_digest_ = digest_;
        seen_ = true;

        second_ll_ += ll_;
        second_rr_ += rr_;
        second_lr_ += lr_;
        if (++second_windows_ == 10) {
            const double product = std::sqrt(second_ll_ * second_rr_);
            correlation_ = product > 1e-12 ? second_lr_ / product : 0.0;
            opposite_seconds_ = correlation_ < rules_.phase_limit ? opposite_seconds_ + 1 : 0;
            if (opposite_seconds_ >= static_cast<int>(std::lround(rules_.phase_s))) {
                phase_ = true;
            } else if (correlation_ > rules_.phase_clear) {
                phase_ = false;
            }
            second_ll_ = second_rr_ = second_lr_ = 0.0;
            second_windows_ = 0;
        }
        ll_ = rr_ = lr_ = 0.0;
        count_ = 0;
    }

    DetectorRules rules_;
    std::size_t window_;
    double ll_ = 0.0;
    double rr_ = 0.0;
    double lr_ = 0.0;
    double second_ll_ = 0.0;
    double second_rr_ = 0.0;
    double second_lr_ = 0.0;
    double first_[2] = {0.0, 0.0};
    double level_ = -200.0;
    double correlation_ = 0.0;
    std::uint64_t digest_ = 0;
    std::uint64_t previous_digest_ = 0;
    std::size_t count_ = 0;
    int quiet_count_ = 0;
    int loud_count_ = 0;
    int same_count_ = 0;
    int second_windows_ = 0;
    int opposite_seconds_ = 0;
    bool constant_ = true;
    bool seen_ = false;
    bool silent_ = false;
    bool frozen_ = false;
    bool phase_ = false;
};

}  // namespace synwave::mux
