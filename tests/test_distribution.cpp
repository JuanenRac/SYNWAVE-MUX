// =============================================================================
// SYNWAVE - tests/test_distribution.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// EDI distribution and its recovery (spread fragments, reordering, forwarder destinations, TCP hold), the time in MNSC,
// the TAI-UTC bulletin and the remote settings. Loopback address only.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "synwave/destination.hpp"
#include "synwave/edi_forward.hpp"
#include "synwave/service.hpp"

#include "check.hpp"

using namespace synwave::mux;
using Bytes = std::vector<std::uint8_t>;

namespace {

void pause() { std::this_thread::sleep_for(std::chrono::milliseconds(2)); }

// The AF packets of `count` frames of a multiplex of two sub-channels.
std::vector<Bytes> af_packets(unsigned count) {
    fic::Ensemble e;
    e.eid = 0x4FFF;
    e.label = "Distribution";
    e.sub_channels = {{1, 64, 3}, {5, 48, 1}};
    e.services = {{0x4001, "One", "", {{1, fic::kAsctyDabPlus}}}, {0x4002, "Two", "", {{5, fic::kAsctyDabPlus}}}};
    dab::Multiplexer mux;
    std::vector<Bytes> out;
    if (!mux.configure(e).empty()) {
        return out;
    }
    edi::Packetizer packetizer{edi::OutputConfig()};
    for (unsigned n = 0; n < count; ++n) {
        mux.push(1, Bytes(192, static_cast<std::uint8_t>(n)));
        mux.push(5, Bytes(144, static_cast<std::uint8_t>(n + 100)));
        dab::LogicalFrame frame;
        mux.next(frame);
        out.push_back(packetizer.packetize(frame).front());
    }
    return out;
}

int destination_settings() {
    out::Destination d;
    CHECK(out::parse_destination("udp:127.0.0.1:9 pft fec=2 mtu=200 spread=96 source=7 dest=9", d));
    CHECK(d.pft && d.fec == 2 && d.mtu == 200 && d.spread_ms == 96 && d.addressed && d.source == 7 && d.target == 9);
    for (const char* bad : {"udp:127.0.0.1:9 spread=48", "udp:127.0.0.1:9 pft spread=25", "udp:127.0.0.1:9 pft spread=168",
                            "udp:127.0.0.1:9 mtu=200", "udp:127.0.0.1:9 pft mtu=10", "udp:127.0.0.1:9 source=1",
                            "tcp:127.0.0.1:9 spread=48", "tcp:127.0.0.1:9 mtu=200"}) {
        out::Destination other;
        CHECK(!out::parse_destination(bad, other));
    }
    return 0;
}

// How many fragments a packet makes with the protection of the test.
std::size_t datagrams_of_one(const Bytes& packet) {
    pft::Options options;
    options.fec = true;
    options.recoverable = 2;
    options.mtu = 120;
    return pft::fragment(options, packet, 0).size();
}

// What one destination sends for those packets, datagram by datagram.
int datagrams_of(const std::string& options, const std::vector<Bytes>& packets, std::vector<Bytes>& datagrams) {
    net::UdpSource receiver;
    CHECK(receiver.open("127.0.0.1", 0));
    out::Destination d;
    CHECK(out::parse_destination("udp:127.0.0.1:" + std::to_string(receiver.port()) + " " + options, d));
    d.enabled = true;
    out::Output output(d);
    CHECK(output.open().empty());
    Bytes datagram;
    for (const Bytes& packet : packets) {
        output.send(packet);
        while (receiver.receive(datagram)) {
            datagrams.push_back(datagram);
        }
    }
    pause();
    while (receiver.receive(datagram)) {
        datagrams.push_back(datagram);
    }
    CHECK(datagrams.size() == output.packets() && output.errors() == 0);
    return 0;
}

// A burst of four lost datagrams takes four fragments of one packet, more than the FEC can make up for; spread over five
// packet times it takes at most two of each, and nothing is lost.
int burst_recovery() {
    const std::vector<Bytes> packets = af_packets(60);
    CHECK(packets.size() == 60);
    for (const bool spread : {false, true}) {
        std::vector<Bytes> datagrams;
        CHECK(datagrams_of(spread ? "pft fec=2 mtu=120 spread=96" : "pft fec=2 mtu=120", packets, datagrams) == 0);
        const std::size_t per_packet = datagrams_of_one(packets.front());
        CHECK(per_packet >= 7);
        const std::size_t burst = 10 * per_packet;  // the first fragments of a packet time
        datagrams.erase(datagrams.begin() + static_cast<std::ptrdiff_t>(burst),
                        datagrams.begin() + static_cast<std::ptrdiff_t>(burst + 4));
        link::ReceiverConfig config;
        config.ordered = spread;
        link::Receiver receiver(config);
        std::vector<Bytes> delivered;
        for (const Bytes& datagram : datagrams) {
            receiver.feed(0, datagram, delivered);
        }
        receiver.flush(delivered);
        // With spreading the last packets are still on their way when the stream ends.
        const std::size_t whole = spread ? 55 : 59;
        CHECK(delivered.size() >= whole);
        std::size_t at = 0;
        std::size_t missing = 0;
        for (std::size_t i = 0; i < 55; ++i) {
            if (at < delivered.size() && delivered[at] == packets[i]) {
                ++at;
            } else {
                ++missing;
            }
        }
        CHECK(missing == (spread ? 0U : 1U));
        if (spread) {
            CHECK(receiver.pft_recovered() >= 4);
        }
    }
    return 0;
}

int reordering() {
    const std::vector<Bytes> packets = af_packets(12);
    link::ReceiverConfig config;
    config.ordered = true;
    config.window = 4;
    link::Receiver receiver(config);
    std::vector<Bytes> delivered;
    for (const std::size_t i : {0U, 1U, 3U, 2U, 2U, 4U, 6U, 7U, 5U, 8U, 9U, 11U, 10U}) {
        receiver.feed(0, packets[i], delivered);
    }
    CHECK(delivered == packets);
    return 0;
}

int forwarder_destinations() {
    forward::ForwardConfig config;
    CHECK(!forward::parse_forward_config("input = udp:127.0.0.1:39601\ndestination.1 = udp:127.0.0.1:39601\n", config).empty());
    CHECK(!forward::parse_forward_config("input = udp:127.0.0.1:39601\ndestination.2.enabled = on\n", config).empty());
    net::UdpSource udp_receiver;
    CHECK(udp_receiver.open("127.0.0.1", 0));
    std::uint32_t tcp_port = 0;
    {
        net::TcpSource probe;
        CHECK(probe.open("127.0.0.1", 0));
        tcp_port = probe.port();
    }
    CHECK(forward::parse_forward_config("input = udp:127.0.0.1:39601\ndestination.1 = udp:127.0.0.1:" +
                                            std::to_string(udp_receiver.port()) + " pft fec=1\ndestination.1.enabled = on\n" +
                                            "destination.2 = tcp:127.0.0.1:" + std::to_string(tcp_port) +
                                            " hold=60000\ndestination.2.enabled = on\ndestination.3 = udp:127.0.0.1:9\n",
                                        config)
              .empty());
    forward::Forwarder relay;
    CHECK(relay.open(config).empty());
    udp::Sender sender;
    edi::OutputConfig to;
    to.udp_enabled = true;
    to.udp_port = 39601;
    CHECK(sender.open(to).empty());
    const std::vector<Bytes> packets = af_packets(20);
    std::int64_t now = 0;
    for (const Bytes& packet : packets) {
        CHECK(sender.send(packet));
        pause();
        relay.poll(now += 24);
    }
    CHECK(relay.stats().forwarded == 20);
    std::vector<Bytes> rebuilt;
    link::Receiver receiver;
    Bytes datagram;
    while (udp_receiver.receive(datagram)) {
        receiver.feed(0, datagram, rebuilt);
    }
    CHECK(rebuilt == packets);
    // The TCP server starts late: what was made meanwhile is held and arrives.
    net::TcpSource server;
    CHECK(server.open("127.0.0.1", tcp_port));
    Bytes stream;
    for (int i = 0; i < 200; ++i) {
        relay.poll(now += 100);
        server.poll(stream);
        pause();
    }
    CHECK(sender.send(packets.front()));
    for (int i = 0; i < 50; ++i) {
        relay.poll(now += 24);
        server.poll(stream);
        pause();
    }
    net::AfSplitter splitter;
    std::vector<Bytes> pushed;
    splitter.push(stream, pushed);
    CHECK(pushed.size() == 21 && pushed.front() == packets.front() && pushed[19] == packets.back());
    CHECK(relay.status().find("\"destination\":2,\"kind\":\"tcp\",\"enabled\":true") != std::string::npos);
    CHECK(relay.status().find("\"destination\":3,\"kind\":\"udp\",\"enabled\":false,\"packets\":0") != std::string::npos);
    return 0;
}

int time_in_mnsc() {
    const std::int64_t start = 1700000000000LL;  // 2023-11-14 22:13:20 UTC
    CHECK(dab::mnsc_time(0, start) == 0 && dab::mnsc_time(4, start) == 0);
    CHECK(dab::mnsc_time(1, start + 24) == 0xA093);
    CHECK(dab::mnsc_time(2, start + 48) == 0x2214);
    CHECK(dab::mnsc_time(7, start + 72) == 0x1123);
    CHECK(dab::mnsc_time(3, 951782400000LL + 72) == 0x0200);  // 2000-02-29: month 02, year 00
    CHECK(dab::mnsc_time(2, 951782400000LL + 48) == 0x0029);

    dab::LeapBulletin bulletin;
    CHECK(!dab::parse_leap_bulletin("# nothing\n", bulletin));
    CHECK(dab::parse_leap_bulletin("#$ 1\n#@ 4000000000\n2272060800 10 # 1972\n3692217600\t37\t# 1 Jan 2017\n", bulletin));
    CHECK(bulletin.at(0) == 0 && bulletin.at(100000000) == 10 && bulletin.at(1700000000) == 37);
    CHECK(bulletin.expires == 4000000000LL - 2208988800LL);
    return 0;
}

void write_text(const std::filesystem::path& file, const std::string& text) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
}

