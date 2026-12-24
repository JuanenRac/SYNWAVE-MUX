// =============================================================================
// SYNWAVE - tests/test_time.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include <vector>

#include "synwave/dab_time.hpp"
#include "synwave/edi_out.hpp"

#include "check.hpp"

using namespace synwave::mux;

int main() {
    dab::LogicalFrame frame;
    frame.fic.assign(96, 0);
    frame.streams.push_back({1, 0, 0x22, std::vector<std::uint8_t>(192, 7)});
    dab::stamp(frame, 946684800000 + 90061500, 37);  // one day, one hour, one minute and 1.5 s after 2000
    CHECK(frame.utco == 5);
    CHECK(frame.seconds == 90061 + 5);
    CHECK(frame.tsta == 8192000);

    const std::vector<std::uint8_t> eti = dab::write_eti_ni(frame);
    CHECK(eti.size() == dab::kEtiBytes);
    dab::LogicalFrame back;
    CHECK(dab::read_eti_ni(eti, back));
    CHECK(back.has_time && back.tsta == frame.tsta);
    // TIST on the wire (table C.2): FF, then the time stamp. 8 192 000 is 0x7D0000.
    const std::size_t tist = 8 + 4 + 4 + 96 + 192 + 4;
    CHECK((std::vector<std::uint8_t>(eti.begin() + tist, eti.begin() + tist + 4) ==
           std::vector<std::uint8_t>{0xFF, 0x7D, 0x00, 0x00}));

    const std::vector<std::uint8_t> af = edi::write_af(frame, 3);
    edi::EdiConfig reader;
    const edi::ReadResult result = edi::read_frame(reader, af);
    CHECK(result.ok());
    CHECK(result.frame.has_timestamp);
    CHECK((result.frame.timestamp == std::vector<std::uint8_t>{5, 0x00, 0x01, 0x5F, 0xD2, 0x7D, 0x00, 0x00}));

    frame.has_time = false;
    CHECK(dab::read_eti_ni(dab::write_eti_ni(frame), back));
    CHECK(!back.has_time);

    const fic::DateTime t = dab::date_time(0);
    CHECK(t.mjd == 40587 && t.hours == 0 && t.milliseconds == 0);
    frame.has_time = true;
    frame.tsta = dab::kTstaPerSecond;
    CHECK(dab::write_eti_ni(frame).empty());
    return 0;
}
