// =============================================================================
// SYNWAVE - tests/check.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cmath>
#include <complex>
#include <cstdio>
#include <vector>

#define CHECK(condition) do { if (!(condition)) { std::printf("FAIL line %d: %s\n", __LINE__, #condition); return 1; } } while (false)

namespace synwave::test {

constexpr double kTwoPi = 6.283185307179586476925286766559;
constexpr double kSampleRate = 192000.0;
// 0.1 s: a whole number of periods of 1 kHz, 19 kHz, 38 kHz and 57 kHz, so single-frequency sums leak nothing.
constexpr std::size_t kWindow = 19200;

// Complex amplitude of the component at `hz` over a whole number of periods: |result| is the peak amplitude of a sine at `hz`.
inline std::complex<double> component(const std::vector<double>& x, double hz, double rate = kSampleRate) {
    double re = 0.0;
    double im = 0.0;
    for (std::size_t n = 0; n < x.size(); ++n) {
        const double angle = kTwoPi * hz * static_cast<double>(n) / rate;
        re += x[n] * std::cos(angle);
        im += x[n] * std::sin(angle);
    }
    const double scale = 2.0 / static_cast<double>(x.size());
    return {re * scale, im * scale};
}

inline double decibels(double ratio) { return 20.0 * std::log10(ratio); }

}  // namespace synwave::test
