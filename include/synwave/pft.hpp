// =============================================================================
// SYNWAVE - include/synwave/pft.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "synwave/edi.hpp"
#include "synwave/rs.hpp"

namespace synwave::mux::pft {

// The protection, fragmentation and transport layer of DCP (ETSI TS 102 821 clause 7): an AF packet, optionally protected
// with Reed-Solomon, cut into fragments that each fit one datagram, and put together again on the other side. It works on
// bytes on a host; no link with other equipment has been tried.

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kMaxTransmitUnit = 16383;  // the payload length field has 14 bits
constexpr unsigned kMaxRecoverable = 5;          // clause 7.2.1 does not recommend more lost fragments than this
constexpr std::size_t kMaxChunks = 256;

struct Options {
    bool fec = false;
    unsigned recoverable = 0;       // m: fragments of one packet that may be lost (needs fec)
    std::size_t mtu = 1400;         // largest datagram, PFT header included
    bool addressed = false;         // add the transport header
    std::uint16_t source = 0;
    std::uint16_t destination = 0xFFFF;  // 0xFFFF is broadcast
};

inline std::size_t header_bytes(bool fec, bool addressed) { return 14U + (fec ? 2U : 0U) + (addressed ? 4U : 0U); }

// An empty string when the options are usable, otherwise the first problem found.
inline std::string validate(const Options& o) {
    if (o.mtu < 32 || o.mtu > kMaxTransmitUnit) {
        return "the transmit unit must be between 32 and 16383 bytes";
    }
    if (o.recoverable > kMaxRecoverable) {
        return "at most 5 lost fragments can be asked for";
    }
    if (o.recoverable > 0 && !o.fec) {
        return "recovering lost fragments needs the FEC";
    }
    return std::string();
}

namespace detail {

inline void put16(Bytes& out, std::size_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

inline void put24(Bytes& out, std::size_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
    put16(out, value);
}

inline std::size_t get16(const std::uint8_t* p) { return (static_cast<std::size_t>(p[0]) << 8) | p[1]; }
inline std::size_t get24(const std::uint8_t* p) { return (static_cast<std::size_t>(p[0]) << 16) | get16(p + 1); }

inline std::size_t ceil_div(std::size_t a, std::size_t b) { return (a + b - 1) / b; }

}  // namespace detail

// Turns one AF packet into its fragments, in the order of their index. An empty result means the packet or the options
// cannot be used (see validate).
inline std::vector<Bytes> fragment(const Options& o, const Bytes& packet, std::uint16_t pseq) {
    if (!validate(o).empty() || packet.empty() || packet.size() > 65535U + edi::kAfHeaderBytes + edi::kCrcBytes) {
        return {};
    }
    const std::size_t room = o.mtu - header_bytes(o.fec, o.addressed);
    std::size_t k = 0;
    std::size_t padding = 0;
    std::size_t size = 0;  // s: payload of each fragment
    std::size_t count = 0;
    Bytes body;  // what is cut into fragments
    if (o.fec) {
        const std::size_t chunks = detail::ceil_div(packet.size(), rs::kData);
        k = detail::ceil_div(packet.size(), chunks);
        padding = chunks * k - packet.size();
        if (padding > 255) {
            return {};
        }
        Bytes block = packet;
        block.resize(chunks * k, 0);
        Bytes protected_block;
        protected_block.reserve(chunks * (k + rs::kParity));
        for (std::size_t c = 0; c < chunks; ++c) {
            const std::uint8_t* data = block.data() + c * k;
            std::uint8_t parity[rs::kParity];
            rs::encode(data, k, parity);
            protected_block.insert(protected_block.end(), data, data + k);
            protected_block.insert(protected_block.end(), parity, parity + rs::kParity);
        }
        std::size_t largest = room;
        if (o.recoverable > 0) {
            largest = std::min(largest, chunks * (rs::kParity / o.recoverable));
        }
        count = detail::ceil_div(protected_block.size(), largest);
        size = detail::ceil_div(protected_block.size(), count);
        // Interleaving: written by rows of `count` bytes, read by columns; the empty end of the last row is zero.
        protected_block.resize(count * size, 0);
        body.resize(count * size);
        for (std::size_t i = 0; i < count; ++i) {
            for (std::size_t row = 0; row < size; ++row) {
                body[i * size + row] = protected_block[row * count + i];
            }
        }
    } else {
        size = detail::ceil_div(packet.size(), detail::ceil_div(packet.size(), room));
        count = detail::ceil_div(packet.size(), size);  // never an empty last fragment
        body = packet;
    }
    std::vector<Bytes> out;
    out.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const std::size_t begin = index * size;
        const std::size_t length = std::min(size, body.size() - begin);
        Bytes f = {'P', 'F'};
        detail::put16(f, pseq);
        detail::put24(f, index);
        detail::put24(f, count);
        detail::put16(f, (o.fec ? 0x8000U : 0U) | (o.addressed ? 0x4000U : 0U) | length);
        if (o.fec) {
            f.push_back(static_cast<std::uint8_t>(k));
            f.push_back(static_cast<std::uint8_t>(padding));
        }
        if (o.addressed) {
            detail::put16(f, o.source);
            detail::put16(f, o.destination);
        }
        detail::put16(f, edi::crc16(f.data(), f.size()));
        f.insert(f.end(), body.begin() + static_cast<std::ptrdiff_t>(begin),
                 body.begin() + static_cast<std::ptrdiff_t>(begin + length));
        out.push_back(std::move(f));
    }
    return out;
}

// One fragment, read back.
struct Fragment {
    std::uint16_t pseq = 0;
    std::size_t index = 0;
    std::size_t count = 0;
    bool fec = false;
    bool addressed = false;
    unsigned rs_k = 0;
    unsigned rs_z = 0;
    std::uint16_t source = 0;
    std::uint16_t destination = 0;
    Bytes payload;
};

// Reads one datagram holding exactly one fragment. False on a wrong sync, header CRC, length or field.
inline bool read_fragment(const std::uint8_t* data, std::size_t size, Fragment& out) {
    if (data == nullptr || size < header_bytes(false, false) || data[0] != 'P' || data[1] != 'F') {
        return false;
    }
    const std::size_t flags = detail::get16(data + 10);
    Fragment f;
    f.fec = (flags & 0x8000U) != 0;
    f.addressed = (flags & 0x4000U) != 0;
    const std::size_t length = flags & 0x3FFFU;
    const std::size_t header = header_bytes(f.fec, f.addressed);
    if (size != header + length || length == 0) {
        return false;
    }
    if (edi::crc16(data, header - 2) != detail::get16(data + header - 2)) {
        return false;
    }
    f.pseq = static_cast<std::uint16_t>(detail::get16(data + 2));
    f.index = detail::get24(data + 4);
    f.count = detail::get24(data + 7);
    std::size_t at = 12;
    if (f.fec) {
        f.rs_k = data[at];
        f.rs_z = data[at + 1];
        at += 2;
        if (f.rs_k < 1 || f.rs_k > rs::kData) {
            return false;
        }
    }
    if (f.addressed) {
        f.source = static_cast<std::uint16_t>(detail::get16(data + at));
        f.destination = static_cast<std::uint16_t>(detail::get16(data + at + 2));
    }
    if (f.count == 0 || f.index >= f.count) {
        return false;
    }
    f.payload.assign(data + header, data + size);
    out = std::move(f);
    return true;
}

struct ReassemblerConfig {
    std::size_t max_packets_in_flight = 8;   // the oldest is given up when one more starts
    std::size_t max_fragments = 1024;        // most fragments of one packet
    std::size_t max_packet_bytes = 65536;    // most bytes held for one packet
    bool filter_source = false;
    std::uint16_t source = 0;
    bool filter_destination = false;
    std::uint16_t destination = 0;
};

enum class Status {
    Pending,       // kept, the packet is not complete yet
    Complete,      // `packet` holds the AF packet
    BadFragment,   // not a fragment, or a damaged header
    WrongAddress,
    TooLarge,
    Inconsistent,  // does not agree with the other fragments of its packet
    Duplicate,     // already held, or its packet was already delivered or given up
    Failed,        // every fragment arrived and the packet still could not be rebuilt
};

struct Result {
    Status status = Status::Pending;
    Bytes packet;
    std::uint16_t pseq = 0;
    bool repaired = false;  // the FEC had to restore missing or wrong bytes
};

// Puts fragments back together, in any order. With FEC a packet is delivered as soon as enough fragments are there to
// rebuild it. A packet is delivered only when its AF length and CRC are right.
class Reassembler {
public:
    explicit Reassembler(const ReassemblerConfig& config = ReassemblerConfig()) : config_(config) {}

