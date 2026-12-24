// =============================================================================
// SYNWAVE - include/synwave/rtp_port.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <string>
#include <vector>

#include "synwave/rtp.hpp"
#include "synwave/udp.hpp"

// The UDP port of one RTP input. Off by default: nothing listens until the settings turn it on, and then only on the
// loopback address unless told otherwise.

namespace synwave::mux::rtp {

struct PortSettings {
    bool enabled = false;
    std::string address = "127.0.0.1";
    std::uint32_t port = 5004;
    std::string allowed_source;  // IPv4 address of the sender; empty takes any
};

class Port {
public:
    // Empty on success. With `enabled` off nothing is opened.
    std::string open(const PortSettings& settings) {
        receiver_.close();
        open_ = false;
        allowed_ = settings.allowed_source;
        if (!settings.enabled) {
            return std::string();
        }
        if (!receiver_.open(settings.port, settings.address, 1)) {
            return "cannot listen on the RTP port";
        }
        open_ = true;
        return std::string();
    }

    bool is_open() const { return open_; }
    std::uint32_t port() const { return receiver_.port(); }
    std::uint64_t refused() const { return refused_; }

    // Waits at most about 1 ms for a datagram and gives it to the input. False when none came.
    bool poll(Input& input) {
        std::string from;
        if (!open_ || !receiver_.receive(datagram_, &from)) {
            return false;
        }
        if (!allowed_.empty() && from != allowed_) {
            ++refused_;
            return true;
        }
        input.push(datagram_.data(), datagram_.size());
        return true;
    }

private:
    udp::Receiver receiver_;
    std::vector<std::uint8_t> datagram_;
    std::string allowed_;
    std::uint64_t refused_ = 0;
    bool open_ = false;
};

}  // namespace synwave::mux::rtp
