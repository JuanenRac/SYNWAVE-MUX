// =============================================================================
// SYNWAVE - include/synwave/dab_area.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "synwave/fm_area.hpp"

// The logical DAB frame the DAB engine hands to the program that feeds the FPGA (version 1, little-endian, a method of
// this project), the shared area that carries it and a SIMULATED FPGA that takes it from there and checks it. Nothing here
// drives a device.
//
// Transmission modes II to IV are named in bits 8 to 10 of the flags (0 there is mode I); the FIC of mode III is 128 B.
// While a reconfiguration is made, an entry may hold more capacity units than its data needs, and an entry of length 0 has
// no data at all: only what the time interleaving still holds goes out in its units (EN 300 401 clause 6.5).
//
//   header 32 B: version(2), ensemble(1), sub-channel count N(1), CIF count(2), flags(2), generation(4), total length(4),
//                payload length(4), reserved(4), emission time(8, units of 1/6144000 s)
//   table  8 B x N, by start address: id(1), protection(1), start CU(2), size CU(2), length in bytes(2)
//   FIC    96 B (128 B in mode III), then the data of the sub-channels in the order of the table, then CRC-32C of all before it (4 B)

namespace synwave::mux::dabarea {

constexpr std::size_t kSlotBytes = 8192;
constexpr std::size_t kHeaderBytes = 32;
constexpr std::size_t kEntryBytes = 8;
constexpr std::size_t kFicBytes = 96;
constexpr std::size_t kMaxFrameBytes = 6196;  // 64 sub-channels, 5520 bytes of data and the FIC of mode III
constexpr std::uint16_t kVersion = 1;
constexpr std::uint16_t kSubstitute = 1;  // flag: the frame stands in for a missing one
constexpr unsigned kModeShift = 8;         // flags: transmission mode II, III or IV
constexpr unsigned kModeMask = 7U << kModeShift;

constexpr std::size_t fic_bytes(unsigned mode) { return mode == 3 ? 128 : kFicBytes; }
constexpr std::uint8_t kFormatDabLogical = 2;
constexpr std::uint64_t kUnitsPerFrame = 147456;  // 24 ms

using DabArea = SlotArea<kSlotBytes>;
using Bytes = std::vector<std::uint8_t>;

struct SubEntry {
    unsigned id = 0;
    unsigned protection = 0;  // bit 7 set: equal protection, bit 2 the set, bits 1:0 level - 1; else index of table 8
    unsigned start_cu = 0;
    unsigned size_cu = 0;
    unsigned length = 0;  // bytes of one logical frame

