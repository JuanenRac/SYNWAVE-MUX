// =============================================================================
// SYNWAVE - include/synwave/packet.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <utility>
#include <vector>

#include "synwave/byte_queue.hpp"
#include "synwave/edi.hpp"
#include "synwave/rs.hpp"

// The data of a packet mode sub-channel (ETSI EN 300 401 clause 5.3.2): the MSC data groups of each packet address are cut
// into packets of 24, 48, 72 or 96 bytes, the addresses take turns, and what is left of a logical frame is filled with
// padding packets (address 0). With the FEC of clause 5.3.5 the packets fill an application data table of 12 rows by 188
// columns, column by column, each row is protected with RS(204,188), and the 16 bytes of parity of the rows follow in 9 FEC
// packets (address 1022). The data groups come from outside, already made; nothing here has been read by a receiver.

namespace synwave::mux::packet {

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kUnit = 24;          // every packet is 1 to 4 of these
constexpr std::size_t kOverhead = 5;       // header of 3 bytes and CRC of 2
constexpr std::size_t kMostUseful = 91;    // bytes of data in a packet of 96
constexpr std::size_t kRows = 12;
constexpr std::size_t kColumns = 188;
constexpr std::size_t kParityColumns = 16;
constexpr std::size_t kTableBytes = kRows * kColumns;  // 2256
constexpr std::size_t kFecPackets = 9;
constexpr std::size_t kFecData = 22;       // RS bytes in each FEC packet
constexpr unsigned kFecAddress = 1022;
constexpr unsigned kMaxAddress = 1021;     // of a data component here
constexpr std::size_t kMaxGroupBytes = 8191;
constexpr std::size_t kMaxGroups = 256;    // waiting for one address

// One packet of `size` bytes (24, 48, 72 or 96) with at most size - 5 bytes of data.
inline Bytes make_packet(unsigned address, std::size_t size, unsigned continuity, bool first, bool last,
                         const std::uint8_t* data, std::size_t useful) {
    Bytes out(size, 0);
    const unsigned length = static_cast<unsigned>(size / kUnit) - 1U;
    out[0] = static_cast<std::uint8_t>((length << 6) | ((continuity & 3U) << 4) | (first ? 8U : 0U) | (last ? 4U : 0U) |
                                       ((address >> 8) & 3U));
    out[1] = static_cast<std::uint8_t>(address & 0xFFU);
    out[2] = static_cast<std::uint8_t>(useful);
    std::copy_n(data, useful, out.begin() + 3);
    const std::uint16_t crc = edi::crc16(out.data(), size - 2);
    out[size - 2] = static_cast<std::uint8_t>(crc >> 8);
    out[size - 1] = static_cast<std::uint8_t>(crc & 0xFFU);
    return out;
}

// The 16 parity bytes of a row of 188 bytes: RS(255,239) over x^8+x^4+x^3+x^2+1 with the roots alpha^0 to alpha^15,
// shortened to (204,188).
inline std::array<std::uint8_t, kParityColumns> row_parity(const std::uint8_t* row) {
    static const std::array<std::uint8_t, kParityColumns + 1> generator = [] {
        std::array<std::uint8_t, kParityColumns + 1> g{};
        g[0] = 1;
        for (unsigned root = 0; root < kParityColumns; ++root) {
            const std::uint8_t alpha = rs::detail::field().exp[root];
            for (std::size_t i = root + 1; i > 0; --i) {
                g[i] = static_cast<std::uint8_t>(g[i] ^ rs::detail::field().mul(g[i - 1], alpha));
            }
        }
        return g;
    }();
    std::array<std::uint8_t, kParityColumns> rest{};
    for (std::size_t i = 0; i < kColumns; ++i) {
        const std::uint8_t feedback = static_cast<std::uint8_t>(row[i] ^ rest[0]);
        for (std::size_t j = 0; j < kParityColumns; ++j) {
            const std::uint8_t next = j + 1 < kParityColumns ? rest[j + 1] : 0;
            rest[j] = static_cast<std::uint8_t>(next ^ rs::detail::field().mul(feedback, generator[j + 1]));
        }
    }
    return rest;
}

// The 9 FEC packets of an application data table of 2256 bytes.
inline Bytes fec_packets(const Bytes& table) {
    std::array<std::uint8_t, kFecPackets * kFecData> parity{};  // the RS data table by columns, then zeros
    for (std::size_t r = 0; r < kRows; ++r) {
        std::array<std::uint8_t, kColumns> row{};
        for (std::size_t c = 0; c < kColumns; ++c) {
            row[c] = table[c * kRows + r];
        }
        const auto check = row_parity(row.data());
        for (std::size_t c = 0; c < kParityColumns; ++c) {
            parity[c * kRows + r] = check[c];
        }
    }
    Bytes out;
    out.reserve(kFecPackets * kUnit);
    for (std::size_t i = 0; i < kFecPackets; ++i) {
        out.push_back(static_cast<std::uint8_t>((i << 2) | (kFecAddress >> 8)));
        out.push_back(static_cast<std::uint8_t>(kFecAddress & 0xFFU));
        out.insert(out.end(), parity.begin() + static_cast<std::ptrdiff_t>(i * kFecData),
                   parity.begin() + static_cast<std::ptrdiff_t>((i + 1) * kFecData));
    }
    return out;
}

// The packets of one sub-channel.
class Packetiser {
public:
    explicit Packetiser(bool fec = false) : fec_(fec) {}

