// =============================================================================
// SYNWAVE - tests/test_rds.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/rds.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "check.hpp"

namespace {

using synwave::mux::MpxConfig;
namespace rds = synwave::mux::rds;

// The offset word advanced `steps` times through the generator register.
std::uint32_t advance(std::uint32_t value, int steps) {
    for (int i = 0; i < steps; ++i) {
        value <<= 1;
        if ((value & 0x400U) != 0) {
            value ^= rds::kGenerator;
        }
    }
    return value;
}

MpxConfig make_config() {
    MpxConfig config;
    config.rds_enabled = true;
    config.rds_pi = 0x2C01;
    config.rds_ps = "SYNWAVE";
    config.rds_radiotext = "Test radio text for the host model";
    config.rds_pty = 10;
    config.rds_tp = true;
    return config;
}

}  // namespace

int main() {
    // The offset words reproduce the published syndrome table (A, B, C, C', D).
    CHECK(advance(rds::kOffsets[0], 325) == 0x3D8);
    CHECK(advance(rds::kOffsets[1], 325) == 0x3D4);
    CHECK(advance(rds::kOffsets[2], 325) == 0x25C);
    CHECK(advance(rds::kOffsetCPrime, 325) == 0x3CC);
    CHECK(advance(rds::kOffsets[3], 325) == 0x258);

    // Every block leaves the offset word as remainder, whatever its data.
    std::uint32_t seed = 12345;
    for (int n = 0; n < 500; ++n) {
        seed = seed * 1664525U + 1013904223U;
        const std::uint16_t data = static_cast<std::uint16_t>(seed >> 16);
        for (const std::uint32_t offset : rds::kOffsets) {
            const std::uint32_t block = rds::make_block(data, offset);
            CHECK((block >> 10) == data);
            CHECK(block < (1U << 26));
            CHECK(rds::remainder(block, 26) == offset);
        }
    }

    // Any single flipped bit, and any burst of two, is noticed.
    const std::uint32_t good = rds::make_block(0x2C01, rds::kOffsets[0]);
    for (int bit = 0; bit < 26; ++bit) {
        CHECK(rds::remainder(good ^ (1U << bit), 26) != rds::kOffsets[0]);
        if (bit < 25) {
            CHECK(rds::remainder(good ^ (3U << bit), 26) != rds::kOffsets[0]);
        }
    }

    // Group 0A and 2A layout.
    MpxConfig config = make_config();
    rds::GroupScheduler scheduler(config);
    const rds::Group first = scheduler.next();   // 0A, segment 0
    const rds::Group second = scheduler.next();  // 2A, segment 0
    CHECK(first[0] == 0x2C01);
    CHECK((first[1] >> 12) == 0);
    CHECK(((first[1] >> 11) & 1) == 0);
    CHECK(((first[1] >> 10) & 1) == 1);          // traffic program
    CHECK(((first[1] >> 5) & 0x1F) == 10);       // program type
    CHECK((first[1] & 3) == 0);
    CHECK(first[2] == 0xE0CD);
    CHECK(first[3] == (('S' << 8) | 'Y'));
    CHECK(second[0] == 0x2C01);
    CHECK((second[1] >> 12) == 2);
    CHECK((second[1] & 0xF) == 0);
    CHECK(second[2] == (('T' << 8) | 'e'));
    CHECK(second[3] == (('s' << 8) | 't'));

    // The stream reads back without error: program service name and radio text are rebuilt.
    rds::BitStream stream(config);
    rds::GroupDecoder decoder;
    for (std::size_t n = 0; n < 104 * 60; ++n) {
        decoder.push(stream.next_bit());
    }
    CHECK(decoder.synced());
    CHECK(decoder.bad_blocks() == 0);
    CHECK(decoder.groups().size() >= 58);
    std::string ps(8, '?');
    std::string text(64, '?');
    for (const rds::Group& group : decoder.groups()) {
        CHECK(group[0] == 0x2C01);
        const unsigned type = group[1] >> 12;
        if (type == 0) {
            const std::size_t segment = group[1] & 3U;
            ps[2 * segment] = static_cast<char>(group[3] >> 8);
            ps[2 * segment + 1] = static_cast<char>(group[3] & 0xFF);
        } else {
            CHECK(type == 2);
            const std::size_t segment = group[1] & 0xFU;
            text[4 * segment] = static_cast<char>(group[2] >> 8);
            text[4 * segment + 1] = static_cast<char>(group[2] & 0xFF);
            text[4 * segment + 2] = static_cast<char>(group[3] >> 8);
            text[4 * segment + 3] = static_cast<char>(group[3] & 0xFF);
        }
    }
    CHECK(ps == "SYNWAVE ");
    CHECK(text.substr(0, text.find('\r')) == "Test radio text for the host model");

    // Without radio text only 0A groups are made.
    config.rds_radiotext.clear();
    rds::GroupScheduler only_ps(config);
    for (int n = 0; n < 8; ++n) {
        CHECK((only_ps.next()[1] >> 12) == 0);
    }

    // A damaged block is counted and its group dropped; the decoder keeps going.
    MpxConfig plain = make_config();
    rds::BitStream source(plain);
    std::vector<int> coded;
    for (std::size_t n = 0; n < 104 * 30; ++n) {
        coded.push_back(source.next_bit());
    }
    // Flip one coded bit inside the 4th block of the 12th group; differential coding turns it into two data bit errors.
    coded[104 * 12 + 80] ^= 1;
    rds::GroupDecoder damaged;
    for (const int bit : coded) {
        damaged.push(bit);
    }
    CHECK(damaged.bad_blocks() >= 1);
    CHECK(damaged.groups().size() >= 25);
    CHECK(damaged.groups().size() < 30);
    return 0;
}
