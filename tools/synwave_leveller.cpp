// =============================================================================
// SYNWAVE - tools/synwave_leveller.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// The loudness leveller of include/synwave/leveller.hpp as a library that the station service loads
// (tools/station_leveller.py): the audio is levelled inside that process, without a program of its own.
#include <cstring>
#include <new>

#include "synwave/leveller.hpp"

#ifdef _WIN32
#define SYNWAVE_EXPORT extern "C" __declspec(dllexport)
#else
#define SYNWAVE_EXPORT extern "C"
#endif

namespace {

struct Handle {
    synwave::Leveller leveller;
    std::vector<std::int16_t> out;
};

std::size_t give(Handle& handle, std::int16_t* out, std::size_t capacity) {
    const std::size_t frames = handle.out.size() / 2;
    if (frames == 0 || frames > capacity) return 0;
    std::memcpy(out, handle.out.data(), handle.out.size() * sizeof(std::int16_t));
    return frames;
}

}  // namespace

SYNWAVE_EXPORT std::size_t synwave_leveller_delay() { return synwave::Leveller::delay_frames(); }

SYNWAVE_EXPORT void* synwave_leveller_new() {
    try {
        return new Handle;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

SYNWAVE_EXPORT void synwave_leveller_free(void* handle) { delete static_cast<Handle*>(handle); }

// Both give the number of stereo frames written to `out`, which holds `capacity` of them: at least `frames` for process,
// at least the delay for flush.
SYNWAVE_EXPORT std::size_t synwave_leveller_process(void* handle, const std::int16_t* in, std::size_t frames,
                                                    std::int16_t* out, std::size_t capacity) {
    Handle& own = *static_cast<Handle*>(handle);
    own.out.clear();
    own.leveller.process(in, frames, own.out);
    return give(own, out, capacity);
}

SYNWAVE_EXPORT std::size_t synwave_leveller_flush(void* handle, std::int16_t* out, std::size_t capacity) {
    Handle& own = *static_cast<Handle*>(handle);
    own.out.clear();
    own.leveller.flush(own.out);
    return give(own, out, capacity);
}
