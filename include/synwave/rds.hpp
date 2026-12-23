// =============================================================================
// SYNWAVE - include/synwave/rds.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "synwave/mpx_config.hpp"

namespace synwave::mux::rds {

// RDS: 26-bit blocks (16 data bits and a 10-bit check word with an offset word), four blocks per group, 1187.5 bit/s,
// differential coding. Groups made: 0A (program service name, alternative frequencies), 2A (radio text), 4A (clock-time),
// 14A and 14B (Enhanced Other Networks). Checked on the host only, not against any receiver.
constexpr std::uint32_t kGenerator = 0x5B9;  // x^10 + x^8 + x^7 + x^5 + x^4 + x^3 + 1
constexpr std::array<std::uint32_t, 4> kOffsets = {0x0FC, 0x198, 0x168, 0x1B4};  // A, B, C, D
constexpr std::uint32_t kOffsetCPrime = 0x350;
constexpr std::size_t kBlockBits = 26;
constexpr std::size_t kGroupBits = 104;
constexpr std::size_t kMaxRadioTextChars = 64;  // 16 segments of 4 characters
constexpr int kPilotCyclesPerBit = 16;  // 19 kHz / 16 = 1187.5 bit/s
constexpr double kGroupSeconds = 104.0 / 1187.5;
constexpr std::uint16_t kVersionB = 0x0800;  // in block B: block C carries the PI again, with the offset word C'
constexpr int kSwitchingRepeats = 4;         // 14B groups sent when an announcement of another station starts
constexpr unsigned kFillerAf = 205;
constexpr unsigned kCountAf = 224;           // 224 + n: n frequencies follow
constexpr std::int64_t kUnixDayMjd = 40587;  // Modified Julian Day of 1 January 1970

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

// The words of block C of the 0A groups for a list of alternative frequencies (method A).
inline std::vector<std::uint16_t> frequency_words(const std::vector<double>& list) {
    std::vector<unsigned> codes;
    codes.push_back(0);
    for (const double mhz : list) {
        const unsigned code = synwave::mux::detail::af_code(mhz);
        if (code != 0 && codes.size() <= kMaxAlternativeFrequencies) {
            codes.push_back(code);
        }
    }
    codes[0] = kCountAf + static_cast<unsigned>(codes.size() - 1);
    if (codes.size() % 2 != 0) {
        codes.push_back(kFillerAf);
    }
    std::vector<std::uint16_t> words;
    for (std::size_t i = 0; i < codes.size(); i += 2) {
        words.push_back(static_cast<std::uint16_t>((codes[i] << 8) | codes[i + 1]));
    }
    return words;
}

// Builds the groups of a configuration. The order is the one of rds_sequence, or else 0A and 2A in turns (with a 14A after
// two of each when other stations are announced). Before it go, when due, the 14B groups of an announcement that started
// elsewhere and the 4A group at the change of minute. update() changes what is sent from the next group on.
class GroupScheduler {
public:
    explicit GroupScheduler(const MpxConfig& config) : config_(config) {
        set_text(config.rds_radiotext);
        build();
        for (std::size_t i = 0; i < other_count(); ++i) {
            if (config_.rds_eon[i].ta && config_.rds_eon[i].tp) {
                queue_switching(config_.rds_eon[i].pi);
            }
        }
    }

    // New RDS values. An empty string on success; otherwise the problem, and nothing changes. A new radio text flips the
    // A/B flag so that a receiver clears the old one.
    std::string update(const MpxConfig& config) {
        const std::string problem = validate(config);
        if (!problem.empty()) {
            return problem;
        }
        const MpxConfig before = config_;
        config_ = config;
        if (config.rds_radiotext != before.rds_radiotext) {
            text_flag_ = !text_flag_;
            text_count_ = 0;
            set_text(config.rds_radiotext);
        }
        if (config.rds_ps != before.rds_ps) {
            name_count_ = 0;
        }
        // What is still to be said about an announcement that goes on is kept.
        switching_.erase(std::remove_if(switching_.begin(), switching_.end(),
                                        [this](std::uint16_t pi) {
                                            const OtherStation* other = find_other(pi);
                                            return other == nullptr || !other->ta;
                                        }),
                         switching_.end());
        build();
        for (std::size_t i = 0; i < other_count(); ++i) {
            const OtherStation& now = config_.rds_eon[i];
            bool was_on = false;
            for (const OtherStation& old : before.rds_eon) {
                was_on = was_on || (old.pi == now.pi && old.ta);
            }
            if (now.ta && now.tp && !was_on) {
                queue_switching(now.pi);
            }
        }
        return std::string();
    }

