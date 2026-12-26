// =============================================================================
// SYNWAVE - tests/test_net_inputs.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Inputs on IPv6 and on multicast groups: the addresses as written, and datagrams and a connection over the loopback.

#include <chrono>
#include <thread>

#include "check.hpp"
#include "synwave/dab_engine.hpp"
#include "synwave/service.hpp"
#include "synwave/stream.hpp"

using namespace synwave::mux;

namespace {

void pause() { std::this_thread::sleep_for(std::chrono::milliseconds(10)); }

// Sends one datagram; a multicast one goes out of the loopback interface and comes back to this computer.
bool send_to(const std::string& address, std::uint32_t port, const net::Bytes& data) {
    udp::Address to;
    if (!udp::resolve(address, port, to)) {
        return false;
    }
    const udp::Handle started = udp::detail::open_socket();
    udp::detail::close_socket(started);
    const udp::Handle handle = socket(to.family(), SOCK_DGRAM, IPPROTO_UDP);
    if (handle == udp::kNone) {
        return false;
    }
    bool ready = true;
    if (to.multicast) {
        const int on = 1;
        ready = setsockopt(handle, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&to.interface4),
                           static_cast<socklen_t>(sizeof(to.interface4))) == 0 &&
                setsockopt(handle, IPPROTO_IP, IP_MULTICAST_LOOP, reinterpret_cast<const char*>(&on), static_cast<socklen_t>(sizeof(on))) == 0;
    }
    const bool sent = ready && sendto(handle, reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), 0,
                                      to.get(), to.length) == static_cast<int>(data.size());
    udp::detail::close_socket(handle);
    return sent;
}

bool arrives(net::UdpSource& source, const net::Bytes& wanted) {
    net::Bytes got;
    for (int i = 0; i < 200; ++i) {
        if (source.receive(got)) {
            return got == wanted;
        }
        pause();
    }
    return false;
}

int addresses() {
    std::string address;
    std::uint32_t port = 0;
    CHECK(udp::split_endpoint("127.0.0.1:12000", address, port) && address == "127.0.0.1" && port == 12000);
    CHECK(udp::split_endpoint("[::1]:12000", address, port) && address == "::1" && port == 12000);
    CHECK(udp::split_endpoint("[ff15::1%2]:5", address, port) && address == "ff15::1%2" && port == 5);
    for (const char* wrong : {"::1:12000", "[127.0.0.1]:5", "[::1]", "127.0.0.1", "127.0.0.1:", "127.0.0.1:70000", "[]:5"}) {
        CHECK(!udp::split_endpoint(wrong, address, port));
    }
    udp::Address found;
    CHECK(udp::resolve("10.0.0.1", 5, found) && found.family() == AF_INET && !found.multicast);
    CHECK(udp::resolve("239.1.2.3", 5, found) && found.multicast);
    CHECK(udp::resolve("239.1.2.3@192.168.1.5", 5, found) && found.multicast);
    CHECK(udp::resolve("2001:db8::1", 5, found) && found.family() == AF_INET6 && !found.multicast);
    CHECK(udp::resolve("ff15::1%3", 5, found) && found.multicast && found.interface6 == 3);
    for (const char* wrong : {"10.0.0.1@127.0.0.1", "239.1.2.3@", "239.1.2.3@host", "ff15::1%", "::g", "localhost", ""}) {
        CHECK(!udp::resolve(wrong, 5, found));
    }
    CHECK(udp::bare_address("239.1.2.3@127.0.0.1") == "239.1.2.3" && udp::bare_address("ff15::1%2") == "ff15::1");
    CHECK(udp::resolve("232.1.2.3~10.0.0.9", 5, found) && found.multicast && found.source_specific);
    CHECK(udp::resolve("232.1.2.3@192.168.1.5~10.0.0.9", 5, found) && found.source_specific);
    CHECK(udp::resolve("ff35::1%3~fd00::2", 5, found) && found.source_specific && found.interface6 == 3);
    CHECK(udp::resolve("239.1.2.3", 5, found) && !found.source_specific);
    for (const char* wrong : {"10.0.0.1~10.0.0.9", "232.1.2.3~", "232.1.2.3~232.1.2.4", "232.1.2.3~0.0.0.0",
                              "232.1.2.3~fd00::2", "ff35::1~10.0.0.9", "ff35::1~::", "ff35::1~ff35::2",
                              "232.1.2.3~10.0.0.9~10.0.0.8"}) {
        CHECK(!udp::resolve(wrong, 5, found));
    }
    CHECK(udp::bare_address("232.1.2.3~10.0.0.9") == "232.1.2.3");
    CHECK(udp::split_endpoint("[ff35::1~fd00::2]:5", address, port) && address == "ff35::1~fd00::2");
    return 0;
}

