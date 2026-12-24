// =============================================================================
// SYNWAVE - tests/test_multiplex_config.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/multiplex_config.hpp"

#include <fstream>
#include <sstream>
#include <string>

#include "check.hpp"
#include "synwave/multiplex.hpp"

using namespace synwave::mux;

int main() {
    std::ifstream file(SYNWAVE_MUX_EXAMPLE_MULTIPLEX);
    CHECK(file.good());
    std::stringstream content;
    content << file.rdbuf();
    fic::Ensemble e;
    CHECK(dab::parse_multiplex_config(content.str(), e).empty());
    CHECK(e.eid == 0x4FFF && e.label == "SYNWAVE Lab" && !e.alarm);
    CHECK(e.sub_channels.size() == 2 && e.sub_channels[0].id == 1 && e.sub_channels[0].bitrate_kbps == 64);
    CHECK(e.sub_channels[1].id == 5 && e.sub_channels[1].level == 3 && e.sub_channels[1].protection == fic::Protection::Uep);
    CHECK(e.services.size() == 2 && e.services[1].sid == 0x4002 && e.services[1].components[0].ascty == fic::kAsctyDab);
    dab::Multiplexer mux;
    CHECK(mux.configure(e).empty());

    // Errors name the line and leave the result as it was.
    const fic::Ensemble before = e;
    const auto refused = [&e](const std::string& text, const std::string& message) {
        return dab::parse_multiplex_config(text, e) == message;
    };
    CHECK(refused("", "there is no [ensemble] section"));
    CHECK(refused("id = 1", "line 1: a key before the first section"));
    CHECK(refused("[ensemble]\n[ensemble]", "line 2: there is only one ensemble"));
    CHECK(refused("[ensemble", "line 1: a section ends with ]"));
    CHECK(refused("[other]", "line 1: unknown section"));
    CHECK(refused("[subchannel 64]", "line 1: a sub-channel needs an id from 0 to 63"));
    CHECK(refused("[subchannel -1]", "line 1: a sub-channel needs an id from 0 to 63"));
    CHECK(refused("[service 0]", "line 1: a service needs a hexadecimal id from 1 to FFFFFFFF"));
    CHECK(refused("[ensemble]\nid = 1\nid = 2", "line 3: repeated key"));
    CHECK(refused("[ensemble]\ncolour = red", "line 2: unknown key colour"));
    CHECK(refused("[ensemble]\nid", "line 2: expected key = value"));
    CHECK(refused("[subchannel 1]\nlevel = 6", "line 2: bad value for level"));
    CHECK(refused("[subchannel 1]\nprotection = eep", "line 2: bad value for protection"));
    CHECK(refused("[service 1]\ncomponent = 1", "line 2: bad value for component"));
    CHECK(refused("[service 1]\ncomponent = 1 mp3", "line 2: bad value for component"));
    CHECK(!dab::parse_multiplex_config("[ensemble]\nid = 1\nlabel = A\n", e).empty());  // no sub-channel
    CHECK(e.eid == before.eid && e.services.size() == before.services.size());
    return 0;
}
