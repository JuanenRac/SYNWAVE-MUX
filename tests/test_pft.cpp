// =============================================================================
// SYNWAVE - tests/test_pft.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/edi.hpp"
#include "synwave/edi_synth.hpp"
#include "synwave/pft.hpp"
#include "synwave/rs.hpp"

#include <algorithm>
#include <set>

#include "check.hpp"

using namespace synwave::mux;
using edi::synth::Xorshift;
using pft::Bytes;
using pft::Status;

namespace {

Bytes af_packet(std::size_t payload, std::uint32_t seed, std::uint8_t ar = edi::synth::kArCrcMajor1Minor0) {
    Xorshift random(seed);
    Bytes body(payload);
    for (auto& b : body) {
        b = static_cast<std::uint8_t>(random.next());
    }
    return edi::synth::make_af(seed & 0xFFFFU, ar, 'T', body);
}

// Feeds every fragment but those in `lost`; true when the packet comes out exactly once and unchanged.
bool round_trip(const std::vector<Bytes>& fragments, const Bytes& packet, const std::set<std::size_t>& lost, bool backwards) {
    pft::Reassembler reassembler;
    std::size_t delivered = 0;
    for (std::size_t n = 0; n < fragments.size(); ++n) {
        const std::size_t i = backwards ? fragments.size() - 1 - n : n;
        if (lost.count(i) != 0) {
            continue;
        }
        const pft::Result result = reassembler.feed(fragments[i]);
        if (result.status == Status::Complete) {
            if (result.packet != packet) {
                return false;
            }
            ++delivered;
        } else if (result.status != Status::Pending && result.status != Status::Duplicate) {
            return false;
        }
    }
    return delivered == 1;
}

int reed_solomon() {
    Xorshift random(7);
    const std::size_t sizes[] = {1, 2, 50, 206, 207};
    for (const std::size_t k : sizes) {
        for (int run = 0; run < 60; ++run) {
            Bytes word(k + rs::kParity);
            for (std::size_t i = 0; i < k; ++i) {
                word[i] = static_cast<std::uint8_t>(random.next());
            }
            CHECK(rs::encode(word.data(), k, word.data() + k));
            const Bytes good = word;
            const std::size_t erased = random.next() % 49U;
            const std::size_t wrong = random.next() % ((48U - erased) / 2U + 1U);
            std::set<std::size_t> places;
            while (places.size() < std::min(erased + wrong, word.size())) {
                places.insert(random.next() % word.size());
            }
            std::vector<std::size_t> erasures;
            for (const std::size_t place : places) {
                if (erasures.size() < erased) {
                    erasures.push_back(place);
                    word[place] = 0;
                } else {
                    word[place] = static_cast<std::uint8_t>(word[place] ^ (1U + random.next() % 255U));
                }
            }
            CHECK(rs::decode(word.data(), k, erasures));
            CHECK(word == good);
        }
    }
    // Beyond its reach the decoder says so and leaves the chunk alone.
    Bytes word(100 + rs::kParity, 0x5A);
    CHECK(rs::encode(word.data(), 100, word.data() + 100));
    for (std::size_t i = 0; i < 40; ++i) {
        word[i * 3] ^= 0xFF;
    }
    const Bytes damaged = word;
    CHECK(!rs::decode(word.data(), 100, {}));
    CHECK(word == damaged);
    CHECK(!rs::decode(word.data(), 100, std::vector<std::size_t>(49, 0)));
    CHECK(!rs::encode(word.data(), 0, word.data()) && !rs::encode(word.data(), 208, word.data()));
    return 0;
}

}  // namespace

