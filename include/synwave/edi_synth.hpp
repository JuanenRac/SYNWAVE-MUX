// =============================================================================
// SYNWAVE - include/synwave/edi_synth.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "synwave/edi.hpp"

namespace synwave::mux::edi::synth {

// A generator of synthetic EDI frames for the simulator and the host tests: valid frames from a few parameters, and the
// building blocks to break them in a chosen way. The content is made up (counting patterns), never a recording.

using Bytes = std::vector<std::uint8_t>;

inline void put16(Bytes& out, unsigned value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

inline void put32(Bytes& out, std::uint32_t value) {
    put16(out, (value >> 16) & 0xFFFFU);
    put16(out, value & 0xFFFFU);
}

// One TAG item: a four-character name, the length in bits and the value. `declared_bits` replaces the true length when it
// is not the default marker, to build items with a wrong length.
constexpr std::uint32_t kTrueLength = 0xFFFFFFFFU;

inline Bytes make_tag(const std::string& name4, const Bytes& value, std::uint32_t declared_bits = kTrueLength) {
    Bytes out(name4.begin(), name4.end());
    out.resize(4, '?');
    put32(out, declared_bits == kTrueLength ? static_cast<std::uint32_t>(value.size() * 8) : declared_bits);
    out.insert(out.end(), value.begin(), value.end());
    return out;
}

inline Bytes protocol_tag(unsigned major = 0, unsigned minor = 0) {
    Bytes value = {'D', 'E', 'T', 'I'};
    put16(value, major);
    put16(value, minor);
    return make_tag("*ptr", value);
}

// The AF layer around a payload. `ar` is the AR byte (CRC flag, major, minor), `type` the payload type; the CRC is added
// when the flag in `ar` is set (0000 otherwise), and `crc_xor` damages it on purpose.
inline Bytes make_af(unsigned sequence, std::uint8_t ar, std::uint8_t type, const Bytes& payload, unsigned crc_xor = 0) {
    Bytes out = {'A', 'F'};
    put32(out, static_cast<std::uint32_t>(payload.size()));
    put16(out, sequence);
    out.push_back(ar);
    out.push_back(type);
    out.insert(out.end(), payload.begin(), payload.end());
    if ((ar & 0x80U) != 0) {
        put16(out, (crc16(out.data(), out.size()) ^ crc_xor) & 0xFFFFU);
    } else {
        put16(out, 0);  // the field is always present (TS 102 821 clause 6.1)
    }
    return out;
}

constexpr std::uint8_t kArCrcMajor1Minor0 = 0x90;  // CRC flag set, major 1, minor 0
constexpr std::uint8_t kArNoCrcMajor1Minor0 = 0x10;

// What a valid frame holds.
struct Params {
    unsigned sequence = 0;
    unsigned frame_counter = 0;       // 0 to 4999
    unsigned mode_id = 1;             // MID: 1 is mode I, 3 is mode III (the only one with a 128-byte FIC)
    unsigned stat = 0xFF;
    unsigned frame_phase = 0;
    unsigned mnsc = 0;
    bool with_rfud = false;
    bool with_deti = true;
    bool with_timestamp = false;
    bool with_fic = true;
    std::size_t fic_bytes = 96;       // must match the reader's fic_bytes
    unsigned sub_channels = 2;        // number of est items, indexes 1 to this value
    std::size_t sub_channel_bytes = 24;
    bool with_crc = true;
    bool with_padding = false;        // adds a *dmy item
};

inline Bytes make_deti(const Params& p) {
    Bytes value;
    const unsigned counter = p.frame_counter % kFrameCountModulus;
    unsigned flags = ((counter / 250U) << 8) | (counter % 250U);
    if (p.with_timestamp) {
        flags |= 0x8000U;
    }
    if (p.with_fic) {
        flags |= 0x4000U;
    }
    if (p.with_rfud) {
        flags |= 0x2000U;
    }
    put16(value, flags);
    value.push_back(static_cast<std::uint8_t>(p.stat));
    value.push_back(static_cast<std::uint8_t>(((p.mode_id & 0x03U) << 6) | ((p.frame_phase & 0x07U) << 3)));
    put16(value, p.mnsc);
    if (p.with_timestamp) {
        for (std::size_t i = 0; i < kTimestampBytes; ++i) {
            value.push_back(static_cast<std::uint8_t>(0xA0 + i));
        }
    }
    if (p.with_fic) {
        for (std::size_t i = 0; i < p.fic_bytes; ++i) {
            value.push_back(static_cast<std::uint8_t>(i * 7 + p.frame_counter));
        }
    }
    if (p.with_rfud) {
        value.insert(value.end(), kRfudBytes, 0xFF);
    }
    return make_tag("deti", value);
}

inline Bytes make_est(unsigned index, std::size_t data_bytes, unsigned frame_counter = 0) {
    Bytes value;
    const unsigned scid = index & 0x3FU;
    const unsigned sad = (index * 37U) & 0x3FFU;
    value.push_back(static_cast<std::uint8_t>((scid << 2) | (sad >> 8)));
    value.push_back(static_cast<std::uint8_t>(sad & 0xFFU));
    value.push_back(static_cast<std::uint8_t>(((index & 0x3FU) << 2)));
    for (std::size_t i = 0; i < data_bytes; ++i) {
        value.push_back(static_cast<std::uint8_t>(i + index + frame_counter));
    }
    std::string name = "est";
    name.push_back(static_cast<char>(index));
    return make_tag(name, value);
}

// The TAG packet of a valid frame: protocol item first, then the DETI item, then the sub-channel items.
inline Bytes make_payload(const Params& p) {
    Bytes payload = protocol_tag(0, 0);
    if (p.with_deti) {
        const Bytes deti = make_deti(p);
        payload.insert(payload.end(), deti.begin(), deti.end());
    }
    for (unsigned index = 1; index <= p.sub_channels; ++index) {
        const Bytes est = make_est(index, p.sub_channel_bytes, p.frame_counter);
        payload.insert(payload.end(), est.begin(), est.end());
    }
    if (p.with_padding) {
        const Bytes pad = make_tag("*dmy", Bytes(5, 0));
        payload.insert(payload.end(), pad.begin(), pad.end());
    }
    return payload;
}

inline Bytes make_frame(const Params& p) {
    return make_af(p.sequence, p.with_crc ? kArCrcMajor1Minor0 : kArNoCrcMajor1Minor0, 'T', make_payload(p));
}

// A run of valid frames with consecutive sequence numbers and frame counters, for stream tests.
inline std::vector<Bytes> make_stream(const Params& first, std::size_t count) {
    std::vector<Bytes> out;
    Params p = first;
    for (std::size_t i = 0; i < count; ++i) {
        out.push_back(make_frame(p));
        p.sequence = (p.sequence + 1U) & 0xFFFFU;
        p.frame_counter = (p.frame_counter + 1U) % kFrameCountModulus;
    }
    return out;
}

// A small deterministic generator of numbers (xorshift32) for the fuzz-style tests; the same seed gives the same run.
class Xorshift {
public:
    explicit Xorshift(std::uint32_t seed) : state_(seed == 0 ? 1U : seed) {}
    std::uint32_t next() {
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return state_;
    }

private:
    std::uint32_t state_;
};

}  // namespace synwave::mux::edi::synth
