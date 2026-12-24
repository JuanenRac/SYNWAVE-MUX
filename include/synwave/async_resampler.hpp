// =============================================================================
// SYNWAVE - include/synwave/async_resampler.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace synwave::mux {

// Sample rate converter whose ratio can be trimmed by parts per million while it runs, so that a source with its own clock
// can feed a consumer with another. A polyphase bank of 256 phases by 64 taps (Kaiser windowed sinc, about 80 dB), with
// linear interpolation between two neighbouring phases. The delay is 32 input frames. Samples are interleaved float.
// Nothing is allocated after construction.
class AsyncResampler {
public:
    static constexpr std::size_t kTaps = 64;
    static constexpr std::size_t kPhases = 256;
    static constexpr std::size_t kHalf = kTaps / 2;
    static constexpr double kMaxTrimPpm = 200.0;

    // `capacity` is the number of input frames that can wait. A cutoff of 0 picks 2 kHz below the lower Nyquist frequency.
    AsyncResampler(std::size_t channels, double input_rate_hz, double output_rate_hz, std::size_t capacity, double cutoff_hz = 0.0)
        : channels_(channels), capacity_(capacity) {
        const double nyquist = 0.5 * std::min(input_rate_hz, output_rate_hz);
        if (cutoff_hz == 0.0) {
            cutoff_hz = nyquist - 2000.0;
        }
        if (channels == 0 || capacity == 0 || !(input_rate_hz > 0.0 && output_rate_hz > 0.0) ||
            !(input_rate_hz / output_rate_hz <= 8.0 && output_rate_hz / input_rate_hz <= 32.0) ||
            !(cutoff_hz > 0.0 && cutoff_hz <= nyquist)) {
            throw std::invalid_argument("resampler: unusable rates, cutoff, channels or capacity");
        }
        base_step_ = input_rate_hz / output_rate_hz;
        step_ = base_step_;
        design(cutoff_hz / input_rate_hz);
        buffer_.assign((capacity + kTaps) * channels, 0.0F);
        reset();
    }

    void reset() {
        std::fill(buffer_.begin(), buffer_.end(), 0.0F);
        frames_ = kHalf - 1;  // silence before the first sample
        position_ = static_cast<double>(kHalf - 1);
    }

    // Positive values consume the input faster.
    void set_trim_ppm(double ppm) {
        trim_ppm_ = std::isfinite(ppm) ? std::clamp(ppm, -kMaxTrimPpm, kMaxTrimPpm) : 0.0;
        step_ = base_step_ * (1.0 + trim_ppm_ * 1e-6);
    }
    double trim_ppm() const { return trim_ppm_; }

    // Input frames waiting to be turned into output.
    double waiting_frames() const { return static_cast<double>(frames_) - position_; }

    // Output frames that read() can give now.
    std::size_t available() const {
        const double last = static_cast<double>(frames_) - static_cast<double>(kHalf) - 1.0;
        return position_ > last + 1.0 - 1e-9 ? 0 : static_cast<std::size_t>((last + 1.0 - 1e-9 - position_) / step_) + 1;
    }

    // Appends whole frames and returns how many fitted.
    std::size_t push(const float* in, std::size_t frames) {
        compact();
        const std::size_t room = buffer_.size() / channels_ - frames_;
        const std::size_t taken = std::min(frames, room);
        std::copy(in, in + taken * channels_, buffer_.begin() + static_cast<std::ptrdiff_t>(frames_ * channels_));
        frames_ += taken;
        return taken;
    }

    // Writes up to `frames` output frames and returns how many were written.
    std::size_t read(float* out, std::size_t frames) {
        std::size_t done = 0;
        while (done < frames) {
            const std::size_t index = static_cast<std::size_t>(position_);
            if (index + kHalf >= frames_) {
                break;
            }
            const double scaled = (position_ - static_cast<double>(index)) * static_cast<double>(kPhases);
            const std::size_t phase = static_cast<std::size_t>(scaled);
            const double blend = scaled - static_cast<double>(phase);
            const double* a = &table_[phase * kTaps];
            const double* b = a + kTaps;
            const float* x = &buffer_[(index + 1 - kHalf) * channels_];
            for (std::size_t c = 0; c < channels_; ++c) {
                double sum = 0.0;
                for (std::size_t t = 0; t < kTaps; ++t) {
                    sum += static_cast<double>(x[t * channels_ + c]) * (a[t] + blend * (b[t] - a[t]));
                }
                out[done * channels_ + c] = static_cast<float>(sum);
            }
            position_ += step_;
            ++done;
        }
        return done;
    }

private:
    static double bessel_i0(double x) {
        double sum = 1.0;
        double term = 1.0;
        for (int k = 1; k < 40; ++k) {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    }

    void design(double cutoff_cycles) {
        constexpr double kPi = 3.141592653589793238462643383279;
        constexpr double kBeta = 7.857;  // about 80 dB of stop band
        table_.assign((kPhases + 1) * kTaps, 0.0);
        for (std::size_t p = 0; p <= kPhases; ++p) {
            const double fraction = static_cast<double>(p) / static_cast<double>(kPhases);
            double sum = 0.0;
            for (std::size_t t = 0; t < kTaps; ++t) {
                const double distance = static_cast<double>(t) - static_cast<double>(kHalf - 1) - fraction;
                const double u = distance / static_cast<double>(kHalf);
                const double window = std::fabs(u) >= 1.0 ? 0.0 : bessel_i0(kBeta * std::sqrt(1.0 - u * u)) / bessel_i0(kBeta);
                const double arg = 2.0 * kPi * cutoff_cycles * distance;
                const double sinc = std::fabs(distance) < 1e-12 ? 1.0 : std::sin(arg) / arg;
                table_[p * kTaps + t] = 2.0 * cutoff_cycles * sinc * window;
                sum += table_[p * kTaps + t];
            }
            for (std::size_t t = 0; t < kTaps; ++t) {
                table_[p * kTaps + t] /= sum;
            }
        }
    }

    // Drops the frames that no output can need any more.
    void compact() {
        const std::size_t index = static_cast<std::size_t>(position_);
        if (index < kHalf) {
            return;
        }
        const std::size_t drop = std::min(index + 1 - kHalf, frames_);
        std::copy(buffer_.begin() + static_cast<std::ptrdiff_t>(drop * channels_),
                  buffer_.begin() + static_cast<std::ptrdiff_t>(frames_ * channels_), buffer_.begin());
        frames_ -= drop;
        position_ -= static_cast<double>(drop);
    }

    std::size_t channels_;
    std::size_t capacity_;
    std::vector<double> table_;
    std::vector<float> buffer_;
    std::size_t frames_ = 0;
    double position_ = 0.0;
    double base_step_ = 1.0;
    double step_ = 1.0;
    double trim_ppm_ = 0.0;
};

}  // namespace synwave::mux
