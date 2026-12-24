// =============================================================================
// SYNWAVE - tests/test_async_resampler.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Host checks of the asynchronous resampler and of the loop that trims it.
#include "synwave/async_resampler.hpp"
#include "synwave/drift_loop.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "check.hpp"

namespace {

using synwave::mux::AsyncResampler;
using synwave::mux::DriftLoop;
namespace test = synwave::test;

// Resamples a sine at `hz` and returns the level of what is not the expected sine, against it, in dB.
double spurious_db(double in_rate, double out_rate, double hz, double ppm) {
    AsyncResampler resampler(1, in_rate, out_rate, 2048);
    resampler.set_trim_ppm(ppm);
    std::vector<float> in(512);
    std::vector<double> out;
    std::vector<float> chunk(1024);
    std::size_t n = 0;
    while (out.size() < 40000) {
        for (float& v : in) {
            v = static_cast<float>(0.8 * std::sin(test::kTwoPi * hz * static_cast<double>(n++) / in_rate));
        }
        resampler.push(in.data(), in.size());
        std::size_t got = 0;
        while ((got = resampler.read(chunk.data(), chunk.size())) != 0) {
            out.insert(out.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(got));
        }
    }
    out.erase(out.begin(), out.begin() + 1000);  // the start of the filter
    const double w = test::kTwoPi * hz * (1.0 + ppm * 1e-6) / out_rate;
    double ss = 0.0, cc = 0.0, sc = 0.0, sy = 0.0, cy = 0.0, yy = 0.0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double s = std::sin(w * static_cast<double>(i));
        const double c = std::cos(w * static_cast<double>(i));
        ss += s * s;
        cc += c * c;
        sc += s * c;
        sy += s * out[i];
        cy += c * out[i];
        yy += out[i] * out[i];
    }
    const double det = ss * cc - sc * sc;
    const double a = (sy * cc - cy * sc) / det;
    const double b = (cy * ss - sy * sc) / det;
    const double fitted = a * sy + b * cy;
    if (std::fabs(std::sqrt(a * a + b * b) - 0.8) > 0.001) {
        return 0.0;  // wrong level
    }
    return 10.0 * std::log10(std::fabs(yy - fitted) / fitted);
}

}  // namespace

int main() {
    for (const double ppm : {-100.0, 0.0, 100.0}) {
        CHECK(spurious_db(48000.0, 48000.0, 1000.0, ppm) < -80.0);
        CHECK(spurious_db(48000.0, 48000.0, 15000.0, ppm) < -80.0);
        CHECK(spurious_db(192000.0, 192000.0, 57000.0, ppm) < -80.0);
        CHECK(spurious_db(192000.0, 192000.0, 80000.0, ppm) < -80.0);
    }
    CHECK(spurious_db(44100.0, 48000.0, 1000.0, 0.0) < -80.0);
    CHECK(spurious_db(96000.0, 48000.0, 1000.0, 0.0) < -80.0);
    CHECK(spurious_db(48000.0, 192000.0, 15000.0, 0.0) < -80.0);

    // The loop against a buffer fed by a source that is 80 ppm fast, then 80 ppm slow.
    for (const double drift : {80.0, -80.0}) {
        DriftLoop loop(20.0);
        double level = 20.0;
        double worst = 0.0;
        for (int i = 0; i < 6000; ++i) {  // 10 minutes
            const double ppm = loop.update(level);
            level += (drift - ppm) * 1e-3 * DriftLoop::kIntervalSeconds;
            worst = std::max(worst, std::fabs(level - 20.0));
        }
        CHECK(worst < 5.0);
        CHECK(std::fabs(level - 20.0) < 1.0);
        CHECK(std::fabs(loop.ppm() - drift) < 2.0);
        CHECK(!loop.drift_alarm());
    }
    // A source the loop cannot follow raises the alarm after 30 s at the limit.
    DriftLoop loop(20.0);
    for (int i = 0; i < 400; ++i) {
        loop.update(40.0);
    }
    CHECK(loop.ppm() == DriftLoop::kLimitPpm);
    CHECK(loop.drift_alarm());
    return 0;
}