    Result feed(const Bytes& datagram) {
        Result result;
        Fragment f;
        if (!read_fragment(datagram.data(), datagram.size(), f)) {
            result.status = Status::BadFragment;
            return result;
        }
        result.pseq = f.pseq;
        if (f.addressed && ((config_.filter_source && f.source != config_.source && f.source != 0xFFFF) ||
                            (config_.filter_destination && f.destination != config_.destination && f.destination != 0xFFFF))) {
            result.status = Status::WrongAddress;
            return result;
        }
        const auto done = std::find_if(finished_.begin(), finished_.end(), [&f](const Finished& x) { return x.pseq == f.pseq; });
        if (done != finished_.end()) {
            if (f.index < done->have.size()) {
                done->have[f.index] = true;  // late, not lost
            }
            result.status = Status::Duplicate;
            return result;
        }
        if (f.count > config_.max_fragments || f.payload.size() > config_.max_packet_bytes / f.count + 1) {
            result.status = Status::TooLarge;
            return result;
        }
        auto it = std::find_if(pending_.begin(), pending_.end(), [&f](const Pending& p) { return p.pseq == f.pseq; });
        if (it == pending_.end()) {
            while (!pending_.empty() && pending_.size() >= config_.max_packets_in_flight) {
                remember(pending_.front(), false);
                pending_.pop_front();
                ++lost_;
            }
            Pending p;
            p.pseq = f.pseq;
            p.count = f.count;
            p.fec = f.fec;
            p.rs_k = f.rs_k;
            p.rs_z = f.rs_z;
            pending_.push_back(std::move(p));
            it = pending_.end() - 1;
        }
        Pending& p = *it;
        if (p.count != f.count || p.fec != f.fec || p.rs_k != f.rs_k || p.rs_z != f.rs_z) {
            result.status = Status::Inconsistent;
            return result;
        }
        if (p.parts.count(f.index) != 0) {
            result.status = Status::Duplicate;
            return result;
        }
        // Every fragment but the last has the same size; with FEC the last one has it too.
        const bool short_allowed = !f.fec && f.index + 1 == f.count;
        if (!short_allowed) {
            if ((p.size != 0 && p.size != f.payload.size()) || p.last_size > f.payload.size()) {
                result.status = Status::Inconsistent;
                return result;
            }
            p.size = f.payload.size();
        } else {
            if (p.size != 0 && f.payload.size() > p.size) {
                result.status = Status::Inconsistent;
                return result;
            }
            p.last_size = f.payload.size();
        }
        p.parts.emplace(f.index, std::move(f.payload));
        const bool all = p.parts.size() == p.count;
        bool built = false;
        if (p.fec) {
            built = rebuild_protected(p, result);
        } else if (all) {
            Bytes joined;
            for (const auto& part : p.parts) {
                joined.insert(joined.end(), part.second.begin(), part.second.end());
            }
            if (whole_af(joined) == joined.size()) {
                result.packet = std::move(joined);
                built = true;
            }
        }
        if (built) {
            result.status = Status::Complete;
        } else if (all) {
            result.status = Status::Failed;
            ++lost_;
        }
        if (built || all) {
            remember(p, built);
            pending_.erase(it);
        }
        return result;
    }

