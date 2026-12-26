// =============================================================================
// SYNWAVE - include/synwave/destination.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "synwave/edi_out.hpp"
#include "synwave/stream.hpp"
#include "synwave/udp.hpp"

namespace synwave::mux::out {

// The further places an EDI stream goes to, for the multiplexer and the forwarder: each a UDP address (unicast or multicast,
// AF packets or PFT fragments) or a TCP server that is connected to, and connected to again after a cut. Each has its own
// PFT protection and its own switch; nothing is sent while it is off.

using Bytes = std::vector<std::uint8_t>;

struct Destination {
    unsigned id = 0;
    bool tcp = false;
    std::string address;
    std::uint32_t port = 0;
    bool pft = false;
    int fec = -1;                 // lost fragments of a packet that can be made again, 0 to 5; -1 without Reed-Solomon
    std::uint32_t mtu = 0;        // UDP with PFT: largest datagram, 0 the usual 1400
    std::uint32_t spread_ms = 0;  // UDP with PFT: the fragments of a packet leave over this long, so that a burst of losses
                                  // takes a few fragments of several packets instead of all those of one
    bool addressed = false;       // the PFT transport header, with the two addresses below
    std::uint16_t source = 0;
    std::uint16_t target = 0xFFFF;
    std::uint32_t hold_ms = 0;    // TCP: what is made during a cut this long is sent when the connection is back
    bool enabled = false;         // destination.N.enabled
};

constexpr unsigned kMaxDestinations = 16;
constexpr std::uint32_t kPacketMs = 24;
constexpr std::uint32_t kMaxSpreadMs = 6 * kPacketMs;  // a receiver holds the fragments of 8 packets at once

// "udp:ADDRESS:PORT [pft] [fec=N] [mtu=BYTES] [spread=MS] [source=N] [dest=N]" or "tcp:ADDRESS:PORT [hold=MS]".
inline bool parse_destination(const std::string& text, Destination& out) {
    std::istringstream words(text);
    std::string first;
    if (!(words >> first) || first.size() < 5) {
        return false;
    }
    const std::string kind = first.substr(0, 4);
    const std::string_view rest = std::string_view(first).substr(4);
    const std::size_t colon = rest.rfind(':');
    unsigned long number = 0;
    sockaddr_in ignored{};
    if ((kind != "udp:" && kind != "tcp:") || colon == std::string_view::npos || colon == 0 ||
        !synwave::mux::detail::to_unsigned(rest.substr(colon + 1), 10, number) || number == 0 || number > 65535) {
        return false;
    }
    out.address = std::string(rest.substr(0, colon));
    out.port = static_cast<std::uint32_t>(number);
    if (!udp::detail::endpoint(out.address, out.port, ignored)) {
        return false;
    }
    out.tcp = kind == "tcp:";
    bool source = false;
    bool target = false;
    for (std::string word; words >> word;) {
        const auto value = [&word, &number](std::size_t at, unsigned long lowest, unsigned long highest) {
            return synwave::mux::detail::to_unsigned(std::string_view(word).substr(at), 10, number) && number >= lowest &&
                   number <= highest;
        };
        if (!out.tcp && word == "pft" && !out.pft) {
            out.pft = true;
        } else if (!out.tcp && word.rfind("fec=", 0) == 0 && out.fec < 0 && value(4, 0, pft::kMaxRecoverable)) {
            out.fec = static_cast<int>(number);
        } else if (!out.tcp && word.rfind("mtu=", 0) == 0 && out.mtu == 0 && value(4, 64, pft::kMaxTransmitUnit)) {
            out.mtu = static_cast<std::uint32_t>(number);
        } else if (!out.tcp && word.rfind("spread=", 0) == 0 && out.spread_ms == 0 && value(7, kPacketMs, kMaxSpreadMs) &&
                   number % kPacketMs == 0) {
            out.spread_ms = static_cast<std::uint32_t>(number);
        } else if (!out.tcp && word.rfind("source=", 0) == 0 && !source && value(7, 0, 65535)) {
            source = out.addressed = true;
            out.source = static_cast<std::uint16_t>(number);
        } else if (!out.tcp && word.rfind("dest=", 0) == 0 && !target && value(5, 0, 65535)) {
            target = out.addressed = true;
            out.target = static_cast<std::uint16_t>(number);
        } else if (out.tcp && word.rfind("hold=", 0) == 0 && out.hold_ms == 0 && value(5, 24, 60000)) {
            out.hold_ms = static_cast<std::uint32_t>(number);
        } else {
            return false;
        }
    }
    // The FEC, the fragment size, the spreading and the addresses are part of PFT.
    return out.pft || (out.fec < 0 && out.mtu == 0 && out.spread_ms == 0 && !out.addressed);
}

// The "destination.N" and "destination.N.enabled" lines of a settings file.
class DestinationLines {
public:
    static bool mine(std::string_view key) { return key.rfind("destination.", 0) == 0; }

    bool take(const std::string& key, const std::string& value) {
        unsigned long number = 0;
        if (key.size() > 20 && key.compare(key.size() - 8, 8, ".enabled") == 0) {
            bool on = false;
            return synwave::mux::detail::to_unsigned(std::string_view(key).substr(12, key.size() - 20), 10, number) &&
                   number >= 1 && number <= kMaxDestinations && synwave::mux::detail::to_bool(value, on) &&
                   switches_.emplace(static_cast<unsigned>(number), on).second;
        }
        Destination d;
        if (!synwave::mux::detail::to_unsigned(std::string_view(key).substr(12), 10, number) || number < 1 ||
            number > kMaxDestinations || !parse_destination(value, d)) {
            return false;
        }
        d.id = static_cast<unsigned>(number);
        for (const Destination& other : found_) {
            if (other.id == d.id) {
                return false;
            }
        }
        found_.push_back(d);
        return true;
    }