    // The UTC time, in seconds since 1970, at which the next group starts. From then on the scheduler counts the time by
    // the groups it makes.
    void set_clock(double unix_seconds) {
        if (!std::isfinite(unix_seconds) || unix_seconds < 0.0 || unix_seconds > 4.0e9) {
            clock_set_ = false;
            return;
        }
        clock_set_ = true;
        clock_start_ = unix_seconds;
        clock_groups_ = 0;
        next_minute_ = static_cast<std::int64_t>(std::ceil(unix_seconds / 60.0 - 1e-9));
    }

    Group next() {
        std::int64_t minute = -1;
        if (clock_set_) {
            const double now = clock_start_ + static_cast<double>(clock_groups_) * kGroupSeconds;
            ++clock_groups_;
            if (now >= static_cast<double>(next_minute_) * 60.0 - 1e-6) {
                minute = static_cast<std::int64_t>((now + 1e-6) / 60.0);
                next_minute_ = minute + 1;
            }
        }
        if (minute >= 0 && config_.rds_ct) {
            return clock_time(minute);
        }
        if (!switching_.empty()) {
            const OtherStation* other = find_other(switching_.front());
            switching_.erase(switching_.begin());
            if (other != nullptr) {
                return switching(*other);
            }
        }
        GroupSlot slot = sequence_[position_];
        position_ = (position_ + 1) % sequence_.size();
        if (slot == GroupSlot::Text && text_segments_ == 0) {
            slot = GroupSlot::Name;
        }
        if (slot == GroupSlot::Other && other_groups_.empty()) {
            slot = GroupSlot::Name;
        }
        if (slot == GroupSlot::Text) {
            return radio_text(static_cast<std::size_t>(text_count_++ % text_segments_));
        }
        if (slot == GroupSlot::Other) {
            return other_groups_[static_cast<std::size_t>(other_count_++ % other_groups_.size())];
        }
        const std::uint64_t index = name_count_++;
        return program_service(static_cast<std::size_t>(index % 4),
                               frequencies_[static_cast<std::size_t>(index % frequencies_.size())]);
    }

private:
    std::size_t other_count() const { return std::min(config_.rds_eon.size(), kMaxOtherStations); }

    void set_text(const std::string& radiotext) {
        // A configuration that was not validated must not push the segment number past the 4 bits it has in the group.
        text_ = radiotext.substr(0, kMaxRadioTextChars);
        if (!text_.empty() && text_.size() < kMaxRadioTextChars) {
            text_.push_back('\r');
        }
        while (text_.size() % 4 != 0) {
            text_.push_back(' ');
        }
        text_segments_ = text_.size() / 4;
    }

    // Everything that only depends on the configuration.
    void build() {
        ps_ = config_.rds_ps;
        ps_.resize(8, ' ');
        frequencies_ = frequency_words(config_.rds_af);
        other_groups_.clear();
        for (std::size_t i = 0; i < other_count(); ++i) {
            add_other(config_.rds_eon[i]);
        }
        if (config_.rds_sequence.empty() || !synwave::mux::detail::to_sequence(config_.rds_sequence, sequence_) ||
            sequence_.empty()) {
            sequence_ = {GroupSlot::Name, GroupSlot::Text};
            if (!other_groups_.empty()) {
                sequence_ = {GroupSlot::Name, GroupSlot::Text, GroupSlot::Name, GroupSlot::Text, GroupSlot::Other};
                if (text_segments_ == 0) {
                    sequence_ = {GroupSlot::Name, GroupSlot::Name, GroupSlot::Other};
                }
            }
        }
        position_ %= sequence_.size();
    }

    std::uint16_t common_b(unsigned type) const {
        const unsigned pty = static_cast<unsigned>(std::clamp(config_.rds_pty, 0, 31));  // 5 bits, whatever the configuration
        return static_cast<std::uint16_t>((type << 12) | (config_.rds_tp ? 0x0400U : 0U) | (pty << 5));
    }

    // Without the traffic programme flag, the announcement flag says that another station that is announced has it.
    bool announcement_flag() const {
        if (config_.rds_tp) {
            return config_.rds_ta;
        }
        for (const OtherStation& other : config_.rds_eon) {
            if (other.tp) {
                return true;
            }
        }
        return false;
    }

    Group program_service(std::size_t segment, std::uint16_t frequencies) const {
        unsigned b = common_b(0);
        b |= announcement_flag() ? 0x10U : 0U;
        b |= config_.rds_music ? 0x08U : 0U;
        // Decoder identification, one bit in each segment: the stereo bit goes with the last one.
        b |= (segment == 3 && config_.stereo) ? 0x04U : 0U;
        b |= static_cast<unsigned>(segment);
        return {config_.rds_pi, static_cast<std::uint16_t>(b), frequencies, pack_chars(ps_[2 * segment], ps_[2 * segment + 1])};
    }