    std::size_t in_flight() const { return pending_.size(); }
    std::size_t lost() const { return lost_; }  // packets given up or failed
    // Fragments that never arrived of packets that were rebuilt all the same: what the FEC made up for. Counted when the
    // packet leaves the memory of the last 32, so it lags by less than a second.
    std::size_t recovered_fragments() const { return recovered_; }

private:
    struct Pending {
        std::uint16_t pseq = 0;
        std::size_t count = 0;
        std::size_t size = 0;
        std::size_t last_size = 0;
        bool fec = false;
        unsigned rs_k = 0;
        unsigned rs_z = 0;
        std::map<std::size_t, Bytes> parts;
    };

    static constexpr std::size_t kRemembered = 32;

    struct Finished {
        std::uint16_t pseq = 0;
        std::vector<bool> have;  // of a delivered packet; empty for one given up
    };

    void remember(const Pending& p, bool delivered) {
        Finished done;
        done.pseq = p.pseq;
        if (delivered) {
            done.have.assign(p.count, false);
            for (const auto& part : p.parts) {
                done.have[part.first] = true;
            }
        }
        finished_.push_back(std::move(done));
        if (finished_.size() > kRemembered) {
            recovered_ += static_cast<std::size_t>(std::count(finished_.front().have.begin(), finished_.front().have.end(), false));
            finished_.pop_front();
        }
    }

