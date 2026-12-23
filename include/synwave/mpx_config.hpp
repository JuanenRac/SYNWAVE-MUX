// =============================================================================
// SYNWAVE - include/synwave/mpx_config.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace synwave::mux {

constexpr std::size_t kMaxAlternativeFrequencies = 25;  // one list of method A
constexpr std::size_t kMaxOtherStations = 4;
constexpr std::size_t kMaxSequenceGroups = 32;
constexpr int kMinClockOffsetHalfHours = -24;  // UTC-12:00
constexpr int kMaxClockOffsetHalfHours = 28;   // UTC+14:00

// Another station announced with Enhanced Other Networks (group 14).
struct OtherStation {
    std::uint16_t pi = 0;
    std::string ps;
    int pty = 0;
    bool tp = false;
    bool ta = false;
    std::vector<double> af;  // MHz
};

// The groups the scheduler can be told to repeat.
enum class GroupSlot { Name, Text, Other };  // 0A, 2A, 14A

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
    std::vector<double> rds_af;          // alternative frequencies in MHz (method A), empty for none
    bool rds_ct = false;                 // clock-time (group 4A), sent only while the scheduler has been given the time
    int rds_ct_offset_half_hours = 0;    // local time offset carried with the clock-time
    std::vector<OtherStation> rds_eon;   // Enhanced Other Networks
    std::string rds_sequence;            // for example "0A,2A,0A,14A"; empty for the built-in order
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

// The 8-bit code of an FM alternative frequency (87.6 to 107.9 MHz in steps of 0.1 MHz), or 0 when it has none.
inline unsigned af_code(double mhz) {
    const double steps = (mhz - 87.5) * 10.0;
    if (!(steps > 0.5 && steps < 204.5) || std::fabs(steps - std::round(steps)) > 1e-6) {
        return 0;
    }
    return static_cast<unsigned>(std::lround(steps));
}

inline bool valid_frequencies(const std::vector<double>& list) {
    if (list.size() > kMaxAlternativeFrequencies) {
        return false;
    }
    for (const double mhz : list) {
        if (af_code(mhz) == 0) {
            return false;
        }
    }
    return true;
}

// "87.6,101.3": an empty text is an empty list.
inline bool to_frequencies(std::string_view text, std::vector<double>& out) {
    out.clear();
    while (!text.empty()) {
        const std::size_t comma = text.find(',');
        double mhz = 0.0;
        if (!to_double(trim(text.substr(0, comma)), mhz) || out.size() >= kMaxAlternativeFrequencies) {
            return false;
        }
        out.push_back(mhz);
        if (comma == std::string_view::npos) {
            break;
        }
        text.remove_prefix(comma + 1);
        if (trim(text).empty()) {
            return false;
        }
    }
    return true;
}

