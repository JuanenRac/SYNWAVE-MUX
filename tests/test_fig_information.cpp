// =============================================================================
// SYNWAVE - tests/test_fig_information.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include <map>
#include <string>
#include <vector>

#include "synwave/dab_time.hpp"
#include "synwave/multiplex_config.hpp"

#include "check.hpp"

using namespace synwave::mux;

namespace {

const char* kConfig =
    "[ensemble]\nid = 4FFF\nlabel = SYNWAVE Lab\nshort_label = SYNWAVE\necc = E2\nlto_half_hours = -3\ndate_time = on\n"
    "reconfiguration_count = 7\n[subchannel 1]\nbitrate_kbps = 64\n[service 4001]\nlabel = Radio One\nshort_label = One\n"
    "component = 1 dab+\nlanguage = 0A\nprogramme_type = 10\nannouncements = traffic,news\nclusters = 1, 2\nslideshow = on\n";

// Runs `periods` of 96 ms and collects the FIGs of type 0 by extension.
bool run(fic::Carousel& carousel, std::size_t periods, std::map<unsigned, std::vector<fic::Bytes>>& found) {
    for (std::size_t i = 0; i < periods * 4; ++i) {
        fic::CifFic cif{};
        if (!carousel.next(cif)) {
            return false;
        }
        for (std::size_t f = 0; f < 3; ++f) {
            std::vector<fic::Fig> figs;
            if (!fic::read_fib(cif.data() + f * 32, figs)) {
                return false;
            }
            for (const fic::Fig& fig : figs) {
                if (fig.type == 0) {
                    found[fig.data[0] & 0x1FU].push_back(fig.data);
                }
            }
        }
    }
    return true;
}

}  // namespace

int main() {
    fic::Ensemble e;
    CHECK(dab::parse_multiplex_config(kConfig, e).empty());
    fic::Carousel carousel;
    CHECK(carousel.configure(e).empty());
    carousel.set_time(dab::date_time(1700000000123));  // 2023-11-14T22:13:20.123Z
    std::map<unsigned, std::vector<fic::Bytes>> found;
    CHECK(run(carousel, 10, found));  // one second, about
    for (const unsigned extension : {0U, 1U, 2U, 5U, 7U, 8U, 9U, 10U, 13U, 17U, 18U}) {
        CHECK(!found[extension].empty());
    }
    CHECK(found[19].empty());
    CHECK((found[5][0] == fic::Bytes{0x05, 0x01, 0x0A}));
    CHECK((found[7][0] == fic::Bytes{0x07, 0x04, 0x07}));
    CHECK((found[8][0] == fic::Bytes{0x08, 0x40, 0x01, 0x00, 0x01}));
    CHECK((found[9][0] == fic::Bytes{0x09, 0x23, 0xE2, 0x01}));
    CHECK((found[13][0] == fic::Bytes{0x0D, 0x40, 0x01, 0x01, 0x00, 0x42, 0x0C, 0x3C}));
    CHECK((found[17][0] == fic::Bytes{0x11, 0x40, 0x01, 0x00, 0x0A}));
    CHECK((found[18][0] == fic::Bytes{0x12, 0x40, 0x01, 0x00, 0x12, 0x02, 0x01, 0x02}));
    // MJD 60262, 22:13, 20 s and 123 ms
    const std::uint32_t word = (60262U << 14) | (1U << 11) | (22U << 6) | 13U;
    CHECK((found[10][0] == fic::Bytes{0x0A, static_cast<std::uint8_t>(word >> 24), static_cast<std::uint8_t>(word >> 16),
                                      static_cast<std::uint8_t>(word >> 8), static_cast<std::uint8_t>(word), 0x50, 0x7B}));

    // An announcement is sent in every period while it is on, then as ended for a while, then no more.
    carousel.set_switching({{1, 0x12, 1}});
    found.clear();
    CHECK(run(carousel, 5, found));
    CHECK(found[19].size() == 5);
    CHECK((found[19][0] == fic::Bytes{0x13, 0x01, 0x00, 0x12, 0x81}));
    carousel.set_switching({});
    found.clear();
    CHECK(run(carousel, 40, found));
    CHECK(found[19].size() == 20);
    CHECK((found[19][0] == fic::Bytes{0x13, 0x01, 0x00, 0x00, 0x81}));

    // Every label still goes out at least once a second with all the service information.
    found.clear();
    for (std::size_t i = 0; i < 40; ++i) {
        fic::CifFic cif{};
        CHECK(carousel.next(cif));
        for (std::size_t f = 0; f < 3; ++f) {
            std::vector<fic::Fig> figs;
            CHECK(fic::read_fib(cif.data() + f * 32, figs));
            for (const fic::Fig& fig : figs) {
                if (fig.type == 1) {
                    found[fig.data[0] & 0x07U].push_back(fig.data);
                }
            }
        }
    }
    CHECK(!found[0].empty() && !found[1].empty());

    // Refused settings.
    fic::Ensemble kept = e;
    CHECK(!dab::parse_multiplex_config(std::string(kConfig) + "[service 4002]\nlabel = B\ncomponent = 1\nclusters = 1\n", kept).empty());
    CHECK(!dab::parse_multiplex_config(std::string(kConfig) + "announcements = nothing\n", kept).empty());
    CHECK(!dab::parse_multiplex_config("[ensemble]\nid = 1\nlabel = A\nlto_half_hours = 25\n", kept).empty());
    return 0;
}
