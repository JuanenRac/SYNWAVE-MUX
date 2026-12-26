// =============================================================================
// SYNWAVE - include/synwave/processor_settings.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

// A copy of include/synwave/processor_settings.hpp of SYNWAVE-ENCODER, where it is kept: change it there first.

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

#include "synwave/text_config.hpp"

namespace synwave::encoder {

constexpr std::size_t kBands = 5;
constexpr unsigned long kPresetFormat = 1;

// The sound of a station: everything that may change on air. A preset file states every value; see docs/examples/presets.
// The defaults below are the neutral preset. They are starting points for listening, not proven values.
struct ProcessorPreset {
    std::string name = "neutral";
    unsigned long version = 1;
    double input_gain_db = 0.0;
    double low_cut_hz = 30.0;                  // 20 to 100
    bool phase_rotator = true;
    bool agc_enabled = true;
    double agc_target_dbfs = -18.0;
    double agc_up_db_per_s = 1.0;
    double agc_down_db_per_s = 3.0;
    double agc_range_db = 12.0;                // plus and minus
    double agc_gate_dbfs = -45.0;              // -60 to -30: below this the gain is frozen
    std::array<double, kBands - 1> crossover_hz = {120.0, 500.0, 2000.0, 6000.0};  // each within one octave of these
    double ratio = 3.0;                        // 1 (no compression) to 10
    std::array<double, kBands> threshold_db = {-18.0, -18.0, -18.0, -18.0, -18.0};
    std::array<double, kBands> attack_ms = {30.0, 17.0, 10.0, 5.0, 3.0};
    std::array<double, kBands> release_ms = {400.0, 250.0, 160.0, 110.0, 80.0};
    std::array<double, kBands> band_ceiling_db = {0.0, 0.0, 0.0, 0.0, 0.0};    // of the limiter of each band
    std::array<double, kBands> band_gain_db = {0.0, 0.0, 0.0, 0.0, 0.0};       // mix
    double drive_db = 0.0;                     // into pre-emphasis and the final ceiling
    // The keys below may be left out of a preset file; left out, they keep these values.
    bool multiband_compressor = true;          // off: the bands are split and mixed without compression
    bool band_limiters = true;                 // off: no limiter in each band (the final ceiling stays)
    bool band_agc = false;                     // slow level control of each band, before its compressor
    std::array<double, kBands> band_agc_target_dbfs = {-24.0, -24.0, -24.0, -24.0, -24.0};  // -48 to -6, RMS of the band
    double band_agc_up_db_per_s = 0.5;         // 0 to 10
    double band_agc_down_db_per_s = 2.0;       // 0 to 20
    double band_agc_range_db = 6.0;            // plus and minus, 0 to 12
    double band_agc_gate_dbfs = -50.0;         // -60 to -30: a band below this keeps its gain
};

// What belongs to the station and does not change with the sound.
struct ProcessorStation {
    double preemphasis_us = 50.0;              // 50 or 75 (0 = none)
    double preemphasis_pole_us = 4.0;
    double ceiling = 1.0;                      // peak of the output: 1 = the deviation the station leaves for audio
    bool swap_channels = false;
    double band_lookahead_ms = 1.0;            // 0 to 5
    double peak_lookahead_ms = 1.0;            // 0.1 to 5
    double hf_release_ms = 20.0;
    double crossfade_ms = 50.0;
    double cpu_high = 0.90;                    // load at or above this switches to the minimal chain
    double cpu_low = 0.70;                     // load must stay at or below this ...
    double cpu_recover_s = 60.0;               // ... this long before the full chain comes back
};

namespace detail {

inline bool between(double value, double low, double high) { return value >= low && value <= high; }  // false for NaN

template <std::size_t N>
bool read_list(std::string_view value, std::array<double, N>& out) {
    std::size_t start = 0;
    for (std::size_t i = 0; i < N; ++i) {
        const std::size_t end = value.find(',', start);
        if ((end == std::string_view::npos) != (i == N - 1)) {
            return false;
        }
        const std::size_t stop = end == std::string_view::npos ? value.size() : end;
        if (!text::to_double(text::trim(value.substr(start, stop - start)), out[i])) {
            return false;
        }
        start = stop + 1;
    }
    return true;
}

template <std::size_t N>
bool all_between(const std::array<double, N>& values, double low, double high) {
    for (const double value : values) {
        if (!between(value, low, high)) {
            return false;
        }
    }
    return true;
}

}  // namespace detail

// An empty string when the preset is usable, otherwise the first problem found.
inline std::string validate(const ProcessorPreset& p) {
    using detail::between;
    if (p.name.empty() || p.name.size() > 32 || !text::printable(p.name)) {
        return "name must be 1 to 32 printable characters";
    }
    if (p.version < 1) {
        return "version must be 1 or more";
    }
    if (!between(p.input_gain_db, -24.0, 24.0)) {
        return "input_gain_db must be between -24 and 24";
    }
    if (!between(p.low_cut_hz, 20.0, 100.0)) {
        return "low_cut_hz must be between 20 and 100";
    }
    if (!between(p.agc_target_dbfs, -30.0, -6.0)) {
        return "agc_target_dbfs must be between -30 and -6";
    }
    if (!between(p.agc_up_db_per_s, 0.0, 10.0) || !between(p.agc_down_db_per_s, 0.0, 20.0)) {
        return "agc rates must be 0 to 10 dB/s up and 0 to 20 dB/s down";
    }
    if (!between(p.agc_range_db, 0.0, 12.0)) {
        return "agc_range_db must be between 0 and 12";
    }
    if (!between(p.agc_gate_dbfs, -60.0, -30.0)) {
        return "agc_gate_dbfs must be between -60 and -30";
    }
    const ProcessorPreset reference;
    for (std::size_t i = 0; i + 1 < kBands; ++i) {
        if (!between(p.crossover_hz[i], reference.crossover_hz[i] / 2.0, reference.crossover_hz[i] * 2.0) ||
            (i > 0 && !(p.crossover_hz[i] > p.crossover_hz[i - 1]))) {
            return "crossover_hz must rise and stay within one octave of 120, 500, 2000, 6000";
        }
    }
    if (!between(p.ratio, 1.0, 10.0)) {
        return "ratio must be between 1 and 10";
    }
    if (!detail::all_between(p.threshold_db, -48.0, 0.0)) {
        return "threshold_db must be between -48 and 0";
    }
    if (!detail::all_between(p.attack_ms, 0.1, 500.0) || !detail::all_between(p.release_ms, 10.0, 5000.0)) {
        return "attack_ms must be 0.1 to 500 and release_ms 10 to 5000";
    }
    if (!detail::all_between(p.band_ceiling_db, -24.0, 6.0)) {
        return "band_ceiling_db must be between -24 and 6";
    }
    if (!detail::all_between(p.band_gain_db, -12.0, 12.0)) {
        return "band_gain_db must be between -12 and 12";
    }
    if (!between(p.drive_db, -12.0, 12.0)) {
        return "drive_db must be between -12 and 12";
    }
    if (!detail::all_between(p.band_agc_target_dbfs, -48.0, -6.0)) {
        return "band_agc_target_dbfs must be between -48 and -6";
    }
    if (!between(p.band_agc_up_db_per_s, 0.0, 10.0) || !between(p.band_agc_down_db_per_s, 0.0, 20.0)) {
        return "band AGC rates must be 0 to 10 dB/s up and 0 to 20 dB/s down";
    }
    if (!between(p.band_agc_range_db, 0.0, 12.0)) {
        return "band_agc_range_db must be between 0 and 12";
    }
    if (!between(p.band_agc_gate_dbfs, -60.0, -30.0)) {
        return "band_agc_gate_dbfs must be between -60 and -30";
    }
    return std::string();
}

inline std::string validate(const ProcessorStation& s) {
    using detail::between;
    if (s.preemphasis_us != 0.0 && s.preemphasis_us != 50.0 && s.preemphasis_us != 75.0) {
        return "preemphasis_us must be 0, 50 or 75";
    }
    if (!between(s.preemphasis_pole_us, 1.0, 10.0)) {
        return "preemphasis_pole_us must be between 1 and 10";
    }
    if (!between(s.ceiling, 0.05, 1.0)) {
        return "ceiling must be between 0.05 and 1";
    }
    if (!between(s.band_lookahead_ms, 0.0, 5.0)) {
        return "band_lookahead_ms must be between 0 and 5";
    }
    if (!between(s.peak_lookahead_ms, 0.1, 5.0)) {
        return "peak_lookahead_ms must be between 0.1 and 5";
    }
    if (!between(s.hf_release_ms, 1.0, 500.0)) {
        return "hf_release_ms must be between 1 and 500";
    }
    if (!between(s.crossfade_ms, 1.0, 1000.0)) {
        return "crossfade_ms must be between 1 and 1000";
    }
    if (!between(s.cpu_high, 0.1, 1.0) || !between(s.cpu_low, 0.0, 1.0) || !(s.cpu_low < s.cpu_high)) {
        return "cpu_high must be 0.1 to 1 and cpu_low below it";
    }
    if (!between(s.cpu_recover_s, 0.1, 3600.0)) {
        return "cpu_recover_s must be between 0.1 and 3600";
    }
    return std::string();
}

// Reads a preset file. It must state preset_format = 1 and every setting exactly once (the switches and the band AGC at most
// once), so that a damaged or cut file, or one of another format, is refused. On success the result is stored in `preset` and the returned string is empty; otherwise
// `preset` is left unchanged (the one in use stays).
inline std::string parse_preset(std::string_view source, ProcessorPreset& preset) {
    ProcessorPreset p;
    bool format_seen = false;
    constexpr std::size_t kRequired = 19;  // the keys after these may be left out
    std::array<bool, kRequired + 8> seen{};
    for (const text::Line& line : text::lines_of(source)) {
        const std::string where = "line " + std::to_string(line.number) + ": ";
        std::string key;
        std::string_view value;
        if (!text::split_pair(line.content, key, value)) {
            return where + "expected key = value";
        }
        unsigned long whole = 0;
        if (key == "preset_format") {
            if (!text::to_unsigned(value, 10, 1000000UL, whole) || whole != kPresetFormat) {
                return where + "unsupported preset_format";
            }
            format_seen = true;
            continue;
        }
        std::size_t index = 0;
        bool known = false;
        bool ok = false;
        std::size_t position = 0;
        const auto field = [&](const char* name, auto&& read) {
            if (!known && key == name) {
                known = true;
                index = position;
                ok = read();
            }
            ++position;
        };
        const auto number = [&](const char* name, double& out) { field(name, [&] { return text::to_double(value, out); }); };
        const auto boolean = [&](const char* name, bool& out) { field(name, [&] { return text::to_bool(value, out); }); };
        const auto list = [&](const char* name, auto& out) { field(name, [&] { return detail::read_list(value, out); }); };
        field("name", [&] {
            p.name = std::string(value);
            return true;
        });
        field("version", [&] { return text::to_unsigned(value, 10, 1000000UL, p.version); });
        number("input_gain_db", p.input_gain_db);
        number("low_cut_hz", p.low_cut_hz);
        boolean("phase_rotator", p.phase_rotator);
        boolean("agc_enabled", p.agc_enabled);
        number("agc_target_dbfs", p.agc_target_dbfs);
        number("agc_up_db_per_s", p.agc_up_db_per_s);
        number("agc_down_db_per_s", p.agc_down_db_per_s);
        number("agc_range_db", p.agc_range_db);
        number("agc_gate_dbfs", p.agc_gate_dbfs);
        list("crossover_hz", p.crossover_hz);
        number("ratio", p.ratio);
        list("threshold_db", p.threshold_db);
        list("attack_ms", p.attack_ms);
        list("release_ms", p.release_ms);
        list("band_ceiling_db", p.band_ceiling_db);
        list("band_gain_db", p.band_gain_db);
        number("drive_db", p.drive_db);
        boolean("multiband_compressor", p.multiband_compressor);
        boolean("band_limiters", p.band_limiters);
        boolean("band_agc", p.band_agc);
        list("band_agc_target_dbfs", p.band_agc_target_dbfs);
        number("band_agc_up_db_per_s", p.band_agc_up_db_per_s);
        number("band_agc_down_db_per_s", p.band_agc_down_db_per_s);
        number("band_agc_range_db", p.band_agc_range_db);
        number("band_agc_gate_dbfs", p.band_agc_gate_dbfs);
        if (!known) {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
        if (seen[index]) {
            return where + "repeated key " + key;
        }
        seen[index] = true;
    }
    if (!format_seen) {
        return "preset_format is missing";
    }
    std::size_t count = 0;
    for (std::size_t i = 0; i < kRequired; ++i) {
        count += seen[i] ? 1U : 0U;
    }
    if (count != kRequired) {
        return "the preset does not state every setting";
    }
    const std::string problem = validate(p);
    if (!problem.empty()) {
        return problem;
    }
    preset = p;
    return std::string();
}

// Reads the station settings over the defaults (docs/examples/processor.conf); `station` is unchanged on failure.
inline std::string parse_station(std::string_view source, ProcessorStation& station) {
    ProcessorStation s;
    for (const text::Line& line : text::lines_of(source)) {
        const std::string where = "line " + std::to_string(line.number) + ": ";
        std::string key;
        std::string_view value;
        if (!text::split_pair(line.content, key, value)) {
            return where + "expected key = value";
        }
        bool ok = true;
        if (key == "preemphasis_us") {
            ok = text::to_double(value, s.preemphasis_us);
        } else if (key == "preemphasis_pole_us") {
            ok = text::to_double(value, s.preemphasis_pole_us);
        } else if (key == "ceiling") {
            ok = text::to_double(value, s.ceiling);
        } else if (key == "swap_channels") {
            ok = text::to_bool(value, s.swap_channels);
        } else if (key == "band_lookahead_ms") {
            ok = text::to_double(value, s.band_lookahead_ms);
        } else if (key == "peak_lookahead_ms") {
            ok = text::to_double(value, s.peak_lookahead_ms);
        } else if (key == "hf_release_ms") {
            ok = text::to_double(value, s.hf_release_ms);
        } else if (key == "crossfade_ms") {
            ok = text::to_double(value, s.crossfade_ms);
        } else if (key == "cpu_high") {
            ok = text::to_double(value, s.cpu_high);
        } else if (key == "cpu_low") {
            ok = text::to_double(value, s.cpu_low);
        } else if (key == "cpu_recover_s") {
            ok = text::to_double(value, s.cpu_recover_s);
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    const std::string problem = validate(s);
    if (!problem.empty()) {
        return problem;
    }
    station = s;
    return std::string();
}

}  // namespace synwave::encoder
