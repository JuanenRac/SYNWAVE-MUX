// =============================================================================
// SYNWAVE - include/synwave/dab_time.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstdint>
#include <optional>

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
