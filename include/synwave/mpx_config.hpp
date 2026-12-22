// =============================================================================
// SYNWAVE - include/synwave/mpx_config.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace synwave::mux {

// Settings of the FM composite (MPX) and of the RDS data in it. The defaults are conservative: RDS is off and the levels leave
// room below the full deviation. Every value can be set from a configuration text (see parse_mpx_config).
//
// Levels are fractions of the full composite, which stands for max_deviation_hz of carrier deviation. They are design targets
// checked on synthetic signals in the host tests, not measured on a transmitter.
struct MpxConfig {
    double sample_rate_hz = 192000.0;
    double max_deviation_hz = 75000.0;
    bool stereo = true;
    double audio_level = 0.85;
    double pilot_level = 0.09;
    bool rds_enabled = false;
    double rds_level = 0.03;
    std::uint16_t rds_pi = 0;
    std::string rds_ps;
    std::string rds_radiotext;
    int rds_pty = 0;
    bool rds_tp = false;
    bool rds_ta = false;
    bool rds_music = true;
};

constexpr double kPilotHz = 19000.0;
constexpr double kMinSampleRateHz = 152000.0;
constexpr double kMaxSampleRateHz = 1000000.0;
constexpr double kMaxDeviationLimitHz = 75000.0;
constexpr double kPilotMin = 0.08;
constexpr double kPilotMax = 0.10;
constexpr double kRdsMax = 0.10;

namespace detail {

inline bool printable(const std::string& text) {
    for (const char c : text) {
        const int code = static_cast<unsigned char>(c);
        if (code < 0x20 || code > 0x7E) {
            return false;
        }
    }
    return true;
}

inline std::string_view trim(std::string_view text) {
    const auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    while (!text.empty() && blank(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && blank(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

// strtod and strtoul skip leading white space of their own (including vertical tab and form feed, which trim leaves alone); a
// number with any control character is refused instead, so "\v-1" cannot slip past the sign check of to_unsigned.
inline bool has_control(const std::string& text) {
    for (const char c : text) {
        const int code = static_cast<unsigned char>(c);
        if (code < 0x20 || code == 0x7F) {
            return true;
        }
    }
    return false;
}

inline bool to_double(std::string_view text, double& out) {
    const std::string copy(text);
    if (has_control(copy)) {
        return false;
    }
    char* end = nullptr;
    out = std::strtod(copy.c_str(), &end);
    return !copy.empty() && end == copy.c_str() + copy.size() && std::isfinite(out);
}

inline bool to_bool(std::string_view text, bool& out) {
    if (text == "true" || text == "1" || text == "on" || text == "yes") {
        out = true;
        return true;
    }
    if (text == "false" || text == "0" || text == "off" || text == "no") {
        out = false;
        return true;
    }
    return false;
}

inline bool to_unsigned(std::string_view text, int base, unsigned long& out) {
    const std::string copy(text);
    if (has_control(copy)) {
        return false;
    }
    char* end = nullptr;
    out = std::strtoul(copy.c_str(), &end, base);
    return !copy.empty() && copy.front() != '-' && end == copy.c_str() + copy.size();
}

}  // namespace detail

// An empty string when the configuration is usable, otherwise the first problem found.
inline std::string validate(const MpxConfig& c) {
    if (!(c.sample_rate_hz >= kMinSampleRateHz && c.sample_rate_hz <= kMaxSampleRateHz)) {
        return "sample_rate_hz must be between 152000 and 1000000";
    }
    if (!(c.max_deviation_hz > 0.0 && c.max_deviation_hz <= kMaxDeviationLimitHz)) {
        return "max_deviation_hz must be above 0 and at most 75000";
    }
    if (!(c.audio_level > 0.0 && c.audio_level <= 1.0)) {
        return "audio_level must be above 0 and at most 1";
    }
    if (c.stereo && !(c.pilot_level >= kPilotMin && c.pilot_level <= kPilotMax)) {
        return "pilot_level must be between 0.08 and 0.10 when stereo is on";
    }
    if (c.rds_enabled && !(c.rds_level > 0.0 && c.rds_level <= kRdsMax)) {
        return "rds_level must be above 0 and at most 0.10 when rds_enabled is on";
    }
    if (c.rds_enabled && c.rds_pi == 0) {
        return "rds_pi must not be 0 when rds_enabled is on";
    }
    const double total = c.audio_level + (c.stereo ? c.pilot_level : 0.0) + (c.rds_enabled ? c.rds_level : 0.0);
    if (total > 1.0 + 1e-12) {
        return "audio, pilot and RDS levels add up to more than the full composite";
    }
    if (c.rds_ps.size() > 8 || !detail::printable(c.rds_ps)) {
        return "rds_ps must be at most 8 printable ASCII characters";
    }
    if (c.rds_radiotext.size() > 64 || !detail::printable(c.rds_radiotext)) {
        return "rds_radiotext must be at most 64 printable ASCII characters";
    }
    if (c.rds_pty < 0 || c.rds_pty > 31) {
        return "rds_pty must be between 0 and 31";
    }
    return std::string();
}

// Reads "key = value" lines ('#' starts a comment line) over the defaults. On success the result is stored in `config` and the
// returned string is empty; otherwise `config` is left unchanged and the string names the line and the problem.
inline std::string parse_mpx_config(std::string_view text, MpxConfig& config) {
    MpxConfig c;
    std::size_t line_number = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = detail::trim(text.substr(start, end - start));
        start = end + 1;
        ++line_number;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(line_number) + ": ";
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            return where + "expected key = value";
        }
        const std::string key(detail::trim(line.substr(0, equals)));
        const std::string_view value = detail::trim(line.substr(equals + 1));
        bool ok = true;
        double number = 0.0;
        unsigned long whole = 0;
        if (key == "sample_rate_hz") {
            ok = detail::to_double(value, c.sample_rate_hz);
        } else if (key == "max_deviation_hz") {
            ok = detail::to_double(value, c.max_deviation_hz);
        } else if (key == "stereo") {
            ok = detail::to_bool(value, c.stereo);
        } else if (key == "audio_level") {
            ok = detail::to_double(value, c.audio_level);
        } else if (key == "pilot_level") {
            ok = detail::to_double(value, c.pilot_level);
        } else if (key == "rds_enabled") {
            ok = detail::to_bool(value, c.rds_enabled);
        } else if (key == "rds_level") {
            ok = detail::to_double(value, c.rds_level);
        } else if (key == "rds_pi") {
            ok = detail::to_unsigned(value, 16, whole) && whole <= 0xFFFF;
            c.rds_pi = static_cast<std::uint16_t>(whole);
        } else if (key == "rds_ps") {
            c.rds_ps = std::string(value);
        } else if (key == "rds_radiotext") {
            c.rds_radiotext = std::string(value);
        } else if (key == "rds_pty") {
            ok = detail::to_double(value, number) && number >= 0.0 && number <= 31.0 && number == std::floor(number);
            c.rds_pty = ok ? static_cast<int>(number) : 0;
        } else if (key == "rds_tp") {
            ok = detail::to_bool(value, c.rds_tp);
        } else if (key == "rds_ta") {
            ok = detail::to_bool(value, c.rds_ta);
        } else if (key == "rds_music") {
            ok = detail::to_bool(value, c.rds_music);
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    const std::string problem = validate(c);
    if (!problem.empty()) {
        return problem;
    }
    config = c;
    return std::string();
}

}  // namespace synwave::mux
