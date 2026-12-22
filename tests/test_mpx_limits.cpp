// =============================================================================
// SYNWAVE - tests/test_mpx_limits.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Boundary and failure cases of the FM composite model, the RDS generator and reader, the settings text and the band table that
// the main tests do not cover. Everything runs on synthetic signals and fixed inputs on a host; nothing is measured on a
// transmitter.
#include "synwave/band.hpp"
#include "synwave/mpx.hpp"
#include "synwave/mpx_config.hpp"
#include "synwave/rds.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "check.hpp"

namespace {

using synwave::mux::Band;
using synwave::mux::MpxConfig;
using synwave::mux::MpxEncoder;
using synwave::mux::band_of;
using synwave::mux::parse_mpx_config;
using synwave::mux::validate;
namespace rds = synwave::mux::rds;

MpxConfig rds_config() {
    MpxConfig config;
    config.rds_enabled = true;
    config.rds_pi = 0x2C01;
    config.rds_ps = "SYNWAVE";
    config.rds_radiotext = "Hello";
    return config;
}

// The text carried by the 2A groups of `count` groups taken from a scheduler: the segments in the order they arrive.
std::string radio_text_segments(const MpxConfig& config, std::size_t count, std::size_t& first_segment_seen) {
    rds::GroupScheduler scheduler(config);
    std::string text;
    bool first = true;
    for (std::size_t n = 0; n < count; ++n) {
        const rds::Group group = scheduler.next();
        if ((group[1] >> 12) != 2) {
            continue;
        }
        if (first) {
            first_segment_seen = group[1] & 0xFU;
            first = false;
        }
        text.push_back(static_cast<char>(group[2] >> 8));
        text.push_back(static_cast<char>(group[2] & 0xFF));
        text.push_back(static_cast<char>(group[3] >> 8));
        text.push_back(static_cast<char>(group[3] & 0xFF));
    }
    return text;
}

}  // namespace

