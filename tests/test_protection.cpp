// =============================================================================
// SYNWAVE - tests/test_protection.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Unequal error protection and equal error protection of set B, on a host: the tables against each other, the FIC and the
// frames of the multiplexer.
#include <string>
#include <vector>

#include "synwave/channel_coding.hpp"
#include "synwave/multiplex.hpp"
#include "synwave/multiplex_config.hpp"
#include "synwave/ofdm.hpp"

#include "check.hpp"

using namespace synwave::mux;
using fic::Protection;

int main() {
    // Each row of tables 8 and 15 agrees with the others: 6 blocks for each 8 kbit/s, and a codeword, with its padding, that
    // fills the capacity units exactly.
    for (const uep::Row& row : uep::kRows) {
        CHECK(row.l[0] + row.l[1] + row.l[2] + row.l[3] == 6 * row.bitrate_kbps / 8);
        const std::vector<std::uint8_t> data(row.bitrate_kbps * 3, 0x5A);
        CHECK(dab::code_sub_channel(data, row.level, Protection::Uep).size() == row.size * dab::kCuBits);
    }
    CHECK(uep::table_index(32, 5) == 0 && uep::table_index(128, 3) == 35 && uep::table_index(384, 1) == 63);
    CHECK(uep::table_index(56, 1) == -1 && uep::table_index(320, 3) == -1 && uep::table_index(40, 3) == -1);
    CHECK(fic::capacity_units(128, 3, Protection::Uep) == 96);

    // Set B (table 10): 27n, 21n, 18n and 15n capacity units.
    for (unsigned rate = 32; rate <= 1824; rate += 32) {
        for (unsigned level = 1; level <= 4; ++level) {
            const dab::Profile p = dab::eep_b_profile(rate, level);
            CHECK(p.l1 + p.l2 == 6 * (rate / 8));
            const std::size_t length = 4U * (p.l1 * (8 + p.pi1) + p.l2 * (8 + p.pi2)) + 12U;
            CHECK(length == static_cast<std::size_t>(fic::capacity_units(rate, level, Protection::EepB)) * dab::kCuBits);
        }
    }
    CHECK(dab::code_sub_channel(std::vector<std::uint8_t>(96 * 3, 1), 3, Protection::EepB).size() == 3 * 18 * 64);
    CHECK(dab::code_sub_channel(std::vector<std::uint8_t>(48 * 3, 1), 3, Protection::EepB).empty());

    fic::Ensemble e;
    const std::string text =
        "[ensemble]\nid = 4FFF\nlabel = Lab\n"
        "[subchannel 2]\nbitrate_kbps = 128\nprotection = uep\nlevel = 3\n"
        "[subchannel 3]\nbitrate_kbps = 64\nprotection = eep-b\nlevel = 2\n"
        "[subchannel 4]\nbitrate_kbps = 32\nprotection = uep\nlevel = 5\n"
        "[service 4001]\nlabel = Old\ncomponent = 2 dab\n[service 4002]\nlabel = New\ncomponent = 3 dab+\n"
        "[service 4003]\nlabel = Talk\ncomponent = 4 dab\n";
    CHECK(dab::parse_multiplex_config(text, e).empty());

    // FIG 0/1: short form (start, table index), long form with option 001, short form.
    const std::vector<fic::Bytes> figs = fic::fig_0_1(e);
    CHECK(figs.size() == 1);
    CHECK((figs[0] == fic::Bytes{0x0B, 0x01, 0x08, 0x00, 35, 0x0C, 96, 0x94, 42, 0x10, 138, 0}));

    // The frames carry the type and protection level of table 6, and the modulator model takes them.
    dab::Multiplexer mux;
    CHECK(mux.configure(e).empty());
    dab::LogicalFrame frame;
    dab::Modulator modulator;
    std::vector<dab::Sample> samples;
    for (int i = 0; i < 4; ++i) {
        CHECK(mux.next(frame));
        CHECK(frame.streams[0].tpl == 0x12 && frame.streams[1].tpl == 0x25 && frame.streams[2].tpl == 0x14);
        CHECK(frame.streams[1].sad == 96 && frame.streams[2].sad == 138);
        CHECK(modulator.push(frame, samples) ==
              (i < 3 ? dab::ModulatorResult::Pending : dab::ModulatorResult::Complete));
    }
    dab::LogicalFrame back;
    CHECK(dab::read_eti_ni(dab::write_eti_ni(frame), back));
    CHECK(back.streams[0].tpl == 0x12 && back.streams[1].tpl == 0x25 && back.streams[2].data.size() == 96);
    frame.streams[0].tpl = 0x30;  // a type that does not exist
    CHECK(modulator.push(frame, samples) != dab::ModulatorResult::Complete);

    // What the standard does not allow is refused.
    const auto refused = [](fic::Ensemble bad, const std::string& message) { return fic::validate(bad) == message; };
    fic::Ensemble bad = e;
    bad.services[0].components[0].ascty = fic::kAsctyDabPlus;
    CHECK(refused(bad, "DAB+ audio needs equal error protection"));
    bad = e;
    bad.services[1].components[0].ascty = fic::kAsctyDab;
    CHECK(refused(bad, "DAB audio at this bit rate needs unequal error protection"));
    bad = e;
    bad.sub_channels[0].bitrate_kbps = 56;
    bad.sub_channels[0].level = 1;
    CHECK(refused(bad, "unequal error protection has no profile for this bit rate and level"));
    bad = e;
    bad.sub_channels[1].bitrate_kbps = 48;
    CHECK(refused(bad, "set B needs a bit rate that is a multiple of 32 kbit/s and a protection level from 1 to 4"));
    bad = e;
    bad.sub_channels[1].level = 5;
    CHECK(refused(bad, "set B needs a bit rate that is a multiple of 32 kbit/s and a protection level from 1 to 4"));
    return 0;
}