int settings() {
    service::ServiceConfig c;
    CHECK(service::parse_service_config("multiplex_file = m.conf\ninput.1 = udp:[::1]:5000\ninput2.1 = udp:239.1.2.3@127.0.0.1:5001\n"
                                        "input.2 = tcp:[::]:5002\ninput.3 = udp:[ff15::7%1]:5003\n",
                                        c)
              .empty());
    CHECK(c.inputs.at(1).endpoint.address == "::1" && c.inputs.at(1).second->address == "239.1.2.3@127.0.0.1");
    for (const char* wrong : {"input.1 = tcp:239.1.2.3:5000\n", "input.1 = zmq:[ff15::1]:5000\n", "input.1 = udp:::1:5000\n"}) {
        CHECK(!service::parse_service_config(std::string("multiplex_file = m.conf\n") + wrong, c).empty());
    }
    forward::ForwardConfig f;
    CHECK(forward::parse_forward_config("input = udp:239.1.2.3@127.0.0.1:5000\ninput2 = udp:[::1]:5001\n", f).empty());
    CHECK(!forward::parse_forward_config("input = tcp-listen:239.1.2.3:5000\n", f).empty());
    // what is sent on to the group it is read from would go round for ever
    CHECK(forward::parse_forward_config(
              "input = udp:239.1.2.3@127.0.0.1:5000\nudp_enabled = on\nudp_address = 239.1.2.3\nudp_port = 5000\n", f) ==
          "an output leads back to the input");
    dabengine::Config e;
    CHECK(dabengine::parse_config("input = tcp:[::1]:5000\n", e).empty() && e.source.address == "::1");
    CHECK(dabengine::parse_config("input = udp:[ff15::1]:5000\n", e).empty());
    CHECK(!dabengine::parse_config("input = tcp:239.1.2.3:5000\n", e).empty());
    return 0;
}

int ipv6() {
    net::UdpSource source;
    CHECK(source.open("::1", 0) && source.port() != 0);
    CHECK(send_to("::1", source.port(), {1, 2, 3}));
    CHECK(arrives(source, {1, 2, 3}));

    net::TcpSource server;
    CHECK(server.open("::1", 0));
    net::TcpClient client;
    CHECK(client.open("::1", server.port()));
    net::Bytes got;
    for (int i = 0; i < 200 && got.size() < 3; ++i) {
        client.maintain(i * 10);
        if (client.connected() && i % 20 == 5) {
            client.send({7, 8, 9});
        }
        server.poll(got);
        pause();
    }
    CHECK(got.size() >= 3 && got[0] == 7 && got[2] == 9);
    CHECK(!client.open("239.1.2.3", 5000));
    return 0;
}

// Only the named sender is heard: what comes from the loopback address arrives where that sender is written, not elsewhere.
int source_specific() {
    net::UdpSource wanted;
    CHECK(wanted.open("232.255.83.78@127.0.0.1~127.0.0.1", 0) && wanted.port() != 0);
    net::UdpSource other;
    CHECK(other.open("232.255.83.78@127.0.0.1~127.0.0.2", wanted.port()));
    CHECK(send_to("232.255.83.78@127.0.0.1", wanted.port(), {6}));
    CHECK(arrives(wanted, {6}));
    CHECK(!arrives(other, {6}));
    return 0;
}

int multicast() {
    net::UdpSource first;
    CHECK(first.open("239.255.83.77@127.0.0.1", 0) && first.port() != 0);
    net::UdpSource second;  // two programs of one computer may listen to the same group
    CHECK(second.open("239.255.83.77@127.0.0.1", first.port()));
    CHECK(send_to("239.255.83.77@127.0.0.1", first.port(), {4, 5}));
    CHECK(arrives(first, {4, 5}));
    CHECK(arrives(second, {4, 5}));
    net::TcpSource stream;
    CHECK(!stream.open("239.255.83.77", 0));
    return 0;
}

}  // namespace

int main() {
    CHECK(addresses() == 0);
    CHECK(settings() == 0);
    CHECK(ipv6() == 0);
    CHECK(multicast() == 0);
    CHECK(source_specific() == 0);
    return 0;
}