int main() {
    // The CRC of the standard: over data followed by its CRC the register ends on the constant 1D0F (annex A).
    const Bytes text = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(edi::crc16(text.data(), text.size()) == 0xD64E);

    if (reed_solomon() != 0) {
        return 1;
    }

    // Plain fragmentation, with the header fields byte by byte.
    pft::Options plain;
    plain.mtu = 100;
    const Bytes packet = af_packet(500, 3);
    const std::vector<Bytes> parts = pft::fragment(plain, packet, 0x1234);
    CHECK(parts.size() == 6);  // 512 bytes in pieces of at most 86
    CHECK(parts[0].size() == 14 + 86 && parts[5].size() == 14 + 82);
    CHECK((Bytes(parts[1].begin(), parts[1].begin() + 12) == Bytes{'P', 'F', 0x12, 0x34, 0, 0, 1, 0, 0, 6, 0x00, 0x56}));
    CHECK(round_trip(parts, packet, {}, false));
    CHECK(round_trip(parts, packet, {}, true));
    CHECK(!round_trip(parts, packet, {2}, false));

    // With FEC and no loss asked for, one fragment holds a small packet whole.
    pft::Options fec;
    fec.fec = true;
    const Bytes small = af_packet(200, 4);
    const std::vector<Bytes> one = pft::fragment(fec, small, 1);
    CHECK(one.size() == 1);
    CHECK(one[0].size() == 16 + 212 + 2 * 48 - 0);  // two chunks of 106 bytes, each with its parity
    CHECK(one[0][12] == 106 && one[0][13] == 0);
    CHECK(round_trip(one, small, {}, false));

    // Any m fragments may be lost, for m from 1 to 5, over many sizes.
    Xorshift random(11);
    const std::size_t payloads[] = {1, 195, 196, 197, 379, 1233, 2000, 5000, 16000};
    for (const std::size_t payload : payloads) {
        for (unsigned m = 1; m <= 5; ++m) {
            pft::Options o = fec;
            o.recoverable = m;
            o.mtu = 600;
            const Bytes af = af_packet(payload, static_cast<std::uint32_t>(payload) + m);
            const std::vector<Bytes> pieces = pft::fragment(o, af, 9);
            CHECK(!pieces.empty());
            for (const Bytes& piece : pieces) {
                CHECK(piece.size() <= o.mtu);
            }
            CHECK(round_trip(pieces, af, {}, false));
            for (int run = 0; run < 6; ++run) {
                std::set<std::size_t> lost;
                while (lost.size() < std::min<std::size_t>(m, pieces.size() - 1)) {
                    lost.insert(random.next() % pieces.size());
                }
                if (pieces.size() > m) {
                    CHECK(round_trip(pieces, af, lost, run % 2 == 1));
                }
            }
        }
    }

    // Wrong bytes inside a payload are repaired, and reported.
    {
        pft::Options o = fec;
        o.recoverable = 1;
        std::vector<Bytes> pieces = pft::fragment(o, packet, 2);
        pieces[0][20] ^= 0x40;
        pft::Reassembler reassembler;
        pft::Result last;
        for (const Bytes& piece : pieces) {
            const pft::Result result = reassembler.feed(piece);
            if (result.status == Status::Complete) {
                last = result;
            }
        }
        CHECK(last.status == Status::Complete && last.packet == packet && last.repaired);
    }

    // A packet without a CRC (the field is 0000) travels too.
    const Bytes no_crc = af_packet(300, 5, edi::synth::kArNoCrcMajor1Minor0);
    CHECK(round_trip(pft::fragment(fec, no_crc, 3), no_crc, {}, false));

    // Damaged headers, addresses, duplicates and disagreements.
    {
        pft::Options o = plain;
        o.addressed = true;
        o.source = 7;
        o.destination = 6;
        const std::vector<Bytes> pieces = pft::fragment(o, packet, 4);
        pft::ReassemblerConfig config;
        config.filter_destination = true;
        config.destination = 5;
        CHECK(pft::Reassembler(config).feed(pieces[0]).status == Status::WrongAddress);
        config.destination = 6;
        config.filter_source = true;
        config.source = 7;
        pft::Reassembler reassembler(config);
        CHECK(reassembler.feed(pieces[0]).status == Status::Pending);
        CHECK(reassembler.feed(pieces[0]).status == Status::Duplicate);
        Bytes bad = pieces[1];
        bad[3] ^= 1;  // inside the header: its CRC no longer agrees
        CHECK(reassembler.feed(bad).status == Status::BadFragment);
        bad = pieces[1];
        bad.pop_back();
        CHECK(reassembler.feed(bad).status == Status::BadFragment);
        CHECK(reassembler.feed(Bytes{'P', 'F'}).status == Status::BadFragment);
        pft::Options other = o;
        other.mtu = 60;
        CHECK(reassembler.feed(pft::fragment(other, packet, 4)[1]).status == Status::Inconsistent);
        // A wrong byte without FEC is caught by the AF CRC.
        std::vector<Bytes> damaged = pft::fragment(o, packet, 5);
        damaged[2].back() ^= 1;
        Status final = Status::Pending;
        for (const Bytes& piece : damaged) {
            final = reassembler.feed(piece).status;
        }
        CHECK(final == Status::Failed && reassembler.lost() == 1);
        CHECK(reassembler.feed(damaged[0]).status == Status::Duplicate);
    }

    // Memory stays bounded: only so many packets wait, and huge ones are refused.
    {
        pft::ReassemblerConfig config;
        config.max_packets_in_flight = 3;
        pft::Reassembler reassembler(config);
        for (std::uint16_t pseq = 0; pseq < 10; ++pseq) {
            CHECK(reassembler.feed(pft::fragment(plain, packet, pseq)[0]).status == Status::Pending);
        }
        CHECK(reassembler.in_flight() == 3 && reassembler.lost() == 7);
        config.max_fragments = 4;
        CHECK(pft::Reassembler(config).feed(pft::fragment(plain, packet, 1)[0]).status == Status::TooLarge);
        config.max_fragments = 1024;
        config.max_packet_bytes = 100;
        CHECK(pft::Reassembler(config).feed(pft::fragment(plain, packet, 1)[0]).status == Status::TooLarge);
    }

    // Random noise is never accepted.
    {
        pft::Reassembler reassembler;
        for (int run = 0; run < 2000; ++run) {
            Bytes noise(random.next() % 64U);
            for (auto& b : noise) {
                b = static_cast<std::uint8_t>(random.next());
            }
            if (noise.size() > 2) {
                noise[0] = 'P';
                noise[1] = 'F';
            }
            CHECK(reassembler.feed(noise).status != Status::Complete);
        }
    }

    // Options that cannot be used give no fragments.
    pft::Options bad;
    bad.recoverable = 1;
    CHECK(!pft::validate(bad).empty() && pft::fragment(bad, packet, 0).empty());
    bad = plain;
    bad.mtu = 31;
    CHECK(!pft::validate(bad).empty());
    bad.mtu = 16384;
    CHECK(!pft::validate(bad).empty());
    CHECK(pft::fragment(plain, Bytes(), 0).empty());
    return 0;
}
