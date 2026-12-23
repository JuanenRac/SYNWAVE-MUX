// =============================================================================
// SYNWAVE - tests/test_sfn.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Single frequency network in simulation: two sites fed by one multiplexer over paths with different delays. Every
// random number comes from a fixed seed; every figure is invented for the tests.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "synwave/dab_time.hpp"
#include "synwave/edi_out.hpp"
#include "synwave/edi_synth.hpp"
#include "synwave/sfn.hpp"

#include "check.hpp"

using namespace synwave::mux;

namespace {

constexpr std::int64_t kMs = sfn::kTicksPerSecond / 1000;
constexpr std::int64_t kStartUnixMs = 1700000000016;  // a whole number of frames
constexpr std::int64_t kStart = (kStartUnixMs - dab::kUnix2000 * 1000) * kMs;

dab::LogicalFrame stamped(std::int64_t unix_ms) {
    dab::LogicalFrame frame;
    frame.fic.assign(96, 0);
    frame.streams.push_back({1, 0, 0x22, std::vector<std::uint8_t>(192, 7)});
    dab::stamp(frame, unix_ms, 37);
    return frame;
}

int test_stamps() {
    const dab::LogicalFrame frame = stamped(kStartUnixMs + 500);
    CHECK(sfn::stamp_of(frame) == kStart + 500 * kMs);  // UTC again, the TAI difference taken out

    edi::EdiConfig reader;
    const edi::ReadResult result = edi::read_frame(reader, edi::write_af(frame, 0));
    CHECK(result.ok());
    CHECK(sfn::stamp_of(result.frame) == sfn::stamp_of(frame));

    dab::LogicalFrame bare = frame;
    bare.has_time = false;
    CHECK(!sfn::stamp_of(bare));
    CHECK(!sfn::stamp_of(edi::read_frame(reader, edi::write_af(bare, 1)).frame));
    CHECK(!sfn::stamp_ticks(5, 0xFFFFFFFFU, 0));
    CHECK(!sfn::stamp_ticks(5, 1, dab::kTstaPerSecond));
    CHECK(sfn::kFrameTicks == 393216 && sfn::kGuardTicks == 4032);
    return 0;
}

int test_guard_interval() {
    // 30 km and 45 km from the receiver: 50 us apart, well inside the guard interval.
    CHECK(sfn::within_guard_interval(0, 30000, 0, 45000));
    // 100 km apart in path length is about 334 us: outside, unless the near site is delayed.
    CHECK(!sfn::within_guard_interval(0, 10000, 0, 110000));
    CHECK(sfn::within_guard_interval(200 * kMs / 1000, 10000, 0, 110000));
    return 0;
}

int test_late_and_early() {
    sfn::ReleaseConfig config;
    config.delay_ticks = 10 * kMs;
    config.processing_ticks = 50 * kMs;
    config.horizon_ticks = 2000 * kMs;
    config.max_held = 3;
    sfn::Releaser releaser(config);
    const std::int64_t emit = kStart + 10 * kMs;

    CHECK(releaser.offer(std::nullopt, 0, kStart) == sfn::Arrival::NoTimestamp);
    CHECK(releaser.offer(kStart, 1, emit - 50 * kMs + 1) == sfn::Arrival::Late);
    CHECK(releaser.offer(kStart, 1, emit - 2000 * kMs - 1) == sfn::Arrival::TooEarly);
    CHECK(releaser.offer(kStart, 1, emit - 50 * kMs) == sfn::Arrival::Accepted);  // exactly in time
    CHECK(releaser.offer(kStart, 1, emit - 60 * kMs) == sfn::Arrival::Duplicate);
    CHECK(releaser.offer(kStart + 48 * kMs, 3, kStart - 100 * kMs) == sfn::Arrival::Accepted);
    CHECK(releaser.offer(kStart + 72 * kMs, 4, kStart - 100 * kMs) == sfn::Arrival::Accepted);
    CHECK(releaser.offer(kStart + 96 * kMs, 5, kStart - 100 * kMs) == sfn::Arrival::Full);

    CHECK(releaser.due(emit - 50 * kMs - 1).empty());
    std::vector<sfn::Slot> slots = releaser.due(emit - 50 * kMs);
    CHECK(slots.size() == 1 && slots[0].id == 1 && slots[0].emit_ticks == emit && !slots[0].missing);
    // The second frame never came: its instant goes by as missing, and it is late if it turns up afterwards.
    slots = releaser.due(emit - 50 * kMs + 48 * kMs);
    CHECK(slots.size() == 2 && slots[0].missing && slots[0].emit_ticks == emit + 24 * kMs && slots[1].id == 3);
    CHECK(releaser.offer(kStart + 24 * kMs, 2, emit - 100 * kMs) == sfn::Arrival::Late);
    CHECK(releaser.stats().missing == 1 && releaser.stats().late == 2 && releaser.stats().released == 2);
    CHECK(releaser.stats().lowest_margin_ticks == 0);

    // A multiplex that was moved in time: the grid is taken up again from the frame that came.
    releaser.restart();
    CHECK(releaser.offer(kStart + 100 * kMs, 6, kStart) == sfn::Arrival::Accepted);
    CHECK(releaser.due(kStart + 60 * kMs).size() == 1);
    CHECK(releaser.offer(kStart + 130 * kMs, 7, kStart + 60 * kMs) == sfn::Arrival::Accepted);
    slots = releaser.due(kStart + 100 * kMs);
    CHECK(slots.size() == 1 && slots[0].id == 7 && releaser.stats().discontinuities == 1);

    // A clock that jumps far ahead does not produce a flood of empty slots.
    CHECK(releaser.due(kStart + 3600 * 1000 * kMs).empty());
    CHECK(releaser.stats().discontinuities == 2);
    return 0;
}

// One multiplexer, two sites. The stamp is the time of the frame plus the longest network delay allowed for; each path
// takes its own time, with jitter. Returns what each site would emit.
struct Network {
    std::vector<sfn::Emission> emissions[2];
    sfn::ReleaseStats stats[2];
};

Network run_network(std::int64_t offset_ms, std::uint32_t seed, std::size_t frames) {
    constexpr std::int64_t kBaseMs[2] = {40, 310};
    constexpr std::int64_t kJitterMs = 60;
    sfn::ReleaseConfig release;
    release.processing_ticks = 30 * kMs;
    sfn::ClockConfig clock;
    sfn::Site sites[2] = {sfn::Site(release, clock), sfn::Site(release, clock)};

    edi::synth::Xorshift random(seed);
    struct Packet {
        std::int64_t at = 0;
        std::size_t site = 0;
        std::uint64_t id = 0;
        std::vector<std::uint8_t> bytes;
    };
    std::vector<Packet> network;
    for (std::size_t i = 0; i < frames; ++i) {
        const std::int64_t made = kStartUnixMs + static_cast<std::int64_t>(i) * 24;
        dab::LogicalFrame frame = stamped(made + offset_ms);
        frame.count = static_cast<unsigned>(i % 5000);
        const std::vector<std::uint8_t> af = edi::write_af(frame, static_cast<std::uint16_t>(i));
        for (std::size_t s = 0; s < 2; ++s) {
            const std::int64_t delay = kBaseMs[s] * kMs + static_cast<std::int64_t>(random.next() % (kJitterMs * kMs));
            network.push_back({kStart + static_cast<std::int64_t>(i) * sfn::kFrameTicks + delay, s, i, af});
        }
    }
    std::stable_sort(network.begin(), network.end(), [](const Packet& a, const Packet& b) { return a.at < b.at; });

    Network out;
    for (sfn::Site& site : sites) {
        site.reference_present(kStart);
        site.arm(kStart);
    }
    std::size_t next = 0;
    const std::int64_t end = kStart + (static_cast<std::int64_t>(frames) * 24 + offset_ms) * kMs;
    edi::EdiConfig reader;
    for (std::int64_t now = kStart; now < end; now += kMs) {
        for (; next < network.size() && network[next].at <= now; ++next) {
            const Packet& packet = network[next];
            const edi::ReadResult result = edi::read_frame(reader, packet.bytes);
            sites[packet.site].offer(sfn::stamp_of(result.frame), packet.id, packet.at);
        }
        for (std::size_t s = 0; s < 2; ++s) {
            for (const sfn::Emission& emission : sites[s].due(now)) {
                out.emissions[s].push_back(emission);
            }
        }
    }
    out.stats[0] = sites[0].stats();
    out.stats[1] = sites[1].stats();
    return out;
}

int test_two_sites() {
    const Network good = run_network(500, 1234, 200);
    for (std::size_t s = 0; s < 2; ++s) {
        CHECK(good.stats[s].accepted == 200 && good.stats[s].late == 0);
        CHECK(good.stats[s].lowest_margin_ticks > 0);
        CHECK(good.emissions[s].size() >= 200);
    }
    for (std::size_t i = 0; i < 200; ++i) {
        const sfn::Emission& a = good.emissions[0][i];
        const sfn::Emission& b = good.emissions[1][i];
        CHECK(a.slot.id == i && b.slot.id == i && !a.muted && !b.muted);
        CHECK(a.true_ticks == b.true_ticks);  // different paths, the same instant
        CHECK(a.true_ticks == kStart + (static_cast<std::int64_t>(i) * 24 + 500) * kMs);
    }
    // The same seed gives the same run.
    CHECK(run_network(500, 1234, 200).stats[1].lowest_margin_ticks == good.stats[1].lowest_margin_ticks);

    // An offset too short for the slow path: its late frames are dropped and their slots are muted.
    const Network tight = run_network(370, 1234, 200);
    CHECK(tight.stats[0].late == 0);
    CHECK(tight.stats[1].late > 0 && tight.stats[1].late < 200);
    CHECK(tight.stats[1].accepted + tight.stats[1].late == 200);
    CHECK(tight.stats[1].missing > 0);
    return 0;
}

int test_reference_loss() {
    sfn::ClockConfig config;
    config.drift_ppb = 100;
    config.holdover_ticks = 100 * sfn::kTicksPerSecond;
    config.max_error_ticks = 100;  // about 6 us, reached after about 61 s at this drift
    config.relock_ticks = 5 * sfn::kTicksPerSecond;
    sfn::SiteClock clock(config);
    const std::int64_t second = sfn::kTicksPerSecond;

    CHECK(clock.state(0) == sfn::ClockState::Unsynced);
    clock.reference_present(0);
    CHECK(clock.state(second) == sfn::ClockState::Acquiring);
    CHECK(clock.state(5 * second) == sfn::ClockState::Locked);
    clock.reference_lost(10 * second);
    CHECK(clock.state(40 * second) == sfn::ClockState::Holdover);
    CHECK(clock.error_ticks(20 * second) == 16);  // 10 s at 100 ppb
    CHECK(clock.state(71 * second) == sfn::ClockState::Holdover);
    CHECK(clock.state(72 * second) == sfn::ClockState::Unsynced);  // the error passed its limit
    clock.reference_present(80 * second);
    CHECK(clock.state(81 * second) == sfn::ClockState::Acquiring);
    CHECK(clock.error_ticks(81 * second) != 0);  // not corrected until the reference has held
    CHECK(clock.state(85 * second) == sfn::ClockState::Locked && clock.error_ticks(85 * second) == 0);

    // Without figures there is no holdover at all.
    sfn::SiteClock bare;
    bare.reference_present(0);
    CHECK(bare.state(0) == sfn::ClockState::Locked);
    bare.reference_lost(second);
    CHECK(bare.state(second) == sfn::ClockState::Unsynced);

    // A site: muted until armed, skews while holding over, mutes by itself and stays muted when the reference returns.
    sfn::ReleaseConfig release;
    config.max_error_ticks = 1000000;
    config.holdover_ticks = 2 * second;
    config.relock_ticks = 0;
    config.drift_ppb = 1000;
    sfn::Site site(release, config);
    CHECK(!site.arm(kStart));
    std::int64_t now = kStart;
    std::size_t clear = 0;
    std::size_t muted = 0;
    std::int64_t worst_skew = 0;
    site.reference_present(now);
    for (int i = 0; i < 250; ++i) {  // six seconds, a frame every 24 ms, offered one second ahead
        now = kStart + i * sfn::kFrameTicks;
        const std::int64_t emit = now + second;
        site.offer(emit, static_cast<std::uint64_t>(i), now);
        if (i == 2) {
            CHECK(site.due(now).empty() && !site.armed());
            CHECK(site.arm(now));
        }
        if (i == 60) {
            site.reference_lost(now);
        }
        if (i == 200) {
            site.reference_present(now);
        }
        for (const sfn::Emission& emission : site.due(now)) {
            if (emission.muted) {
                ++muted;
            } else {
                ++clear;
                const std::int64_t skew = emission.slot.emit_ticks - emission.true_ticks;
                worst_skew = std::max(worst_skew, skew);
            }
        }
    }
    CHECK(clear > 0 && muted > 0);
    CHECK(worst_skew > 0 && worst_skew < sfn::kGuardTicks);
    CHECK(site.state(now) == sfn::ClockState::Locked);
    CHECK(!site.armed());  // the return of the reference gives no permission
    CHECK(site.arm(now));
    return 0;
}

}  // namespace

int main() {
    if (test_stamps() || test_guard_interval() || test_late_and_early() || test_two_sites() || test_reference_loss()) {
        return 1;
    }
    return 0;
}
