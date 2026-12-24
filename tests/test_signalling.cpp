// =============================================================================
// SYNWAVE - tests/test_signalling.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Packet mode signalling, service following, extended labels, announcement rates and repetition rates. The expected bytes
// are written from the tables of ETSI EN 300 401, TS 101 756 and TS 103 176, not taken from the multiplexer.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "synwave/multiplex_config.hpp"

#include "check.hpp"

using namespace synwave::mux;
using fic::Bytes;

namespace {

const char* kConfig = R"(
[ensemble]
id = 4FFF
label = SYNWAVE Lab
short_label = SYNWAVE
ecc = E2
alarm = on
[subchannel 1]
bitrate_kbps = 64
[subchannel 2]
bitrate_kbps = 32
[subchannel 7]
bitrate_kbps = 16
fec_scheme = 1
[service 4001]
label = Señal Uno
short_label = Uno
extended_label = Радио Один
component = 1 dab+
component = 2 dab+
component = 7 packet
language = 0A
[component 4001 1]
label = Second
language = 09
[component 4001 2]
packet_address = 5
user_application = spi
[service E1C00099]
label = Data service
component = 7 packet
[component E1C00099 0]
packet_address = 6
[linkage 1]
service = 4001
kind = hard
fm = C201, C202
[linkage 2]
service = 4001
kind = soft
dab = E1:4003
fm = C3FF
[frequency dab F001]
khz = 225648, 227360
[frequency fm C201]
khz = 95300
[frequency drm E1C238]
khz = 6095
[other_service 4009]
ensembles = F001
[change 4001 1]
change = removed
date = 2026-12-31
time = 23:59:30
)";

struct Seen {
    std::vector<unsigned> at;  // the CIFs
};

// Every FIG of `cifs` CIFs, with the CIFs it went out in.
bool collect(fic::Carousel& carousel, unsigned cifs, std::map<Bytes, Seen>& found) {
    for (unsigned n = 0; n < cifs; ++n) {
        fic::CifFic cif{};
        if (!carousel.next(cif)) {
            return false;
        }
        for (std::size_t f = 0; f < fic::kFibsPerCif; ++f) {
            std::vector<fic::Fig> figs;
            if (!fic::read_fib(cif.data() + f * fic::kFibBytes, figs)) {
                return false;
            }
            for (const fic::Fig& fig : figs) {
                Bytes key = {static_cast<std::uint8_t>(fig.type)};
                key.insert(key.end(), fig.data.begin(), fig.data.end());
                found[key].at.push_back(n);
            }
        }
    }
    return true;
}

// A FIG of type `type` with exactly this data field was sent.
bool sent(const std::map<Bytes, Seen>& found, unsigned type, Bytes data) {
    data.insert(data.begin(), static_cast<std::uint8_t>(type));
    if (found.count(data) != 0) {
        return true;
    }
    std::printf("missing FIG %u:", type);
    for (std::size_t i = 1; i < data.size(); ++i) {
        std::printf(" %02X", data[i]);
    }
    std::printf("\n");
    return false;
}

Bytes label_data(Bytes head, const std::string& text, unsigned flags) {
    for (std::size_t i = 0; i < 16; ++i) {
        head.push_back(static_cast<std::uint8_t>(i < text.size() ? text[i] : 0));
    }
    head.push_back(static_cast<std::uint8_t>(flags >> 8));
    head.push_back(static_cast<std::uint8_t>(flags & 0xFF));
    return head;
}

