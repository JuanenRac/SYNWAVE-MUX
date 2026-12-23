// =============================================================================
// SYNWAVE - include/synwave/sfn.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "synwave/edi.hpp"
#include "synwave/multiplex.hpp"

namespace synwave::mux::sfn {

// A simulated transmitter site of a single frequency network: it takes time-stamped frames of the multiplex, waits, and
// says at which instant each one would be emitted. It drives no device and emits nothing.
//
// From public specifications: the time stamp of EDI (UTCO, seconds, TSTA; ETSI TS 102 693) and its unit of 1/16.384 MHz,
// the 24 ms logical frame and the guard interval of transmission mode I (504 samples at 2.048 MHz, ETSI EN 300 401).
// A method of this project: the site delay, what counts as late or early, what a gap does, the simulated clock with its
// holdover and the latched mute. Only whole numbers are used, so a run repeats on every computer.

constexpr std::int64_t kTicksPerSecond = dab::kTstaPerSecond;                    // 16 384 000
constexpr std::int64_t kFrameTicks = kTicksPerSecond / 1000 * 24;                // one logical frame
constexpr std::int64_t kGuardTicks = 504 * (kTicksPerSecond / 2048000);          // about 246 us
constexpr std::int64_t kSpeedOfLight = 299792458;                                // m/s

// The instant of a time stamp, in ticks since 2000-01-01T00:00:00 UTC. Nothing when the stamp is not a time.
inline std::optional<std::int64_t> stamp_ticks(unsigned utco, std::uint32_t seconds, std::uint32_t tsta) {
    if (seconds == 0xFFFFFFFFU || tsta >= dab::kTstaPerSecond) {
        return std::nullopt;
    }
    return (static_cast<std::int64_t>(seconds) - static_cast<std::int64_t>(utco)) * kTicksPerSecond + tsta;
}

inline std::optional<std::int64_t> stamp_of(const dab::LogicalFrame& frame) {
    if (!frame.has_time) {
        return std::nullopt;
    }
    return stamp_ticks(frame.utco, frame.seconds, frame.tsta);
}

// The stamp of a frame read from EDI: UTCO (1 byte), seconds (4) and TSTA (3).
inline std::optional<std::int64_t> stamp_of(const edi::Frame& frame) {
    if (!frame.has_timestamp || frame.timestamp.size() != edi::kTimestampBytes) {
        return std::nullopt;
    }
    const std::vector<std::uint8_t>& b = frame.timestamp;
    const std::uint32_t seconds = edi::detail_edi::be32(b.data() + 1);
    const std::uint32_t tsta = (static_cast<std::uint32_t>(b[5]) << 16) | (static_cast<std::uint32_t>(b[6]) << 8) | b[7];
    return stamp_ticks(b[0], seconds, tsta);
}

// Signals of two sites at one receiver are useful to each other when they arrive within the guard interval. The delays are
// those of the sites, the distances those from each site to the receiver. Geometry only: no terrain, no levels.
inline bool within_guard_interval(std::int64_t delay_a_ticks, std::int64_t metres_a, std::int64_t delay_b_ticks,
                                  std::int64_t metres_b) {
    const std::int64_t a = delay_a_ticks + metres_a * kTicksPerSecond / kSpeedOfLight;
    const std::int64_t b = delay_b_ticks + metres_b * kTicksPerSecond / kSpeedOfLight;
    return (a > b ? a - b : b - a) <= kGuardTicks;
}

// ---------------------------------------------------------------------------------------------------------------------
// The waiting room of one site.

struct ReleaseConfig {
    std::int64_t delay_ticks = 0;       // static delay of the site, added to the stamp
    std::int64_t processing_ticks = 0;  // the chain needs a frame this long before it is emitted
    std::int64_t horizon_ticks = 10 * kTicksPerSecond;  // a frame further ahead than this is refused
    std::size_t max_held = 500;                         // most frames waiting
};

enum class Arrival { Accepted, Late, TooEarly, NoTimestamp, Duplicate, Full };

struct ReleaseStats {
    std::size_t accepted = 0;
    std::size_t late = 0;       // arrived after its moment, or for an instant already passed
    std::size_t too_early = 0;  // further ahead than the horizon
    std::size_t unstamped = 0;
    std::size_t duplicated = 0;
    std::size_t refused_full = 0;
    std::size_t released = 0;
    std::size_t missing = 0;          // instants that no frame came for
    std::size_t discontinuities = 0;  // the stamps left the 24 ms grid or the clock jumped
    std::int64_t lowest_margin_ticks = 0;  // least time to spare of an accepted frame; meaningful when accepted > 0
};

// One emission instant of the site, on the clock of the site.
struct Slot {
    std::int64_t emit_ticks = 0;
    std::uint64_t id = 0;  // what was offered; not meaningful when missing
    bool missing = false;
};

class Releaser {
public:
    explicit Releaser(const ReleaseConfig& config = ReleaseConfig()) : config_(config) {}

