// =============================================================================
// SYNWAVE - include/synwave/preemphasis.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

// A copy of include/synwave/preemphasis.hpp of SYNWAVE-ENCODER, where it is kept: change it there first.

#include <cmath>
#include <stdexcept>

namespace synwave::encoder {

constexpr double kPreemphasisMinRateHz = 96000.0;

// FM pre-emphasis: the analogue response (1 + s*tau) / (1 + s*tau_pole) turned into a first-order digital filter with the
// bilinear transform, the two corner frequencies pre-warped so that they stay where they are. tau is 50 us or 75 us (or 0:
// the filter passes the signal unchanged). The pole only keeps the gain finite at high frequency.
//
// Near 15 kHz the digital response is close to the analogue one only at a high sample rate (about +1.2 dB at 96 kHz and +0.3 dB
// at 192 kHz), so the filter refuses rates below 96 kHz: the audio is expected to be resampled first.
class Preemphasis {
public:
    Preemphasis(double tau_us, double pole_us, double sample_rate_hz) {
        if (!std::isfinite(tau_us) || tau_us < 0.0 || !std::isfinite(pole_us) || !(pole_us > 0.0) || !std::isfinite(sample_rate_hz) ||
            !(sample_rate_hz > 0.0)) {
            throw std::invalid_argument("pre-emphasis needs a time constant of 0 or more, a positive pole and a positive rate");
        }
        if (tau_us == 0.0) {
            return;
        }
        if (sample_rate_hz < kPreemphasisMinRateHz) {
            throw std::invalid_argument("pre-emphasis needs a sample rate of 96 kHz or more");
        }
        const double k = 2.0 * sample_rate_hz;
        const double zero = 1.0 / (tau_us * 1e-6);
        const double pole = 1.0 / (pole_us * 1e-6);
        const double warped_zero = k * std::tan(zero / k);
        const double warped_pole = k * std::tan(pole / k);
        const double gain = warped_pole / warped_zero;
        const double a0 = warped_pole + k;
        b0_ = gain * (warped_zero + k) / a0;
        b1_ = gain * (warped_zero - k) / a0;
        a1_ = (warped_pole - k) / a0;
        enabled_ = true;
    }

    double process(double x) {
        if (!enabled_) {
            return x;
        }
        const double y = b0_ * x + b1_ * x1_ - a1_ * y1_;
        x1_ = x;
        y1_ = y;
        return y;
    }

    void reset() {
        x1_ = 0.0;
        y1_ = 0.0;
    }

    bool enabled() const { return enabled_; }

private:
    bool enabled_ = false;
    double b0_ = 1.0;
    double b1_ = 0.0;
    double a1_ = 0.0;
    double x1_ = 0.0;
    double y1_ = 0.0;
};

}  // namespace synwave::encoder
