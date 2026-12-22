// =============================================================================
// SYNWAVE - include/synwave/rds.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "synwave/mpx_config.hpp"

namespace synwave::mux::rds {

// Basic RDS: 26-bit blocks (16 data bits and a 10-bit check word with an offset word), four blocks per group, 1187.5 bit/s,
// differential coding. Groups made: 0A (program service name) and 2A (radio text).
constexpr std::uint32_t kGenerator = 0x5B9;  // x^10 + x^8 + x^7 + x^5 + x^4 + x^3 + 1
constexpr std::array<std::uint32_t, 4> kOffsets = {0x0FC, 0x198, 0x168, 0x1B4};  // A, B, C, D
constexpr std::uint32_t kOffsetCPrime = 0x350;
constexpr std::size_t kBlockBits = 26;
constexpr std::size_t kGroupBits = 104;
constexpr std::size_t kMaxRadioTextChars = 64;  // 16 segments of 4 characters
constexpr int kPilotCyclesPerBit = 16;  // 19 kHz / 16 = 1187.5 bit/s

// Remainder of the lowest `bits` bits of `value` (most significant first) divided by the generator.
constexpr std::uint32_t remainder(std::uint32_t value, int bits) {
    std::uint32_t reg = 0;
    for (int i = bits - 1; i >= 0; --i) {
        reg = (reg << 1) | ((value >> i) & 1U);
        if ((reg & 0x400U) != 0) {
            reg ^= kGenerator;
        }
    }
    return reg;
}

// A 26-bit block: data, then the check word of the data with the offset word added.
constexpr std::uint32_t make_block(std::uint16_t data, std::uint32_t offset) {
    const std::uint32_t shifted = static_cast<std::uint32_t>(data) << 10;
    return shifted | ((remainder(shifted, 26) ^ offset) & 0x3FFU);
}

using Group = std::array<std::uint16_t, 4>;

inline std::uint16_t pack_chars(char high, char low) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(static_cast<unsigned char>(high)) << 8) |
                                      static_cast<unsigned char>(low));
}

// Builds the groups of a configuration, in a repeating order: 0A groups carry the program service name (4 segments of 2
// characters), 2A groups the radio text (up to 16 segments of 4 characters). Without radio text only 0A groups are sent.
class GroupScheduler {
public:
    explicit GroupScheduler(const MpxConfig& config) : config_(config) {
        ps_ = config.rds_ps;
        ps_.resize(8, ' ');
        // A configuration that was not validated must not push the segment number past the 4 bits it has in the group.
        text_ = config.rds_radiotext.substr(0, kMaxRadioTextChars);
        if (!text_.empty() && text_.size() < 64) {
            text_.push_back('\r');
        }
        while (text_.size() % 4 != 0) {
            text_.push_back(' ');
        }
        text_segments_ = text_.size() / 4;
    }

    Group next() {
        const std::uint64_t index = counter_++;
        const std::uint64_t slot = index / 2;
        if (index % 2 == 1 && text_segments_ != 0) {
            return radio_text(static_cast<std::size_t>(slot % text_segments_));
        }
        return program_service(static_cast<std::size_t>(slot % 4));
    }

private:
    std::uint16_t common_b(unsigned type) const {
        const unsigned pty = static_cast<unsigned>(std::clamp(config_.rds_pty, 0, 31));  // 5 bits, whatever the configuration
        return static_cast<std::uint16_t>((type << 12) | (config_.rds_tp ? 0x0400U : 0U) | (pty << 5));
    }

    Group program_service(std::size_t segment) const {
        unsigned b = common_b(0);
        b |= config_.rds_ta ? 0x10U : 0U;
        b |= config_.rds_music ? 0x08U : 0U;
        b |= (segment == 0 && config_.stereo) ? 0x04U : 0U;
        b |= static_cast<unsigned>(segment);
        return {config_.rds_pi, static_cast<std::uint16_t>(b), 0xE0CD, pack_chars(ps_[2 * segment], ps_[2 * segment + 1])};
    }

    Group radio_text(std::size_t segment) const {
        const unsigned b = common_b(2) | static_cast<unsigned>(segment);
        return {config_.rds_pi, static_cast<std::uint16_t>(b), pack_chars(text_[4 * segment], text_[4 * segment + 1]),
                pack_chars(text_[4 * segment + 2], text_[4 * segment + 3])};
    }