    // A frame with its stamp arrives when the clock of the site reads `now`.
    Arrival offer(std::optional<std::int64_t> stamp, std::uint64_t id, std::int64_t now) {
        if (!stamp) {
            ++stats_.unstamped;
            return Arrival::NoTimestamp;
        }
        const std::int64_t emit = *stamp + config_.delay_ticks;
        const std::int64_t margin = emit - config_.processing_ticks - now;
        if (held_.count(emit) != 0) {
            ++stats_.duplicated;
            return Arrival::Duplicate;
        }
        if (margin < 0 || (expected_ && emit < *expected_)) {
            ++stats_.late;
            return Arrival::Late;
        }
        if (emit - now > config_.horizon_ticks) {
            ++stats_.too_early;
            return Arrival::TooEarly;
        }
        if (held_.size() >= config_.max_held) {
            ++stats_.refused_full;
            return Arrival::Full;
        }
        held_[emit] = id;
        if (stats_.accepted == 0 || margin < stats_.lowest_margin_ticks) {
            stats_.lowest_margin_ticks = margin;
        }
        ++stats_.accepted;
        return Arrival::Accepted;
    }

    // What has to be handed to the chain by now, in order of emission. After the first frame there is one slot every
    // 24 ms, marked missing when nothing came for it.
    std::vector<Slot> due(std::int64_t now) {
        std::vector<Slot> out;
        if (expected_ && now - *expected_ > config_.horizon_ticks) {  // the clock jumped: start again
            ++stats_.discontinuities;
            expected_.reset();
            while (!held_.empty() && held_.begin()->first - config_.processing_ticks < now) {
                held_.erase(held_.begin());
                ++stats_.late;
            }
        }
        for (;;) {
            const std::int64_t horizon = now + config_.processing_ticks;
            if (!expected_) {
                if (held_.empty() || held_.begin()->first > horizon) {
                    break;
                }
                release(out);
            } else if (*expected_ > horizon) {
                break;
            } else if (!held_.empty() && held_.begin()->first < *expected_ + kFrameTicks) {
                if (held_.begin()->first != *expected_) {
                    ++stats_.discontinuities;
                }
                release(out);
            } else {
                out.push_back({*expected_, 0, true});
                ++stats_.missing;
                *expected_ += kFrameTicks;
            }
        }
        return out;
    }

    // Drops what is waiting and the grid; the counters stay.
    void restart() {
        held_.clear();
        expected_.reset();
    }

    std::size_t held() const { return held_.size(); }
    const ReleaseStats& stats() const { return stats_; }

private:
    void release(std::vector<Slot>& out) {
        const auto first = held_.begin();
        out.push_back({first->first, first->second, false});
        expected_ = first->first + kFrameTicks;
        ++stats_.released;
        held_.erase(first);
    }

