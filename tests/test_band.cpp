// =============================================================================
// SYNWAVE - tests/test_band.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/band.hpp"

#include <cstdio>

#define CHECK(condition) do { if (!(condition)) { std::printf("FAIL line %d\n", __LINE__); return 1; } } while (false)

int main() {
    using synwave::mux::Band;
    using synwave::mux::band_of;
    CHECK(band_of(87.0) == Band::Fm);
    CHECK(band_of(108.0) == Band::Fm);
    CHECK(band_of(108.1) == Band::Outside);
    CHECK(band_of(174.0) == Band::Dab);
    CHECK(band_of(230.1) == Band::Outside);
    return 0;
}