int test_bytes() {
    fic::Ensemble e;
    const std::string problem = dab::parse_multiplex_config(kConfig, e);
    if (!problem.empty()) {
        std::printf("%s\n", problem.c_str());
    }
    CHECK(problem.empty());
    CHECK(e.services[0].components[2].scid == 0 && e.services[1].components[0].scid == 1);
    fic::Carousel carousel;
    CHECK(carousel.configure(e).empty());
    std::map<Bytes, Seen> found;
    CHECK(collect(carousel, 500, found));

    // Packet mode: FIG 0/2 for both kinds of service, FIG 0/3, FIG 0/14.
    CHECK(sent(found, 0, {0x02, 0x40, 0x01, 0x03, 0x3F, 0x06, 0x3F, 0x08, 0xC0, 0x00}));
    CHECK(sent(found, 0, {0x22, 0xE1, 0xC0, 0x00, 0x99, 0x01, 0xC0, 0x06}));
    CHECK(sent(found, 0, {0x03, 0x00, 0x00, 0x3C, 0x1C, 0x05, 0x00, 0x10, 0x3C, 0x1C, 0x06}));
    CHECK(sent(found, 0, {0x0E, 0x1D}));
    // FIG 0/8 for the secondary audio and packet components and for the data service; FIG 0/13; FIG 0/5.
    CHECK(sent(found, 0, {0x08, 0x40, 0x01, 0x01, 0x02}));
    CHECK(sent(found, 0, {0x08, 0x40, 0x01, 0x02, 0x80, 0x00}));
    CHECK(sent(found, 0, {0x28, 0xE1, 0xC0, 0x00, 0x99, 0x00, 0x80, 0x01}));
    CHECK(sent(found, 0, {0x0D, 0x40, 0x01, 0x21, 0x00, 0xE0}));
    CHECK(sent(found, 0, {0x05, 0x01, 0x0A}));
    CHECK(sent(found, 0, {0x05, 0x02, 0x09}));
    // Alarm announcements bring the configuration information with them.
    CHECK(sent(found, 0, {0x07, 0x08, 0x00}));

    // Service linking: a national hard set, and an international soft set whose RDS list continues the database entry.
    CHECK(sent(found, 0, {0x06, 0xE0, 0x01, 0x23, 0x40, 0x01, 0xC2, 0x01, 0xC2, 0x02}));
    CHECK(sent(found, 0, {0x06, 0xD0, 0x02, 0x02, 0xE2, 0x40, 0x01, 0xE1, 0x40, 0x03}));
    CHECK(sent(found, 0, {0x86, 0xD0, 0x02, 0x21, 0xE2, 0xC3, 0xFF}));
    // Frequency information: another DAB ensemble (OE), the FM frequency of the linked service, a DRM service.
    CHECK(sent(found, 0, {0x55, 0x00, 0x09, 0xF0, 0x01, 0x06, 0x10, 0x37, 0x17, 0x10, 0x37, 0x82}));
    CHECK(sent(found, 0, {0x15, 0x00, 0x04, 0xC2, 0x01, 0x81, 0x4E}));
    CHECK(sent(found, 0, {0x55, 0x00, 0x06, 0xC2, 0x38, 0x63, 0xE1, 0x17, 0xCF}));
    // Other ensemble services and the announced change of a component.
    CHECK(sent(found, 0, {0x58, 0x40, 0x09, 0x01, 0xF0, 0x01}));
    CHECK(sent(found, 0, {0x14, 0x40, 0x01, 0x19, 0x3F, 0xED, 0xFB, 0x78}));

    // Labels: EBU Latin (the n with tilde is 0x9A), the data service in FIG 1/5 and the component in FIG 1/4.
    CHECK(sent(found, 1, label_data({0x01, 0x40, 0x01}, "Se\x9A"
                                                        "al Uno",
                                    0x0380)));
    CHECK(sent(found, 1, label_data({0x05, 0xE1, 0xC0, 0x00, 0x99}, "Data service", 0)));
    CHECK(sent(found, 1, label_data({0x04, 0x01, 0x40, 0x01}, "Second", 0)));
    // FIG 2/1 of 19 bytes of UTF-8 in two segments, with the Rfu bit and the text control field.
    const std::string radio = "Радио Один";
    Bytes first = {0x09, 0x40, 0x01, 0x10};
    first.insert(first.end(), radio.begin(), radio.begin() + 16);
    Bytes second = {0x19, 0x40, 0x01};
    second.insert(second.end(), radio.begin() + 16, radio.end());
    CHECK(sent(found, 2, first));
    CHECK(sent(found, 2, second));
    return 0;
}

// A DRM only set: the key service keeps its country code, the DRM identifier its most significant byte.
int test_drm_linkage() {
    fic::Ensemble e;
    e.eid = 1;
    e.ecc = 0xE2;
    fic::Linkage l;
    l.lsn = 3;
    l.key = 0x4001;
    l.drm = {{0xE1C238, 0}};
    CHECK((fic::fig_0_6(e, l) == std::vector<Bytes>{{0x0A, 0x06, 0xF0, 0x03, 0x62, 0xE2, 0x40, 0x01, 0xE1, 0xC2, 0x38}}));
    return 0;
}

