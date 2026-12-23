// =============================================================================
// SYNWAVE - tests/test_rds_services.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// The RDS services read back from the coded bit stream: alternative frequencies, clock-time, traffic flags, radio text
// changes, Enhanced Other Networks and the group order. The reader below is part of this test; no receiver and no other
// decoder has read this stream.
#include <cstdint>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "check.hpp"
#include "synwave/mpx.hpp"
#include "synwave/rds.hpp"

namespace {

using synwave::mux::MpxConfig;
using synwave::mux::OtherStation;
using synwave::mux::parse_mpx_config;
namespace rds = synwave::mux::rds;

double frequency(unsigned code) { return 87.5 + 0.1 * static_cast<double>(code); }

struct Other {
    std::string ps = "????????";
    std::set<int> af;  // in tenths of MHz
    unsigned pty = 99;
    bool tp = false;
    bool ta = false;
    int switches = 0;
};

struct Clock {
    std::uint32_t mjd = 0;
    unsigned hour = 0;
    unsigned minute = 0;
    bool negative = false;
    unsigned half_hours = 0;
    std::size_t group = 0;
};

// What a listener would know after the groups.
struct Receiver {
    std::uint16_t pi = 0;
    unsigned pty = 99;
    bool tp = false;
    bool ta = false;
    bool stereo = false;
    std::string ps = "????????";
    std::string text = std::string(64, '?');
    int text_flag = -1;
    int text_clears = 0;
    int announced = 0;
    std::set<int> af;
    std::vector<Clock> clocks;
    std::map<std::uint16_t, Other> others;
    std::map<unsigned, int> types;  // group type times 2, plus 1 for version B
    std::size_t groups = 0;
    bool consistent = true;

    void frequencies(std::uint16_t word, std::set<int>& list, bool count) {
        for (const unsigned code : {static_cast<unsigned>(word >> 8), static_cast<unsigned>(word & 0xFF)}) {
            if (code >= 1 && code <= 204) {
                list.insert(static_cast<int>(frequency(code) * 10.0 + 0.5));
            } else if (count && code >= 225 && code <= 249) {
                announced = static_cast<int>(code - 224);
            }
        }
    }

    void read(const rds::Group& g) {
        const unsigned type = g[1] >> 12;
        const bool version_b = (g[1] & 0x0800U) != 0;
        consistent = consistent && (pi == 0 || pi == g[0]);
        pi = g[0];
        tp = (g[1] & 0x0400U) != 0;
        pty = (g[1] >> 5) & 0x1FU;
        ++types[type * 2 + (version_b ? 1U : 0U)];
        ++groups;
        const unsigned low = g[1] & 0x1FU;
        if (type == 0) {
            const unsigned segment = low & 3U;
            ta = (low & 0x10U) != 0;
            if (segment == 3) {
                stereo = (low & 0x04U) != 0;
            }
            frequencies(g[2], af, true);
            ps[2 * segment] = static_cast<char>(g[3] >> 8);
            ps[2 * segment + 1] = static_cast<char>(g[3] & 0xFF);
        } else if (type == 2) {
            const int flag = static_cast<int>((low >> 4) & 1U);
            if (text_flag >= 0 && flag != text_flag) {
                text.assign(64, '?');
                ++text_clears;
            }
            text_flag = flag;
            const std::size_t at = 4U * (low & 0xFU);
            text[at] = static_cast<char>(g[2] >> 8);
            text[at + 1] = static_cast<char>(g[2] & 0xFF);
            text[at + 2] = static_cast<char>(g[3] >> 8);
            text[at + 3] = static_cast<char>(g[3] & 0xFF);
        } else if (type == 4) {
            Clock c;
            c.mjd = (static_cast<std::uint32_t>(g[1] & 3U) << 15) | (g[2] >> 1);
            c.hour = ((g[2] & 1U) << 4) | (g[3] >> 12);
            c.minute = (g[3] >> 6) & 0x3FU;
            c.negative = (g[3] & 0x20U) != 0;
            c.half_hours = g[3] & 0x1FU;
            c.group = groups - 1;
            clocks.push_back(c);
        } else if (type == 14) {
            Other& other = others[g[3]];
            other.tp = (g[1] & 0x10U) != 0;
            if (version_b) {
                other.ta = (g[1] & 0x08U) != 0;
                consistent = consistent && g[2] == g[0];
                ++other.switches;
                return;
            }
            const unsigned variant = g[1] & 0xFU;
            if (variant < 4) {
                other.ps[2 * variant] = static_cast<char>(g[2] >> 8);
                other.ps[2 * variant + 1] = static_cast<char>(g[2] & 0xFF);
            } else if (variant == 4) {
                frequencies(g[2], other.af, false);
            } else if (variant == 13) {
                other.pty = g[2] >> 11;
                other.ta = (g[2] & 1U) != 0;
            }
        }
    }