int main() {
    const double not_a_number = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();

    // ---- Band table ------------------------------------------------------------------------------------------------------
    static_assert(band_of(100.0) == Band::Fm, "FM band");
    static_assert(band_of(200.0) == Band::Dab, "DAB band");
    CHECK(band_of(86.999) == Band::Outside);
    CHECK(band_of(87.0) == Band::Fm);
    CHECK(band_of(108.0) == Band::Fm);
    CHECK(band_of(108.001) == Band::Outside);
    CHECK(band_of(150.0) == Band::Outside);
    CHECK(band_of(173.999) == Band::Outside);
    CHECK(band_of(174.0) == Band::Dab);
    CHECK(band_of(230.0) == Band::Dab);
    CHECK(band_of(230.001) == Band::Outside);
    CHECK(band_of(0.0) == Band::Outside);
    CHECK(band_of(-100.0) == Band::Outside);
    CHECK(band_of(1.0e9) == Band::Outside);
    CHECK(band_of(not_a_number) == Band::Outside);
    CHECK(band_of(infinity) == Band::Outside);
    CHECK(band_of(-infinity) == Band::Outside);

    // ---- Validation of a configuration built in code: exact limits and wording -------------------------------------------
    {
        MpxConfig c;
        c.sample_rate_hz = 152000.0;
        CHECK(validate(c).empty());
        c.sample_rate_hz = 151999.9;
        CHECK(validate(c) == "sample_rate_hz must be between 152000 and 1000000");
        c.sample_rate_hz = 1000000.0;
        CHECK(validate(c).empty());
        c.sample_rate_hz = 1000000.1;
        CHECK(validate(c) == "sample_rate_hz must be between 152000 and 1000000");
        for (const double bad : {not_a_number, infinity, -infinity, 0.0, -192000.0}) {
            c.sample_rate_hz = bad;
            CHECK(validate(c) == "sample_rate_hz must be between 152000 and 1000000");
        }

        c = MpxConfig();
        c.max_deviation_hz = 75000.0;
        CHECK(validate(c).empty());
        c.max_deviation_hz = 0.001;
        CHECK(validate(c).empty());
        for (const double bad : {75000.1, 0.0, -1.0, not_a_number, infinity}) {
            c.max_deviation_hz = bad;
            CHECK(validate(c) == "max_deviation_hz must be above 0 and at most 75000");
        }

        // Audio level: above 0 and at most 1; at 1 only the mono composite without extras fits.
        c = MpxConfig();
        c.stereo = false;
        c.audio_level = 1.0;
        CHECK(validate(c).empty());
        for (const double bad : {0.0, -0.1, 1.0001, not_a_number}) {
            c.audio_level = bad;
            CHECK(validate(c) == "audio_level must be above 0 and at most 1");
        }
        c = MpxConfig();
        c.audio_level = 1.0;  // with the 9 % pilot the sum is over the full composite
        CHECK(validate(c) == "audio, pilot and RDS levels add up to more than the full composite");

        // Pilot: 8 % to 10 % with stereo, ignored without it.
        c = MpxConfig();
        c.pilot_level = 0.08;
        CHECK(validate(c).empty());
        c.pilot_level = 0.10;
        CHECK(validate(c).empty());
        for (const double bad : {0.0799, 0.1001, 0.0, not_a_number}) {
            c.pilot_level = bad;
            CHECK(validate(c) == "pilot_level must be between 0.08 and 0.10 when stereo is on");
        }
        c.stereo = false;
        CHECK(validate(c).empty());  // the pilot level does not matter in mono, even when it is not a number

        // RDS: level 0 to 10 %, an identification, and the sum of all levels.
        c = rds_config();
        c.audio_level = 0.8;
        c.pilot_level = 0.1;
        c.rds_level = 0.1;  // exactly the full composite
        CHECK(validate(c).empty());
        c.rds_level = 0.1001;
        CHECK(validate(c) == "rds_level must be above 0 and at most 0.10 when rds_enabled is on");
        c.rds_level = 0.0;
        CHECK(validate(c) == "rds_level must be above 0 and at most 0.10 when rds_enabled is on");
        c.rds_level = not_a_number;
        CHECK(validate(c) == "rds_level must be above 0 and at most 0.10 when rds_enabled is on");
        c.rds_level = 0.1;
        c.audio_level = 0.81;  // a hundredth over
        CHECK(validate(c) == "audio, pilot and RDS levels add up to more than the full composite");
        c.audio_level = 0.8;
        c.rds_pi = 0;
        CHECK(validate(c) == "rds_pi must not be 0 when rds_enabled is on");
        c.rds_enabled = false;  // with RDS off, its level, its identification and its share of the sum do not count
        c.rds_level = 5.0;
        CHECK(validate(c).empty());

        // Text and type.
        c = MpxConfig();
        c.rds_ps = "ABCDEFGH";
        c.rds_radiotext = std::string(64, 'x');
        c.rds_pty = 31;
        CHECK(validate(c).empty());
        c.rds_ps = "ABCDEFGHI";
        CHECK(validate(c) == "rds_ps must be at most 8 printable ASCII characters");
        c.rds_ps = std::string("A") + static_cast<char>(0x01);
        CHECK(validate(c) == "rds_ps must be at most 8 printable ASCII characters");
        c.rds_ps = std::string("A") + static_cast<char>(0x7F);
        CHECK(validate(c) == "rds_ps must be at most 8 printable ASCII characters");
        c.rds_ps = std::string("A") + static_cast<char>(0x80);
        CHECK(validate(c) == "rds_ps must be at most 8 printable ASCII characters");
        c.rds_ps = " ~";  // the first and the last printable characters
        CHECK(validate(c).empty());
        c.rds_radiotext = std::string(65, 'x');
        CHECK(validate(c) == "rds_radiotext must be at most 64 printable ASCII characters");
        c.rds_radiotext = "line\nbreak";
        CHECK(validate(c) == "rds_radiotext must be at most 64 printable ASCII characters");
        c.rds_radiotext.clear();
        c.rds_pty = 32;
        CHECK(validate(c) == "rds_pty must be between 0 and 31");
        c.rds_pty = -1;
        CHECK(validate(c) == "rds_pty must be between 0 and 31");

        // The order of the checks: the first problem found is the one reported.
        c = MpxConfig();
        c.sample_rate_hz = 1.0;
        c.max_deviation_hz = 0.0;
        c.audio_level = 0.0;
        CHECK(validate(c) == "sample_rate_hz must be between 152000 and 1000000");
        c.sample_rate_hz = 192000.0;
        CHECK(validate(c) == "max_deviation_hz must be above 0 and at most 75000");
        c.max_deviation_hz = 75000.0;
        CHECK(validate(c) == "audio_level must be above 0 and at most 1");
    }

    // ---- The settings text: numbers, words and lines ---------------------------------------------------------------------
    {
        MpxConfig config;
        const auto accepted = [&config](const std::string& text) { return parse_mpx_config(text, config).empty(); };

        CHECK(accepted("sample_rate_hz = 152000\n") && config.sample_rate_hz == 152000.0);
        CHECK(parse_mpx_config("sample_rate_hz = 151999.9\n", config) == "sample_rate_hz must be between 152000 and 1000000");
        CHECK(accepted("sample_rate_hz = 1e6\n") && config.sample_rate_hz == 1000000.0);
        CHECK(parse_mpx_config("sample_rate_hz = 1000000.1\n", config) == "sample_rate_hz must be between 152000 and 1000000");
        for (const char* bad : {"nan", "inf", "-inf", "1e999", "", "19 2000", "192000Hz", "0x10p4x"}) {
            CHECK(parse_mpx_config(std::string("sample_rate_hz = ") + bad + "\n", config) == "line 1: bad value for sample_rate_hz");
        }
        CHECK(accepted("max_deviation_hz = 75000\n"));
        CHECK(parse_mpx_config("max_deviation_hz = 75000.1\n", config) == "max_deviation_hz must be above 0 and at most 75000");
        CHECK(parse_mpx_config("max_deviation_hz = 0\n", config) == "max_deviation_hz must be above 0 and at most 75000");
        CHECK(parse_mpx_config("max_deviation_hz = -1\n", config) == "max_deviation_hz must be above 0 and at most 75000");

        CHECK(parse_mpx_config("audio_level = 1\n", config) == "audio, pilot and RDS levels add up to more than the full composite");
        CHECK(accepted("stereo = off\naudio_level = 1\n") && !config.stereo && config.audio_level == 1.0);
        CHECK(parse_mpx_config("audio_level = 0\n", config) == "audio_level must be above 0 and at most 1");
        CHECK(accepted("pilot_level = 0.08\n") && accepted("pilot_level = 0.1\n"));
        CHECK(parse_mpx_config("pilot_level = 0.0799\n", config) == "pilot_level must be between 0.08 and 0.10 when stereo is on");
        CHECK(parse_mpx_config("pilot_level = 0.1001\n", config) ==
              "pilot_level must be between 0.08 and 0.10 when stereo is on");
        CHECK(accepted("stereo = no\npilot_level = 0.5\n"));

        // RDS switched on needs an identification; its level is looked at only then.
        CHECK(parse_mpx_config("rds_enabled = on\n", config) == "rds_pi must not be 0 when rds_enabled is on");
        CHECK(accepted("rds_level = 5\n"));
        CHECK(parse_mpx_config("rds_enabled = on\nrds_pi = 1\nrds_level = 0.1001\n", config) ==
              "rds_level must be above 0 and at most 0.10 when rds_enabled is on");
        CHECK(accepted("rds_enabled = on\nrds_pi = 1\naudio_level = 0.8\npilot_level = 0.1\nrds_level = 0.1\n"));

        // The identification is hexadecimal, 16 bits, with or without the prefix.
        CHECK(accepted("rds_pi = FFFF\n") && config.rds_pi == 0xFFFF);
        CHECK(accepted("rds_pi = 0xffff\n") && config.rds_pi == 0xFFFF);
        CHECK(accepted("rds_pi = 0\n") && config.rds_pi == 0);
        for (const char* bad : {"10000", "-1", "g", "", "0x", "12 34", "1.5"}) {
            CHECK(parse_mpx_config(std::string("rds_pi = ") + bad + "\n", config) == "line 1: bad value for rds_pi");
        }

        // Program type: whole numbers from 0 to 31, in any notation that reads as one.
        CHECK(accepted("rds_pty = 31\n") && config.rds_pty == 31);
        CHECK(accepted("rds_pty = 5.0\n") && config.rds_pty == 5);
        CHECK(accepted("rds_pty = 1e1\n") && config.rds_pty == 10);
        for (const char* bad : {"32", "-1", "1.5", "nan", "inf", "", "ten"}) {
            CHECK(parse_mpx_config(std::string("rds_pty = ") + bad + "\n", config) == "line 1: bad value for rds_pty");
        }

        // Words for the switches: exact, lower case.
        for (const char* good : {"true", "1", "on", "yes"}) {
            CHECK(accepted(std::string("rds_tp = ") + good + "\n") && config.rds_tp);
        }
        for (const char* good : {"false", "0", "off", "no"}) {
            CHECK(accepted(std::string("rds_music = ") + good + "\n") && !config.rds_music);
        }
        for (const char* bad : {"TRUE", "Yes", "y", "2", "", "enabled"}) {
            CHECK(parse_mpx_config(std::string("rds_ta = ") + bad + "\n", config) == "line 1: bad value for rds_ta");
        }

        // Names: the limit is in the check, the text is kept as written between the blanks.
        CHECK(accepted("rds_ps = ABCDEFGH\n") && config.rds_ps == "ABCDEFGH");
        CHECK(parse_mpx_config("rds_ps = ABCDEFGHI\n", config) == "rds_ps must be at most 8 printable ASCII characters");
        CHECK(accepted("rds_ps =   AB  \n") && config.rds_ps == "AB");
        CHECK(accepted("rds_ps =\n") && config.rds_ps.empty());
        CHECK(accepted("rds_ps = A#B\n") && config.rds_ps == "A#B");
        CHECK(accepted("rds_radiotext = a=b\n") && config.rds_radiotext == "a=b");
        CHECK(accepted("rds_radiotext = " + std::string(64, 'x') + "\n"));
        CHECK(parse_mpx_config("rds_radiotext = " + std::string(65, 'x') + "\n", config) ==
              "rds_radiotext must be at most 64 printable ASCII characters");

        // Lines: Windows ends, numbering with comments and blanks, a repeated key, no newline at the end, unknown keys.
        CHECK(accepted("stereo = off\r\naudio_level = 0.5\r\n") && !config.stereo && config.audio_level == 0.5);
        CHECK(parse_mpx_config("# a\n\n   \nbogus\n", config) == "line 4: expected key = value");
        CHECK(parse_mpx_config("stereo = on\ncolour = red\n", config) == "line 2: unknown key colour");
        CHECK(parse_mpx_config("Stereo = on\n", config) == "line 1: unknown key Stereo");
        CHECK(accepted("audio_level = 0.5\naudio_level = 0.6\n") && config.audio_level == 0.6);
        CHECK(accepted("audio_level = 0.5") && config.audio_level == 0.5);
        CHECK(parse_mpx_config("= 5\n", config) == "line 1: unknown key ");

        // A refusal, wherever it comes from, leaves the earlier configuration alone.
        CHECK(accepted("audio_level = 0.7\nrds_ps = KEEP\n"));
        const MpxConfig kept = config;
        CHECK(!parse_mpx_config("audio_level = 0.5\nrds_ps = X\nnonsense = 1\n", config).empty());
        CHECK(!parse_mpx_config("audio_level = 0.5\nrds_ps = X\npilot_level = 0.5\n", config).empty());
        CHECK(config.audio_level == kept.audio_level && config.rds_ps == kept.rds_ps);
    }

    // ---- Composite: inputs out of range, mono, long runs, full-scale peaks -----------------------------------------------
    {
        // Inputs beyond full scale are limited to it, on each side separately.
        const MpxConfig config = rds_config();
        MpxEncoder wild(config);
        MpxEncoder tame(config);
        for (int n = 0; n < 500; ++n) {
            const double a = (n % 3 == 0) ? 7.5 : -9.0;
            const double b = (n % 2 == 0) ? 1e9 : -0.25;
            CHECK(wild.process(a, b) == tame.process(std::clamp(a, -1.0, 1.0), std::clamp(b, -1.0, 1.0)));
        }

        // Without stereo, the difference between the channels is lost and there is no pilot: opposite channels give silence.
        MpxConfig mono;
        mono.stereo = false;
        MpxEncoder mono_encoder(mono);
        for (int n = 0; n < 200; ++n) {
            CHECK(mono_encoder.process(1.0, -1.0) == 0.0);
            CHECK(mono_encoder.process(0.5, 0.5) == 0.85 * 0.5);
        }

        // The pilot of a silent stereo composite is a sine of 19 kHz that starts at zero.
        MpxConfig silent;
        MpxEncoder encoder(silent);
        for (int n = 0; n < 2000; ++n) {
            const double expected = 0.09 * std::sin(synwave::test::kTwoPi * 19000.0 * n / 192000.0);
            CHECK(std::abs(encoder.process(0.0, 0.0) - expected) < 1e-9);
        }

        // After a whole number of seconds the phase is where it was: the first samples of the next second repeat the first
        // samples of the first (the phase is not allowed to drift).
        MpxEncoder long_run(silent);
        std::vector<double> head;
        for (int n = 0; n < 10; ++n) {
            head.push_back(long_run.process(0.0, 0.0));
        }
        for (int n = 10; n < 192000; ++n) {
            long_run.process(0.0, 0.0);
        }
        for (int n = 0; n < 10; ++n) {
            CHECK(std::abs(long_run.process(0.0, 0.0) - head[static_cast<std::size_t>(n)]) < 1e-6);
        }

        // The lowest and the highest sample rate give a finite composite with the pilot at the right level.
        for (const double rate : {152000.0, 1000000.0}) {
            MpxConfig edge;
            edge.sample_rate_hz = rate;
            MpxEncoder edge_encoder(edge);
            double peak = 0.0;
            const std::size_t count = static_cast<std::size_t>(rate * 0.05);
            for (std::size_t n = 0; n < count; ++n) {
                const double y = edge_encoder.process(0.0, 0.0);
                CHECK(std::isfinite(y));
                peak = std::max(peak, std::abs(y));
            }
            CHECK(peak > 0.089 && peak <= 0.09 + 1e-12);
        }

        // Deviation is linear, also for negative samples, and follows the configured reference.
        MpxConfig narrow;
        narrow.max_deviation_hz = 50000.0;
        const MpxEncoder reference(narrow);
        CHECK(reference.deviation_hz(0.0) == 0.0);
        CHECK(reference.deviation_hz(-0.5) == -25000.0);
        CHECK(reference.config().max_deviation_hz == 50000.0);

        // With the levels adding up to exactly the full composite, no input can make it exceed it: at most 75 kHz.
        MpxConfig full = rds_config();
        full.audio_level = 0.8;
        full.pilot_level = 0.1;
        full.rds_level = 0.1;
        MpxEncoder loud(full);
        std::uint32_t seed = 987654321U;
        double peak = 0.0;
        for (int n = 0; n < 40000; ++n) {
            seed = seed * 1664525U + 1013904223U;
            const double left = (seed & 0x10000U) != 0 ? 1.0 : -1.0;
            const double right = (seed & 0x20000U) != 0 ? 1.0 : -1.0;
            const double y = loud.process(left, right);
            CHECK(std::isfinite(y));
            peak = std::max(peak, std::abs(y));
        }
        CHECK(peak <= 1.0 + 1e-9);
        CHECK(loud.deviation_hz(peak) <= 75000.0 + 1e-3);

        // An unusable configuration is refused with the text of the check.
        MpxConfig bad_rate;
        bad_rate.sample_rate_hz = 100000.0;
        try {
            MpxEncoder refused(bad_rate);
            CHECK(false);
        } catch (const std::invalid_argument& error) {
            CHECK(std::string(error.what()) == "sample_rate_hz must be between 152000 and 1000000");
        }
        MpxConfig no_pi;
        no_pi.rds_enabled = true;
        try {
            MpxEncoder refused(no_pi);
            CHECK(false);
        } catch (const std::invalid_argument& error) {
            CHECK(std::string(error.what()) == "rds_pi must not be 0 when rds_enabled is on");
        }
    }

    // ---- RDS blocks ------------------------------------------------------------------------------------------------------
    {
        // Zero data leaves only the offset word; all ones still carries the data and a check word that matches.
        CHECK(rds::make_block(0, rds::kOffsets[0]) == rds::kOffsets[0]);
        CHECK(rds::make_block(0, rds::kOffsets[3]) == rds::kOffsets[3]);
        const std::uint32_t full = rds::make_block(0xFFFF, rds::kOffsets[1]);
        CHECK((full >> 10) == 0xFFFFU && full < (1U << 26));
        CHECK(rds::remainder(full, 26) == rds::kOffsets[1]);
        // The alternative offset of block C (groups of version B) works the same way.
        for (const std::uint16_t data : {std::uint16_t{0}, std::uint16_t{1}, std::uint16_t{0x2C01}, std::uint16_t{0xFFFF}}) {
            CHECK(rds::remainder(rds::make_block(data, rds::kOffsetCPrime), 26) == rds::kOffsetCPrime);
        }
        // Zero bits have a zero remainder, and the generator itself divides to zero.
        CHECK(rds::remainder(0, 26) == 0);
        CHECK(rds::remainder(rds::kGenerator, 11) == 0);
        // Characters are packed high byte first; a byte above 127 is not turned into a negative number.
        CHECK(rds::pack_chars('A', 'B') == 0x4142);
        CHECK(rds::pack_chars(static_cast<char>(0xFF), static_cast<char>(0x80)) == 0xFF80);
    }

    // ---- RDS groups: padding, text lengths, flags ------------------------------------------------------------------------
    {
        // A short name is padded with blanks to 8 characters, an empty one is all blanks, a long one (not validated here) is cut.
        const auto name_of = [](const std::string& ps) {
            MpxConfig c = rds_config();
            c.rds_ps = ps;
            c.rds_radiotext.clear();
            rds::GroupScheduler scheduler(c);
            std::string name;
            for (int n = 0; n < 8; ++n) {
                const rds::Group group = scheduler.next();
                if (n % 2 != 0) {
                    continue;  // without radio text each segment of the name is sent twice in a row
                }
                name.push_back(static_cast<char>(group[3] >> 8));
                name.push_back(static_cast<char>(group[3] & 0xFF));
            }
            return name;
        };
        CHECK(name_of("AB") == "AB      ");
        CHECK(name_of("") == "        ");
        CHECK(name_of("ABCDEFGH") == "ABCDEFGH");
        CHECK(name_of("ABCDEFGHIJ") == "ABCDEFGH");

        // Radio text: one character, 62, 63 and 64 characters. A text shorter than 64 ends with a carriage return and is padded
        // to whole segments of 4; one of exactly 64 has no end mark.
        std::size_t first = 99;
        std::string text = radio_text_segments([] {
            MpxConfig c = rds_config();
            c.rds_radiotext = "x";
            return c;
        }(), 12, first);
        CHECK(first == 0);
        CHECK(text.size() == 24);  // six groups of 2A, all the same single segment
        for (std::size_t n = 0; n < text.size(); n += 4) {
            CHECK(text.substr(n, 4) == std::string("x\r  "));
        }

        const std::string sixty_two(62, 'a');
        MpxConfig c = rds_config();
        c.rds_radiotext = sixty_two;
        text = radio_text_segments(c, 32, first);  // 16 groups of 2A: one pass through all 16 segments
        CHECK(first == 0 && text.size() == 64);
        CHECK(text == sixty_two + "\r ");

        c.rds_radiotext = std::string(63, 'b');
        text = radio_text_segments(c, 32, first);
        CHECK(text == std::string(63, 'b') + "\r");

        c.rds_radiotext = std::string(64, 'c');
        text = radio_text_segments(c, 32, first);
        CHECK(text == std::string(64, 'c'));  // no end mark, and no segment 16
        // The second pass starts again at segment 0.
        text = radio_text_segments(c, 64, first);
        CHECK(text == std::string(64, 'c') + std::string(64, 'c'));

        // Order of the groups: 0A and 2A alternate, the name cycles through its four segments, the text through its own.
        c = rds_config();
        c.rds_radiotext = "abcdefghijk";  // eleven characters and the end mark: three segments
        rds::GroupScheduler scheduler(c);
        for (std::size_t n = 0; n < 24; ++n) {
            const rds::Group group = scheduler.next();
            CHECK(group[0] == 0x2C01);
            if (n % 2 == 0) {
                CHECK((group[1] >> 12) == 0);
                CHECK((group[1] & 3U) == (n / 2) % 4);
            } else {
                CHECK((group[1] >> 12) == 2);
                CHECK((group[1] & 0xFU) == (n / 2) % 3);
            }
        }

        // Flags: traffic program, traffic announcement, music/speech and program type in the right bits; the stereo flag shares
        // the bit 2 of the name groups and is not looked at here.
        c = rds_config();
        c.rds_tp = true;
        c.rds_ta = true;
        c.rds_music = false;
        c.rds_pty = 31;
        rds::GroupScheduler flags(c);
        for (std::size_t n = 0; n < 8; ++n) {
            const rds::Group group = flags.next();
            if (n % 2 == 0) {
                CHECK((group[1] & 0xFFF8U & ~0x4U) == (0x0400U | 0x0010U | (31U << 5)));
            } else {
                CHECK((group[1] & 0xFFF0U) == (0x2000U | 0x0400U | (31U << 5)));
            }
        }
        c.rds_tp = false;
        c.rds_ta = false;
        c.rds_music = true;
        c.rds_pty = 0;
        rds::GroupScheduler plain(c);
        plain.next();
        plain.next();
        const rds::Group second_name = plain.next();  // 0A, segment 1
        CHECK((second_name[1] & 0xFFFFU) == 0x0008U + 1U);
        CHECK((plain.next()[1] & 0xFFFFU) == 0x2001U);  // 2A, segment 1: no flags at all
    }

    // ---- RDS reading: starts in the middle, noise, other sources of offset words, loss of synchronisation --------------------
    {
        const MpxConfig config = rds_config();
        const auto coded_bits = [](const MpxConfig& c, std::size_t groups) {
            rds::BitStream stream(c);
            std::vector<int> bits;
            for (std::size_t n = 0; n < groups * rds::kGroupBits; ++n) {
                bits.push_back(stream.next_bit());
            }
            return bits;
        };

        // Nothing read yet: not in step, no groups, no errors.
        rds::GroupDecoder idle;
        CHECK(!idle.synced() && idle.groups().empty() && idle.bad_blocks() == 0);

        // Only zeros, or only ones, are never taken for data.
        for (const int value : {0, 1}) {
            rds::GroupDecoder constant;
            for (int n = 0; n < 104 * 20; ++n) {
                constant.push(value);
            }
            CHECK(!constant.synced() && constant.groups().empty());
        }

        // Starting in the middle of a block: the reader finds the next group boundary by itself.
        const std::vector<int> bits = coded_bits(config, 40);
        rds::GroupDecoder late;
        for (std::size_t n = 37; n < bits.size(); ++n) {
            late.push(bits[n]);
        }
        CHECK(late.synced());
        CHECK(late.groups().size() >= 36);
        for (const rds::Group& group : late.groups()) {
            CHECK(group[0] == 0x2C01);
        }

        // Only the lowest bit of what is pushed counts.
        rds::GroupDecoder plain;
        rds::GroupDecoder masked;
        for (const int bit : bits) {
            plain.push(bit);
            masked.push(bit | 6);
        }
        CHECK(plain.groups().size() == masked.groups().size() && plain.groups().size() >= 38);
        CHECK(plain.groups() == masked.groups());

        // Blocks of version B (offset C' in the third block) are accepted.
        std::vector<int> coded;
        int previous = 0;
        const auto push_block = [&coded, &previous](std::uint32_t block) {
            for (int i = 25; i >= 0; --i) {
                previous ^= static_cast<int>((block >> i) & 1U);
                coded.push_back(previous);
            }
        };
        for (int n = 0; n < 12; ++n) {
            push_block(rds::make_block(0x2C01, rds::kOffsets[0]));
            push_block(rds::make_block(0x0800, rds::kOffsets[1]));
            push_block(rds::make_block(0x2C01, rds::kOffsetCPrime));
            push_block(rds::make_block(0x4142, rds::kOffsets[3]));
        }
        rds::GroupDecoder version_b;
        for (const int bit : coded) {
            version_b.push(bit);
        }
        CHECK(version_b.groups().size() >= 10);
        for (const rds::Group& group : version_b.groups()) {
            CHECK(group[0] == 0x2C01 && group[2] == 0x2C01 && group[3] == 0x4142);
        }

        // After a burst of noise that is a whole number of groups long, reading goes on and finds the groups that follow.
        rds::BitStream source(config);
        rds::GroupDecoder resilient;
        for (std::size_t n = 0; n < rds::kGroupBits * 20; ++n) {
            resilient.push(source.next_bit());
        }
        const std::size_t before = resilient.groups().size();
        CHECK(before >= 18);
        std::uint32_t seed = 4242U;
        for (std::size_t n = 0; n < rds::kGroupBits * 3; ++n) {
            seed = seed * 1664525U + 1013904223U;
            resilient.push(static_cast<int>((seed >> 20) & 1U));
            source.next_bit();  // the generator goes on in step with the time that passes
        }
        for (std::size_t n = 0; n < rds::kGroupBits * 30; ++n) {
            resilient.push(source.next_bit());
        }
        CHECK(resilient.synced());
        CHECK(resilient.groups().size() >= before + 20);
    }
    return 0;
}
