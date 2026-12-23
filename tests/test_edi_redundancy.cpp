// =============================================================================
// SYNWAVE - tests/test_edi_redundancy.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/edi.hpp"
#include "synwave/edi_synth.hpp"
#include "synwave/fault.hpp"
#include "synwave/link_stats.hpp"
#include "synwave/pft.hpp"
#include "synwave/redundancy.hpp"

#include <algorithm>
#include <set>

#include "check.hpp"

using namespace synwave::mux;
using edi::synth::Xorshift;
using link::Arrival;
using link::Bytes;

namespace {

// AF packets with consecutive numbers from `first` and made-up content.
std::vector<Bytes> stream(std::size_t count, unsigned first, std::size_t payload, std::uint32_t seed) {
    Xorshift random(seed);
    std::vector<Bytes> out;
    for (std::size_t n = 0; n < count; ++n) {
        Bytes body(payload);
        for (auto& b : body) {
            b = static_cast<std::uint8_t>(random.next());
        }
        out.push_back(edi::synth::make_af((first + n) & 0xFFFFU, edi::synth::kArCrcMajor1Minor0, 'T', body));
    }
    return out;
}

int statistics() {
    link::SequenceTracker t;
    CHECK(t.observe(65534, 1) == Arrival::First);
    CHECK(t.observe(65535, 2) == Arrival::Next);
    CHECK(t.observe(2, 3) == Arrival::Gap);  // 0 and 1 are missing across the wrap
    CHECK(t.stats().lost == 2);
    CHECK(t.observe(0, 4) == Arrival::Late);
    CHECK(t.stats().lost == 1 && t.stats().reordered == 1);
    CHECK(t.observe(0, 4) == Arrival::Duplicate);
    CHECK(t.observe(2, 9) == Arrival::Mismatch);
    CHECK(t.stats().duplicated == 1 && t.stats().mismatched == 1 && t.stats().received == 4);
    // A jump beyond the history is a source that started again, not thousands of losses.
    CHECK(t.observe(30000, 5) == Arrival::Restart);
    CHECK(t.stats().restarts == 1 && t.stats().lost == 1);

    // A source that restarts on numbers just used is recognised by its content after a few packets.
    link::SequenceTracker again;
    for (unsigned n = 0; n < 100; ++n) {
        again.observe(static_cast<std::uint16_t>(n), static_cast<std::uint16_t>(n));
    }
    for (unsigned n = 0; n < 3; ++n) {
        CHECK(again.observe(static_cast<std::uint16_t>(n), 500) == Arrival::Mismatch);
    }
    CHECK(again.observe(3, 500) == Arrival::Restart);
    CHECK(again.observe(4, 500) == Arrival::Next);
    // Old copies of the same packets, from a path that lags, never look like a restart.
    for (unsigned n = 0; n < 50; ++n) {
        again.observe(static_cast<std::uint16_t>(5 + n), 7);
    }
    for (unsigned n = 0; n < 50; ++n) {
        CHECK(again.observe(static_cast<std::uint16_t>(5 + n), 7) == Arrival::Duplicate);
    }
    CHECK(again.stats().restarts == 1);
    return 0;
}

int merging() {
    const std::vector<Bytes> packets = stream(20, 65530, 40, 1);
    link::OrderedMerge merge(3);
    std::vector<Bytes> out;
    merge.push(packets[0], out);
    merge.push(packets[2], out);
    CHECK(out.size() == 1 && merge.held() == 1);
    merge.push(packets[1], out);  // the other path brings the missing one
    merge.push(packets[1], out);
    CHECK(out.size() == 3 && out[1] == packets[1] && out[2] == packets[2]);
    for (std::size_t n = 4; n < 8; ++n) {  // number 3 is on neither path
        merge.push(packets[n], out);
    }
    CHECK(out.size() == 7 && out[3] == packets[4] && merge.held() == 0);
    merge.push(packets[3], out);  // too late: its place was given up
    CHECK(out.size() == 7 && merge.too_late() == 1);
    merge.push(packets[9], out);
    merge.flush(out);
    CHECK(out.size() == 8 && out[7] == packets[9]);

    CHECK(link::sound_af(packets[0]));
    Bytes bad = packets[0];
    bad[8] = static_cast<std::uint8_t>(bad[8] & 0x7F);  // the CRC flag lost on the way
    CHECK(!link::sound_af(bad) && !link::sound_af(Bytes{'A', 'F'}));
    // Something that is neither a packet nor a fragment is counted and not handed on.
    link::Receiver one;
    std::vector<Bytes> nothing;
    one.feed(0, Bytes{'X', 'F', 0, 0}, nothing);
    CHECK(nothing.empty() && one.path(0).damaged == 1);
    return 0;
}

struct Run {
    std::vector<Bytes> delivered;
    std::size_t datagrams = 0;
    std::size_t lost_a = 0;
    std::size_t lost_b = 0;
    std::size_t lost = 0;
};

// Sends every packet (cut by PFT when `options` is given) over one or two faulty paths.
Run send(const std::vector<Bytes>& packets, const pft::Options* options, const link::FaultPlan& a, const link::FaultPlan& b,
         bool two_paths, std::uint32_t seed) {
    link::ReceiverConfig config;
    config.two_paths = two_paths;
    link::Receiver receiver(config);
    link::FaultyPath path_a(a, seed);
    link::FaultyPath path_b(b, seed + 1U);
    Run run;
    std::vector<Bytes> at_a;
    std::vector<Bytes> at_b;
    const auto hand_over = [&]() {
        for (std::size_t i = 0; i < std::max(at_a.size(), at_b.size()); ++i) {
            if (i < at_a.size()) {
                receiver.feed(0, at_a[i], run.delivered);
            }
            if (i < at_b.size()) {
                receiver.feed(1, at_b[i], run.delivered);
            }
        }
        run.datagrams += at_a.size() + at_b.size();
        at_a.clear();
        at_b.clear();
    };
    for (std::size_t n = 0; n < packets.size(); ++n) {
        const std::vector<Bytes> datagrams = options != nullptr
                                                 ? pft::fragment(*options, packets[n], static_cast<std::uint16_t>(n))
                                                 : std::vector<Bytes>{packets[n]};
        for (const Bytes& datagram : datagrams) {
            if (n == 0 || n + 1 == packets.size()) {  // the first and last packets arrive, so that both ends are known
                at_a.push_back(datagram);
                at_b.push_back(datagram);
            } else {
                path_a.push(datagram, at_a);
                if (two_paths) {
                    path_b.push(datagram, at_b);
                }
            }
        }
        hand_over();
    }
    path_a.flush(at_a);
    path_b.flush(at_b);
    hand_over();
    receiver.flush(run.delivered);
    run.lost_a = receiver.path(0).packets.lost;
    run.lost_b = receiver.path(1).packets.lost;
    run.lost = receiver.stats().lost;
    return run;
}

// Every packet delivered is one that was sent, unchanged, once and in order; the positions are given back.
bool in_order(const std::vector<Bytes>& delivered, const std::vector<Bytes>& sent, std::set<std::size_t>& places) {
    std::size_t next = 0;
    for (const Bytes& packet : delivered) {
        while (next < sent.size() && sent[next] != packet) {
            ++next;
        }
        if (next == sent.size()) {
            return false;
        }
        places.insert(next++);
    }
    return true;
}

// Plain AF packets on two paths: exactly what at least one path brought comes out. The expected set is made by running
// the same two faulty paths again with the same seeds.
int plain_paths() {
    const std::vector<Bytes> packets = stream(3000, 64000, 120, 2);  // goes over the wrap
    link::FaultPlan a;
    a.drop = 80;
    a.duplicate = 30;
    a.delay = 40;
    a.corrupt = 20;
    a.truncate = 10;
    link::FaultPlan b = a;
    b.drop = 120;
    b.burst = 3;
    b.burst_length = 20;

    for (const std::uint32_t seed : {11U, 12345U, 0xC0FFEEU}) {
        link::FaultyPath again_a(a, seed);
        link::FaultyPath again_b(b, seed + 1U);
        std::vector<Bytes> arrived;
        for (std::size_t n = 1; n + 1 < packets.size(); ++n) {
            again_a.push(packets[n], arrived);
            again_b.push(packets[n], arrived);
        }
        again_a.flush(arrived);
        again_b.flush(arrived);
        std::set<Bytes> intact(arrived.begin(), arrived.end());
        intact.insert(packets.front());
        intact.insert(packets.back());
        std::size_t expected = 0;
        for (const Bytes& packet : packets) {
            expected += intact.count(packet);
        }

        const Run two = send(packets, nullptr, a, b, true, seed);
        std::set<std::size_t> places;
        CHECK(in_order(two.delivered, packets, places));
        CHECK(places.size() == expected);
        CHECK(two.lost == packets.size() - expected);
        CHECK(two.lost < two.lost_a && two.lost < two.lost_b);
        CHECK(again_b.counts().dropped > 0 && again_a.counts().corrupted > 0 && again_a.counts().delayed > 0);

        const Run same = send(packets, nullptr, a, b, true, seed);
        CHECK(same.delivered == two.delivered && same.datagrams == two.datagrams);
    }
    return 0;
}

// PFT fragments with Reed-Solomon on lossy, damaging paths.
int protected_paths() {
    const std::vector<Bytes> packets = stream(150, 0, 2400, 3);
    pft::Options options;
    options.fec = true;
    options.recoverable = 2;
    options.mtu = 200;
    link::FaultPlan plan;
    plan.drop = 100;
    plan.duplicate = 30;
    plan.delay = 40;
    plan.corrupt = 20;
    plan.truncate = 10;

    const Run one = send(packets, &options, plan, plan, false, 77);
    const Run two = send(packets, &options, plan, plan, true, 77);
    std::set<std::size_t> from_one;
    std::set<std::size_t> from_two;
    CHECK(in_order(two.delivered, packets, from_two));
    for (const Bytes& packet : one.delivered) {  // one path delivers as packets complete, not always in order
        const auto found = std::find(packets.begin(), packets.end(), packet);
        CHECK(found != packets.end());
        from_one.insert(static_cast<std::size_t>(found - packets.begin()));
    }
    CHECK(from_one.size() < packets.size());  // one path alone loses packets
    CHECK(std::includes(from_two.begin(), from_two.end(), from_one.begin(), from_one.end()));
    CHECK(from_two.size() > from_one.size());
    CHECK(from_two.size() + two.lost == packets.size());
    return 0;
}

// What the protection can and cannot do, for every number of lost fragments it can be asked to survive.
int protection_limits() {
    Xorshift random(99);
    for (unsigned m = 1; m <= pft::kMaxRecoverable; ++m) {
        for (const std::size_t size : {std::size_t{60}, std::size_t{700}, std::size_t{3000}}) {
            pft::Options options;
            options.fec = true;
            options.recoverable = m;
            options.mtu = 1400;
            const Bytes packet = stream(1, 5, size, m)[0];
            const std::vector<Bytes> fragments = pft::fragment(options, packet, 9);
            CHECK(fragments.size() > m);
            for (int run = 0; run < 40; ++run) {
                std::set<std::size_t> lost;
                while (lost.size() < m) {
                    lost.insert(random.next() % fragments.size());
                }
                pft::Reassembler reassembler;
                std::size_t delivered = 0;
                for (std::size_t i = 0; i < fragments.size(); ++i) {
                    if (lost.count(i) != 0) {
                        continue;
                    }
                    const pft::Result result = reassembler.feed(fragments[i]);
                    if (result.status == pft::Status::Complete) {
                        CHECK(result.packet == packet);
                        ++delivered;
                    }
                }
                CHECK(delivered == 1);
            }
            // With most fragments gone nothing comes out, rather than something wrong.
            pft::Reassembler reassembler;
            CHECK(reassembler.feed(fragments[0]).status != pft::Status::Complete || fragments.size() <= 2);
        }
    }
    return 0;
}

}  // namespace

int main() {
    if (statistics() != 0 || merging() != 0 || plain_paths() != 0 || protected_paths() != 0 || protection_limits() != 0) {
        return 1;
    }
    return 0;
}
