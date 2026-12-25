// =============================================================================
// SYNWAVE - tests/test_fic.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/edi.hpp"
#include "synwave/edi_synth.hpp"
#include "synwave/fic.hpp"

#include <set>
#include <string>

#include "check.hpp"

using namespace synwave::mux::fic;

namespace {

Ensemble example() {
    Ensemble e;
    e.eid = 0x4FFF;
    e.label = "SYNWAVE Lab";
    e.short_label = "SYNWAVE";
    e.sub_channels = {{1, 64, 3}, {5, 48, 3}};
    e.services = {{0x4001, "Radio One", "One", {{1, kAsctyDabPlus}}}, {0x4002, "Radio Two", "Two", {{5, kAsctyDabPlus}}}};
    return e;
}

// Services of one sub-channel each, with 8 kbit/s at 4-A (4 capacity units).
Ensemble many(unsigned services) {
    Ensemble e = example();
    e.sub_channels.clear();
    e.services.clear();
    for (unsigned i = 0; i < services; ++i) {
        e.sub_channels.push_back({i, 8, 4});
        e.services.push_back({static_cast<std::uint16_t>(0x4001 + i), "Service", "Serv", {{i, kAsctyDabPlus}}});
    }
    return e;
}

// The design load: services with a label, a programme type, a language and a slideshow each.
Ensemble loaded(unsigned services, unsigned bitrate_kbps) {
    Ensemble e = many(services);
    for (unsigned i = 0; i < services; ++i) {
        e.sub_channels[i].bitrate_kbps = bitrate_kbps;
        e.sub_channels[i].level = 3;
        e.services[i].label = "Service Name " + std::to_string(100 + i);
        e.services[i].short_label = "Serv";
        e.services[i].language = 0x0A;
        e.services[i].programme_type = 10;
        e.services[i].slideshow = true;
    }
    return e;
}

}  // namespace

