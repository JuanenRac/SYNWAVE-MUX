// =============================================================================
// SYNWAVE - include/synwave/edi_forward.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "synwave/destination.hpp"
#include "synwave/edi_out.hpp"
#include "synwave/redundancy.hpp"
#include "synwave/stream.hpp"

namespace synwave::mux::forward {

// Forwarding of one EDI stream: it is taken from UDP (AF packets or PFT fragments, over one or two paths) or from TCP (AF
// packets), and sent on over UDP, with or without PFT, and over TCP. The AF packets go out byte for byte, so the sequence
// numbers, the FIC, the time stamps and the data are those of the source; only the PFT layer is made anew. A damaged packet
// is not forwarded. Every input and output is off unless the settings turn it on; nothing is emitted.

using Bytes = std::vector<std::uint8_t>;

enum class InputKind { None, Udp, TcpConnect, TcpListen };

struct Endpoint {
    std::string address;
    std::uint32_t port = 0;  // 0 means not set
};

struct ForwardConfig {
    InputKind input = InputKind::None;
    Endpoint source;
    Endpoint second_source;  // a second UDP path of the same source
    std::uint32_t redundancy_window = 8;
    edi::OutputConfig output;  // UDP and PFT
    Endpoint tcp_listen;       // serves the AF packets to the programs that connect
    Endpoint tcp_connect;      // pushes the AF packets to a server
    std::vector<out::Destination> destinations;  // destination.N, as in the multiplexer
    std::uint32_t reorder_window = 0;  // one UDP path: packets held for a missing or late one; 0 none
    std::string status_file;
    std::uint32_t status_interval_ms = 1000;
    std::uint64_t max_packets = 0;  // 0 runs until stopped
};

namespace detail {

inline bool endpoint(std::string_view text, Endpoint& out) {
    const std::size_t colon = text.rfind(':');
    unsigned long port = 0;
    if (colon == std::string_view::npos || colon == 0 || !synwave::mux::detail::to_unsigned(text.substr(colon + 1), 10, port) ||
        port == 0 || port > 65535) {
        return false;
    }
    Endpoint found{std::string(text.substr(0, colon)), static_cast<std::uint32_t>(port)};
    sockaddr_in ignored{};
    if (!udp::detail::endpoint(found.address, found.port, ignored)) {
        return false;
    }
    out = std::move(found);
    return true;
}

// An input: also "[IPv6]:port" and, for datagrams, a multicast group to join (see udp::Address).
inline bool input_endpoint(std::string_view text, Endpoint& out, bool datagrams) {
    Endpoint found;
    udp::Address address;
    if (!udp::split_endpoint(text, found.address, found.port) || found.port == 0 ||
        !udp::resolve(found.address, found.port, address) || (address.multicast && !datagrams)) {
        return false;
    }
    out = std::move(found);
    return true;
}

// True when what is sent to `to` would arrive at what listens on `on` of this computer.
inline bool returns(const Endpoint& to, const Endpoint& on) {
    const std::string heard = udp::bare_address(on.address);
    return on.port != 0 && to.port == on.port &&
           (to.address == heard || (heard == "0.0.0.0" && to.address.rfind("127.", 0) == 0));
}

}  // namespace detail

// Reads "key = value" lines ('#' starts a comment line). An empty string on success; otherwise `config` is left unchanged
// and the string names the line and the problem. See docs/examples/ediforward.conf.
inline std::string parse_forward_config(std::string_view text, ForwardConfig& config) {
    ForwardConfig c;
    std::string output_lines;  // the keys of the UDP output are read by its own parser
    out::DestinationLines destinations;
    std::istringstream lines{std::string(text)};
    std::string raw;
    std::size_t number = 0;
    while (std::getline(lines, raw)) {
        ++number;
        const std::string_view line = synwave::mux::detail::trim(raw);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(number) + ": ";
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            return where + "expected key = value";
        }
        const std::string key(synwave::mux::detail::trim(line.substr(0, equals)));
        const std::string value(synwave::mux::detail::trim(line.substr(equals + 1)));
        const std::string_view view(value);
        unsigned long whole = 0;
        bool ok = true;
        if (key.rfind("udp_", 0) == 0 || key.rfind("udp2_", 0) == 0 || key.rfind("pft_", 0) == 0) {
            output_lines += std::string(line) + "\n";
        } else if (key == "input") {
            if (value.rfind("udp:", 0) == 0) {
                c.input = InputKind::Udp;
                ok = detail::input_endpoint(view.substr(4), c.source, value.front() == 'u');
            } else if (value.rfind("tcp:", 0) == 0) {
                c.input = InputKind::TcpConnect;
                ok = detail::input_endpoint(view.substr(4), c.source, value.front() == 'u');
            } else if (value.rfind("tcp-listen:", 0) == 0) {
                c.input = InputKind::TcpListen;
                ok = detail::input_endpoint(view.substr(11), c.source, false);
            } else {
                ok = false;
            }
        } else if (key == "input2") {
            ok = value.rfind("udp:", 0) == 0 && detail::input_endpoint(view.substr(4), c.second_source, true);
        } else if (key == "redundancy_window") {
            ok = synwave::mux::detail::to_unsigned(view, 10, whole) && whole <= 64;
            c.redundancy_window = static_cast<std::uint32_t>(whole);
        } else if (out::DestinationLines::mine(key)) {
            ok = destinations.take(key, value);
        } else if (key == "reorder_window") {
            ok = synwave::mux::detail::to_unsigned(view, 10, whole) && whole <= 64;
            c.reorder_window = static_cast<std::uint32_t>(whole);
        } else if (key == "tcp_listen") {
            ok = detail::endpoint(view, c.tcp_listen);
        } else if (key == "tcp_connect") {
            ok = detail::endpoint(view, c.tcp_connect);
        } else if (key == "status_file") {
            c.status_file = value;
        } else if (key == "status_interval_ms") {
            ok = synwave::mux::detail::to_unsigned(view, 10, whole) && whole >= 100 && whole <= 60000;
            c.status_interval_ms = static_cast<std::uint32_t>(whole);
        } else if (key == "max_packets") {
            ok = synwave::mux::detail::to_unsigned(view, 10, whole);
            c.max_packets = whole;
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    const std::string problem = edi::parse_output_config(output_lines, c.output);
    if (!problem.empty()) {
        return "UDP output: " + problem;
    }
    if (c.input == InputKind::None) {
        return "input is missing";
    }
    if (c.second_source.port != 0 && c.input != InputKind::Udp) {
        return "input2 needs a udp input";
    }
    // A stream sent back to where it is read from would go round for ever.
    const bool udp_in = c.input == InputKind::Udp;
    const Endpoint first{c.output.udp_address, c.output.udp_enabled ? c.output.udp_port : 0};
    const Endpoint second{c.output.udp2_address, c.output.udp_enabled ? c.output.udp2_port : 0};
    const bool udp_loop = udp_in && (detail::returns(first, c.source) || detail::returns(first, c.second_source) ||
                                     detail::returns(second, c.source) || detail::returns(second, c.second_source));
    const bool listen_loop = c.input == InputKind::TcpListen && detail::returns(c.tcp_connect, c.source);
    const bool connect_loop = c.input == InputKind::TcpConnect && detail::returns(c.source, c.tcp_listen);
    if (udp_loop || listen_loop || connect_loop || detail::returns(c.tcp_connect, c.tcp_listen)) {
        return "an output leads back to the input";
    }
    if (const std::string wrong = destinations.finish(c.destinations); !wrong.empty()) {
        return wrong;
    }
    for (const out::Destination& d : c.destinations) {
        const Endpoint to{d.address, d.port};
        const bool back = d.tcp ? (c.input == InputKind::TcpListen && detail::returns(to, c.source)) || detail::returns(to, c.tcp_listen)
                                : udp_in && (detail::returns(to, c.source) || detail::returns(to, c.second_source));
        if (back) {
            return "destination." + std::to_string(d.id) + " leads back to the input";
        }
    }
    config = std::move(c);
    return std::string();
}

// True for exactly one AF packet whose length is right and, when it says it has a CRC, whose CRC is right.
inline bool forwardable(const Bytes& packet) {
    if (packet.size() < edi::kAfHeaderBytes + edi::kCrcBytes || packet[0] != 'A' || packet[1] != 'F' ||
        edi::detail_edi::be32(packet.data() + 2) != packet.size() - edi::kAfHeaderBytes - edi::kCrcBytes) {
        return false;
    }
    return (packet[8] & 0x80) == 0 || link::sound_af(packet);
}

struct ForwardStats {
    std::size_t forwarded = 0;    // AF packets sent on
    std::size_t rejected = 0;     // damaged AF packets, not sent on
    std::size_t send_errors = 0;  // datagrams the system did not take
};

// The caller owns the clock and calls poll() a few times for each frame (tools/synwave_ediforward.cpp does it).
class Forwarder {
public:
    // An empty string on success; otherwise the problem and nothing runs.
    std::string open(const ForwardConfig& config) {
        config_ = config;
        link::ReceiverConfig receiving;
        receiving.two_paths = config.second_source.port != 0;
        receiving.ordered = config.input == InputKind::Udp && config.reorder_window != 0;
        receiving.window = receiving.two_paths ? std::max(config.redundancy_window, config.reorder_window) : config.reorder_window;
        receiver_ = link::Receiver(receiving);
        stats_ = ForwardStats();
        splitter_.reset();
        const Endpoint& in = config.source;
        if (config.input == InputKind::Udp) {
            if (!udp_.open(in.address, in.port)) {
                return "cannot listen on UDP port " + std::to_string(in.port);
            }
            if (receiving.two_paths && !udp_second_.open(config.second_source.address, config.second_source.port)) {
                return "cannot listen on UDP port " + std::to_string(config.second_source.port);
            }
        } else if (config.input == InputKind::TcpListen) {
            if (!source_.open(in.address, in.port)) {
                return "cannot listen on TCP port " + std::to_string(in.port);
            }
        } else if (config.input == InputKind::TcpConnect) {
            if (!upstream_.open(in.address, in.port)) {
                return "input is not an IPv4 address and port";
            }
        } else {
            return "input is missing";
        }
        if (config.tcp_listen.port != 0 && !fanout_.open(config.tcp_listen.address, config.tcp_listen.port)) {
            return "cannot listen on TCP port " + std::to_string(config.tcp_listen.port);
        }
        if (config.tcp_connect.port != 0 && !push_.open(config.tcp_connect.address, config.tcp_connect.port)) {
            return "tcp_connect is not an IPv4 address and port";
        }
        outputs_.clear();
        for (const out::Destination& d : config.destinations) {
            auto output = std::make_unique<out::Output>(d);
            const std::string wrong = output->open();
            if (!wrong.empty()) {
                return "destination." + std::to_string(d.id) + ": " + wrong;
            }
            outputs_.push_back(std::move(output));
        }
        std::string problem = sender_.open(config.output);
        if (!problem.empty()) {
            return problem;
        }
        edi::OutputConfig second = config.output;
        second.udp_enabled = config.output.udp_enabled && config.output.udp2_port != 0;
        second.udp_address = config.output.udp2_address;
        second.udp_port = config.output.udp2_port;
        problem = sender_second_.open(second);
        return problem.empty() ? problem : "second path: " + problem;
    }

    // Takes what has arrived and sends it on. Never waits.
    void poll(std::int64_t now_ms) {
        push_.maintain(now_ms);
        for (auto& output : outputs_) {
            output->maintain(now_ms);
        }
        std::vector<Bytes> delivered;
        if (config_.input == InputKind::Udp) {
            receive_udp(delivered, now_ms);
        } else {
            receive_tcp(delivered, now_ms);
        }
        for (const Bytes& packet : delivered) {
            forward(packet);
        }
        fanout_.send(Bytes());  // takes new programs and writes what is waiting
        push_.flush();
        for (auto& output : outputs_) {
            output->flush();
        }
    }

    const ForwardStats& stats() const { return stats_; }
    const link::Receiver& receiver() const { return receiver_; }
    const net::TcpFanout& fanout() const { return fanout_; }
    bool pushing() const { return push_.connected(); }
    bool input_connected() const {
        return config_.input == InputKind::TcpListen    ? source_.connected()
               : config_.input == InputKind::TcpConnect ? upstream_.connected()
                                                        : config_.input == InputKind::Udp;
    }
    bool done() const { return config_.max_packets != 0 && stats_.forwarded >= config_.max_packets; }

    // The state as one line of JSON, for the status file.
    std::string status() const {
        std::ostringstream out;
        const link::SequenceStats& s = receiver_.stats();
        out << "{\"service\":\"synwave-ediforward\",\"forwarded\":" << stats_.forwarded << ",\"rejected\":" << stats_.rejected
            << ",\"send_errors\":" << stats_.send_errors << ",\"input_connected\":" << (input_connected() ? "true" : "false")
            << ",\"seq_lost\":" << s.lost << ",\"seq_duplicated\":" << s.duplicated << ",\"seq_reordered\":" << s.reordered
            << ",\"seq_restarts\":" << s.restarts << ",\"tcp_clients\":" << fanout_.clients()
            << ",\"tcp_clients_dropped\":" << fanout_.dropped() << ",\"tcp_connected\":" << (push_.connected() ? "true" : "false")
            << ",\"pft_recovered_fragments\":" << receiver_.pft_recovered() << ",\"pft_lost_packets\":" << receiver_.pft_lost()
            << ",\"destinations\":[";
        for (std::size_t i = 0; i < outputs_.size(); ++i) {
            out << (i == 0 ? "" : ",") << outputs_[i]->json();
        }
        out << "]}\n";
        return out.str();
    }

private:
    static constexpr std::int64_t kQuietMs = 500;  // then what waits for a missing packet is let go

    void receive_udp(std::vector<Bytes>& delivered, std::int64_t now_ms) {
        Bytes datagram;
        bool more = true;
        for (unsigned i = 0; i < 256 && more; ++i) {
            more = false;
            if (udp_.receive(datagram)) {
                receiver_.feed(0, datagram, delivered);
                last_data_ms_ = now_ms;
                more = true;
            }
            if (udp_second_.receive(datagram)) {
                receiver_.feed(1, datagram, delivered);
                last_data_ms_ = now_ms;
                more = true;
            }
        }
        if (now_ms - last_data_ms_ >= kQuietMs) {
            receiver_.flush(delivered);
        }
    }

    void receive_tcp(std::vector<Bytes>& delivered, std::int64_t now_ms) {
        Bytes data;
        std::size_t connections = 0;
        if (config_.input == InputKind::TcpListen) {
            source_.poll(data);
            connections = source_.connections();
        } else {
            upstream_.maintain(now_ms);
            upstream_.receive(data);
            connections = upstream_.connections();
        }
        if (connections != connections_) {  // a new connection starts at its own first packet
            connections_ = connections;
            splitter_.reset();
        }
        std::vector<Bytes> packets;
        splitter_.push(data, packets);
        for (const Bytes& packet : packets) {
            receiver_.feed(0, packet, delivered);
        }
    }

    void forward(const Bytes& packet) {
        if (!forwardable(packet)) {
            ++stats_.rejected;
            return;
        }
        if (config_.max_packets != 0 && stats_.forwarded >= config_.max_packets) {
            return;
        }
        ++stats_.forwarded;
        fanout_.send(packet);
        push_.send(packet);
        for (auto& output : outputs_) {
            output->send(packet);
        }
        if (!sender_.is_open()) {
            return;
        }
        std::vector<Bytes> datagrams;
        if (config_.output.pft_enabled) {
            datagrams = pft::fragment(config_.output.pft, packet, pseq_++);
        } else {
            datagrams.push_back(packet);
        }
        if (datagrams.empty()) {
            ++stats_.send_errors;
        }
        for (const Bytes& datagram : datagrams) {
            if (!sender_.send(datagram)) {
                ++stats_.send_errors;
            }
            if (sender_second_.is_open() && !sender_second_.send(datagram)) {
                ++stats_.send_errors;
            }
        }
    }

    ForwardConfig config_;
    std::vector<std::unique_ptr<out::Output>> outputs_;
    link::Receiver receiver_;
    net::UdpSource udp_;
    net::UdpSource udp_second_;
    net::TcpSource source_;
    net::TcpClient upstream_;
    net::AfSplitter splitter_;
    net::TcpFanout fanout_;
    net::TcpClient push_;
    udp::Sender sender_;
    udp::Sender sender_second_;
    ForwardStats stats_;
    std::int64_t last_data_ms_ = 0;
    std::size_t connections_ = 0;
    std::uint16_t pseq_ = 0;
};

}  // namespace synwave::mux::forward
