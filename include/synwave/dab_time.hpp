// =============================================================================
// SYNWAVE - include/synwave/dab_time.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstdint>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifdef __linux__
#include <sys/timex.h>
#endif

#include "synwave/multiplex.hpp"

namespace synwave::mux::dab {

// Time of the multiplex: the time stamp of each logical frame (TIST in ETI, ATST in EDI, ETSI TS 102 693) and the date and
// time of FIG 0/10. The difference between TAI and UTC is given by hand, so that nothing needs the Internet.

constexpr std::int64_t kUnix2000 = 946684800;  // 2000-01-01T00:00:00 UTC
constexpr std::int64_t kFrameMs = 24;

// Gives `frame` the time of `unix_ms` (milliseconds since 1970, UTC) with `tai_utc` seconds between TAI and UTC (at least 32).
inline void stamp(LogicalFrame& frame, std::int64_t unix_ms, unsigned tai_utc) {
    frame.has_time = true;
    frame.utco = tai_utc - 32;
    frame.seconds = static_cast<std::uint32_t>(unix_ms / 1000 - kUnix2000 + frame.utco);
    frame.tsta = static_cast<std::uint32_t>((unix_ms % 1000) * (kTstaPerSecond / 1000));
}

inline fic::DateTime date_time(std::int64_t unix_ms) {
    fic::DateTime out;
    const std::int64_t seconds = unix_ms / 1000;
    out.mjd = static_cast<unsigned>(seconds / 86400 + 40587);
    out.hours = static_cast<unsigned>(seconds % 86400 / 3600);
    out.minutes = static_cast<unsigned>(seconds % 3600 / 60);
    out.seconds = static_cast<unsigned>(seconds % 60);
    out.milliseconds = static_cast<unsigned>(unix_ms % 1000);
    return out;
}

// The date and time that ETI carries in MNSC (ETS 300 799, annex A), for the frame with frame phase `frame_phase` whose time is
// `unix_ms`. A group of four frames (phase 0 to 3, and 4 to 7) carries the second of its first frame: type and identifier
// 0; then seconds and minutes (synchronised to the frame); hour and day; month and year. The first byte on ETI is the high
// byte of the result. TIST only gives the position in the second, so this is what tells which second it is.
inline unsigned mnsc_time(unsigned frame_phase, std::int64_t unix_ms) {
    const unsigned part = frame_phase % 4U;
    if (part == 0) {
        return 0;
    }
    const std::int64_t seconds = (unix_ms - static_cast<std::int64_t>(part) * kFrameMs) / 1000;
    const std::int64_t days = seconds / 86400;
    // Civil date of a count of days since 1970-01-01 (proleptic Gregorian calendar).
    const std::int64_t z = days + 719468;
    const std::int64_t era = z / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const unsigned day = static_cast<unsigned>(doy - (153 * mp + 2) / 5 + 1);
    const unsigned month = static_cast<unsigned>(mp < 10 ? mp + 3 : mp - 9);
    const unsigned year = static_cast<unsigned>((yoe + era * 400 + (month <= 2 ? 1 : 0)) % 100);
    const auto bcd = [](unsigned value) { return (value % 10U) | ((value / 10U) << 4); };
    const unsigned second = static_cast<unsigned>(seconds % 60);
    const unsigned minute = static_cast<unsigned>(seconds % 3600 / 60);
    const unsigned hour = static_cast<unsigned>(seconds % 86400 / 3600);
    if (part == 1) {
        return ((bcd(second) | 0x80U) << 8) | bcd(minute) | 0x80U;  // accurate; synchronised to the frame
    }
    return part == 2 ? (bcd(hour) << 8) | bcd(day) : (bcd(month) << 8) | bcd(year);
}

// The TAI-UTC difference from a leap second bulletin (leap-seconds.list, as tzdata installs it), so that it need not be
// written by hand. Nothing is downloaded.
struct LeapBulletin {
    std::vector<std::pair<std::int64_t, unsigned>> steps;  // Unix seconds from which each difference applies
    std::int64_t expires = 0;                              // Unix seconds; 0 when the file does not say

    // The difference at that instant; 0 when the bulletin says nothing about it.
    unsigned at(std::int64_t unix_s) const {
        unsigned found = 0;
        for (const auto& step : steps) {
            if (step.first <= unix_s) {
                found = step.second;
            }
        }
        return found;
    }
};

// False, and `out` untouched, when the text holds no usable line.
inline bool parse_leap_bulletin(const std::string& text, LeapBulletin& out) {
    constexpr std::int64_t kNtpToUnix = 2208988800LL;
    LeapBulletin found;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::string first;
        std::int64_t ntp = 0;
        unsigned offset = 0;
        if (line.rfind("#@", 0) == 0) {
            std::istringstream rest(line.substr(2));
            if (rest >> ntp) {
                found.expires = ntp - kNtpToUnix;
            }
        } else if (!line.empty() && line[0] != '#' && (words >> ntp >> offset) && offset >= 10 && offset <= 255 &&
                   (found.steps.empty() || ntp - kNtpToUnix > found.steps.back().first)) {
            found.steps.emplace_back(ntp - kNtpToUnix, offset);
        }
    }
    if (found.steps.empty()) {
        return false;
    }
    out = std::move(found);
    return true;
}

// Whether the system clock says it is synchronised (NTP or the like). Nothing when the system cannot tell.
inline std::optional<bool> clock_synchronised() {
#ifdef __linux__
    timex state{};
    const int result = adjtimex(&state);
    if (result < 0) {
        return std::nullopt;
    }
    return result != TIME_ERROR && (state.status & STA_UNSYNC) == 0;
#else
    return std::nullopt;
#endif
}

}  // namespace synwave::mux::dab
