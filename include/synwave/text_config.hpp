// =============================================================================
// SYNWAVE - include/synwave/text_config.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

// A copy of include/synwave/text_config.hpp of SYNWAVE-ENCODER, where it is kept: change it there first.

#include <cmath>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace synwave::encoder::text {

// One line of a configuration text: its number (from 1) and its content without the surrounding blanks.
struct Line {
    std::size_t number = 0;
    std::string_view content;
};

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

// The lines that carry something: blank lines and lines starting with '#' are left out.
inline std::vector<Line> lines_of(std::string_view text) {
    std::vector<Line> out;
    std::size_t number = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view content = trim(text.substr(start, end - start));
        start = end + 1;
        ++number;
        if (!content.empty() && content.front() != '#') {
            out.push_back({number, content});
        }
    }
    return out;
}

// Splits "key = value" at the first '='. False when there is no '='.
inline bool split_pair(std::string_view line, std::string& key, std::string_view& value) {
    const std::size_t equals = line.find('=');
    if (equals == std::string_view::npos) {
        return false;
    }
    key = std::string(trim(line.substr(0, equals)));
    value = trim(line.substr(equals + 1));
    return true;
}

inline bool to_double(std::string_view value, double& out) {
    const std::string copy(value);
    char* end = nullptr;
    const double parsed = std::strtod(copy.c_str(), &end);
    if (copy.empty() || end != copy.c_str() + copy.size() || !std::isfinite(parsed)) {
        return false;
    }
    out = parsed;
    return true;
}

inline bool to_bool(std::string_view value, bool& out) {
    if (value == "true" || value == "1" || value == "on" || value == "yes") {
        out = true;
        return true;
    }
    if (value == "false" || value == "0" || value == "off" || value == "no") {
        out = false;
        return true;
    }
    return false;
}

// A whole number in the given base ("0x" prefix allowed in base 16), at most `limit`.
inline bool to_unsigned(std::string_view value, int base, unsigned long limit, unsigned long& out) {
    const std::string copy(value);
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(copy.c_str(), &end, base);
    if (copy.empty() || copy.front() == '-' || end != copy.c_str() + copy.size() || parsed > limit) {
        return false;
    }
    out = parsed;
    return true;
}

inline bool printable(std::string_view value) {
    for (const char c : value) {
        const int code = static_cast<unsigned char>(c);
        if (code < 0x20 || code > 0x7E) {
            return false;
        }
    }
    return true;
}

}  // namespace synwave::encoder::text
