// =============================================================================
// SYNWAVE - tests/test_mpx_config.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/mpx_config.hpp"

#include <fstream>
#include <sstream>
#include <string>

#include "check.hpp"

#ifndef SYNWAVE_MUX_EXAMPLE_CONF
#error "SYNWAVE_MUX_EXAMPLE_CONF must name docs/examples/mux.conf"
#endif

int main() {
    using synwave::mux::MpxConfig;
    using synwave::mux::parse_mpx_config;
    using synwave::mux::validate;

    // The defaults are valid and conservative.
    MpxConfig defaults;
    CHECK(validate(defaults).empty());
    CHECK(!defaults.rds_enabled);
    CHECK(defaults.max_deviation_hz == 75000.0);

    // An empty text keeps the defaults.
    MpxConfig config;
    CHECK(parse_mpx_config("", config).empty());
    CHECK(config.audio_level == defaults.audio_level);

    // Values are read, comments and blanks skipped.
    CHECK(parse_mpx_config("# a comment\n\nrds_enabled = on\nrds_pi = 0x2C01\nrds_ps = TEST\nrds_pty = 10\nrds_level=0.02\n", config).empty());
    CHECK(config.rds_enabled);
    CHECK(config.rds_pi == 0x2C01);
    CHECK(config.rds_ps == "TEST");
    CHECK(config.rds_pty == 10);
    CHECK(config.rds_level == 0.02);

    // A bad text leaves the configuration as it was.
    const MpxConfig before = config;
    CHECK(!parse_mpx_config("audio_level = 0.5\nnonsense = 1\n", config).empty());
    CHECK(config.audio_level == before.audio_level);
    CHECK(parse_mpx_config("sample_rate_hz = fast\n", config).find("line 1") == 0);
    CHECK(!parse_mpx_config("just words\n", config).empty());
    CHECK(!parse_mpx_config("rds_pi = -1\n", config).empty());
    CHECK(!parse_mpx_config("rds_pty = 40\n", config).empty());
    CHECK(!parse_mpx_config("stereo = maybe\n", config).empty());

    // Limits.
    MpxConfig limit;
    limit.max_deviation_hz = 80000.0;
    CHECK(!validate(limit).empty());
    limit = MpxConfig();
    limit.sample_rate_hz = 96000.0;
    CHECK(!validate(limit).empty());
    limit = MpxConfig();
    limit.pilot_level = 0.12;
    CHECK(!validate(limit).empty());
    limit = MpxConfig();
    limit.audio_level = 0.95;  // 0.95 + 0.09 pilot is over the full composite
    CHECK(!validate(limit).empty());
    limit = MpxConfig();
    limit.rds_enabled = true;  // no PI
    CHECK(!validate(limit).empty());
    limit.rds_pi = 0x1234;
    CHECK(validate(limit).empty());
    limit.rds_ps = "TOO LONG NAME";
    CHECK(!validate(limit).empty());
    limit.rds_ps = "OK";
    limit.rds_radiotext = std::string(65, 'x');
    CHECK(!validate(limit).empty());
    limit.rds_radiotext = "tab\there";
    CHECK(!validate(limit).empty());

    // Mono needs no pilot level.
    limit = MpxConfig();
    limit.stereo = false;
    limit.pilot_level = 0.5;
    limit.audio_level = 0.95;
    CHECK(validate(limit).empty());

    // The example configuration shipped in docs/ is valid.
    std::ifstream file(SYNWAVE_MUX_EXAMPLE_CONF);
    CHECK(file.good());
    std::ostringstream text;
    text << file.rdbuf();
    MpxConfig example;
    CHECK(parse_mpx_config(text.str(), example).empty());
    CHECK(example.rds_enabled);
    return 0;
}