// The slots named by a sequence text; false when a name is unknown or there are too many.
inline bool to_sequence(std::string_view text, std::vector<GroupSlot>& out) {
    out.clear();
    while (!text.empty()) {
        const std::size_t comma = text.find(',');
        const std::string_view name = trim(text.substr(0, comma));
        if (out.size() >= kMaxSequenceGroups) {
            return false;
        }
        if (name == "0A") {
            out.push_back(GroupSlot::Name);
        } else if (name == "2A") {
            out.push_back(GroupSlot::Text);
        } else if (name == "14A") {
            out.push_back(GroupSlot::Other);
        } else {
            return false;
        }
        if (comma == std::string_view::npos) {
            break;
        }
        text.remove_prefix(comma + 1);
        if (trim(text).empty()) {
            return false;
        }
    }
    return true;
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
    // Without the traffic programme flag, the announcement flag has another meaning and is set by the scheduler alone.
    if (c.rds_ta && !c.rds_tp) {
        return "rds_ta needs rds_tp";
    }
    if (!detail::valid_frequencies(c.rds_af)) {
        return "rds_af must be at most 25 frequencies from 87.6 to 107.9 MHz in steps of 0.1";
    }
    if (c.rds_ct_offset_half_hours < kMinClockOffsetHalfHours || c.rds_ct_offset_half_hours > kMaxClockOffsetHalfHours) {
        return "rds_ct_offset must be between -24 and 28 half hours";
    }
    if (c.rds_eon.size() > kMaxOtherStations) {
        return "at most 4 other stations can be announced";
    }
    for (std::size_t i = 0; i < c.rds_eon.size(); ++i) {
        const OtherStation& other = c.rds_eon[i];
        if (other.pi == 0 || other.pi == c.rds_pi) {
            return "the PI of another station must not be 0 or the own PI";
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (c.rds_eon[j].pi == other.pi) {
                return "the PI of another station is repeated";
            }
        }
        if (other.ps.size() > 8 || !detail::printable(other.ps)) {
            return "the name of another station must be at most 8 printable ASCII characters";
        }
        if (other.pty < 0 || other.pty > 31) {
            return "the program type of another station must be between 0 and 31";
        }
        if (other.ta && !other.tp) {
            return "the announcement flag of another station needs its traffic programme flag";
        }
        if (!detail::valid_frequencies(other.af)) {
            return "the frequencies of another station must be at most 25 from 87.6 to 107.9 MHz in steps of 0.1";
        }
    }
    if (!c.rds_sequence.empty()) {
        std::vector<GroupSlot> slots;
        if (!detail::to_sequence(c.rds_sequence, slots)) {
            return "rds_sequence must list at most 32 of 0A, 2A and 14A";
        }
        bool name = false;
        bool text = false;
        bool other = false;
        for (const GroupSlot slot : slots) {
            name = name || slot == GroupSlot::Name;
            text = text || slot == GroupSlot::Text;
            other = other || slot == GroupSlot::Other;
        }
        if (!name || (!c.rds_radiotext.empty() && !text) || (!c.rds_eon.empty() && !other)) {
            return "rds_sequence must have 0A, and 2A and 14A when there is radio text or another station";
        }
    }
    return std::string();
}

// Reads "key = value" lines ('#' starts a comment line) over the defaults. On success the result is stored in `config` and the
// returned string is empty; otherwise `config` is left unchanged and the string names the line and the problem.
inline std::string parse_mpx_config(std::string_view text, MpxConfig& config) {
    MpxConfig c;
    std::array<OtherStation, kMaxOtherStations> others{};
    std::array<bool, kMaxOtherStations> named{};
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
        } else if (key == "rds_af") {
            ok = detail::to_frequencies(value, c.rds_af);
        } else if (key == "rds_ct") {
            ok = detail::to_bool(value, c.rds_ct);
        } else if (key == "rds_ct_offset") {
            ok = detail::to_double(value, number) && number >= kMinClockOffsetHalfHours && number <= kMaxClockOffsetHalfHours &&
                 number == std::floor(number);
            c.rds_ct_offset_half_hours = ok ? static_cast<int>(number) : 0;
        } else if (key == "rds_sequence") {
            c.rds_sequence = std::string(value);
        } else if (key.size() > 9 && key.compare(0, 7, "rds_eon") == 0 && key[7] >= '1' &&
                   key[7] < static_cast<char>('1' + kMaxOtherStations) && key[8] == '_') {
            const std::size_t index = static_cast<std::size_t>(key[7] - '1');
            OtherStation& other = others[index];
            const std::string field = key.substr(9);
            named[index] = true;
            if (field == "pi") {
                ok = detail::to_unsigned(value, 16, whole) && whole <= 0xFFFF;
                other.pi = static_cast<std::uint16_t>(whole);
            } else if (field == "ps") {
                other.ps = std::string(value);
            } else if (field == "pty") {
                ok = detail::to_double(value, number) && number >= 0.0 && number <= 31.0 && number == std::floor(number);
                other.pty = ok ? static_cast<int>(number) : 0;
            } else if (field == "tp") {
                ok = detail::to_bool(value, other.tp);
            } else if (field == "ta") {
                ok = detail::to_bool(value, other.ta);
            } else if (field == "af") {
                ok = detail::to_frequencies(value, other.af);
            } else {
                return where + "unknown key " + key;
            }
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    for (std::size_t i = 0; i < kMaxOtherStations; ++i) {
        if (named[i]) {
            c.rds_eon.push_back(others[i]);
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