int test_extended_forms() {
    charset::Extended out;
    CHECK(charset::encode_extended("ラジオ日本", out) && out.utf16 && out.bytes.size() == 10 && out.control == 0);
    CHECK(out.bytes[0] == 0x30 && out.bytes[1] == 0xE9);
    CHECK(charset::encode_extended("راديو", out) && !(out.control & 0x8U) && (out.control & 0x4U) && (out.control & 0x2U));
    CHECK(charset::encode_extended("Radio שלום", out) && (out.control & 0x8U) && !(out.control & 0x4U));
    CHECK(charset::encode_extended("Cafe\xCC\x81", out) && (out.control & 0x1U));
    CHECK(!charset::encode_extended("", out) && !charset::encode_extended("12345678901234567", out));
    CHECK(!charset::encode_extended("\xC0\xAF", out) && !charset::encode_extended("a\tb", out));
    CHECK(charset::encode_extended("\xF0\x9F\x93\xBB FM", out) && !out.utf16);
    std::vector<std::uint8_t> ebu;
    CHECK(charset::to_ebu("ñ$ł", ebu) && ebu == (std::vector<std::uint8_t>{0x9A, 0xAB, 0x24}));
    CHECK(!charset::to_ebu("Ω", ebu));

    // The older form keeps the character flag field and the short label.
    fic::Ensemble e;
    CHECK(dab::parse_multiplex_config("[ensemble]\nid = 1\nlabel = Mux\nextended_label = Múx\nextended_short_label = Mú\n"
                                      "extended_label_form = character-flags\n[subchannel 1]\nbitrate_kbps = 64\n"
                                      "[service 4001]\nlabel = A\ncomponent = 1 dab+\n",
                                      e)
              .empty());
    fic::Carousel carousel;
    CHECK(carousel.configure(e).empty());
    std::map<Bytes, Seen> found;
    CHECK(collect(carousel, 40, found));
    CHECK(sent(found, 2, {0x00, 0x00, 0x01, 0x00, 0xC0, 0x00, 'M', 0xC3, 0xBA, 'x'}));
    return 0;
}

// The CIFs in which FIG 0/19 went out.
std::vector<unsigned> announcements(fic::Carousel& carousel, unsigned cifs, unsigned flags) {
    std::map<Bytes, Seen> found;
    std::vector<unsigned> out;
    if (collect(carousel, cifs, found)) {
        for (const auto& entry : found) {
            if (entry.first.size() >= 6 && entry.first[0] == 0 && entry.first[1] == 0x13 &&
                entry.first[4] == (flags & 0xFF)) {
                out = entry.second.at;
            }
        }
    }
    return out;
}

int test_announcement_rates() {
    fic::Ensemble e;
    CHECK(dab::parse_multiplex_config("[ensemble]\nid = 1\nlabel = Mux\n[subchannel 1]\nbitrate_kbps = 64\n"
                                      "[service 4001]\nlabel = A\ncomponent = 1 dab+\nprogramme_type = 10\n",
                                      e)
              .empty());
    fic::Carousel carousel;
    CHECK(carousel.configure(e).empty());
    carousel.set_switching({{1, 0x02, 1}});
    // 52 periods of 4 CIFs in every one, then one period in ten; the same list given again does not start a new burst.
    std::vector<unsigned> at = announcements(carousel, 208, 0x02);
    CHECK(at.size() == 52);
    carousel.set_switching({{1, 0x02, 1}});
    at = announcements(carousel, 400, 0x02);
    CHECK(at.size() == 10);
    carousel.set_switching({});
    CHECK(announcements(carousel, 400, 0x00).size() == 20);

    // A programme type that follows what is on has the dynamic flag, and goes back to the configured one.
    std::map<Bytes, Seen> found;
    carousel.set_programme_types({{0x4001, 4}});
    CHECK(collect(carousel, 40, found));
    CHECK(sent(found, 0, {0x11, 0x40, 0x01, 0x80, 0x04}));
    found.clear();
    carousel.set_programme_types({});
    CHECK(collect(carousel, 40, found));
    CHECK(sent(found, 0, {0x11, 0x40, 0x01, 0x00, 0x0A}));
    return 0;
}