    std::string radiotext() const { return text.substr(0, text.find('\r')); }
};

// Sends `count` groups through the bit coding and reads back those that arrive; the first one is used for synchronising.
struct Air {
    rds::BitStream stream;
    rds::GroupDecoder decoder;
    Receiver receiver;
    std::size_t taken = 0;

    explicit Air(const MpxConfig& config) : stream(config) {}

    void send(std::size_t count) {
        for (std::size_t n = 0; n < count * rds::kGroupBits; ++n) {
            decoder.push(stream.next_bit());
        }
        for (; taken < decoder.groups().size(); ++taken) {
            receiver.read(decoder.groups()[taken]);
        }
    }
};

MpxConfig base() {
    MpxConfig c;
    c.rds_enabled = true;
    c.rds_pi = 0x2C01;
    c.rds_ps = "SYNWAVE";
    c.rds_radiotext = "First text";
    c.rds_pty = 10;
    c.rds_tp = true;
    return c;
}

}  // namespace

int main() {
    // ---- Name, type, flags and alternative frequencies ------------------------------------------------------------------
    {
        MpxConfig c = base();
        c.rds_af = {87.6, 98.1, 101.3, 107.9};
        Air air(c);
        air.send(60);
        const Receiver& r = air.receiver;
        CHECK(air.decoder.bad_blocks() == 0 && r.consistent);
        CHECK(r.pi == 0x2C01 && r.pty == 10 && r.tp && !r.ta && r.stereo);
        CHECK(r.ps == "SYNWAVE " && r.radiotext() == "First text");
        CHECK(r.announced == 4);
        CHECK((r.af == std::set<int>{876, 981, 1013, 1079}));
    }
    // The words of the list: count and first frequency, then pairs, a filler at the end of an odd number of codes.
    {
        CHECK((rds::frequency_words({}) == std::vector<std::uint16_t>{0xE0CD}));
        CHECK((rds::frequency_words({87.6}) == std::vector<std::uint16_t>{0xE101}));
        CHECK((rds::frequency_words({87.6, 87.7}) == std::vector<std::uint16_t>{0xE201, 0x02CD}));
        CHECK((rds::frequency_words({107.9, 100.0, 100.1}) == std::vector<std::uint16_t>{0xE3CC, 0x7D7E}));
    }

    // ---- Traffic announcement and radio text changes while running ------------------------------------------------------
    {
        MpxConfig c = base();
        Air air(c);
        air.send(30);
        CHECK(!air.receiver.ta && air.receiver.text_clears == 0);
        c.rds_ta = true;
        CHECK(air.stream.update(c).empty());
        air.send(10);
        CHECK(air.receiver.ta && air.receiver.tp);
        c.rds_radiotext = "Second";
        c.rds_ta = false;
        CHECK(air.stream.update(c).empty());
        air.send(30);
        CHECK(!air.receiver.ta && air.receiver.text_clears == 1 && air.receiver.radiotext() == "Second");
        // The same text again does not clear the receiver.
        c.rds_pty = 3;
        CHECK(air.stream.update(c).empty());
        air.send(10);
        CHECK(air.receiver.text_clears == 1 && air.receiver.pty == 3);
        // A value that is not valid changes nothing.
        MpxConfig bad = c;
        bad.rds_ps = "TOO LONG NAME";
        CHECK(!air.stream.update(bad).empty());
        bad = c;
        bad.rds_tp = false;
        bad.rds_ta = true;
        CHECK(air.stream.update(bad) == "rds_ta needs rds_tp");
        air.send(10);
        CHECK(air.receiver.ps == "SYNWAVE " && air.receiver.tp);
    }

    // ---- Clock-time -----------------------------------------------------------------------------------------------------
    {
        MpxConfig c = base();
        c.rds_ct = true;
        c.rds_ct_offset_half_hours = -3;
        rds::GroupScheduler scheduler(c);
        Receiver r;
        // 1999-12-31 23:59:30 UTC: the change of minute, of day and of year comes 30 s later.
        const double start = 946684800.0 - 30.0;
        scheduler.set_clock(start);
        for (int n = 0; n < 1800; ++n) {  // a little over 157 s
            r.read(scheduler.next());
        }
        CHECK(r.clocks.size() == 3);
        CHECK(r.clocks[0].mjd == 51544 && r.clocks[0].hour == 0 && r.clocks[0].minute == 0);  // 2000-01-01
        CHECK(r.clocks[1].mjd == 51544 && r.clocks[1].minute == 1);
        CHECK(r.clocks[2].minute == 2);
        CHECK(r.clocks[0].negative && r.clocks[0].half_hours == 3);
        // Each one is the first group at or after its minute: less than a group later.
        for (std::size_t i = 0; i < 3; ++i) {
            const double late = start + static_cast<double>(r.clocks[i].group) * rds::kGroupSeconds - (946684800.0 + 60.0 * static_cast<double>(i));
            CHECK(late > -1e-3 && late < rds::kGroupSeconds);
        }
        // An hour above 15 uses the bit that sits in block C; 1970-01-01 is day 40587.
        rds::GroupScheduler late(c);
        late.set_clock(23.0 * 3600.0 + 58.0 * 60.0);
        Receiver first;
        first.read(late.next());
        CHECK(first.clocks.size() == 1 && first.clocks[0].mjd == 40587 && first.clocks[0].hour == 23 && first.clocks[0].minute == 58);
        // Without the time, or with clock-time off, no group 4A is made.
        rds::GroupScheduler unset(c);
        c.rds_ct = false;
        rds::GroupScheduler off(c);
        off.set_clock(start);
        for (int n = 0; n < 800; ++n) {
            CHECK((unset.next()[1] >> 12) != 4);
            CHECK((off.next()[1] >> 12) != 4);
        }
    }

    // ---- Enhanced Other Networks ----------------------------------------------------------------------------------------
    {
        MpxConfig c = base();
        OtherStation other;
        other.pi = 0x2C02;
        other.ps = "TRAFFIC";
        other.pty = 3;
        other.tp = true;
        other.af = {99.9, 104.5};
        c.rds_eon = {other};
        OtherStation second;
        second.pi = 0x2C03;
        second.ps = "NEWS";
        second.pty = 1;
        c.rds_eon.push_back(second);
        Air air(c);
        air.send(200);
        Receiver& r = air.receiver;
        CHECK(air.decoder.bad_blocks() == 0 && r.consistent && r.pi == 0x2C01);
        CHECK(r.others.size() == 2);
        CHECK(r.others[0x2C02].ps == "TRAFFIC " && r.others[0x2C02].pty == 3 && r.others[0x2C02].tp && !r.others[0x2C02].ta);
        CHECK((r.others[0x2C02].af == std::set<int>{999, 1045}));
        CHECK(r.others[0x2C03].ps == "NEWS    " && r.others[0x2C03].pty == 1 && !r.others[0x2C03].tp);
        CHECK(r.others[0x2C02].switches == 0);
        CHECK(r.ps == "SYNWAVE " && r.radiotext() == "First text");

        // An announcement starts on the other station: the 14B groups go first, their block C with the offset word C'.
        c.rds_eon[0].ta = true;
        CHECK(air.stream.update(c).empty());
        air.send(2);
        CHECK(air.stream.update(c).empty());  // new content in the middle of the groups does not drop the rest
        air.send(6);
        CHECK(air.decoder.bad_blocks() == 0);
        CHECK(r.others[0x2C02].switches == rds::kSwitchingRepeats && r.others[0x2C02].ta && r.consistent);
        CHECK(r.types[14 * 2 + 1] == rds::kSwitchingRepeats);
        // It goes on: nothing is repeated; it ends: variant 13 says so.
        CHECK(air.stream.update(c).empty());
        c.rds_eon[0].ta = false;
        CHECK(air.stream.update(c).empty());
        air.send(100);
        CHECK(r.others[0x2C02].switches == rds::kSwitchingRepeats && !r.others[0x2C02].ta);

        // A station without the traffic programme flag says with the announcement flag that another one has it.
        c.rds_tp = false;
        CHECK(air.stream.update(c).empty());
        air.send(10);
        CHECK(!r.tp && r.ta);
        c.rds_eon[0].tp = false;
        CHECK(air.stream.update(c).empty());
        air.send(10);
        CHECK(!r.tp && !r.ta);
    }

    // ---- Group order ----------------------------------------------------------------------------------------------------
    {
        MpxConfig c = base();
        OtherStation other;
        other.pi = 0x2C02;
        c.rds_eon = {other};
        rds::GroupScheduler built_in(c);
        Receiver r;
        for (int n = 0; n < 500; ++n) {
            r.read(built_in.next());
        }
        CHECK(r.types[0] == 200 && r.types[4] == 200 && r.types[28] == 100);

        c.rds_sequence = "0A, 0A, 14A, 2A";
        CHECK(synwave::mux::validate(c).empty());
        rds::GroupScheduler chosen(c);
        const unsigned order[4] = {0, 0, 14, 2};
        for (int n = 0; n < 40; ++n) {
            CHECK((chosen.next()[1] >> 12) == order[n % 4]);
        }
        for (const char* bad : {"0A,3A", "2A,14A", "0A,14A", "0A,2A", "0A,,2A", "0A,2A,14A,"}) {
            c.rds_sequence = bad;
            CHECK(!synwave::mux::validate(c).empty());
        }
    }

    // ---- The text SYNWAVE-SERVER writes ---------------------------------------------------------------------------------
    {
        std::ifstream file(SYNWAVE_MUX_SERVER_RDS, std::ios::binary);
        CHECK(static_cast<bool>(file));
        std::ostringstream text;
        text << file.rdbuf();
        MpxConfig c;
        CHECK(parse_mpx_config(text.str(), c).empty());
        CHECK(c.rds_pi == 0x2C01 && c.rds_ps == "MORNING" && c.rds_ct && c.rds_ct_offset_half_hours == 2);
        CHECK(c.rds_af.size() == 3 && c.rds_eon.size() == 1 && c.rds_eon[0].pi == 0x2C02 && c.rds_eon[0].af.size() == 1);

        // Through the whole composite object: new content is taken, a problem is refused.
        synwave::mux::MpxEncoder encoder(c);
        CHECK(encoder.update_rds(c).empty());
        MpxConfig bad = c;
        bad.rds_pi = 0;
        CHECK(!encoder.update_rds(bad).empty());
        CHECK(encoder.config().rds_pi == 0x2C01);
    }

    // ---- Settings that are refused --------------------------------------------------------------------------------------
    {
        const auto refused = [](const std::string& line) {
            MpxConfig c;
            return !parse_mpx_config("rds_pi = 2C01\nrds_tp = on\n" + line + "\n", c).empty();
        };
        for (const char* bad : {"rds_af = 87.5", "rds_af = 108.0", "rds_af = 98.15", "rds_af = 98.1,", "rds_ct_offset = 29",
                                "rds_ct_offset = 1.5", "rds_eon1_ps = X", "rds_eon1_pi = 2C01", "rds_eon5_pi = 2C05",
                                "rds_eon1_pi = 2C02\nrds_eon2_pi = 2C02", "rds_eon1_pi = 2C02\nrds_eon1_ta = on",
                                "rds_eon1_pi = 2C02\nrds_eon1_xx = 1"}) {
            CHECK(refused(bad));
        }
        CHECK(!refused("rds_eon4_pi = 2C05"));
    }
    return 0;
}
