// =============================================================================
// SYNWAVE - include/synwave/edi_out.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "synwave/edi.hpp"
#include "synwave/multiplex.hpp"
#include "synwave/pft.hpp"

namespace synwave::mux::edi {

// The EDI output of the multiplexer: one logical frame as an AF packet with a DETI item and one est item for each stream
// (ETSI TS 102 693), then, when asked for, PFT fragments (ETSI TS 102 821). Nothing here opens a socket (see udp.hpp).

// Settings of the output. Sending over the network is off by default.
struct OutputConfig {
    bool udp_enabled = false;
    std::string udp_address = "127.0.0.1";  // IPv4, numbers only
    std::uint32_t udp_port = 0;             // must be set when sending is on
    std::string udp2_address = "127.0.0.1";  // a second path for the same datagrams
    std::uint32_t udp2_port = 0;            // 0: no second path
    bool pft_enabled = false;
    pft::Options pft;                       // used when pft_enabled is on
};

inline std::string validate(const OutputConfig& c) {
    if (c.udp_port > 65535 || (c.udp_enabled && c.udp_port == 0)) {
        return "udp_port must be between 1 and 65535 when udp_enabled is on";
    }
    if (c.udp_enabled && c.udp_address.empty()) {
        return "udp_address must be set when udp_enabled is on";
    }
    if (c.udp2_port > 65535 || (c.udp2_port != 0 && c.udp2_address.empty())) {
        return "udp2_port must be between 0 and 65535 and udp2_address set when it is not 0";
    }
    return c.pft_enabled ? pft::validate(c.pft) : std::string();
}

// Reads "key = value" lines ('#' starts a comment line) over the defaults. On success the result is stored in `config` and the
// returned string is empty; otherwise `config` is left unchanged and the string names the line and the problem.
inline std::string parse_output_config(std::string_view text, OutputConfig& config) {
    OutputConfig c;
    std::size_t line_number = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = synwave::mux::detail::trim(text.substr(start, end - start));
        start = end + 1;
        ++line_number;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(line_number) + ": ";
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            return where + "expected key = value";
        }
        const std::string key(synwave::mux::detail::trim(line.substr(0, equals)));
        const std::string_view value = synwave::mux::detail::trim(line.substr(equals + 1));
        bool ok = true;
        unsigned long whole = 0;
        const auto number = [&ok, &whole, value](unsigned long highest) {
            ok = synwave::mux::detail::to_unsigned(value, 10, whole) && whole <= highest;
            return ok ? whole : 0UL;
        };
        if (key == "udp_enabled") {
            ok = synwave::mux::detail::to_bool(value, c.udp_enabled);
        } else if (key == "udp_address") {
            c.udp_address = std::string(value);
        } else if (key == "udp_port") {
            c.udp_port = static_cast<std::uint32_t>(number(65535));
        } else if (key == "udp2_address") {
            c.udp2_address = std::string(value);
        } else if (key == "udp2_port") {
            c.udp2_port = static_cast<std::uint32_t>(number(65535));
        } else if (key == "pft_enabled") {
            ok = synwave::mux::detail::to_bool(value, c.pft_enabled);
        } else if (key == "pft_fec") {
            ok = synwave::mux::detail::to_bool(value, c.pft.fec);
        } else if (key == "pft_recoverable") {
            c.pft.recoverable = static_cast<unsigned>(number(1000));
        } else if (key == "pft_mtu") {
            c.pft.mtu = number(100000);
        } else if (key == "pft_addressed") {
            ok = synwave::mux::detail::to_bool(value, c.pft.addressed);
        } else if (key == "pft_source") {
            c.pft.source = static_cast<std::uint16_t>(number(65535));
        } else if (key == "pft_destination") {
            c.pft.destination = static_cast<std::uint16_t>(number(65535));
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    const std::string problem = validate(c);
    if (!problem.empty()) {
        return problem;
    }
    config = c;
    return std::string();
}

namespace detail_out {

inline void tag(dab::Bytes& out, const char (&name)[5], const dab::Bytes& value) {
    out.insert(out.end(), name, name + 4);
    const std::size_t bits = value.size() * 8;
    dab::detail::put16(out, static_cast<unsigned>((bits >> 16) & 0xFFFFU));
    dab::detail::put16(out, static_cast<unsigned>(bits & 0xFFFFU));
    out.insert(out.end(), value.begin(), value.end());
}

}  // namespace detail_out

// The AF packet (with its CRC) of one logical frame. An empty result when the frame is not usable.
inline dab::Bytes write_af(const dab::LogicalFrame& frame, std::uint16_t sequence) {
    if (!dab::usable(frame)) {
        return {};
    }
    dab::Bytes payload;
    detail_out::tag(payload, "*ptr", {'D', 'E', 'T', 'I', 0, 0, 0, 0});
    dab::Bytes deti;
    // FIC present, and the time stamp (ATSTF) when the frame has a time
    dab::detail::put16(deti, (frame.has_time ? 0x8000U : 0U) | 0x4000U | ((frame.count / 250U) << 8) | (frame.count % 250U));
    deti.push_back(static_cast<std::uint8_t>(frame.stat));
    deti.push_back(static_cast<std::uint8_t>((frame.mode_id << 6) | (frame.frame_phase << 3)));
    dab::detail::put16(deti, frame.mnsc);
    if (frame.has_time) {
        deti.push_back(static_cast<std::uint8_t>(frame.utco));
        dab::detail::put16(deti, frame.seconds >> 16);
        dab::detail::put16(deti, frame.seconds & 0xFFFFU);
        deti.push_back(static_cast<std::uint8_t>(frame.tsta >> 16));
        dab::detail::put16(deti, frame.tsta & 0xFFFFU);
    }
    deti.insert(deti.end(), frame.fic.begin(), frame.fic.end());
    detail_out::tag(payload, "deti", deti);
    for (std::size_t i = 0; i < frame.streams.size(); ++i) {
        const dab::Stream& s = frame.streams[i];
        dab::Bytes value;
        value.push_back(static_cast<std::uint8_t>((s.scid << 2) | (s.sad >> 8)));
        value.push_back(static_cast<std::uint8_t>(s.sad & 0xFFU));
        value.push_back(static_cast<std::uint8_t>(s.tpl << 2));
        value.insert(value.end(), s.data.begin(), s.data.end());
        const char name[5] = {'e', 's', 't', static_cast<char>(i + 1), 0};
        detail_out::tag(payload, name, value);
    }
    dab::Bytes out = {'A', 'F'};
    dab::detail::put16(out, static_cast<unsigned>((payload.size() >> 16) & 0xFFFFU));
    dab::detail::put16(out, static_cast<unsigned>(payload.size() & 0xFFFFU));
    dab::detail::put16(out, sequence);
    out.push_back(0x90);  // CRC present, version 1.0
    out.push_back('T');
    out.insert(out.end(), payload.begin(), payload.end());
    dab::detail::put16(out, crc16(out.data(), out.size()));
    return out;
}

// Numbers the AF packets and the PFT sequence, and gives the datagrams of each frame: one AF packet, or its fragments.
class Packetizer {
public:
    explicit Packetizer(const OutputConfig& config) : config_(config) {}

    // Empty when the settings or the frame cannot be used; the numbers then stay as they were.
    std::vector<dab::Bytes> packetize(const dab::LogicalFrame& frame) {
        if (!validate(config_).empty()) {
            return {};
        }
        dab::Bytes af = write_af(frame, sequence_);
        if (af.empty()) {
            return {};
        }
        std::vector<dab::Bytes> out;
        if (config_.pft_enabled) {
            out = pft::fragment(config_.pft, af, pseq_);
            if (out.empty()) {
                return {};
            }
            ++pseq_;
        } else {
            out.push_back(std::move(af));
        }
        ++sequence_;
        return out;
    }

private:
    OutputConfig config_;
    std::uint16_t sequence_ = 0;
    std::uint16_t pseq_ = 0;
};

}  // namespace synwave::mux::edi