    ReleaseConfig config_;
    std::map<std::int64_t, std::uint64_t> held_;
    std::optional<std::int64_t> expected_;
    ReleaseStats stats_;
};

// ---------------------------------------------------------------------------------------------------------------------
// The simulated clock of a site: exact while it has its reference, drifting without it.

struct ClockConfig {
    std::int64_t drift_ppb = 0;        // how fast the free-running oscillator gains (negative: loses)
    std::int64_t holdover_ticks = 0;   // longest time without reference; 0: none
    std::int64_t max_error_ticks = 0;  // largest time error accepted without reference; 0: none
    std::int64_t relock_ticks = 0;     // a returned reference must hold this long before it is used
};

enum class ClockState { Unsynced, Acquiring, Locked, Holdover };

class SiteClock {
public:
    explicit SiteClock(const ClockConfig& config = ClockConfig()) : config_(config) {}

    // `now` is the true time of the simulation, which a real site does not know.
    void reference_present(std::int64_t now) {
        if (!present_) {
            present_ = true;
            since_ = now;
        }
    }

    void reference_lost(std::int64_t now) {
        if (present_) {
            if (now - since_ >= config_.relock_ticks) {  // it had been taken into use
                lost_at_ = now;
            }
            present_ = false;
        }
    }

    ClockState state(std::int64_t now) const {
        if (present_ && now - since_ >= config_.relock_ticks) {
            return ClockState::Locked;
        }
        if (lost_at_ && now - *lost_at_ < config_.holdover_ticks && magnitude(error_ticks(now)) <= config_.max_error_ticks &&
            config_.max_error_ticks > 0) {
            return ClockState::Holdover;
        }
        return present_ ? ClockState::Acquiring : ClockState::Unsynced;
    }

    // How far the clock of the site is from true time.
    std::int64_t error_ticks(std::int64_t now) const {
        if (!lost_at_ || (present_ && now - since_ >= config_.relock_ticks)) {
            return 0;
        }
        const std::int64_t elapsed = now - *lost_at_;
        return elapsed / 1000000000 * config_.drift_ppb + elapsed % 1000000000 * config_.drift_ppb / 1000000000;
    }

    std::int64_t local(std::int64_t now) const { return now + error_ticks(now); }

private:
    static std::int64_t magnitude(std::int64_t v) { return v < 0 ? -v : v; }

    ClockConfig config_;
    bool present_ = false;
    std::int64_t since_ = 0;
    std::optional<std::int64_t> lost_at_;
};

// ---------------------------------------------------------------------------------------------------------------------
// A whole simulated site. It starts muted; only arm() lets a slot through, and only with the reference. When the clock
// can no longer be trusted it disarms, and the return of the reference does not arm it again.

struct Emission {
    Slot slot;
    bool muted = true;
    std::int64_t true_ticks = 0;  // when it would leave, on the true time of the simulation
};

class Site {
public:
    Site(const ReleaseConfig& release, const ClockConfig& clock) : clock_(clock), releaser_(release) {}

    void reference_present(std::int64_t now) { clock_.reference_present(now); }
    void reference_lost(std::int64_t now) { clock_.reference_lost(now); }

    // An order of a person or of the software above. False when the clock is not locked.
    bool arm(std::int64_t now) {
        armed_ = clock_.state(now) == ClockState::Locked;
        return armed_;
    }
    void disarm() { armed_ = false; }
    bool armed() const { return armed_; }

    Arrival offer(std::optional<std::int64_t> stamp, std::uint64_t id, std::int64_t now) {
        return releaser_.offer(stamp, id, clock_.local(now));
    }

    std::vector<Emission> due(std::int64_t now) {
        const ClockState state = clock_.state(now);
        if (state != ClockState::Locked && state != ClockState::Holdover) {
            armed_ = false;
        }
        std::vector<Emission> out;
        for (const Slot& slot : releaser_.due(clock_.local(now))) {
            out.push_back({slot, !armed_ || slot.missing, slot.emit_ticks - clock_.error_ticks(now)});
        }
        return out;
    }

    ClockState state(std::int64_t now) const { return clock_.state(now); }
    const SiteClock& clock() const { return clock_; }
    const ReleaseStats& stats() const { return releaser_.stats(); }

private:
    SiteClock clock_;
    Releaser releaser_;
    bool armed_ = false;
};

}  // namespace synwave::mux::sfn