    bool fec() const { return fec_; }

    // Queues a data group for an address. False when the address or the group cannot be used, or too many are waiting.
    bool push(unsigned address, Bytes group) {
        if (address < 1 || address > kMaxAddress || group.empty() || group.size() > kMaxGroupBytes) {
            return false;
        }
        Stream& stream = streams_[address];
        if (stream.groups.size() >= kMaxGroups) {
            return false;
        }
        stream.groups.push_back(std::move(group));
        return true;
    }

    std::size_t waiting(unsigned address) const {
        const auto found = streams_.find(address);
        return found == streams_.end() ? 0 : found->second.groups.size();
    }

    // A stopped address keeps its data groups and sends none until it goes on.
    void pause(unsigned address, bool stop) { streams_[address].paused = stop; }
    bool paused(unsigned address) const {
        const auto found = streams_.find(address);
        return found != streams_.end() && found->second.paused;
    }

    // Data groups sent whole.
    std::size_t sent(unsigned address) const {
        const auto found = streams_.find(address);
        return found == streams_.end() ? 0 : found->second.sent;
    }

    // The next logical frame of the sub-channel: `size` bytes, a multiple of 24.
    Bytes frame(std::size_t size) {
        while (ready_.size() < size) {
            add(size - ready_.size());
        }
        Bytes out;
        ready_.take(size, out);
        return out;
    }

private:
    struct Stream {
        std::deque<Bytes> groups;
        std::size_t at = 0;  // bytes of the first group already sent
        unsigned continuity = 0;
        std::size_t sent = 0;
        bool paused = false;
    };

    // One packet that ends where the frame (`room` bytes left) and the FEC table end, or before.
    void add(std::size_t room) {
        std::size_t most = std::min<std::size_t>(room, 4 * kUnit);
        if (fec_) {
            most = std::min(most, kTableBytes - table_.size());
        }
        Bytes packet = data_packet(most);
        if (packet.empty()) {
            const std::uint8_t none = 0;
            packet = make_packet(0, kUnit, 0, false, false, &none, 0);
        }
        ready_.push(packet.data(), packet.size());
        if (!fec_) {
            return;
        }
        table_.insert(table_.end(), packet.begin(), packet.end());
        if (table_.size() == kTableBytes) {
            const Bytes check = fec_packets(table_);
            ready_.push(check.data(), check.size());
            table_.clear();
        }
    }

    // A packet of at most `most` bytes from the next address with data; empty when none has any.
    Bytes data_packet(std::size_t most) {
        auto it = streams_.upper_bound(turn_);
        for (std::size_t tried = 0; tried < streams_.size(); ++tried, ++it) {
            if (it == streams_.end()) {
                it = streams_.begin();
            }
            Stream& s = it->second;
            if (s.groups.empty() || s.paused) {
                continue;
            }
            const Bytes& group = s.groups.front();
            const std::size_t left = group.size() - s.at;
            const std::size_t wanted = ((std::min(left, kMostUseful) + kOverhead + kUnit - 1) / kUnit) * kUnit;
            const std::size_t size = std::min(wanted, most / kUnit * kUnit);
            const std::size_t useful = std::min(left, size - kOverhead);
            const bool first = s.at == 0;
            const bool last = useful == left;
            Bytes out = make_packet(it->first, size, s.continuity, first, last, group.data() + s.at, useful);
            s.continuity = (s.continuity + 1U) & 3U;
            s.at += useful;
            if (last) {
                s.groups.pop_front();
                s.at = 0;
                ++s.sent;
            }
            turn_ = it->first;
            return out;
        }
        return {};
    }

    bool fec_;
    std::map<unsigned, Stream> streams_;
    unsigned turn_ = 0;
    ByteQueue ready_;
    Bytes table_;  // the application data table being filled
};

}  // namespace synwave::mux::packet
