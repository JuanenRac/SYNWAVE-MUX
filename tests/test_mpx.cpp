// =============================================================================
// SYNWAVE - tests/test_mpx.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Synthetic-signal checks of the composite model on a host: pilot level, stereo separation, RDS level and readback, and the
// largest deviation. Nothing here is measured on a transmitter.
#include "synwave/mpx.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <stdexcept>
#include <string>
#include <vector>

#include "check.hpp"

namespace {

using synwave::mux::MpxConfig;
using synwave::mux::MpxEncoder;
namespace test = synwave::test;
namespace rds = synwave::mux::rds;

constexpr double kPilot = 19000.0;

MpxConfig stereo_config() {
    MpxConfig config;
    config.sample_rate_hz = test::kSampleRate;
    return config;
}

MpxConfig rds_config() {
    MpxConfig config = stereo_config();
    config.audio_level = 0.88;
    config.rds_enabled = true;
    config.rds_pi = 0x2C01;
    config.rds_ps = "SYNWAVE";
    config.rds_radiotext = "Host model of the composite";
    return config;
}

// The composite of a left and a right sine (0 amplitude: silent), over `count` samples.
std::vector<double> render(const MpxConfig& config, double left_amp, double left_hz, double right_amp, double right_hz, std::size_t count) {
    MpxEncoder encoder(config);
    std::vector<double> out(count);
    for (std::size_t n = 0; n < count; ++n) {
        const double t = static_cast<double>(n) / config.sample_rate_hz;
        out[n] = encoder.process(left_amp * std::sin(test::kTwoPi * left_hz * t), right_amp * std::sin(test::kTwoPi * right_hz * t));
    }
    return out;
}

// Left and right amplitude at `hz` recovered by the stereo decoding rule (L = M + D, R = M - D) with the 38 kHz subcarrier
// taken from the pilot phase.
void decode_stereo(const std::vector<double>& x, double hz, double audio_level, double& left, double& right) {
    std::vector<double> difference(x.size());
    for (std::size_t n = 0; n < x.size(); ++n) {
        const double cycles = static_cast<double>(n) * kPilot / test::kSampleRate;
        difference[n] = 2.0 * x[n] * std::sin(test::kTwoPi * 2.0 * cycles);
    }
    const std::complex<double> mid = test::component(x, hz);
    const std::complex<double> side = test::component(difference, hz);
    left = std::abs(mid + side) / audio_level;
    right = std::abs(mid - side) / audio_level;
}

}  // namespace

