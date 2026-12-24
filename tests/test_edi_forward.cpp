// =============================================================================
// SYNWAVE - tests/test_edi_forward.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Forwarding of EDI over the loopback address only, with invented frames.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "synwave/edi_forward.hpp"

#include "check.hpp"

using namespace synwave::mux;
using forward::Bytes;

namespace {

Bytes packet_of(std::uint16_t sequence, std::uint8_t value) {
    dab::LogicalFrame frame;
    frame.fic.assign(96, 0);
    frame.streams.push_back({1, 0, 0x22, Bytes(192, value)});
    return edi::write_af(frame, sequence);
}

void rest() { std::this_thread::sleep_for(std::chrono::milliseconds(2)); }

// A port that was free a moment ago, for the sockets the forwarder has to be told about.
std::uint32_t free_port() {
    udp::Receiver probe;
    probe.open();
    return probe.port();
}

std::string at(std::uint32_t port) { return "127.0.0.1:" + std::to_string(port); }

int test_settings() {
    forward::ForwardConfig c;
    CHECK(forward::parse_forward_config("input = udp:127.0.0.1:12000\n", c).empty());
    CHECK(c.input == forward::InputKind::Udp && !c.output.udp_enabled && c.tcp_listen.port == 0 && c.tcp_connect.port == 0);
    CHECK(forward::parse_forward_config("input = tcp:127.0.0.1:9100\ntcp_listen = 127.0.0.1:9200\n", c).empty());
    CHECK(c.input == forward::InputKind::TcpConnect);
    CHECK(forward::parse_forward_config("input = tcp-listen:127.0.0.1:9100\ntcp_connect = 127.0.0.1:9201\n", c).empty());
    CHECK(c.input == forward::InputKind::TcpListen);
    const forward::ForwardConfig before = c;
    for (const char* bad :
         {"", "input = silence", "input = udp:host:1", "input = udp:127.0.0.1:0", "x = 1\ninput = udp:127.0.0.1:1",
          "input = tcp:127.0.0.1:1\ninput2 = udp:127.0.0.1:2", "input = udp:127.0.0.1:1\nudp_enabled = true",
          "input = udp:127.0.0.1:1\nudp_enabled = true\nudp_port = 1",
          "input = udp:0.0.0.0:1\nudp_enabled = true\nudp_port = 1",
          "input = udp:127.0.0.1:1\ninput2 = udp:127.0.0.1:2\nudp_enabled = true\nudp_port = 3\nudp2_port = 2",
          "input = tcp:127.0.0.1:1\ntcp_listen = 127.0.0.1:1", "input = tcp-listen:127.0.0.1:1\ntcp_connect = 127.0.0.1:1",
          "input = udp:127.0.0.1:1\ntcp_listen = 127.0.0.1:2\ntcp_connect = 127.0.0.1:2"}) {
        CHECK(!forward::parse_forward_config(bad, c).empty());
    }
    CHECK(c.tcp_connect.port == before.tcp_connect.port);
    return 0;
}

int test_example() {
    std::ifstream in(std::filesystem::path(SYNWAVE_MUX_EXAMPLES) / "ediforward.conf", std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    forward::ForwardConfig c;
    CHECK(forward::parse_forward_config(text, c).empty());
    CHECK(!c.output.udp_enabled && c.tcp_listen.port == 0 && c.tcp_connect.port == 0);
    return 0;
}

int test_forwardable() {
    Bytes good = packet_of(1, 7);
    CHECK(forward::forwardable(good));
    Bytes damaged = good;
    damaged[20] ^= 0x01;
    CHECK(!forward::forwardable(damaged));
    Bytes without_crc = good;
    without_crc[8] = 0x10;
    CHECK(forward::forwardable(without_crc));
    without_crc.pop_back();
    CHECK(!forward::forwardable(without_crc));
    return 0;
}

// UDP with PFT and Reed-Solomon in, plain AF and new PFT fragments out; the AF packets are the same bytes.
int test_udp(bool pft_out) {
    udp::Receiver sink;
    CHECK(sink.open(0, "127.0.0.1", 200));
    const std::uint32_t port = free_port();
    forward::ForwardConfig c;
    CHECK(forward::parse_forward_config("input = udp:" + at(port) + "\nudp_enabled = true\nudp_port = " +
                                            std::to_string(sink.port()) + (pft_out ? "\npft_enabled = true\npft_mtu = 100\n" : "\n"),
                                        c)
              .empty());
    forward::Forwarder relay;
    CHECK(relay.open(c).empty());

    edi::OutputConfig source;
    source.udp_enabled = true;
    source.udp_port = port;
    udp::Sender sender;
    CHECK(sender.open(source).empty());
    pft::Options protection;
    protection.fec = true;
    protection.recoverable = 1;
    protection.mtu = 120;
    pft::Reassembler reassembler;
    for (std::uint16_t n = 0; n < 5; ++n) {
        const Bytes packet = packet_of(n, static_cast<std::uint8_t>(n + 1));
        std::vector<Bytes> fragments = pft::fragment(protection, packet, n);
        CHECK(fragments.size() > 2);
        fragments.erase(fragments.begin() + 1);  // one fragment lost on the way
        for (const Bytes& fragment : fragments) {
            CHECK(sender.send(fragment));
        }
        for (int i = 0; i < 500 && relay.stats().forwarded <= n; ++i) {
            relay.poll(i);
            rest();
        }
        CHECK(relay.stats().forwarded == n + 1U);
        Bytes datagram;
        Bytes received;
        while (received.empty()) {
            CHECK(sink.receive(datagram));
            if (!pft_out) {
                received = datagram;
            } else {
                const pft::Result result = reassembler.feed(datagram);
                if (result.status == pft::Status::Complete) {
                    received = result.packet;
                }
            }
        }
        CHECK(received == packet);
    }
    CHECK(relay.stats().rejected == 0 && relay.stats().send_errors == 0);

    Bytes damaged = packet_of(5, 9);
    damaged[20] ^= 0x01;
    CHECK(sender.send(damaged));
    for (int i = 0; i < 500 && relay.stats().rejected == 0; ++i) {
        relay.poll(i);
        rest();
    }
    CHECK(relay.stats().rejected == 1 && relay.stats().forwarded == 5);
    CHECK(relay.status().find("\"forwarded\":5,\"rejected\":1,") != std::string::npos);
    return 0;
}

// A TCP server gives the stream to the forwarder, which pushes it to another server and serves it to a client.
int test_tcp() {
    net::TcpFanout origin;
    CHECK(origin.open("127.0.0.1", 0));
    net::TcpSource destination;
    CHECK(destination.open("127.0.0.1", 0));
    const std::uint32_t served = free_port();
    forward::ForwardConfig c;
    CHECK(forward::parse_forward_config("input = tcp:" + at(origin.port()) + "\ntcp_connect = " + at(destination.port()) +
                                            "\ntcp_listen = " + at(served) + "\n",
                                        c)
              .empty());
    forward::Forwarder relay;
    CHECK(relay.open(c).empty());
    net::TcpClient listener;
    CHECK(listener.open("127.0.0.1", served));

    Bytes pushed;
    Bytes heard;
    for (int i = 0; i < 1000 && !(relay.input_connected() && relay.pushing() && listener.connected() &&
                                  origin.clients() == 1 && relay.fanout().clients() == 1);
         ++i) {
        relay.poll(i);
        listener.maintain(i);
        origin.send(Bytes());
        destination.poll(pushed);
        rest();
    }
    CHECK(relay.input_connected() && relay.pushing() && relay.fanout().clients() == 1 && origin.clients() == 1);

    Bytes expected;
    for (std::uint16_t n = 0; n < 4; ++n) {
        const Bytes packet = packet_of(n, static_cast<std::uint8_t>(n));
        expected.insert(expected.end(), packet.begin(), packet.end());
        origin.send(packet);
    }
    for (int i = 1000; i < 2000 && (pushed.size() < expected.size() || heard.size() < expected.size()); ++i) {
        relay.poll(i);
        origin.send(Bytes());
        destination.poll(pushed);
        listener.receive(heard);
        rest();
    }
    CHECK(pushed == expected);
    CHECK(heard == expected);
    CHECK(relay.stats().forwarded == 4);

    // The origin goes away and comes back: the forwarder connects again by itself.
    const std::uint32_t port = origin.port();
    origin.close();
    for (int i = 2000; i < 2500 && relay.input_connected(); ++i) {
        relay.poll(i);
        rest();
    }
    CHECK(!relay.input_connected());
    CHECK(origin.open("127.0.0.1", port));
    for (int i = 0; i < 2000 && !relay.input_connected(); ++i) {
        relay.poll(4000 + i * 10);
        origin.send(Bytes());
        rest();
    }
    CHECK(relay.input_connected());
    return 0;
}

}  // namespace

int main() {
    if (test_settings() != 0 || test_example() != 0 || test_forwardable() != 0 || test_udp(false) != 0 || test_udp(true) != 0 ||
        test_tcp() != 0) {
        return 1;
    }
    std::printf("PASS test_edi_forward\n");
    return 0;
}
