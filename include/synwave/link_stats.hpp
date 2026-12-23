// =============================================================================
// SYNWAVE - include/synwave/link_stats.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace synwave::mux::link {

// Sequence and loss statistics over the 16-bit sequence numbers of EDI (the SEQ field of the AF layer, ETSI TS 102 821).
// The mark of a packet (its AF CRC) tells a repeated packet from a different one that carries the same number, which is
// what a source that has restarted sends.

struct SequenceStats {
    std::size_t received = 0;    // different packets seen
    std::size_t lost = 0;        // numbers skipped that have not arrived afterwards
    std::size_t duplicated = 0;  // the same packet again
    std::size_t reordered = 0;   // arrived after a later number
    std::size_t mismatched = 0;  // the same number with other content, not taken
    std::size_t restarts = 0;    // the numbering started again
};

enum class Arrival { First, Next, Gap, Late, Duplicate, Mismatch, Restart };

class SequenceTracker {
public:
    static constexpr unsigned kHistory = 1024;          // a power of two, so that the ring follows the wrap at 65536
    static constexpr unsigned kRestartAfterMismatch = 4;

    Arrival observe(std::uint16_t sequence, std::uint16_t mark) {
        if (!started_) {
            started_ = true;
            start(sequence, mark);
            return Arrival::First;
        }
        const unsigned ahead = static_cast<std::uint16_t>(sequence - highest_);
        if (ahead != 0 && ahead <= kHistory) {
            for (unsigned i = 1; i < ahead; ++i) {
                ring_[static_cast<std::uint16_t>(highest_ + i) % kHistory].valid = false;
            }
            stats_.lost += ahead - 1;
            highest_ = sequence;
            keep(sequence, mark);
            ++stats_.received;
            mismatches_ = 0;
            return ahead == 1 ? Arrival::Next : Arrival::Gap;
        }
        const unsigned behind = static_cast<std::uint16_t>(highest_ - sequence);
        if (behind < kHistory) {
            const Entry& entry = ring_[sequence % kHistory];
            if (entry.valid && entry.sequence == sequence) {
                if (entry.mark == mark) {
                    ++stats_.duplicated;
                    mismatches_ = 0;
                    return Arrival::Duplicate;
                }
                if (++mismatches_ < kRestartAfterMismatch) {
                    ++stats_.mismatched;
                    return Arrival::Mismatch;
                }
            } else {
                stats_.lost -= stats_.lost > 0 ? 1U : 0U;
                ++stats_.reordered;
                ++stats_.received;
                keep(sequence, mark);
                mismatches_ = 0;
                return Arrival::Late;
            }
        }
        ++stats_.restarts;
        start(sequence, mark);
        return Arrival::Restart;
    }

    const SequenceStats& stats() const { return stats_; }

private:
    struct Entry {
        std::uint16_t sequence = 0;
        std::uint16_t mark = 0;
        bool valid = false;
    };

    void keep(std::uint16_t sequence, std::uint16_t mark) { ring_[sequence % kHistory] = {sequence, mark, true}; }

    void start(std::uint16_t sequence, std::uint16_t mark) {
        ring_.fill(Entry());
        highest_ = sequence;
        keep(sequence, mark);
        ++stats_.received;
        mismatches_ = 0;
    }

    std::array<Entry, kHistory> ring_{};
    SequenceStats stats_;
    std::uint16_t highest_ = 0;
    unsigned mismatches_ = 0;
    bool started_ = false;
};

}  // namespace synwave::mux::link
