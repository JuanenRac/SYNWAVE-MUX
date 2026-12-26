// =============================================================================
// SYNWAVE - tests/test_reference_modulator.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// The host model of the modulator (include/synwave/ofdm.hpp) against the reference DAB modulator of SYNWAVE, that of
// SYNWAVE-RF, on the same logical frames: the four transmission modes, the three kinds of protection, an announced
// reconfiguration and a gap. Built only with -DSYNWAVE_DABMOD_REFERENCE=<checkout of SYNWAVE-RF>.
#include <cmath>
#include <cstdio>
#include <vector>

#include "synwave/dabmod/modulator.hpp"
#include "synwave/ofdm.hpp"

#include "check.hpp"

using namespace synwave::mux;
namespace reference = synwave::rf::dabmod;

namespace {

reference::Stream stream_of(const dab::Stream& s) {
    reference::Stream out;
    out.scid = s.scid;
    out.sad = s.sad;
    out.tpl = s.tpl;
    out.data = s.data;
    out.cus = s.cus;
    return out;
}

reference::EtiFrame frame_of(const dab::LogicalFrame& f) {
    reference::EtiFrame out;
    out.phase = f.frame_phase;
    out.mode = f.mode_id == 0 ? 4U : f.mode_id;
    out.fic = f.fic;
    for (const dab::Stream& s : f.streams) out.streams.push_back(stream_of(s));
    for (const dab::Stream& s : f.draining) out.draining.push_back(stream_of(s));
    return out;
}

fic::Ensemble example(unsigned mode) {
    fic::Ensemble e;
    e.mode = mode;
    e.eid = 0x4FFF;
    e.label = "SYNWAVE Lab";
    e.short_label = "SYNWAVE";
    e.sub_channels = {{1, 64, 3}, {5, 48, 1}, {9, 128, 3, fic::Protection::Uep}, {12, 64, 2, fic::Protection::EepB}};
    e.services = {{0x4001, "Radio One", "One", {{1, fic::kAsctyDabPlus}}},
                  {0x4002, "Radio Two", "Two", {{5, fic::kAsctyDabPlus}}},
                  {0x4003, "Radio Three", "Three", {{9, fic::kAsctyDab}}},
                  {0x4004, "Radio Four", "Four", {{12, fic::kAsctyDabPlus}}}};
    return e;
}

// Frames of the multiplexer through both modulators; counts the transmission frames and keeps the largest difference.
struct Pair {
    dab::Modulator model;
    reference::Modulator modulator;
    std::vector<dab::Sample> ours;
    std::vector<reference::Sample> theirs;
    unsigned complete = 0;
    double worst = 0.0;

    explicit Pair(unsigned mode) : modulator(reference::Settings{mode, 1, 1.0}) {}

    int push(const dab::LogicalFrame& frame) {
        const dab::ModulatorResult a = model.push(frame, ours);
        const reference::PushResult b = modulator.push(frame_of(frame), theirs);
        if (b == reference::PushResult::Rejected) std::printf("refused: %s\n", modulator.error().c_str());
        CHECK(a != dab::ModulatorResult::Rejected && b != reference::PushResult::Rejected);
        CHECK((a == dab::ModulatorResult::Complete) == (b == reference::PushResult::Complete));
        if (a != dab::ModulatorResult::Complete) return 0;
        CHECK(ours.size() == theirs.size());
        double error = 0.0, power = 0.0;
        for (std::size_t i = 0; i < ours.size(); ++i) {
            error += std::norm(ours[i] - theirs[i]);
            power += std::norm(ours[i]);
        }
        CHECK(power > 0.0);
        worst = std::max(worst, std::sqrt(error / power));
        ++complete;
        return 0;
    }
};

int feed(dab::Multiplexer& mux, Pair& pair, unsigned count, unsigned& made, unsigned skip = 0) {
    for (unsigned n = 0; n < count; ++n, ++made) {
        mux.begin_frame();
        for (const unsigned id : {1U, 5U, 9U, 12U, 20U}) {
            dab::Bytes data(mux.frame_bytes(id));
            for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<std::uint8_t>(made * 31 + i * 7 + id + (i * i) / 11);
            if (!data.empty()) CHECK(mux.push(id, data));
        }
        dab::LogicalFrame frame;
        CHECK(mux.next(frame));
        if (skip != 0 && n == count / 2) continue;  // a frame lost on the way: both start interleaving again
        CHECK(pair.push(frame) == 0);
    }
    return 0;
}

int every_mode() {
    for (unsigned mode = 1; mode <= 4; ++mode) {
        dab::Multiplexer mux;
        CHECK(mux.configure(example(mode)).empty());
        Pair pair(mode);
        unsigned made = 0;
        CHECK(feed(mux, pair, 24, made) == 0);
        CHECK(feed(mux, pair, 24, made, 1) == 0);
        CHECK(pair.complete >= 8 && pair.worst < 1e-5);
        std::printf("mode %u: %u transmission frames, relative difference %.2e\n", mode, pair.complete, pair.worst);
    }
    return 0;
}

// One sub-channel shrinks, one leaves and one comes: allocations and sub-channels going away.
int reconfiguration() {
    dab::Multiplexer mux;
    CHECK(mux.configure(example(1)).empty());
    Pair pair(1);
    unsigned made = 0;
    CHECK(feed(mux, pair, 24, made) == 0);
    fic::Ensemble wanted = example(1);
    wanted.sub_channels = {{1, 32, 3}, {9, 128, 3, fic::Protection::Uep}, {12, 64, 2, fic::Protection::EepB}, {20, 32, 3}};
    wanted.services = {{0x4001, "Radio One", "One", {{1, fic::kAsctyDabPlus}}},
                       {0x4003, "Radio Three", "Three", {{9, fic::kAsctyDab}}},
                       {0x4004, "Radio Four", "Four", {{12, fic::kAsctyDabPlus}}},
                       {0x4005, "Radio Five", "Five", {{20, fic::kAsctyDabPlus}}}};
    CHECK(mux.reconfigure(wanted, 48).empty());
    CHECK(feed(mux, pair, mux.switch_at() + 40 - made, made) == 0);
    CHECK(mux.generation() == 1);
    CHECK(pair.worst < 1e-5);
    std::printf("reconfiguration: %u transmission frames, relative difference %.2e\n", pair.complete, pair.worst);
    return 0;
}

}  // namespace

int main() {
    CHECK(every_mode() == 0);
    CHECK(reconfiguration() == 0);
    return 0;
}