    Group radio_text(std::size_t segment) const {
        const unsigned b = common_b(2) | (text_flag_ ? 0x10U : 0U) | static_cast<unsigned>(segment);
        return {config_.rds_pi, static_cast<std::uint16_t>(b), pack_chars(text_[4 * segment], text_[4 * segment + 1]),
                pack_chars(text_[4 * segment + 2], text_[4 * segment + 3])};
    }

    Group clock_time(std::int64_t unix_minute) const {
        const std::uint32_t day = static_cast<std::uint32_t>(unix_minute / 1440 + kUnixDayMjd) & 0x1FFFFU;
        const unsigned hour = static_cast<unsigned>((unix_minute / 60) % 24);
        const unsigned minute = static_cast<unsigned>(unix_minute % 60);
        const int offset = std::clamp(config_.rds_ct_offset_half_hours, -31, 31);
        const unsigned b = common_b(4) | (day >> 15);
        const unsigned c = ((day & 0x7FFFU) << 1) | (hour >> 4);
        const unsigned d = ((hour & 0xFU) << 12) | (minute << 6) | (offset < 0 ? 0x20U : 0U) |
                           static_cast<unsigned>(offset < 0 ? -offset : offset);
        return {config_.rds_pi, static_cast<std::uint16_t>(b), static_cast<std::uint16_t>(c), static_cast<std::uint16_t>(d)};
    }

    // The 14A groups of one station: variants 0 to 3 (name), 4 (frequencies, one pair each) and 13 (type and announcement).
    void add_other(const OtherStation& other) {
        const auto add = [&](unsigned variant, std::uint16_t word) {
            const unsigned b = common_b(14) | (other.tp ? 0x10U : 0U) | variant;
            other_groups_.push_back({config_.rds_pi, static_cast<std::uint16_t>(b), word, other.pi});
        };
        std::string name = other.ps;
        name.resize(8, ' ');
        for (unsigned segment = 0; segment < 4; ++segment) {
            add(segment, pack_chars(name[2 * segment], name[2 * segment + 1]));
        }
        if (!other.af.empty()) {
            for (const std::uint16_t word : frequency_words(other.af)) {
                add(4, word);
            }
        }
        const unsigned pty = static_cast<unsigned>(std::clamp(other.pty, 0, 31));
        add(13, static_cast<std::uint16_t>((pty << 11) | (other.ta ? 1U : 0U)));
    }

    const OtherStation* find_other(std::uint16_t pi) const {
        for (std::size_t i = 0; i < other_count(); ++i) {
            if (config_.rds_eon[i].pi == pi) {
                return &config_.rds_eon[i];
            }
        }
        return nullptr;
    }

    void queue_switching(std::uint16_t pi) {
        for (int n = 0; n < kSwitchingRepeats; ++n) {
            switching_.push_back(pi);
        }
    }

    Group switching(const OtherStation& other) const {
        const unsigned b = common_b(14) | kVersionB | (other.tp ? 0x10U : 0U) | (other.ta ? 0x08U : 0U);
        return {config_.rds_pi, static_cast<std::uint16_t>(b), config_.rds_pi, other.pi};
    }

    MpxConfig config_;
    std::string ps_;
    std::string text_;
    std::size_t text_segments_ = 0;
    bool text_flag_ = false;
    std::vector<std::uint16_t> frequencies_;
    std::vector<Group> other_groups_;
    std::vector<GroupSlot> sequence_;
    std::vector<std::uint16_t> switching_;
    std::size_t position_ = 0;
    std::uint64_t name_count_ = 0;
    std::uint64_t text_count_ = 0;
    std::uint64_t other_count_ = 0;
    bool clock_set_ = false;
    double clock_start_ = 0.0;
    std::uint64_t clock_groups_ = 0;
    std::int64_t next_minute_ = 0;
};

// The bit stream to send, differentially coded: each bit sent is the previous bit sent XOR the data bit.
class BitStream {
public:
    explicit BitStream(const MpxConfig& config) : scheduler_(config) {}

    // See GroupScheduler; both take effect with the next group.
    std::string update(const MpxConfig& config) { return scheduler_.update(config); }
    void set_clock(double unix_seconds) { scheduler_.set_clock(unix_seconds); }

    int next_bit() {
        if (position_ == 0) {
            const Group group = scheduler_.next();
            for (std::size_t i = 0; i < 4; ++i) {
                const bool repeated_pi = i == 2 && (group[1] & kVersionB) != 0;
                blocks_[i] = make_block(group[i], repeated_pi ? kOffsetCPrime : kOffsets[i]);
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