    bool operator==(const SubEntry&) const = default;
};

struct Frame {
    unsigned ensemble = 0;
    unsigned cif_count = 0;
    unsigned flags = 0;  // without the bits of the mode
    unsigned mode = 1;   // transmission mode, 1 to 4
    std::uint32_t generation = 1;
    std::uint64_t emit_time = 0;
    std::vector<SubEntry> table;
    Bytes fic;
    Bytes payload;
};

// CRC-32C (Castagnoli). Check value of "123456789": 0xE3069283.
inline std::uint32_t crc32c(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0x82F63B78U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

namespace detail {

inline void put(Bytes& out, std::uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

inline std::uint64_t get(const std::uint8_t* at, unsigned bytes) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        value |= static_cast<std::uint64_t>(at[i]) << (8 * i);
    }
    return value;
}

}  // namespace detail

// True when the table is in order without overlaps and agrees with the sizes of the payload and the FIC.
inline bool consistent(const Frame& f) {
    std::size_t bytes = 0;
    unsigned end = 0;
    for (const SubEntry& s : f.table) {
        if (s.id > 63 || s.protection > 0xFF || s.size_cu < 1 || s.start_cu < end || s.start_cu + s.size_cu > 864 ||
            s.length > 0xFFFF) {
            return false;
        }
        end = s.start_cu + s.size_cu;
        bytes += s.length;
    }
    return f.table.size() <= 64 && f.ensemble <= 4 && f.cif_count < 5000 && f.mode >= 1 && f.mode <= 4 &&
           (f.flags & kModeMask) == 0 && f.fic.size() == fic_bytes(f.mode) && f.payload.size() == bytes &&
           kHeaderBytes + kEntryBytes * f.table.size() + f.fic.size() + bytes + 4 <= kMaxFrameBytes;
}

// An empty result when the frame is not consistent.
inline Bytes write_frame(const Frame& f) {
    if (!consistent(f)) {
        return {};
    }
    const std::size_t total = kHeaderBytes + kEntryBytes * f.table.size() + f.fic.size() + f.payload.size() + 4;
    Bytes out;
    out.reserve(total);
    detail::put(out, kVersion, 2);
    detail::put(out, f.ensemble, 1);
    detail::put(out, f.table.size(), 1);
    detail::put(out, f.cif_count, 2);
    detail::put(out, f.flags | (f.mode == 1 ? 0U : f.mode << kModeShift), 2);
    detail::put(out, f.generation, 4);
    detail::put(out, total, 4);
    detail::put(out, f.payload.size(), 4);
    detail::put(out, 0, 4);
    detail::put(out, f.emit_time, 8);
    for (const SubEntry& s : f.table) {
        detail::put(out, s.id, 1);
        detail::put(out, s.protection, 1);
        detail::put(out, s.start_cu, 2);
        detail::put(out, s.size_cu, 2);
        detail::put(out, s.length, 2);
    }
    out.insert(out.end(), f.fic.begin(), f.fic.end());
    out.insert(out.end(), f.payload.begin(), f.payload.end());
    detail::put(out, crc32c(out.data(), out.size()), 4);
    return out;
}

// False, and `out` untouched, for anything that is not exactly one frame with a right CRC and a consistent table.
inline bool read_frame(const Bytes& in, Frame& out) {
    if (in.size() < kHeaderBytes + kFicBytes + 4 || detail::get(in.data(), 2) != kVersion ||
        detail::get(in.data() + 12, 4) != in.size() || detail::get(in.data() + in.size() - 4, 4) != crc32c(in.data(), in.size() - 4)) {
        return false;
    }
    Frame f;
    f.ensemble = in[2];
    const std::size_t count = in[3];
    f.cif_count = static_cast<unsigned>(detail::get(in.data() + 4, 2));
    const unsigned flags = static_cast<unsigned>(detail::get(in.data() + 6, 2));
    const unsigned mode = (flags & kModeMask) >> kModeShift;
    if (mode == 1 || mode > 4) {
        return false;
    }
    f.flags = flags & ~kModeMask;
    f.mode = mode == 0 ? 1U : mode;
    const std::size_t fic = fic_bytes(f.mode);
    f.generation = static_cast<std::uint32_t>(detail::get(in.data() + 8, 4));
    const std::size_t payload = static_cast<std::size_t>(detail::get(in.data() + 16, 4));
    f.emit_time = detail::get(in.data() + 24, 8);
    if (count > 64 || kHeaderBytes + kEntryBytes * count + fic + payload + 4 != in.size()) {
        return false;
    }
    const std::uint8_t* at = in.data() + kHeaderBytes;
    for (std::size_t i = 0; i < count; ++i, at += kEntryBytes) {
        f.table.push_back({at[0], at[1], static_cast<unsigned>(detail::get(at + 2, 2)),
                           static_cast<unsigned>(detail::get(at + 4, 2)), static_cast<unsigned>(detail::get(at + 6, 2))});
    }
    f.fic.assign(at, at + fic);
    f.payload.assign(at + fic, at + fic + payload);
    if (!consistent(f)) {
        return false;
    }
    out = std::move(f);
    return true;
}

// The SIMULATED reader of the area. It takes what is there, checks each frame and counts; it emits nothing. The CIF counts
// of the frames it takes must follow each other, and an emission time must lie ahead of its clock.
class SimFpgaDab {
public:
    struct Stats {
        std::size_t frames = 0;
        std::size_t substituted = 0;
        std::size_t bad = 0;    // wrong length, format or CRC
        std::size_t jumps = 0;  // the CIF count did not follow the last one
        std::size_t late = 0;   // the emission time had passed
    };

    // `now` in units of 1/6144000 s; `taken` receives the good frames as bytes.
    void run(DabArea& area, std::uint64_t now, std::vector<Bytes>& taken) {
        Bytes buffer(kMaxFrameBytes);
        QueueItem item;
        while (area.take_bytes(item, buffer.data(), buffer.size())) {
            Frame frame;
            const Bytes bytes(buffer.begin(),
                              buffer.begin() + static_cast<std::ptrdiff_t>(item.length <= kMaxFrameBytes ? item.length : 0));
            if (item.format != kFormatDabLogical || !read_frame(bytes, frame) || frame.emit_time != item.emit_time) {
                ++stats_.bad;
                continue;
            }
            if (stats_.frames != 0 && frame.cif_count != (last_count_ + 1) % 5000) {
                ++stats_.jumps;
            }
            last_count_ = frame.cif_count;
            ++stats_.frames;
            stats_.substituted += (frame.flags & kSubstitute) != 0 ? 1U : 0U;
            stats_.late += frame.emit_time < now ? 1U : 0U;
            taken.push_back(bytes);
        }
    }

    const Stats& stats() const { return stats_; }

private:
    Stats stats_;
    unsigned last_count_ = 0;
};

}  // namespace synwave::mux::dabarea