int main() {
    const Ensemble e = example();
    CHECK(validate(e).empty());

    // Character flags: bit 15 is the first character.
    unsigned flags = 0;
    CHECK(character_flags("Radio One", "One", flags) && flags == 0x0380U);
    CHECK(character_flags("AB", "", flags) && flags == 0);
    CHECK(!character_flags("Radio", "xyz", flags));
    CHECK(label_character('$') && !label_character('{') && !label_character('\n') && label_character('z'));

    // FIG by FIG, byte by byte.
    CHECK((fig_0_0(e, 0) == Bytes{0x05, 0x00, 0x4F, 0xFF, 0x00, 0x00}));
    CHECK((fig_0_0(e, 1234) == Bytes{0x05, 0x00, 0x4F, 0xFF, 0x04, 0xEA}));
    CHECK(fig_0_0(e, 5000) == fig_0_0(e, 0));
    // Sub-channel 1: start 0, 48 capacity units; sub-channel 5: start 48, 36 capacity units; long form, level 3-A.
    CHECK((fig_0_1(e).size() == 1 && fig_0_1(e)[0] == Bytes{0x09, 0x01, 0x04, 0x00, 0x88, 0x30, 0x14, 0x30, 0x88, 0x24}));
    CHECK((fig_0_2(e).size() == 1 && fig_0_2(e)[0] == Bytes{0x0B, 0x02, 0x40, 0x01, 0x01, 0x3F, 0x06, 0x40, 0x02, 0x01, 0x3F, 0x16}));

    // FIB: end marker, zero padding and the inverted CRC.
    const Fib empty = make_fib(Bytes());
    CHECK(empty[0] == 0xFF && empty[1] == 0 && empty[29] == 0);
    std::vector<Fig> figs;
    CHECK(read_fib(empty.data(), figs) && figs.empty());
    Fib damaged = make_fib(fig_0_0(e, 7));
    CHECK(read_fib(damaged.data(), figs) && figs.size() == 1 && figs[0].type == 0 && figs[0].data.size() == 5);
    damaged[3] ^= 0x01;
    CHECK(!read_fib(damaged.data(), figs));
    CHECK(make_fib(Bytes(30, 0x01))[29] == 0x01);  // a full data field has no end marker

    // The carousel: FIG 0/0 first in every fourth CIF with the CIF count, the configuration in every period, every label
    // within a second.
    Carousel carousel;
    CifFic fic{};
    CHECK(!carousel.next(fic));
    CHECK(carousel.configure(e).empty());
    std::set<unsigned> labelled;
    for (unsigned cif = 0; cif < 4 * kLabelPeriods; ++cif) {
        CHECK(carousel.next(fic));
        std::set<unsigned> extensions;
        for (std::size_t i = 0; i < kFibsPerCif; ++i) {
            CHECK(read_fib(fic.data() + i * kFibBytes, figs));
            if (cif % 4 == 0 && i == 0) {
                CHECK(!figs.empty() && figs[0].type == 0 && figs[0].data[0] == 0x00);
                CHECK(figs[0].data[3] == cif / 250 && figs[0].data[4] == cif % 250);
            }
            for (const Fig& f : figs) {
                if (f.type == 1) {
                    CHECK(f.data.size() == 21);
                    labelled.insert((static_cast<unsigned>(f.data[1]) << 8) | f.data[2]);
                } else {
                    extensions.insert(f.data[0]);
                }
            }
        }
        if (cif % 4 == 0) {
            CHECK(extensions.count(0) == 1 && extensions.count(1) == 1 && extensions.count(2) == 1);
        }
    }
    CHECK((labelled == std::set<unsigned>{0x4FFF, 0x4001, 0x4002}));

    // The CIF count wraps at 5000.
    for (unsigned cif = carousel.cif_count(); cif != 0; cif = carousel.cif_count()) {
        CHECK(carousel.next(fic));
    }
    CHECK(carousel.next(fic) && fic[4] == 0 && fic[5] == 0);

    // A large ensemble is split into several FIGs and still carries every label in time.
    const Ensemble large = many(20);
    CHECK(carousel.configure(large).empty());
    CHECK(fig_0_1(large).size() == 3 && fig_0_2(large).size() > 1);
    labelled.clear();
    for (unsigned cif = 0; cif < 4 * kLabelPeriods; ++cif) {
        CHECK(carousel.next(fic));
        for (std::size_t i = 0; i < kFibsPerCif; ++i) {
            CHECK(read_fib(fic.data() + i * kFibBytes, figs));
            for (const Fig& f : figs) {
                if (f.type == 1) {
                    labelled.insert((static_cast<unsigned>(f.data[1]) << 8) | f.data[2]);
                }
            }
        }
    }
    CHECK(labelled.size() == 21);

    // 24 services of 48 kbit/s and 32 of 32 kbit/s (3-A) fill their capacity units, and the FIC carries their service
    // information with every label in time.
    for (const Ensemble& full : {loaded(24, 48), loaded(32, 32)}) {
        CHECK(validate(full).empty());
        CHECK(carousel.configure(full).empty());
        CHECK(carousel.configuration_periods() == 2);
        labelled.clear();
        for (unsigned cif = 0; cif < 4 * kLabelPeriods; ++cif) {
            CHECK(carousel.next(fic));
            for (std::size_t i = 0; i < kFibsPerCif; ++i) {
                CHECK(read_fib(fic.data() + i * kFibBytes, figs));
                for (const Fig& f : figs) {
                    if (f.type == 1) {
                        labelled.insert((static_cast<unsigned>(f.data[1]) << 8) | f.data[2]);
                    }
                }
            }
        }
        CHECK(labelled.size() == full.services.size() + 1);
    }
    CHECK(!validate(loaded(32, 40)).empty());  // more than 864 capacity units

    // A small multiplex keeps the whole configuration in every period.
    CHECK(carousel.configure(e).empty() && carousel.configuration_periods() == 1);

    // Refusals, and a refused ensemble leaves the carousel as it was.
    Ensemble bad = e;
    bad.eid = 0;
    CHECK(!carousel.configure(bad).empty());
    CHECK(carousel.next(fic));
    CHECK(carousel.configure(many(48)) == "the labels do not fit in the FIC at one repetition per second");
    CHECK(carousel.configure(many(63)) == "the multiplex configuration does not fit in 96 ms of FIC");
    bad = e;
    bad.label = "Cash {";
    CHECK(!validate(bad).empty());
    bad = e;
    bad.services[0].components[0].subchannel_id = 9;
    CHECK(!validate(bad).empty());
    bad = e;
    bad.sub_channels[1].id = 1;
    CHECK(!validate(bad).empty());
    bad = e;
    bad.sub_channels[0] = {1, 1728, 1};
    CHECK(!validate(bad).empty());
    bad = e;
    bad.services[1].sid = bad.services[0].sid;
    CHECK(!validate(bad).empty());

    // The FIC of one CIF is what a DETI item of mode I carries.
    CHECK(carousel.configure(e).empty() && carousel.next(fic));
    namespace edi = synwave::mux::edi;
    Bytes deti = {0x40, 0x00, 0xFF, 0x40, 0x00, 0x00};
    deti.insert(deti.end(), fic.begin(), fic.end());
    Bytes payload = edi::synth::protocol_tag();
    const Bytes item = edi::synth::make_tag("deti", deti);
    payload.insert(payload.end(), item.begin(), item.end());
    const edi::ReadResult read = edi::read_frame(edi::EdiConfig(), edi::synth::make_af(0, edi::synth::kArCrcMajor1Minor0, 'T', payload));
    CHECK(read.ok() && read.frame.fic == Bytes(fic.begin(), fic.end()));
    return 0;
}
