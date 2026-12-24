// =============================================================================
// SYNWAVE - tests/test_multiplex.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/multiplex.hpp"

#include <vector>

#include "check.hpp"

using namespace synwave::mux;
using dab::Bytes;

namespace {

fic::Ensemble example() {
    fic::Ensemble e;
    e.eid = 0x4FFF;
    e.label = "SYNWAVE Lab";
    e.short_label = "SYNWAVE";
    e.sub_channels = {{1, 64, 3}, {5, 48, 1}};
    e.services = {{0x4001, "Radio One", "One", {{1, fic::kAsctyDabPlus}}}, {0x4002, "Radio Two", "Two", {{5, fic::kAsctyDabPlus}}}};
    return e;
}

Bytes pattern(std::size_t size, unsigned start) {
    Bytes out(size);
    for (std::size_t i = 0; i < size; ++i) {
        out[i] = static_cast<std::uint8_t>(start + i * 13);
    }
    return out;
}

}  // namespace

int main() {
    dab::Multiplexer mux;
    dab::LogicalFrame frame;
    CHECK(!mux.next(frame) && !mux.push(1, Bytes(1, 0)));
    CHECK(!mux.configure(fic::Ensemble()).empty());
    CHECK(mux.configure(example()).empty());

    // A super frame of five frames goes in as one block and comes out 192 bytes at a time.
    const Bytes super = pattern(5 * 192, 1);
    CHECK(mux.push(1, super));
    CHECK(mux.push(5, pattern(2 * 144 + 10, 9)));
    CHECK(!mux.push(2, super));  // no such sub-channel
    fic::Carousel reference;
    CHECK(reference.configure(example()).empty());
    for (unsigned n = 0; n < 6; ++n) {
        CHECK(mux.next(frame));
        fic::CifFic expected{};
        CHECK(reference.next(expected));
        CHECK(frame.count == n && frame.frame_phase == n % 8);
        CHECK(frame.fic == Bytes(expected.begin(), expected.end()));
        CHECK(frame.streams.size() == 2);
        CHECK(frame.streams[0].scid == 1 && frame.streams[0].sad == 0 && frame.streams[0].tpl == 0x22);
        CHECK(frame.streams[1].scid == 5 && frame.streams[1].sad == 48 && frame.streams[1].tpl == 0x20);
        CHECK(frame.streams[0].data.size() == 192 && frame.streams[1].data.size() == 144);
        const Bytes first = n < 5 ? Bytes(super.begin() + n * 192, super.begin() + (n + 1) * 192) : Bytes(192, 0);
        CHECK(frame.streams[0].data == first);
        if (n >= 2) {
            CHECK(frame.streams[1].data == Bytes(144, 0));  // the 10 bytes wait for the rest of their frame
        }
    }
    CHECK(mux.underruns() == 1 + 4);

    // The queue has a limit, and a refused block leaves it as it was.
    dab::MultiplexConfig small;
    small.max_queued_frames = 2;
    dab::Multiplexer narrow(small);
    CHECK(narrow.configure(example()).empty());
    CHECK(!narrow.push(1, Bytes(385, 0)));
    CHECK(narrow.push(1, Bytes(384, 0)) && !narrow.push(1, Bytes(1, 0)));

    // ETI(NI), field by field.
    dab::Multiplexer again;
    CHECK(again.configure(example()).empty());
    CHECK(again.push(1, pattern(2 * 192, 3)) && again.push(5, pattern(2 * 144, 4)));
    CHECK(again.next(frame));
    const Bytes eti = dab::write_eti_ni(frame);
    CHECK(eti.size() == 6144);
    CHECK((Bytes(eti.begin(), eti.begin() + 8) == Bytes{0xFF, 0x07, 0x3A, 0xB6, 0x00, 0x82, 0x08, 0x6F}));  // FL = 111 words
    CHECK((Bytes(eti.begin() + 8, eti.begin() + 16) == Bytes{0x04, 0x00, 0x88, 0x18, 0x14, 0x30, 0x80, 0x12}));
    CHECK(eti[16] == 0xFF && eti[17] == 0xFF);
    const std::size_t end = 20 + 96 + 192 + 144;
    CHECK(eti[end + 2] == 0xFF && eti[end + 3] == 0xFF && eti[end + 4] == 0xFF && eti[end + 7] == 0xFF);
    CHECK(eti[end + 8] == 0x55 && eti.back() == 0x55);
    dab::LogicalFrame read;
    CHECK(dab::read_eti_ni(eti, read));
    CHECK(read.count == 0 && read.fic == frame.fic && read.mnsc == 0xFFFF && read.streams.size() == 2);
    CHECK(read.streams[1].data == frame.streams[1].data && read.streams[1].sad == 48 && read.streams[1].tpl == 0x20);

    // The sync word alternates with the frame phase.
    CHECK(again.next(frame));
    const Bytes second = dab::write_eti_ni(frame);
    CHECK(second[1] == 0xF8 && second[2] == 0xC5 && second[3] == 0x49 && second[4] == 1);

    // Any damaged bit of the header, the data or their CRCs is noticed.
    for (std::size_t at = 1; at < end + 2; ++at) {
        Bytes bad = eti;
        bad[at] ^= 0x04;
        CHECK(!dab::read_eti_ni(bad, read));
    }
    CHECK(!dab::read_eti_ni(Bytes(eti.begin(), eti.end() - 1), read));

    // Frames that cannot be written give nothing.
    dab::LogicalFrame broken = frame;
    broken.fic.pop_back();
    CHECK(dab::write_eti_ni(broken).empty());
    broken = frame;
    broken.streams[0].data.push_back(0);
    CHECK(dab::write_eti_ni(broken).empty());

    // The CIF count wraps at 5000; the ETI carries its low part.
    for (unsigned n = 2; n < 5002; ++n) {
        CHECK(again.next(frame));
        CHECK(frame.count == n % 5000);
    }
    CHECK(dab::write_eti_ni(frame)[4] == 1);

    // A full multiplex still fits: 864 capacity units at 4-A.
    fic::Ensemble full = example();
    full.sub_channels = {{1, 1152, 4}, {5, 576, 4}};
    dab::Multiplexer big;
    CHECK(big.configure(full).empty() && big.next(frame) && dab::write_eti_ni(frame).size() == 6144);
    return 0;
}
