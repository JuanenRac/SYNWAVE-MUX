// =============================================================================
// SYNWAVE - include/synwave/fault.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "synwave/edi_synth.hpp"

namespace synwave::mux::link {

// A simulated network path that loses, repeats, delays and damages datagrams, for the host tests. The same seed and plan
// give the same faults on every computer: only whole numbers are used. Probabilities are in thousandths.
struct FaultPlan {
    unsigned drop = 0;
    unsigned duplicate = 0;
    unsigned delay = 0;      // held back by 1 to delay_max later datagrams
    unsigned delay_max = 3;
    unsigned corrupt = 0;    // one byte changed
    unsigned truncate = 0;   // the end cut off
    unsigned burst = 0;      // chance that a run of losses starts
    unsigned burst_length = 0;
};

struct FaultCounts {
    std::size_t dropped = 0;
    std::size_t duplicated = 0;
    std::size_t delayed = 0;
    std::size_t corrupted = 0;
    std::size_t truncated = 0;
};

class FaultyPath {
public:
    using Bytes = std::vector<std::uint8_t>;

    FaultyPath(const FaultPlan& plan, std::uint32_t seed) : plan_(plan), random_(seed) {}

    // Appends to `out` what arrives at the far end when `datagram` is sent.
    void push(const Bytes& datagram, std::vector<Bytes>& out) {
        // The same number of draws for every datagram, whatever happens to it.
        const bool burst = hit(plan_.burst);
        const bool drop = hit(plan_.drop);
        const bool duplicate = hit(plan_.duplicate);
        const bool delay = hit(plan_.delay);
        const bool corrupt = hit(plan_.corrupt);
        const bool truncate = hit(plan_.truncate);
        const std::uint32_t amount = random_.next();
        const std::uint32_t place = random_.next();

        std::vector<Held> still;
        std::vector<Bytes> due;
        for (Held& held : held_) {
            if (--held.wait == 0) {
                due.push_back(std::move(held.data));
            } else {
                still.push_back(std::move(held));
            }
        }
        held_ = std::move(still);

        if (burst && burst_left_ == 0) {
            burst_left_ = plan_.burst_length;
        }
        if (burst_left_ > 0 || drop || datagram.empty()) {
            burst_left_ -= burst_left_ > 0 ? 1U : 0U;
            ++counts_.dropped;
        } else {
            Bytes data = datagram;
            if (corrupt) {
                data[place % data.size()] ^= static_cast<std::uint8_t>(1U + amount % 255U);
                ++counts_.corrupted;
            }
            if (truncate && data.size() > 1) {
                data.resize(1 + place % (data.size() - 1));
                ++counts_.truncated;
            }
            if (delay && plan_.delay_max > 0) {
                held_.push_back({1U + amount % plan_.delay_max, std::move(data)});
                ++counts_.delayed;
            } else {
                out.push_back(data);
                if (duplicate) {
                    out.push_back(std::move(data));
                    ++counts_.duplicated;
                }
            }
        }
        for (Bytes& data : due) {
            out.push_back(std::move(data));
        }
    }

    // What is still on the way.
    void flush(std::vector<Bytes>& out) {
        for (Held& held : held_) {
            out.push_back(std::move(held.data));
        }
        held_.clear();
    }

    const FaultCounts& counts() const { return counts_; }

private:
    struct Held {
        unsigned wait = 0;
        Bytes data;
    };

    bool hit(unsigned permille) { return random_.next() % 1000U < permille; }

    FaultPlan plan_;
    edi::synth::Xorshift random_;
    std::vector<Held> held_;
    FaultCounts counts_;
    unsigned burst_left_ = 0;
};

}  // namespace synwave::mux::link