// Twenty DAB+ services, each with a slideshow, language, programme type, announcements, a linkage set and an FM frequency,
// and date and time: every FIG is repeated at its rate.
int test_repetition() {
    std::string config =
        "[ensemble]\nid = 4FFF\nlabel = SYNWAVE Lab\necc = E2\ndate_time = on\n";
    for (int i = 0; i < 20; ++i) {
        config += "[subchannel " + std::to_string(i) + "]\nbitrate_kbps = 32\n";
    }
    for (int i = 0; i < 20; ++i) {
        const std::string sid = std::to_string(4001 + i);
        config += "[service " + sid + "]\nlabel = Service " + std::to_string(i) + "\ncomponent = " + std::to_string(i) +
                  " dab+\nlanguage = 09\nprogramme_type = 10\nannouncements = traffic,news\nclusters = 1\nslideshow = on\n";
        config += "[linkage " + std::to_string(100 + i) + "]\nservice = " + sid + "\nfm = " + sid + "\n";
        config += "[frequency fm " + sid + "]\nkhz = 98100, 101200\n";
    }
    fic::Ensemble e;
    const std::string problem = dab::parse_multiplex_config(config, e);
    if (!problem.empty()) {
        std::printf("%s\n", problem.c_str());
    }
    CHECK(problem.empty());
    fic::Carousel carousel;
    CHECK(carousel.configure(e).empty());
    std::map<Bytes, Seen> found;
    constexpr unsigned kCifs = 2000;
    CHECK(collect(carousel, kCifs, found));
    unsigned worst_label = 0;
    unsigned worst_database = 0;
    std::size_t labels = 0;
    for (const auto& entry : found) {
        if (entry.first[0] == 0 && (entry.first[1] & 0x1F) == 0) {
            continue;  // FIG 0/0 changes with the CIF count
        }
        const std::vector<unsigned>& at = entry.second.at;
        unsigned gap = std::max(at.front(), kCifs - at.back());
        for (std::size_t i = 1; i < at.size(); ++i) {
            gap = std::max(gap, at[i] - at[i - 1]);
        }
        const unsigned extension = entry.first[1] & 0x1F;
        unsigned& worst = entry.first[0] == 0 && (extension == 6 || extension == 21) ? worst_database : worst_label;
        worst = std::max(worst, gap);
        labels += entry.first[0] == 1 ? 1 : 0;
    }
    std::printf("worst gap: labels and service information %u ms, databases %u ms\n", worst_label * 24, worst_database * 24);
    CHECK(labels == 21);
    CHECK(worst_label * 24 <= 1100);  // a FIG may move from the first to the last CIF of its period
    CHECK(worst_database * 24 <= 10100);
    return 0;
}

int test_refusals() {
    const std::string base = "[ensemble]\nid = 1\nlabel = Mux\necc = E2\n[subchannel 1]\nbitrate_kbps = 64\n"
                             "[subchannel 7]\nbitrate_kbps = 16\n[service 4001]\nlabel = A\ncomponent = 1 dab+\n";
    fic::Ensemble e;
    CHECK(dab::parse_multiplex_config(base, e).empty());
    for (const char* bad : {
             "announcements = alarm\nclusters = 1\n",
             "announcements = news\nclusters = 1,2,3,4,5,6,7,8\n",
             "extended_short_label = x\n",
             "extended_label = B\nextended_short_label = B\n",
             "component = 7 packet\n[component 4001 1]\npacket_address = 0\n",
             "component = 1 packet\n",
             "[component 4001 0]\nlabel = B\n",
             "[component 4001 1]\nlabel = B\n",
             "[service 00012345]\nlabel = D\ncomponent = 1 dab+\n",
             "[linkage 1]\nservice = 4002\n",
             "[linkage 1]\nservice = 4001\n[linkage 2]\nservice = 4001\n",
             "[frequency dab F001]\nkhz = 225649\n",
             "[frequency fm C201]\nkhz = 87500\n",
             "[other_service 4001]\nensembles = 1\n",
             "[change 4001 16]\n",
             "[change 4001 0]\ndate = 2026-02-29\n",
             "[subchannel 3]\nbitrate_kbps = 8\nfec_scheme = 1\n",
         }) {
        fic::Ensemble kept = e;
        const std::string problem = dab::parse_multiplex_config(base + bad, kept);
        if (problem.empty()) {
            std::printf("accepted: %s", bad);
        }
        CHECK(!problem.empty());
        CHECK(kept.services.size() == 1);
    }
    std::vector<fic::Switching> on = {{255, 0x0001, 1}};
    CHECK(!fic::check_switching(e, on).empty());
    e.alarm = true;
    CHECK(fic::check_switching(e, on).empty());
    return 0;
}

int test_example() {
    std::ifstream input(SYNWAVE_MUX_EXAMPLE_SIGNALLING, std::ios::binary);
    std::ostringstream text;
    text << input.rdbuf();
    fic::Ensemble e;
    const std::string problem = dab::parse_multiplex_config(text.str(), e);
    if (!problem.empty()) {
        std::printf("%s\n", problem.c_str());
    }
    CHECK(input && problem.empty());
    CHECK(e.linkages.size() == 2 && e.frequencies.size() == 2 && e.changes.size() == 1);
    return 0;
}

}  // namespace

int main() {
    int failed = test_bytes();
    failed += test_drm_linkage();
    failed += test_extended_forms();
    failed += test_announcement_rates();
    failed += test_repetition();
    failed += test_refusals();
    failed += test_example();
    return failed == 0 ? 0 : 1;
}
