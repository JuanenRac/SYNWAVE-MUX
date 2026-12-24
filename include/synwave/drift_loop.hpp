// =============================================================================
// SYNWAVE - include/synwave/drift_loop.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cmath>

namespace synwave::mux {

// Turns the level of the input buffer into the trim of the resampler: a proportional and integral loop, critically damped,
// slow enough not to follow network jitter. Call update() every 0.1 s with the mean level of that interval.
class DriftLoop {
public:
    static constexpr double kIntervalSeconds = 0.1;
    static constexpr double kProportionalPpmPerMs = 20.0;
    static constexpr double kIntegralPpmPerMsSecond = 0.1;
    static constexpr double kLimitPpm = 100.0;
    static constexpr double kSlewPpmPerSecond = 5.0;  // once locked
    static constexpr double kLockedErrorMs = 1.0;
    static constexpr double kAlarmSeconds = 30.0;

    explicit DriftLoop(double target_ms) : target_ms_(target_ms) {}

    void reset(double start_ppm = 0.0) {
        ppm_ = std::clamp(start_ppm, -kLimitPpm, kLimitPpm);
        integral_ = ppm_ / kIntegralPpmPerMsSecond;
        locked_ = false;
        saturated_s_ = 0.0;
    }

    double update(double level_ms) {
        if (!std::isfinite(level_ms)) {
            return ppm_;
        }
        const double error = level_ms - target_ms_;
        const double next_integral = integral_ + error * kIntervalSeconds;
        const double wanted = kProportionalPpmPerMs * error + kIntegralPpmPerMsSecond * next_integral;
        double value = std::clamp(wanted, -kLimitPpm, kLimitPpm);
        // No wind-up: the integral only moves while the limit lets it act, or when it moves back.
        if (value == wanted || (wanted > 0.0) != (error > 0.0)) {
            integral_ = next_integral;
        }
        if (locked_) {
            const double step = kSlewPpmPerSecond * kIntervalSeconds;
            value = std::clamp(value, ppm_ - step, ppm_ + step);
        } else if (std::fabs(error) < kLockedErrorMs && std::fabs(value - ppm_) <= kSlewPpmPerSecond * kIntervalSeconds) {
            locked_ = true;
        }
        ppm_ = value;
        saturated_s_ = std::fabs(ppm_) >= kLimitPpm - 1e-9 ? saturated_s_ + kIntervalSeconds : 0.0;
        return ppm_;
    }

    double ppm() const { return ppm_; }
    double target_ms() const { return target_ms_; }
    // The source clock is further away than the loop can follow.
    bool drift_alarm() const { return saturated_s_ >= kAlarmSeconds - 1e-9; }

private:
    double target_ms_;
    double ppm_ = 0.0;
    double integral_ = 0.0;
    double saturated_s_ = 0.0;
    bool locked_ = false;
};

}  // namespace synwave::mux
