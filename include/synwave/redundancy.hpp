// =============================================================================
// SYNWAVE - include/synwave/redundancy.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "synwave/edi.hpp"
#include "synwave/link_stats.hpp"
#include "synwave/pft.hpp"

namespace synwave::mux::link {

// One EDI stream received over one or two network paths. The same datagrams (AF packets or PFT fragments) are expected on
// both; a packet that either path brings, or that the fragments of both rebuild together, is delivered once and in order.
// This is a way of joining two copies chosen for this project: ETSI TS 102 821 does not define it. Host model only.

using Bytes = std::vector<std::uint8_t>;

// True for exactly one AF packet with its CRC flag set and a right CRC.
inline bool sound_af(const Bytes& packet) {
    if (packet.size() < edi::kAfHeaderBytes + edi::kCrcBytes || packet[0] != 'A' || packet[1] != 'F' || (packet[8] & 0x80) == 0 ||
        edi::detail_edi::be32(packet.data() + 2) != packet.size() - edi::kAfHeaderBytes - edi::kCrcBytes) {
        return false;
    }
    const std::size_t covered = packet.size() - edi::kCrcBytes;
    return edi::crc16(packet.data(), covered) == edi::detail_edi::be16(packet.data() + covered);
}

inline std::uint16_t af_sequence(const Bytes& packet) {
    return static_cast<std::uint16_t>(edi::detail_edi::be16(packet.data() + 6));
}

inline std::uint16_t af_mark(const Bytes& packet) {
    return static_cast<std::uint16_t>(edi::detail_edi::be16(packet.data() + packet.size() - edi::kCrcBytes));
}

// Puts the sound AF packets of two paths in order. A missing number is waited for until more than `window` packets are
// held behind it; with 0 nothing is held and a packet that arrives after a later one is dropped.
class OrderedMerge {
public:
    explicit OrderedMerge(std::size_t window = 8) : window_(window) {}

    void push(const Bytes& packet, std::vector<Bytes>& out) {
        const std::uint16_t sequence = af_sequence(packet);
        const Arrival arrival = tracker_.observe(sequence, af_mark(packet));
        if (arrival == Arrival::Duplicate || arrival == Arrival::Mismatch) {
            return;
        }
        if (arrival == Arrival::First || arrival == Arrival::Restart) {
            flush(out);
            next_ = sequence;
        }
        if (static_cast<std::uint16_t>(sequence - next_) >= 0x8000U) {
            ++too_late_;
            return;
        }
        held_[sequence] = packet;
        release(out);
        while (held_.size() > window_) {
            skip_to_oldest();
            release(out);
        }
    }

    // Delivers what is held, without waiting for the missing numbers.
    void flush(std::vector<Bytes>& out) {
        while (!held_.empty()) {
            skip_to_oldest();
            release(out);
        }
    }

    const SequenceStats& stats() const { return tracker_.stats(); }
    std::size_t held() const { return held_.size(); }
    std::size_t too_late() const { return too_late_; }  // arrived after its place was given up

private:
    void release(std::vector<Bytes>& out) {
        for (auto it = held_.find(next_); it != held_.end(); it = held_.find(next_)) {
            out.push_back(std::move(it->second));
            held_.erase(it);
            ++next_;
        }
    }

    void skip_to_oldest() {
        unsigned nearest = 0x10000U;
        for (const auto& entry : held_) {
            const unsigned offset = static_cast<std::uint16_t>(entry.first - next_);
            if (offset < nearest) {
                nearest = offset;
            }
        }
        next_ = static_cast<std::uint16_t>(next_ + nearest);
    }

    std::size_t window_;
    std::map<std::uint16_t, Bytes> held_;
    SequenceTracker tracker_;
    std::uint16_t next_ = 0;
    std::size_t too_late_ = 0;
};

struct ReceiverConfig {
    bool two_paths = false;
    std::size_t window = 8;  // packets held for a missing one; used with two paths, or with `ordered`
    bool ordered = false;    // one path too: only sound packets, each once and in order (for a sender that spreads)
    pft::ReassemblerConfig pft;
};

struct PathStats {
    std::size_t datagrams = 0;
    std::size_t damaged = 0;  // a bad fragment, a packet that could not be rebuilt or a bad AF packet
    std::size_t bad_fragments = 0;  // the part of `damaged` for which nothing was handed on (PFT and unknown datagrams)
    SequenceStats packets;    // the sound AF packets this path brought by itself
};

// With one path every AF packet is delivered as it comes (a damaged one too, for the reader to reject) and only counted.
// With two paths only sound packets are delivered, each once and in order.
class Receiver {
public:
    static constexpr std::size_t kPaths = 2;

    explicit Receiver(const ReceiverConfig& config = ReceiverConfig())
        : config_(config),
          alone_{pft::Reassembler(config.pft), pft::Reassembler(config.pft)},
          joined_(config.pft),
          merge_(config.window) {}

    void feed(std::size_t path, const Bytes& datagram, std::vector<Bytes>& out) {
        if (path >= kPaths || (path != 0 && !config_.two_paths)) {
            return;
        }
        PathStats& stats = paths_[path];
        ++stats.datagrams;
        if (datagram.size() >= 2 && datagram[0] == 'P' && datagram[1] == 'F') {
            const pft::Result alone = alone_[path].feed(datagram);
            if (alone.status == pft::Status::Complete) {
                take(path, alone.packet, out);
            } else if (alone.status != pft::Status::Pending && alone.status != pft::Status::Duplicate) {
                ++stats.damaged;
                ++stats.bad_fragments;
            }
            if (config_.two_paths) {
                const pft::Result both = joined_.feed(datagram);
                if (both.status == pft::Status::Complete && sound_af(both.packet)) {
                    merge_.push(both.packet, out);
                }
            }
        } else if (datagram.size() >= 2 && datagram[0] == 'A' && datagram[1] == 'F') {
            take(path, datagram, out);
        } else {
            ++stats.damaged;  // neither a packet nor a fragment
            ++stats.bad_fragments;
        }
    }

    void flush(std::vector<Bytes>& out) { merge_.flush(out); }

    bool two_paths() const { return config_.two_paths; }
    bool ordered() const { return config_.two_paths || config_.ordered; }
    // PFT fragments that never arrived and the FEC made up for, and packets that could not be rebuilt.
    std::size_t pft_recovered() const { return (config_.two_paths ? joined_ : alone_[0]).recovered_fragments(); }
    std::size_t pft_lost() const { return (config_.two_paths ? joined_ : alone_[0]).lost(); }
    const PathStats& path(std::size_t index) const { return paths_[index]; }
    // The stream as a whole: of the merge with two paths, of the only path otherwise.
    const SequenceStats& stats() const { return ordered() ? merge_.stats() : paths_[0].packets; }
    std::size_t too_late() const { return merge_.too_late(); }

private:
    void take(std::size_t path, const Bytes& packet, std::vector<Bytes>& out) {
        const bool sound = sound_af(packet);
        if (sound) {
            trackers_[path].observe(af_sequence(packet), af_mark(packet));
            paths_[path].packets = trackers_[path].stats();
        } else {
            ++paths_[path].damaged;
        }
        if (!ordered()) {
            out.push_back(packet);
        } else if (sound) {
            merge_.push(packet, out);
        }
    }

    ReceiverConfig config_;
    std::array<pft::Reassembler, kPaths> alone_;
    pft::Reassembler joined_;
    OrderedMerge merge_;
    std::array<SequenceTracker, kPaths> trackers_;
    std::array<PathStats, kPaths> paths_;
};

}  // namespace synwave::mux::link
