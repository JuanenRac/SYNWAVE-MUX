// =============================================================================
// SYNWAVE - tests/test_leveller.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

#include "check.hpp"
#include "synwave/leveller.hpp"

namespace {

constexpr double kRate = 48000.0;
constexpr double kPi = 3.141592653589793;

using Audio = std::vector<std::int16_t>;

// A sine on both channels, `dbfs` its peak.
void tone(Audio& audio, double hz, double dbfs, double seconds, double phase = 0.0) {
    const double peak = 32768.0 * std::pow(10.0, dbfs / 20.0);
    const auto frames = static_cast<std::size_t>(seconds * kRate);
    for (std::size_t n = 0; n < frames; ++n) {
        const double value = std::round(peak * std::sin(2.0 * kPi * hz * static_cast<double>(n) / kRate + phase));
        const auto sample = static_cast<std::int16_t>(std::clamp(value, -32768.0, 32767.0));
        audio.push_back(sample);
        audio.push_back(sample);
    }
}

Audio levelled(const Audio& in, std::size_t piece = 1152) {
    synwave::Leveller leveller;
    Audio out;
    for (std::size_t at = 0; at < in.size() / 2; at += piece) {
        leveller.process(in.data() + 2 * at, std::min(piece, in.size() / 2 - at), out);
    }
    leveller.flush(out);
    return out;
}

// Loudness of a stretch of a 1 kHz stereo sine: BS.1770 gives its level in dBFS peak (both channels add to it).
double tone_lufs(const Audio& audio, double from_s, double seconds) {
    double sum = 0;
    const auto from = static_cast<std::size_t>(from_s * kRate), frames = static_cast<std::size_t>(seconds * kRate);
    for (std::size_t n = from; n < from + frames; ++n) {
        const double value = audio[2 * n] / 32768.0;
        sum += value * value;
    }
    return 10.0 * std::log10(sum / static_cast<double>(frames) * 2.0);
}

int peak_of(const Audio& audio, double from_s, double seconds) {
    int peak = 0;
    const auto from = static_cast<std::size_t>(from_s * kRate), frames = static_cast<std::size_t>(seconds * kRate);
    for (std::size_t n = 2 * from; n < 2 * (from + frames); ++n) peak = std::max(peak, std::abs(static_cast<int>(audio[n])));
    return peak;
}

}  // namespace

int main() {
    // Quiet and loud programmes both come to -23 LUFS, and what goes in comes out, frame for frame.
    for (const double level : {-38.0, -23.0, -8.0}) {
        Audio in;
        tone(in, 1000.0, level, 8.0);
        const Audio out = levelled(in);
        CHECK(out.size() == in.size());
        CHECK(std::abs(tone_lufs(out, 1.0, 1.0) + 23.0) < 0.5);
        CHECK(std::abs(tone_lufs(out, 6.0, 1.0) + 23.0) < 0.5);
    }
    // The sizes of the pieces change nothing.
    {
        Audio in;
        tone(in, 440.0, -12.0, 2.0);
        CHECK(levelled(in, 7) == levelled(in, 96000));
    }
    // Silence stays silence and noise under -60 dBFS is not brought up, also after a quiet programme that was boosted.
    {
        Audio in;
        tone(in, 1000.0, -38.0, 5.0);
        tone(in, 1000.0, -66.0, 10.0);
        tone(in, 1000.0, -38.0, 4.0);
        const Audio out = levelled(in);
        CHECK(peak_of(out, 10.0, 4.0) < 33);
        CHECK(std::abs(tone_lufs(out, 16.0, 1.0) + 23.0) < 1.5);  // the boost is back when the sound is
        Audio silent(96000 * 2, 0);
        CHECK(peak_of(levelled(silent), 0.0, 2.0) == 0);
    }
    // A much louder passage is met before it sounds, and no peak goes over -2 dBTP.
    {
        Audio in;
        tone(in, 1000.0, -35.0, 6.0);
        tone(in, 1000.0, 0.0, 6.0);
        const Audio out = levelled(in);
        CHECK(peak_of(out, 0.0, 12.0) <= static_cast<int>(32768.0 * std::pow(10.0, -2.0 / 20.0)));
        CHECK(std::abs(tone_lufs(out, 11.0, 1.0) + 23.0) < 1.5);
    }
    // Peaks between samples: a sine at a quarter of the rate, sampled 45 degrees from its peaks, at full scale.
    {
        Audio in;
        tone(in, 12000.0, 2.9, 0.3, kPi / 4.0);  // the samples are just under full scale, the wave 3 dB over them
        Audio loud;
        tone(loud, 1000.0, -23.0, 5.0);
        loud.insert(loud.end(), in.begin(), in.end());
        const Audio out = levelled(loud);
        // The wave of these samples peaks 3 dB over them: under -2 dBTP they stay under -5 dBFS.
        CHECK(peak_of(out, 5.05, 0.2) <= static_cast<int>(32768.0 * std::pow(10.0, -4.9 / 20.0)));
    }
    std::printf("PASS\n");
    return 0;
}
