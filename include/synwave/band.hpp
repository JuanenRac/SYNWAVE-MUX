// =============================================================================
// SYNWAVE - include/synwave/band.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

namespace synwave::mux {

enum class Band { Outside, Fm, Dab };

// The design target bands, in megahertz: FM 87 to 108 and DAB 174 to 230. A target, not a measured capability.
constexpr Band band_of(double mhz) {
    if (mhz >= 87.0 && mhz <= 108.0) {
        return Band::Fm;
    }
    if (mhz >= 174.0 && mhz <= 230.0) {
        return Band::Dab;
    }
    return Band::Outside;
}

}  // namespace synwave::mux
