// =============================================================================
// SYNWAVE - tests/test_mpx_inputs.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Inputs that the other tests leave out: samples that are not numbers, control characters in numeric settings, and RDS settings
// that did not go through validation. Fixed inputs on a host; nothing is measured on a transmitter.
#include "synwave/edi.hpp"
#include "synwave/mpx.hpp"
#include "synwave/mpx_config.hpp"
#include "synwave/rds.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "check.hpp"

namespace {

using synwave::mux::MpxConfig;
using synwave::mux::MpxEncoder;
using synwave::mux::parse_mpx_config;
namespace rds = synwave::mux::rds;

MpxConfig rds_config() {
    MpxConfig config;
    config.rds_enabled = true;
    config.rds_pi = 0x2C01;
    config.rds_ps = "SYNWAVE";
    config.rds_radiotext = "Hello";
    return config;
}

}  // namespace

int main() {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();

    // --- Samples that are not numbers: silence, never a non-finite composite ---
    {
        const MpxConfig config = rds_config();
        MpxEncoder bad(config);
        MpxEncoder silent_left(config);
        MpxEncoder silent_both(config);
        MpxEncoder clipped(config);
        MpxEncoder limit(config);
        for (int n = 0; n < 2000; ++n) {
            const double right = 0.3 * std::sin(0.01 * n);
            const double y = bad.process(nan, right);
            CHECK(std::isfinite(y));
            CHECK(y == silent_left.process(0.0, right));
            const double both = silent_both.process(-nan, nan);
            CHECK(std::isfinite(both));
        }
        for (int n = 0; n < 500; ++n) {
            // Infinity is plain overload: it is limited to full scale like any other large value.
            CHECK(clipped.process(inf, -inf) == limit.process(1.0, -1.0));
        }
    }
    {
        // A bad sample in the middle does not disturb the samples around it, or the RDS bit timing.
        const MpxConfig config = rds_config();
        MpxEncoder with_gap(config);
        MpxEncoder reference(config);
        for (int n = 0; n < 4000; ++n) {
            const bool gap = (n % 97) == 5;
            const double a = 0.4 * std::sin(0.02 * n);
            const double got = with_gap.process(gap ? nan : a, a);
            const double want = reference.process(gap ? 0.0 : a, a);
            CHECK(got == want);
            CHECK(std::abs(got) <= 1.0);
        }
    }

    // --- Control characters in numeric settings ---
    {
        MpxConfig config;
        const MpxConfig kept = config;
        // Vertical tab and form feed are skipped by the C number readers and are not trimmed by the settings reader.
        for (const char* bad : {"sample_rate_hz = \v192000", "sample_rate_hz = \f192000", "audio_level = \v0.5", "audio_level = 0.5\v",
                                "audio_level = 0.\x01" "5", "pilot_level = \x7F" "0.09", "rds_pi = \v2C01", "rds_pi = \f-1",
                                "rds_pi = \v-4294967295", "rds_pi = 2C\x01" "01", "rds_pty = \v5", "rds_pty = 5\x1F"}) {
            const std::string text = std::string(bad) + "\n";
            const std::string answer = parse_mpx_config(text, config);
            CHECK(!answer.empty());
            CHECK(answer.rfind("line 1: bad value for ", 0) == 0);
            CHECK(config.sample_rate_hz == kept.sample_rate_hz && config.rds_pi == kept.rds_pi);  // untouched on error
        }
        // The edges that are still trimmed keep working.
        CHECK(parse_mpx_config("audio_level =\t0.5\t\r\nrds_pi =  2c01 \r\n", config).empty());
        CHECK(config.audio_level == 0.5 && config.rds_pi == 0x2C01);

        synwave::mux::edi::EdiConfig edi;
        const synwave::mux::edi::EdiConfig edi_kept = edi;
        for (const char* bad : {"max_tags = \v-4294967295", "max_tags = \v5", "max_payload_bytes = \f1000", "fic_bytes = 9\x02" "6",
                                "edi_major = \v-1", "edi_max_minor = 0\v", "max_sub_channels = \v-4294967295"}) {
            const std::string answer = synwave::mux::edi::parse_edi_config(std::string(bad) + "\n", edi);
            CHECK(answer.rfind("line 1: bad value for ", 0) == 0);
            CHECK(edi.max_tags == edi_kept.max_tags && edi.fic_bytes == edi_kept.fic_bytes);
        }
    }

    // --- RDS settings that did not go through validation ---
    {
        // Long radio text: only 16 segments of 4 characters exist, and the segment number has 4 bits.
        MpxConfig config = rds_config();
        config.rds_radiotext = std::string(100, 'A');
        rds::GroupScheduler scheduler(config);
        std::size_t text_groups = 0;
        bool seen[16] = {};
        for (int n = 0; n < 200; ++n) {
            const rds::Group group = scheduler.next();
            if ((group[1] >> 12) != 2) {
                continue;
            }
            ++text_groups;
            CHECK((group[1] & 0x0FE0U) == (static_cast<unsigned>(config.rds_pty) << 5));  // nothing leaked into the other fields
            CHECK((group[1] & 0x0010U) == 0);                                              // the A/B flag stays on
            seen[group[1] & 0xFU] = true;
        }
        CHECK(text_groups == 100);
        for (const bool one : seen) {
            CHECK(one);
        }
    }
    {
        // Program type outside 0..31 is limited to the 5 bits it has; it never reaches the group type or the traffic flag.
        for (const int pty : {-1000, -1, 0, 31, 32, 63, 1000, std::numeric_limits<int>::max(), std::numeric_limits<int>::min()}) {
            MpxConfig config = rds_config();
            config.rds_pty = pty;
            config.rds_tp = false;
            rds::GroupScheduler scheduler(config);
            const unsigned expect = pty < 0 ? 0U : (pty > 31 ? 31U : static_cast<unsigned>(pty));
            for (int n = 0; n < 8; ++n) {
                const rds::Group group = scheduler.next();
                const unsigned type = group[1] >> 12;
                CHECK(type == 0 || type == 2);
                CHECK(((group[1] >> 5) & 0x1FU) == expect);
                CHECK((group[1] & 0x0400U) == 0);  // traffic program flag untouched
            }
        }
        // A name longer than 8 characters is cut, a shorter one padded.
        MpxConfig config = rds_config();
        config.rds_ps = "ABCDEFGHIJKL";
        rds::GroupScheduler scheduler(config);
        std::string name;
        for (int n = 0; n < 8; ++n) {
            const rds::Group group = scheduler.next();
            if ((group[1] >> 12) == 0) {
                name.push_back(static_cast<char>(group[3] >> 8));
                name.push_back(static_cast<char>(group[3] & 0xFF));
            }
        }
        CHECK(name == "ABCDEFGH");
    }
    return 0;
}
