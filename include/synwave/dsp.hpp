// =============================================================================
// SYNWAVE - include/synwave/dsp.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

// A copy of include/synwave/dsp.hpp of SYNWAVE-ENCODER, where it is kept: change it there first.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

// Small building blocks of the FM audio processor: second-order sections, delay lines, a linear-phase low-pass, a
// polyphase up-sampler and a look-ahead peak limiter. Everything is deterministic and allocation-free once built.
namespace synwave::encoder::dsp {

constexpr double kPi = 3.141592653589793238462643383279502884;
constexpr double kButterworthQ = 0.70710678118654752440;

inline double db_to_linear(double db) { return std::pow(10.0, db / 20.0); }
inline double linear_to_db(double value) { return 20.0 * std::log10(std::max(value, 1e-12)); }

// The coefficient of a one-pole smoother that covers 63 % of a step in `time_ms`.
inline double smoothing(double time_ms, double rate_hz) { return time_ms <= 0.0 ? 1.0 : 1.0 - std::exp(-1000.0 / (time_ms * rate_hz)); }

// Second-order section (transposed direct form II), designed with the bilinear transform.
class Biquad {
public:
    static Biquad low_pass(double hz, double q, double rate) {
        const Design d(hz, q, rate);
        return d.make((1.0 - d.cosine) / 2.0, 1.0 - d.cosine, (1.0 - d.cosine) / 2.0);
    }
    static Biquad high_pass(double hz, double q, double rate) {
        const Design d(hz, q, rate);
        return d.make((1.0 + d.cosine) / 2.0, -(1.0 + d.cosine), (1.0 + d.cosine) / 2.0);
    }
    static Biquad all_pass(double hz, double q, double rate) {
        const Design d(hz, q, rate);
        return d.make(1.0 - d.alpha, -2.0 * d.cosine, 1.0 + d.alpha);
    }

    double process(double x) {
        const double y = b0_ * x + s1_;
        s1_ = b1_ * x - a1_ * y + s2_;
        s2_ = b2_ * x - a2_ * y;
        // A tail that dies away must not turn into denormal numbers, which are very slow on some processors.
        if (std::fabs(s1_) < 1e-30) {
            s1_ = 0.0;
        }
        if (std::fabs(s2_) < 1e-30) {
            s2_ = 0.0;
        }
        return y;
    }
    // Takes the coefficients of another section and keeps the state, so that a change on air does not restart the filter.
    void retune(const Biquad& other) {
        b0_ = other.b0_;
        b1_ = other.b1_;
        b2_ = other.b2_;
        a1_ = other.a1_;
        a2_ = other.a2_;
    }

private:
    struct Design {
        double cosine;
        double alpha;
        Design(double hz, double q, double rate) : cosine(std::cos(2.0 * kPi * hz / rate)), alpha(std::sin(2.0 * kPi * hz / rate) / (2.0 * q)) {}
        Biquad make(double b0, double b1, double b2) const {
            const double a0 = 1.0 + alpha;
            Biquad out;
            out.b0_ = b0 / a0;
            out.b1_ = b1 / a0;
            out.b2_ = b2 / a0;
            out.a1_ = -2.0 * cosine / a0;
            out.a2_ = (1.0 - alpha) / a0;
            return out;
        }
    };
    double b0_ = 1.0;
    double b1_ = 0.0;
    double b2_ = 0.0;
    double a1_ = 0.0;
    double a2_ = 0.0;
    double s1_ = 0.0;
    double s2_ = 0.0;
};

// A fixed delay of `samples` samples (0 passes through).
class Delay {
public:
    explicit Delay(std::size_t samples = 0) : line_(samples, 0.0) {}
    double process(double x) {
        if (line_.empty()) {
            return x;
        }
        const double y = line_[at_];
        line_[at_] = x;
        at_ = (at_ + 1) % line_.size();
        return y;
    }

private:
    std::vector<double> line_;
    std::size_t at_ = 0;
};

inline double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 60; ++k) {
        term *= (x * x) / (4.0 * k * k);
        sum += term;
    }
    return sum;
}

// Windowed-sinc low-pass of `taps` coefficients (odd), Kaiser window, unit gain at DC.
inline std::vector<double> kaiser_low_pass(std::size_t taps, double cutoff_hz, double rate_hz, double beta) {
    std::vector<double> h(taps, 0.0);
    const double middle = static_cast<double>(taps - 1) / 2.0;
    double sum = 0.0;
    for (std::size_t n = 0; n < taps; ++n) {
        const double t = static_cast<double>(n) - middle;
        const double wc = 2.0 * cutoff_hz / rate_hz;
        const double sinc = t == 0.0 ? wc : std::sin(kPi * wc * t) / (kPi * t);
        const double r = middle > 0.0 ? t / middle : 0.0;
        h[n] = sinc * bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / bessel_i0(beta);
        sum += h[n];
    }
    for (double& value : h) {
        value /= sum;
    }
    return h;
}