    // The length of the AF packet at the start of `bytes`, when it is there whole and its CRC (if used) is right; 0 if not.
    static std::size_t whole_af(const Bytes& bytes) {
        if (bytes.size() < edi::kAfHeaderBytes + edi::kCrcBytes || bytes[0] != 'A' || bytes[1] != 'F') {
            return 0;
        }
        const std::size_t payload = edi::detail_edi::be32(bytes.data() + 2);
        if (payload > bytes.size() - edi::kAfHeaderBytes - edi::kCrcBytes) {
            return 0;
        }
        const std::size_t covered = edi::kAfHeaderBytes + payload;
        if ((bytes[8] & 0x80) != 0 && edi::crc16(bytes.data(), covered) != detail::get16(bytes.data() + covered)) {
            return 0;
        }
        return covered + edi::kCrcBytes;
    }

    // Clause 7.4.4: undo the interleaving, then repair chunk by chunk until the whole AF packet is there.
    bool rebuild_protected(const Pending& p, Result& result) const {
        const std::size_t size = p.size;
        const std::size_t word = p.rs_k + rs::kParity;
        const std::size_t chunks = p.count * size / word;  // never fewer than were sent
        const std::size_t spare = chunks * rs::kParity / size;
        const std::size_t needed = p.count > spare ? p.count - spare : 1;
        if (chunks == 0 || p.parts.size() < needed) {
            return false;
        }
        Bytes packet;
        std::size_t total = 0;
        bool repaired = false;
        for (std::size_t c = 0; c < chunks && c < kMaxChunks * 2; ++c) {
            Bytes chunk(word, 0);
            std::vector<std::size_t> erasures;
            for (std::size_t i = 0; i < word; ++i) {
                const std::size_t at = c * word + i;
                const auto part = p.parts.find(at % p.count);
                if (part == p.parts.end()) {
                    erasures.push_back(i);
                } else {
                    chunk[i] = part->second[at / p.count];
                }
            }
            const Bytes received = chunk;
            if (!rs::decode(chunk.data(), p.rs_k, erasures)) {
                return false;
            }
            repaired = repaired || !erasures.empty() || chunk != received;
            packet.insert(packet.end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(p.rs_k));
            if (total == 0 && packet.size() >= edi::kAfHeaderBytes) {
                if (packet[0] != 'A' || packet[1] != 'F') {
                    return false;
                }
                const std::size_t payload = edi::detail_edi::be32(packet.data() + 2);
                if (payload > config_.max_packet_bytes) {
                    return false;
                }
                total = edi::kAfHeaderBytes + payload + edi::kCrcBytes;
            }
            if (total != 0 && packet.size() >= total) {
                break;
            }
        }
        if (total == 0 || packet.size() < total) {
            return false;
        }
        packet.resize(total);
        if (whole_af(packet) != total) {
            return false;
        }
        result.packet = std::move(packet);
        result.repaired = repaired;
        return true;
    }

    ReassemblerConfig config_;
    std::deque<Pending> pending_;
    std::deque<Finished> finished_;
    std::size_t lost_ = 0;
    std::size_t recovered_ = 0;
};

}  // namespace synwave::mux::pft