    // An empty string and the list, or the problem.
    std::string finish(std::vector<Destination>& out) {
        for (const auto& entry : switches_) {
            bool found = false;
            for (Destination& d : found_) {
                if (d.id == entry.first) {
                    d.enabled = entry.second;
                    found = true;
                }
            }
            if (!found) {
                return "destination." + std::to_string(entry.first) + ".enabled needs a destination." + std::to_string(entry.first);
            }
        }
        out = found_;
        return std::string();
    }

private:
    std::vector<Destination> found_;
    std::map<unsigned, bool> switches_;
};

inline edi::OutputConfig output_settings(const Destination& d) {
    edi::OutputConfig settings;
    settings.udp_enabled = !d.tcp;
    settings.udp_address = d.address;
    settings.udp_port = d.port;
    settings.pft_enabled = d.pft;
    settings.pft.fec = d.fec >= 0;
    settings.pft.recoverable = d.fec > 0 ? static_cast<unsigned>(d.fec) : 0;
    if (d.mtu != 0) {
        settings.pft.mtu = d.mtu;
    }
    settings.pft.addressed = d.addressed;
    settings.pft.source = d.source;
    settings.pft.destination = d.target;
    return settings;
}

// One destination at work. It takes one AF packet for each 24 ms.
class Output {
public:
    explicit Output(const Destination& spec) : spec_(spec) {}
    Output(const Output&) = delete;
    Output& operator=(const Output&) = delete;

    // Opens what an enabled destination needs. An empty string on success.
    std::string open() {
        if (!spec_.enabled) {
            return std::string();
        }
        if (spec_.tcp) {
            return tcp_.open(spec_.address, spec_.port) ? std::string() : "bad address";
        }
        return udp_.open(output_settings(spec_));
    }

    // Switches it on or off while running: sockets are new, the numbering of its fragments goes on.
    std::string set(bool on) {
        if (on == spec_.enabled) {
            return std::string();
        }
        udp_.close();
        tcp_.close();
        held_.clear();
        later_.clear();
        spec_.enabled = on;
        const std::string problem = open();
        if (!problem.empty()) {
            spec_.enabled = false;
        }
        return problem;
    }

    // Starts or completes a TCP connection.
    void maintain(std::int64_t now_ms) { tcp_.maintain(now_ms); }

    // Writes what is waiting on a TCP connection.
    void flush() { tcp_.flush(); }

    void send(const Bytes& af) {
        if (!spec_.enabled) {
            return;
        }
        if (spec_.tcp) {
            send_tcp(af);
            return;
        }
        std::vector<Bytes> datagrams;
        if (spec_.pft) {
            datagrams = pft::fragment(output_settings(spec_).pft, af, pseq_++);
            if (datagrams.empty()) {
                ++errors_;
            }
        } else {
            datagrams.push_back(af);
        }
        const std::size_t steps = spec_.spread_ms / kPacketMs;  // packets after this one that carry part of it
        if (steps == 0) {
            for (const Bytes& datagram : datagrams) {
                transmit(datagram);
            }
            return;
        }
        later_.resize(steps + 1);
        for (std::size_t i = 0; i < datagrams.size(); ++i) {
            later_[i * (steps + 1) / datagrams.size()].push_back(std::move(datagrams[i]));
        }
        for (const Bytes& datagram : later_.front()) {
            transmit(datagram);
        }
        later_.pop_front();
    }

    const Destination& spec() const { return spec_; }
    std::size_t packets() const { return packets_; }
    std::size_t errors() const { return errors_; }  // datagrams the system did not take
    bool alarm() const { return spec_.tcp && spec_.enabled && !tcp_.connected(); }

    // For the state.
    std::string json() const {
        std::ostringstream out;
        out << "{\"destination\":" << spec_.id << ",\"kind\":\"" << (spec_.tcp ? "tcp" : "udp")
            << "\",\"enabled\":" << (spec_.enabled ? "true" : "false") << ",\"packets\":" << packets_;
        if (spec_.tcp) {
            out << ",\"connected\":" << (tcp_.connected() ? "true" : "false") << ",\"connections\":" << tcp_.connections()
                << ",\"discarded\":" << discarded_ << ",\"held\":" << held_.size();
        } else {
            out << ",\"errors\":" << errors_ << ",\"fec\":" << spec_.fec << ",\"spread_ms\":" << spec_.spread_ms;
        }
        out << "}";
        return out.str();
    }

private:
    void transmit(const Bytes& datagram) { ++(udp_.send(datagram) ? packets_ : errors_); }

    void send_tcp(const Bytes& af) {
        if (tcp_.connected()) {
            for (const Bytes& kept : held_) {  // what the cut left behind goes first
                tcp_.send(kept);
                ++packets_;
            }
            held_.clear();
            tcp_.send(af);
            ++packets_;
        } else if (spec_.hold_ms != 0) {
            held_.push_back(af);
            if (held_.size() > spec_.hold_ms / kPacketMs) {
                held_.pop_front();
                ++discarded_;
            }
        } else {
            ++discarded_;
        }
    }

    Destination spec_;
    udp::Sender udp_;
    net::TcpClient tcp_;
    std::deque<Bytes> held_;                 // kept for hold_ms
    std::deque<std::vector<Bytes>> later_;  // fragments of earlier packets, by the packet they leave with
    std::size_t packets_ = 0;  // datagrams sent, or AF packets written to a TCP connection
    std::size_t errors_ = 0;
    std::size_t discarded_ = 0;  // AF packets made while there was no TCP connection
    std::uint16_t pseq_ = 0;
};

}  // namespace synwave::mux::out
