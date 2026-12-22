// =============================================================================
// SYNWAVE - include/synwave/channel_coding.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "synwave/fic.hpp"

namespace synwave::mux::dab {

// Channel coding of DAB after ETSI EN 300 401: energy dispersal (clause 10), the punctured convolutional code (clause 11,
// equal error protection, set A) and time interleaving (clause 12). A reference model on a host, with one value (0 or 1) in a
// byte for each bit; it is not fast and nothing is transmitted.

using Bits = std::vector<std::uint8_t>;

constexpr std::size_t kCuBits = 64;
constexpr std::size_t kCifBits = fic::kCapacityUnits * kCuBits;  // 55 296
constexpr std::size_t kFicCodewordBits = 2304;                   // the three FIBs of one CIF, mode I
constexpr std::size_t kInterleaverDepth = 16;                    // logical frames
constexpr std::size_t kTailBits = 24;                            // of the mother codeword

// Most significant bit first.
inline Bits unpack_bits(const std::uint8_t* data, std::size_t size) {
    Bits out(size * 8);
    for (std::size_t i = 0; i < size * 8; ++i) {
        out[i] = static_cast<std::uint8_t>((data[i / 8] >> (7 - i % 8)) & 1U);
    }
    return out;
}

// The pseudo-random binary sequence of clause 10.1: polynomial x^9 + x^5 + 1, all stages one at the start.
inline Bits prbs(std::size_t length) {
    Bits out(length);
    unsigned stages = 0x1FF;  // bit 0 is stage 1
    for (std::size_t i = 0; i < length; ++i) {
        const unsigned bit = ((stages >> 8) ^ (stages >> 4)) & 1U;
        out[i] = static_cast<std::uint8_t>(bit);
        stages = ((stages << 1) | bit) & 0x1FFU;
    }
    return out;
}

// Adds the sequence, from its first bit, to the whole vector. Applying it twice gives the input back.
inline void disperse_energy(Bits& bits) {
    const Bits sequence = prbs(bits.size());
    for (std::size_t i = 0; i < bits.size(); ++i) {
        bits[i] ^= sequence[i];
    }
}

// The generators of the mother code (clause 11.1.1), 133, 171, 145 and 133 octal. Bit 6 is the input bit, bit 0 the input
// bit six places earlier.
constexpr std::array<unsigned, 4> kGenerators = {0133, 0171, 0145, 0133};

inline unsigned parity(unsigned value) {
    unsigned out = 0;
    for (; value != 0; value &= value - 1) {
        out ^= 1U;
    }
    return out;
}

// The serial mother codeword of I input bits: 4 I + 24 bits, the register starting and ending at zero.
inline Bits mother_code(const Bits& in) {
    Bits out;
    out.reserve(in.size() * 4 + kTailBits);
    unsigned window = 0;
    for (std::size_t i = 0; i < in.size() + 6; ++i) {
        const unsigned bit = i < in.size() ? in[i] & 1U : 0U;
        window = (window >> 1) | (bit << 6);
        for (const unsigned generator : kGenerators) {
            out.push_back(static_cast<std::uint8_t>(parity(window & generator)));
        }
    }
    return out;
}

// The puncturing vector of index PI, 1 to 24, as 32 bits with the first one in bit 31 (table 13): every group of four keeps
// its first bit, and each step of PI keeps one more bit in one of the eight groups. 0 for an index that does not exist.
constexpr std::uint32_t puncturing_vector(unsigned index) {
    constexpr unsigned order[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    if (index < 1 || index > 24) {
        return 0;
    }
    std::uint32_t out = 0x88888888U;
    for (unsigned n = 0; n < index; ++n) {
        const unsigned group = order[n % 8];
        const unsigned place = 1 + n / 8;
        out |= 1U << (31 - (group * 4 + place));
    }
    return out;
}

constexpr std::uint32_t kTailVector = 0xCCCCCC00U;  // 1100 six times, over 24 bits

// Blocks of 128 mother bits: the first l1 are punctured with pi1, the next l2 with pi2.
struct Profile {
    unsigned l1 = 0;
    unsigned l2 = 0;
    unsigned pi1 = 0;
    unsigned pi2 = 0;
};

// Equal error protection, set A (table 18), for a bit rate of n times 8 kbit/s and level 1-A to 4-A. All zero when the bit
// rate or the level is out of range.
constexpr Profile eep_a_profile(unsigned bitrate_kbps, unsigned level) {
    if (bitrate_kbps < 8 || bitrate_kbps > 1728 || bitrate_kbps % 8 != 0 || level < 1 || level > 4) {
        return Profile();
    }
    const unsigned n = bitrate_kbps / 8;
    if (level == 1) {
        return Profile{6 * n - 3, 3, 24, 23};
    }
    if (level == 2) {
        return n == 1 ? Profile{5, 1, 13, 12} : Profile{2 * n - 3, 4 * n + 3, 14, 13};
    }
    if (level == 3) {
        return Profile{6 * n - 3, 3, 8, 7};
    }
    return Profile{4 * n - 3, 2 * n + 3, 3, 2};
}

// The punctured codeword of an input of 32 (l1 + l2) bits, tail included. Empty when the input has another length or the
// profile is not one.
inline Bits convolutional_code(const Bits& in, const Profile& profile) {
    const std::size_t blocks = static_cast<std::size_t>(profile.l1) + profile.l2;
    if (blocks == 0 || in.size() != blocks * 32 || puncturing_vector(profile.pi1) == 0 ||
        puncturing_vector(profile.pi2) == 0) {
        return Bits();
    }
    const Bits mother = mother_code(in);
    Bits out;
    for (std::size_t i = 0; i < blocks * 128; ++i) {
        const std::uint32_t vector = puncturing_vector(i / 128 < profile.l1 ? profile.pi1 : profile.pi2);
        if ((vector >> (31 - i % 32)) & 1U) {
            out.push_back(mother[i]);
        }
    }
    for (std::size_t i = 0; i < kTailBits; ++i) {
        if ((kTailVector >> (31 - i)) & 1U) {
            out.push_back(mother[blocks * 128 + i]);
        }
    }
    return out;
}

// The FIC of one CIF in mode I (clauses 10.2 and 11.2.1): 96 bytes to 2304 bits. Empty for another length.
inline Bits code_fic(const std::vector<std::uint8_t>& fibs) {
    if (fibs.size() != fic::kFibsPerCif * fic::kFibBytes) {
        return Bits();
    }
    Bits bits = unpack_bits(fibs.data(), fibs.size());
    disperse_energy(bits);
    return convolutional_code(bits, Profile{21, 3, 16, 15});
}

// One logical frame of a sub-channel (bit rate times 3 bytes) with EEP set A (clauses 10.3 and 11.3.2). The result fills the
// capacity units of the sub-channel exactly. Empty when the length or the level is out of range.
inline Bits code_sub_channel(const std::vector<std::uint8_t>& data, unsigned level) {
    if (data.empty() || data.size() % 24 != 0 || data.size() > 1728 * 3) {
        return Bits();
    }
    Bits bits = unpack_bits(data.data(), data.size());
    disperse_energy(bits);
    return convolutional_code(bits, eep_a_profile(static_cast<unsigned>(data.size() / 3), level));
}

// How many logical frames the bit at position i waits (table 21): the four bits of i modulo 16 in reverse order.
constexpr unsigned interleaving_delay(std::size_t i) {
    constexpr unsigned delay[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
    return delay[i % 16];
}

// Time interleaving of one sub-channel (clause 12). The frames before the first one count as zeros, so the first 15 outputs
// are not complete. A change of length starts again: the procedure of a multiplex reconfiguration is not modelled.
class TimeInterleaver {
public:
    Bits next(Bits codeword) {
        if (codeword.size() != size_) {
            size_ = codeword.size();
            for (Bits& frame : history_) {
                frame.assign(size_, 0);
            }
            at_ = 0;
        }
        history_[at_] = std::move(codeword);
        Bits out(size_);
        for (std::size_t i = 0; i < size_; ++i) {
            out[i] = history_[(at_ + kInterleaverDepth - interleaving_delay(i)) % kInterleaverDepth][i];
        }
        at_ = (at_ + 1) % kInterleaverDepth;
        return out;
    }

private:
    std::array<Bits, kInterleaverDepth> history_;
    std::size_t size_ = 0;
    std::size_t at_ = 0;
};

}  // namespace synwave::mux::dab
