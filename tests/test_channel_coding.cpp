// =============================================================================
// SYNWAVE - tests/test_channel_coding.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/channel_coding.hpp"

#include <string>
#include <vector>

#include "check.hpp"

using namespace synwave::mux;
using dab::Bits;

namespace {

std::string text(const Bits& bits, std::size_t from, std::size_t count) {
    std::string out;
    for (std::size_t i = from; i < from + count; ++i) {
        out += bits[i] ? '1' : '0';
    }
    return out;
}

std::string vector_text(std::uint32_t vector) {
    std::string out;
    for (unsigned i = 0; i < 32; ++i) {
        out += (vector >> (31 - i)) & 1U ? '1' : '0';
    }
    return out;
}

}  // namespace

int main() {
    // Table 12: the first 16 bits of the energy dispersal sequence, which repeats after 511.
    const Bits sequence = dab::prbs(1022);
    CHECK(text(sequence, 0, 16) == "0000011110111110");
    CHECK(text(sequence, 0, 511) == text(sequence, 511, 511));
    Bits bits = dab::prbs(100);
    dab::disperse_energy(bits);
    CHECK(bits == Bits(100, 0));
    const std::uint8_t byte = 0xA1;
    CHECK(text(dab::unpack_bits(&byte, 1), 0, 8) == "10100001");

    // The impulse response of the mother code gives the generators 133, 171, 145 and 133 octal.
    const Bits impulse = dab::mother_code(Bits{1});
    CHECK(impulse.size() == 4 + 24);
    std::array<std::string, 4> response;
    for (std::size_t i = 0; i < 7; ++i) {
        for (std::size_t g = 0; g < 4; ++g) {
            response[g] += impulse[i * 4 + g] ? '1' : '0';
        }
    }
    CHECK(response[0] == "1011011" && response[1] == "1111001" && response[2] == "1100101" && response[3] == "1011011");

    // Table 13, some rows, and the number of ones of every index.
    CHECK(vector_text(dab::puncturing_vector(1)) == "11001000100010001000100010001000");
    CHECK(vector_text(dab::puncturing_vector(2)) == "11001000100010001100100010001000");
    CHECK(vector_text(dab::puncturing_vector(5)) == "11001100110010001100100011001000");
    CHECK(vector_text(dab::puncturing_vector(10)) == "11101100110011001110110011001100");
    CHECK(vector_text(dab::puncturing_vector(15)) == "11101110111011101110111011101100");
    CHECK(vector_text(dab::puncturing_vector(19)) == "11111110111111101111111011101110");
    CHECK(vector_text(dab::puncturing_vector(24)) == std::string(32, '1'));
    CHECK(dab::puncturing_vector(0) == 0 && dab::puncturing_vector(25) == 0);
    for (unsigned pi = 1; pi <= 24; ++pi) {
        unsigned ones = 0;
        for (const char c : vector_text(dab::puncturing_vector(pi))) {
            ones += c == '1' ? 1U : 0U;
        }
        CHECK(ones == 8 + pi);
    }

    // Every bit rate and level of set A fills its capacity units exactly.
    for (unsigned rate = 8; rate <= 1728; rate += 8) {
        for (unsigned level = 1; level <= 4; ++level) {
            const dab::Profile p = dab::eep_a_profile(rate, level);
            CHECK(p.l1 + p.l2 == 6 * (rate / 8));
            const std::size_t length = 4U * (p.l1 * (8 + p.pi1) + p.l2 * (8 + p.pi2)) + 12U;
            CHECK(length == static_cast<std::size_t>(fic::capacity_units(rate, level)) * dab::kCuBits);
        }
    }
    CHECK(dab::eep_a_profile(12, 3).l1 == 0 && dab::eep_a_profile(64, 5).l1 == 0);
    for (const unsigned rate : {8U, 16U, 64U, 192U}) {
        for (unsigned level = 1; level <= 4; ++level) {
            CHECK(dab::code_sub_channel(std::vector<std::uint8_t>(rate * 3, 0x5A), level).size() ==
                  static_cast<std::size_t>(fic::capacity_units(rate, level)) * dab::kCuBits);
        }
    }
    CHECK(dab::code_sub_channel(std::vector<std::uint8_t>(23, 0), 3).empty());
    CHECK(dab::code_sub_channel(std::vector<std::uint8_t>(), 3).empty());
    CHECK(dab::code_fic(std::vector<std::uint8_t>(96, 0)).size() == dab::kFicCodewordBits);
    CHECK(dab::code_fic(std::vector<std::uint8_t>(95, 0)).empty());

    // Table 21: a bit at position i leaves as many frames later as the four bits of i reversed.
    for (std::size_t i = 0; i < 32; ++i) {
        const unsigned m = static_cast<unsigned>(i % 16);
        const unsigned reversed = ((m & 1U) << 3) | ((m & 2U) << 1) | ((m & 4U) >> 1) | ((m & 8U) >> 3);
        CHECK(dab::interleaving_delay(i) == reversed);
    }
    dab::TimeInterleaver interleaver;
    for (unsigned r = 0; r < 40; ++r) {
        const Bits out = interleaver.next(r == 3 ? Bits(64, 1) : Bits(64, 0));
        for (std::size_t i = 0; i < 64; ++i) {
            CHECK(out[i] == (r == 3 + dab::interleaving_delay(i) ? 1 : 0));
        }
    }
    CHECK(interleaver.next(Bits(128, 0)) == Bits(128, 0));  // another length: nothing of the shorter frames beyond them
    CHECK(interleaver.next(Bits(), 64) == Bits(64, 0));
    return 0;
}