int service_time_and_settings() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "synwave_mux_distribution";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    write_text(dir / "multiplex.conf", "[ensemble]\nid = 4FFF\nlabel = Time\n[subchannel 1]\nbitrate_kbps = 64\n"
                                       "[service 4001]\nlabel = One\ncomponent = 1 dab+\n");
    write_text(dir / "leap.list", "#@ 4200000000\n3692217600 37 # 2017\n4100000000 38 # an invented later step\n");
    service::ServiceConfig c;
    CHECK(service::parse_service_config("multiplex_file = multiplex.conf\neti_file = out.eti\nmnsc_time = on\n"
                                        "tai_utc_file = leap.list\nstart_time = 1700000000\n",
                                        c)
              .empty());
    service::Service s;
    CHECK(s.open(c, dir.string(), 1700000000000LL).empty());
    for (unsigned n = 0; n < 8; ++n) {
        CHECK(s.tick(s.next_frame_ms()));
    }
    CHECK(s.status(1700000000000LL).find("\"tai_utc\":37,\"tai_bulletin\":\"current\"") != std::string::npos);
    CHECK(s.command("set tai_utc 40", 1700000000000LL).find("\"ok\":false") != std::string::npos);
    CHECK(s.command("set mnsc_time off", 0) == "{\"ok\":true}\n");
    CHECK(s.command("set tist_offset_ms 500", 0) == "{\"ok\":true}\n");
    CHECK(s.command("set tist_offset_ms 600001", 0).find("\"ok\":false") != std::string::npos);
    CHECK(s.command("set reconfiguration maybe", 0).find("\"ok\":false") != std::string::npos);
    CHECK(s.command("set nothing 1", 0).find("\"ok\":false") != std::string::npos);
    CHECK(s.command("settings", 1700000000000LL).find("\"mnsc_time\":false,\"tist_offset_ms\":500,\"tai_utc\":37") !=
          std::string::npos);
    CHECK(s.command("show", 0).find("\"components\":[{\"subchannel\":1,\"packet\":false}]") != std::string::npos);
    CHECK(s.command("packet 1 7 off", 0).find("\"ok\":false") != std::string::npos);
    CHECK(s.tick(s.next_frame_ms()));
    std::ifstream eti(dir / "out.eti", std::ios::binary);
    Bytes frame(dab::kEtiBytes);
    unsigned n = 0;
    std::int64_t first = 0;
    while (eti.read(reinterpret_cast<char*>(frame.data()), static_cast<std::streamsize>(frame.size()))) {
        dab::LogicalFrame read;
        CHECK(dab::read_eti_ni(frame, read));
        const std::int64_t ms = 1700000000000LL - 1700000000000LL % 24 + static_cast<std::int64_t>(n) * 24;
        if (n == 0) {
            first = ms;
        }
        CHECK(read.has_time);
        CHECK(read.mnsc == (n < 8 ? dab::mnsc_time(n % 8U, first + static_cast<std::int64_t>(n) * 24) : 0xFFFFU));
        ++n;
    }
    CHECK(n == 9);
    std::filesystem::remove_all(dir);
    return 0;
}

}  // namespace

int main() {
    return destination_settings() != 0 || burst_recovery() != 0 || reordering() != 0 || forwarder_destinations() != 0 ||
                   time_in_mnsc() != 0 || service_time_and_settings() != 0
               ? 1
               : 0;
}