int main() {
    // Pilot level: 9 % of the composite, that is 6.75 kHz of deviation, with the audio silent and with loud audio.
    {
        const MpxConfig config = stereo_config();
        const std::vector<double> quiet = render(config, 0.0, 1000.0, 0.0, 1000.0, test::kWindow);
        CHECK(std::abs(std::abs(test::component(quiet, kPilot)) - 0.09) < 1e-6);
        CHECK(std::abs(MpxEncoder(config).deviation_hz(std::abs(test::component(quiet, kPilot))) - 6750.0) < 0.1);
        const std::vector<double> loud = render(config, 0.9, 1000.0, 0.9, 3000.0, test::kWindow);
        CHECK(std::abs(std::abs(test::component(loud, kPilot)) - 0.09) < 1e-4);
        // Nothing at 38 kHz without a difference signal.
        CHECK(std::abs(test::component(quiet, 38000.0)) < 1e-6);
        // A mono configuration carries no pilot.
        MpxConfig mono = stereo_config();
        mono.stereo = false;
        const std::vector<double> mono_out = render(mono, 0.5, 1000.0, 0.5, 1000.0, test::kWindow);
        CHECK(std::abs(test::component(mono_out, kPilot)) < 1e-6);
        CHECK(std::abs(std::abs(test::component(mono_out, 1000.0)) - 0.85 * 0.5) < 1e-6);
    }

    // Stereo separation: a signal on one channel only leaves the other 60 dB down or more, with and without RDS.
    for (const bool with_rds : {false, true}) {
        const MpxConfig config = with_rds ? rds_config() : stereo_config();
        double left = 0.0;
        double right = 0.0;
        decode_stereo(render(config, 0.8, 1000.0, 0.0, 1000.0, test::kWindow), 1000.0, config.audio_level, left, right);
        CHECK(std::abs(left - 0.8) < 1e-3);
        CHECK(test::decibels(left / std::max(right, 1e-12)) > 60.0);
        decode_stereo(render(config, 0.0, 1000.0, 0.6, 1000.0, test::kWindow), 1000.0, config.audio_level, left, right);
        CHECK(std::abs(right - 0.6) < 1e-3);
        CHECK(test::decibels(right / std::max(left, 1e-12)) > 60.0);
    }

    // The largest deviation never goes over 75 kHz, with full-scale opposite-phase square audio and with inputs beyond full
    // scale, which are clamped.
    {
        for (const bool with_rds : {false, true}) {
            MpxConfig config = with_rds ? rds_config() : stereo_config();
            config.audio_level = 0.88;  // 0.88 + 0.09 + 0.03 uses the whole composite
            MpxEncoder encoder(config);
            double peak = 0.0;
            for (std::size_t n = 0; n < 3 * test::kWindow; ++n) {
                const double t = static_cast<double>(n) / config.sample_rate_hz;
                const double square = std::sin(test::kTwoPi * 997.0 * t) >= 0.0 ? 5.0 : -5.0;
                const double sample = encoder.process(square, -square);
                peak = std::max(peak, std::abs(encoder.deviation_hz(sample)));
            }
            CHECK(peak <= 75000.0 + 1e-6);
            CHECK(peak > 0.7 * 75000.0);
        }
        // A lower reference deviation scales the same composite.
        MpxConfig scaled = stereo_config();
        scaled.max_deviation_hz = 50000.0;
        MpxEncoder encoder(scaled);
        CHECK(std::abs(encoder.deviation_hz(1.0) - 50000.0) < 1e-9);
    }

    // RDS injection: with the audio silent and no pilot, the composite peak is the RDS level (3 % = 2.25 kHz).
    {
        MpxConfig config = rds_config();
        config.stereo = false;
        const std::vector<double> x = render(config, 0.0, 1000.0, 0.0, 1000.0, 4 * test::kWindow);
        double peak = 0.0;
        for (const double v : x) {
            peak = std::max(peak, std::abs(v));
        }
        CHECK(peak <= 0.03 + 1e-12);
        CHECK(peak > 0.9 * 0.03);
    }

    // RDS readback: with stereo audio present, 2 s of composite is demodulated at 57 kHz and read as groups without any error.
    {
        const MpxConfig config = rds_config();
        const std::size_t count = static_cast<std::size_t>(2.0 * test::kSampleRate);
        const std::vector<double> x = render(config, 0.5, 1000.0, 0.3, 2300.0, count);
        const std::size_t bits = static_cast<std::size_t>(static_cast<double>(count) * kPilot / test::kSampleRate / rds::kPilotCyclesPerBit);
        std::vector<double> sums(bits + 2, 0.0);
        for (std::size_t n = 0; n < count; ++n) {
            const double cycles = static_cast<double>(n) * kPilot / test::kSampleRate;
            const std::size_t bit = static_cast<std::size_t>(cycles / rds::kPilotCyclesPerBit);
            const double inside = (cycles - static_cast<double>(bit) * rds::kPilotCyclesPerBit) / rds::kPilotCyclesPerBit;
            sums[bit] += x[n] * std::sin(test::kTwoPi * 3.0 * cycles) * std::sin(test::kTwoPi * inside);
        }
        rds::GroupDecoder decoder;
        for (std::size_t k = 0; k < bits; ++k) {
            decoder.push(sums[k] > 0.0 ? 1 : 0);
        }
        CHECK(decoder.synced());
        CHECK(decoder.bad_blocks() == 0);
        CHECK(decoder.groups().size() >= 20);
        std::string ps(8, '?');
        for (const rds::Group& group : decoder.groups()) {
            CHECK(group[0] == 0x2C01);
            if ((group[1] >> 12) == 0) {
                const std::size_t segment = group[1] & 3U;
                ps[2 * segment] = static_cast<char>(group[3] >> 8);
                ps[2 * segment + 1] = static_cast<char>(group[3] & 0xFF);
            }
        }
        CHECK(ps == "SYNWAVE ");
    }

    // A configuration that is not valid does not build an encoder.
    {
        MpxConfig bad = stereo_config();
        bad.audio_level = 0.99;
        bool thrown = false;
        try {
            MpxEncoder encoder(bad);
        } catch (const std::invalid_argument&) {
            thrown = true;
        }
        CHECK(thrown);
    }
    return 0;
}