// Linear-phase (symmetric, odd length) FIR. Its delay is (taps - 1) / 2 samples.
class SymmetricFir {
public:
    explicit SymmetricFir(const std::vector<double>& h) : h_(h.begin(), h.begin() + static_cast<std::ptrdiff_t>(h.size() / 2 + 1)), size_(h.size()), line_(2 * h.size(), 0.0) {}

    double process(double x) {
        at_ = at_ == 0 ? size_ - 1 : at_ - 1;
        line_[at_] = x;
        line_[at_ + size_] = x;
        const double* p = line_.data() + at_;
        const std::size_t half = size_ / 2;
        double y = h_[half] * p[half];
        for (std::size_t n = 0; n < half; ++n) {
            y += h_[n] * (p[n] + p[size_ - 1 - n]);
        }
        return y;
    }
    std::size_t delay() const { return size_ / 2; }

private:
    std::vector<double> h_;
    std::size_t size_;
    std::vector<double> line_;
    std::size_t at_ = 0;
};

// Raises the sample rate four times with a polyphase low-pass (48 kHz to 192 kHz).
class Upsampler4 {
public:
    static constexpr std::size_t kFactor = 4;
    static constexpr std::size_t kTaps = 193;  // 96 samples of delay at the high rate

    Upsampler4() {
        const std::vector<double> h = kaiser_low_pass(kTaps, 22000.0, 192000.0, 7.0);
        for (std::size_t n = 0; n < kTaps; ++n) {
            phase_[n % kFactor][n / kFactor] = h[n] * static_cast<double>(kFactor);
        }
    }
    void process(double x, std::array<double, kFactor>& out) {
        std::copy_backward(line_.begin(), line_.end() - 1, line_.end());
        line_[0] = x;
        for (std::size_t p = 0; p < kFactor; ++p) {
            double y = 0.0;
            for (std::size_t n = 0; n < kPerPhase; ++n) {
                y += phase_[p][n] * line_[n];
            }
            out[p] = y;
        }
    }
    static constexpr std::size_t delay() { return (kTaps - 1) / 2; }

private:
    static constexpr std::size_t kPerPhase = (kTaps + kFactor - 1) / kFactor;
    std::array<std::array<double, kPerPhase>, kFactor> phase_{};
    std::array<double, kPerPhase> line_{};
};

// Stereo-linked look-ahead peak limiter. The signal is delayed by `lookahead` samples and the gain is the average, over
// lookahead + 1 samples, of the minimum gain needed in the preceding lookahead + 1 samples. Every gain that is averaged when
// a sample leaves is at most what that sample needs, so its output never exceeds the ceiling; the average avoids steps.
class PeakLimiter {
public:
    PeakLimiter(std::size_t lookahead, double release_ms, double rate_hz)
        : window_(lookahead + 1), release_(smoothing(release_ms, rate_hz)), need_(window_, 1.0), average_(window_, 1.0),
          sum_(static_cast<double>(window_)), left_(lookahead), right_(lookahead) {}

    void set_release(double release_ms, double rate_hz) { release_ = smoothing(release_ms, rate_hz); }

    // Returns the gain that was applied.
    double process(double& left, double& right, double ceiling) {
        const double peak = std::max(std::fabs(left), std::fabs(right));
        need_[at_] = peak > ceiling ? ceiling / peak : 1.0;
        double lowest = need_[at_];
        for (const double value : need_) {
            lowest = std::min(lowest, value);
        }
        held_ = lowest < held_ ? lowest : held_ + release_ * (lowest - held_);
        sum_ += held_ - average_[at_];
        average_[at_] = held_;
        at_ = (at_ + 1) % window_;
        if (at_ == 0) {  // recompute now and then so that rounding does not accumulate
            sum_ = 0.0;
            for (const double value : average_) {
                sum_ += value;
            }
        }
        const double gain = std::min(1.0, sum_ / static_cast<double>(window_));
        left = std::clamp(left_.process(left) * gain, -ceiling, ceiling);
        right = std::clamp(right_.process(right) * gain, -ceiling, ceiling);
        return gain;
    }
    std::size_t delay() const { return window_ - 1; }

private:
    std::size_t window_;
    double release_;
    std::vector<double> need_;
    std::vector<double> average_;
    double sum_;
    double held_ = 1.0;
    std::size_t at_ = 0;
    Delay left_;
    Delay right_;
};

}  // namespace synwave::encoder::dsp