    MpxConfig config_;
    std::string ps_;
    std::string text_;
    std::size_t text_segments_ = 0;
    std::uint64_t counter_ = 0;
};

// The bit stream to send, differentially coded: each bit sent is the previous bit sent XOR the data bit.
class BitStream {
public:
    explicit BitStream(const MpxConfig& config) : scheduler_(config) {}

    int next_bit() {
        if (position_ == 0) {
            const Group group = scheduler_.next();
            for (std::size_t i = 0; i < 4; ++i) {
                blocks_[i] = make_block(group[i], kOffsets[i]);
            }
        }
        const std::size_t block = position_ / kBlockBits;
        const std::size_t shift = kBlockBits - 1 - (position_ % kBlockBits);
        const int data_bit = static_cast<int>((blocks_[block] >> shift) & 1U);
        position_ = (position_ + 1) % kGroupBits;
        previous_ ^= data_bit;
        return previous_;
    }

private:
    GroupScheduler scheduler_;
    std::array<std::uint32_t, 4> blocks_{};
    std::size_t position_ = 0;
    int previous_ = 0;
};

// Reads differentially coded bits back into groups: finds the block boundaries from the offset words, checks every block and
// keeps the groups whose four blocks are all correct.
class GroupDecoder {
public:
    void push(int coded_bit) {
        if (!have_previous_) {
            previous_ = coded_bit & 1;
            have_previous_ = true;
            return;
        }
        const std::uint32_t data_bit = static_cast<std::uint32_t>((coded_bit & 1) ^ previous_);
        previous_ = coded_bit & 1;
        shift_ = ((shift_ << 1) | data_bit) & 0x3FFFFFFU;
        ++received_;
        if (!synced_) {
            search();
        } else {
            follow();
        }
    }

    const std::vector<Group>& groups() const { return groups_; }
    std::size_t bad_blocks() const { return bad_blocks_; }
    bool synced() const { return synced_; }

private:
    bool is_block(std::size_t slot, std::uint32_t word) const {
        const std::uint32_t r = remainder(word, 26);
        if (slot == 2) {
            return r == kOffsets[2] || r == kOffsetCPrime;
        }
        return r == kOffsets[slot];
    }

    void search() {
        if (a_seen_) {
            ++since_a_;
            if (since_a_ == kBlockBits) {
                a_seen_ = false;
                if (is_block(1, shift_)) {
                    synced_ = true;
                    current_[0] = a_data_;
                    current_[1] = static_cast<std::uint16_t>(shift_ >> 10);
                    slot_ = 2;
                    filled_ = 0;
                    group_ok_ = true;
                    bad_run_ = 0;
                    return;
                }
            }
        }
        if (!a_seen_ && received_ >= kBlockBits && is_block(0, shift_)) {
            a_seen_ = true;
            since_a_ = 0;
            a_data_ = static_cast<std::uint16_t>(shift_ >> 10);
        }
    }

    void follow() {
        ++filled_;
        if (filled_ < kBlockBits) {
            return;
        }
        filled_ = 0;
        if (slot_ == 0) {
            group_ok_ = true;
        }
        if (is_block(slot_, shift_)) {
            current_[slot_] = static_cast<std::uint16_t>(shift_ >> 10);
            bad_run_ = 0;
        } else {
            group_ok_ = false;
            ++bad_blocks_;
            ++bad_run_;
        }
        if (slot_ == 3) {
            if (group_ok_) {
                groups_.push_back(current_);
            }
            slot_ = 0;
        } else {
            ++slot_;
        }
        if (bad_run_ >= 8) {
            synced_ = false;
            a_seen_ = false;
            bad_run_ = 0;
        }
    }

    bool have_previous_ = false;
    int previous_ = 0;
    std::uint32_t shift_ = 0;
    std::size_t received_ = 0;
    bool synced_ = false;
    bool a_seen_ = false;
    std::size_t since_a_ = 0;
    std::uint16_t a_data_ = 0;
    std::size_t slot_ = 0;
    std::size_t filled_ = 0;
    bool group_ok_ = true;
    std::size_t bad_run_ = 0;
    std::size_t bad_blocks_ = 0;
    Group current_{};
    std::vector<Group> groups_;
};

}  // namespace synwave::mux::rds
