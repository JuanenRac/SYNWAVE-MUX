// =============================================================================
// SYNWAVE - tests/test_service.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// The service on a simulated clock: files in a temporary directory and the loopback address only.
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "synwave/service.hpp"

#include "check.hpp"

using namespace synwave::mux;
using service::Bytes;

namespace {

const char* kMultiplex =
    "[ensemble]\nid = 4FFF\nlabel = Lab\ndate_time = on\n[subchannel 1]\nbitrate_kbps = 64\n[subchannel 5]\nbitrate_kbps = 48\n"
    "[service 4001]\nlabel = One\ncomponent = 1 dab+\n[service 4002]\nlabel = Two\ncomponent = 5 dab+\n";

void save(const std::filesystem::path& file, const std::string& text) {
    std::ofstream out(file, std::ios::binary);
    out << text;
}

Bytes load(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// One logical frame of a source as an AF packet: what an encoder sends.
Bytes source_packet(std::uint16_t sequence, std::size_t bytes, std::uint8_t value) {
    dab::LogicalFrame frame;
    frame.fic.assign(96, 0);
    frame.streams.push_back({1, 0, 0x22, Bytes(bytes, value)});
    return edi::write_af(frame, sequence);
}

int test_settings() {
    service::ServiceConfig c;
    CHECK(service::parse_service_config("multiplex_file = m\ninput.1 = tcp:127.0.0.1:0\npace = fast\n", c).empty());
    CHECK(c.inputs.at(1).kind == service::InputKind::Tcp && !c.realtime && !c.output.udp_enabled);
    for (const char* bad : {"", "multiplex_file = m\ninput.64 = silence", "multiplex_file = m\ninput.1 = tcp:host:1",
                            "multiplex_file = m\nx = 1", "multiplex_file = m\ntai_utc = 31", "multiplex_file = m\nudp_enabled = on",
                            "multiplex_file = m\nprebuffer_frames = 20\nbuffer_frames = 10"}) {
        CHECK(!service::parse_service_config(bad, c).empty());
    }
    fic::Ensemble e;
    e.eid = 0x4FFF;
    e.alarm = true;
    e.sub_channels = {{5, 64, 3}};
    e.services = {{0x4001, "Radio One", "One", {{5, fic::kAsctyDabPlus}}}};
    e.services[0].programme_type = 10;
    std::vector<fic::Switching> active;
    std::map<std::uint32_t, unsigned> types;
    CHECK(service::parse_control("# none\n1 traffic 5\n255 alarm 5\npty 4001 4\n", e, active, types));
    CHECK(active.size() == 2 && active[0].flags == 0x02 && active[0].subchannel_id == 5 && active[1].cluster == 255);
    CHECK(types.size() == 1 && types.at(0x4001) == 4);
    for (const char* bad : {"1 traffic", "1 traffic,news 5", "1 traffic 6", "1 traffic 5\n1 news 5", "1 alarm 5", "255 news 5",
                            "pty 4001 32", "pty 4002 1", "pty 4001 1\npty 4001 2"}) {
        CHECK(!service::parse_control(bad, e, active, types));
    }
    CHECK(active.size() == 2 && types.size() == 1);
    return 0;
}

int test_files(const std::filesystem::path& dir) {
    save(dir / "mux.conf", kMultiplex);
    std::string source;
    for (int i = 0; i < 192 * 10; ++i) {
        source.push_back(static_cast<char>(i % 251));
    }
    save(dir / "one.bin", source);
    service::ServiceConfig c;
    CHECK(service::parse_service_config("multiplex_file = mux.conf\ninput.1 = file:one.bin\neti_file = out.eti\n"
                                        "edi_file = out.edi\niq_file = out.iq\niq_format = cu8\nstatus_file = status.json\n"
                                        "start_time = 1700000000\n",
                                        c)
              .empty());
    service::Service s;
    CHECK(!s.tick(0));
    CHECK(s.open(c, dir.string(), 0).empty());
    for (int i = 0; i < 24; ++i) {
        CHECK(s.tick(s.next_frame_ms()));
    }
    CHECK(s.write_status(s.next_frame_ms()));
    const Bytes eti = load(dir / "out.eti");
    CHECK(eti.size() == 24 * dab::kEtiBytes);
    for (int i = 0; i < 24; ++i) {
        dab::LogicalFrame frame;
        const auto from = eti.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(i) * dab::kEtiBytes);
        CHECK(dab::read_eti_ni(Bytes(from, from + dab::kEtiBytes), frame));
        CHECK(frame.count == static_cast<unsigned>(i) && frame.has_time && frame.streams.size() == 2);
        CHECK(frame.streams[0].data.size() == 192);
        CHECK(frame.streams[0].data[0] == static_cast<std::uint8_t>((i % 10) * 192 % 251));
        CHECK(std::all_of(frame.streams[1].data.begin(), frame.streams[1].data.end(), [](std::uint8_t b) { return b == 0; }));
    }
    net::AfSplitter splitter;
    std::vector<Bytes> packets;
    splitter.push(load(dir / "out.edi"), packets);
    CHECK(packets.size() == 24 && splitter.skipped_bytes() == 0);
    CHECK(edi::read_frame(edi::EdiConfig(), packets[23]).ok());
    CHECK(load(dir / "out.iq").size() == 6 * dab::kFrameSamples * 2);  // one transmission frame for every four
    const Bytes status = load(dir / "status.json");
    const std::string text(status.begin(), status.end());
    CHECK(text.find("\"frames\":24") != std::string::npos && text.find("\"state\":\"silence\"") != std::string::npos);

    // A configuration that names a sub-channel that is not there, or a file that is not there.
    c.inputs[9] = {};
    CHECK(!service::Service().open(c, dir.string(), 0).empty());
    c.inputs.erase(9);
    c.inputs[1].path = "missing";
    CHECK(!service::Service().open(c, dir.string(), 0).empty());
    return 0;
}

int test_rolling(const std::filesystem::path& dir) {
    service::RollingFile file;
    const std::string name = (dir / "roll").string();
    CHECK(file.open(name, 10));
    const Bytes six(6, 1);
    file.write(six.data(), six.size());
    file.write(six.data(), six.size());
    CHECK(load(dir / "roll").size() == 6 && load(dir / "roll.1").size() == 6 && file.errors() == 0);
    return 0;
}

int test_splitter() {
    const Bytes packet = source_packet(1, 24, 9);
    Bytes stream = {'x', 'A', 'F', 0xFF, 0xFF};
    stream.insert(stream.end(), packet.begin(), packet.end());
    stream.insert(stream.end(), packet.begin(), packet.end());
    net::AfSplitter splitter(4096);
    std::vector<Bytes> packets;
    for (const std::uint8_t byte : stream) {
        splitter.push({byte}, packets);
    }
    CHECK(packets.size() == 2 && packets[1] == packet && splitter.skipped_bytes() == 5);
    return 0;
}

// EDI in over TCP and over UDP with PFT, EDI out over TCP, all on the loopback address.
int test_network(const std::filesystem::path& dir) {
    save(dir / "mux.conf", kMultiplex);
    service::ServiceConfig c;
    CHECK(service::parse_service_config("multiplex_file = mux.conf\ninput.1 = tcp:127.0.0.1:39481\ninput.5 = udp:127.0.0.1:39482\n"
                                        "edi_tcp_listen = 127.0.0.1:39483\neti_tcp_listen = 127.0.0.1:39487\nprebuffer_frames = 2\n"
                                        "buffer_frames = 4\n",
                                        c)
              .empty());
    service::Service s;
    CHECK(s.open(c, dir.string(), 1700000000000).empty());

    sockaddr_in to{};
    CHECK(udp::detail::endpoint("127.0.0.1", 39481, to));
    udp::detail::close_socket(udp::detail::open_socket());
    const udp::Handle encoder = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(connect(encoder, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == 0);
    CHECK(udp::detail::endpoint("127.0.0.1", 39483, to));
    const udp::Handle listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(connect(listener, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == 0);

    CHECK(udp::detail::endpoint("127.0.0.1", 39487, to));
    const udp::Handle eti_listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(connect(eti_listener, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == 0);

    edi::OutputConfig out;
    out.udp_enabled = true;
    out.udp_port = 39482;
    udp::Sender sender;
    CHECK(sender.open(out).empty());
    pft::Options options;
    options.fec = true;
    options.recoverable = 1;
    options.mtu = 64;
    for (std::uint16_t i = 0; i < 6; ++i) {
        const Bytes one = source_packet(i, 192, static_cast<std::uint8_t>(10 + i));
        CHECK(net::detail::transmit(encoder, one.data(), one.size()) == static_cast<long>(one.size()));
        const std::vector<Bytes> parts = pft::fragment(options, source_packet(i, 144, 50), i);
        CHECK(parts.size() > 2);
        for (std::size_t p = 1; p < parts.size(); ++p) {  // the first fragment of each packet is lost
            CHECK(sender.send(parts[p]));
        }
    }
    for (int i = 0; i < 50 && (s.inputs()[0]->packets < 6 || s.inputs()[1]->packets < 6); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        s.poll(1700000000000);
    }
    CHECK(s.inputs()[0]->packets == 6 && s.inputs()[1]->packets == 6);
    CHECK(s.inputs()[0]->overflows == 2 * 192);  // the buffer holds four frames, the newest ones
    CHECK(s.tick(1700000000000));
    CHECK(s.tick(1700000000024));
    CHECK(s.status(1700000000030).find("\"state\":\"ok\"") != std::string::npos);
    CHECK(s.status(1700000001000).find("\"state\":\"stale\"") != std::string::npos);
    for (int i = 0; i < 6; ++i) {
        CHECK(s.tick(1700000001000));
    }
    CHECK(s.inputs()[0]->underruns > 0);

    CHECK(net::detail::non_blocking(listener));
    Bytes received;
    for (int i = 0; i < 50; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::uint8_t buffer[4096];
        long got = 0;
        while ((got = net::detail::receive(listener, buffer, sizeof(buffer))) > 0) {
            received.insert(received.end(), buffer, buffer + got);
        }
    }
    net::AfSplitter splitter;
    std::vector<Bytes> packets;
    splitter.push(received, packets);
    CHECK(packets.size() == 8);
    edi::EdiConfig reader;
    const edi::ReadResult first = edi::read_frame(reader, packets[0]);
    CHECK(first.ok() && first.frame.sub_channels.size() == 2);
    CHECK(first.frame.sub_channels[0].data[0] == 12 && first.frame.sub_channels[1].data[0] == 50);

    // Live ETI: the same eight frames, whole, with their time stamps.
    CHECK(s.status(1700000001000).find("\"eti_tcp_clients\":1") != std::string::npos);
    CHECK(net::detail::non_blocking(eti_listener));
    Bytes live;
    for (int i = 0; i < 100 && live.size() < 8 * dab::kEtiBytes; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::uint8_t buffer[4096];
        long got = 0;
        while ((got = net::detail::receive(eti_listener, buffer, sizeof(buffer))) > 0) {
            live.insert(live.end(), buffer, buffer + got);
        }
    }
    CHECK(live.size() == 8 * dab::kEtiBytes);
    for (std::size_t i = 0; i < 8; ++i) {
        const auto from = live.begin() + static_cast<std::ptrdiff_t>(i * dab::kEtiBytes);
        dab::LogicalFrame frame;
        CHECK(dab::read_eti_ni(Bytes(from, from + dab::kEtiBytes), frame) && frame.has_time && frame.count == i);
    }

    udp::detail::close_socket(eti_listener);
    udp::detail::close_socket(encoder);
    udp::detail::close_socket(listener);
    for (int i = 0; i < 3; ++i) {
        CHECK(s.tick(1700000002000));  // the peers have gone; the service goes on
    }
    return 0;
}

// The same source over two UDP paths, each losing other packets, and the same output to two addresses.
int test_two_paths(const std::filesystem::path& dir) {
    save(dir / "mux.conf", kMultiplex);
    udp::Receiver first;
    udp::Receiver second;
    CHECK(first.open() && second.open());
    service::ServiceConfig c;
    const std::string settings = "multiplex_file = mux.conf\ninput.5 = udp:127.0.0.1:39484\ninput2.5 = udp:127.0.0.1:39485\n"
                                 "udp_enabled = true\nudp_port = " + std::to_string(first.port()) +
                                 "\nudp2_port = " + std::to_string(second.port()) + "\n";
    CHECK(service::parse_service_config(settings, c).empty());
    CHECK(c.inputs.at(5).second && c.redundancy_window == 8 && c.output.udp2_port == second.port());
    service::ServiceConfig rejected;
    CHECK(!service::parse_service_config("multiplex_file = m\ninput2.5 = udp:127.0.0.1:1\n", rejected).empty());
    CHECK(!service::parse_service_config("multiplex_file = m\ninput.5 = silence\ninput2.5 = udp:127.0.0.1:1\n", rejected).empty());
    service::Service s;
    CHECK(s.open(c, dir.string(), 1700000000000).empty());

    edi::OutputConfig to;
    to.udp_enabled = true;
    to.udp_port = 39484;
    udp::Sender path_a;
    CHECK(path_a.open(to).empty());
    to.udp_port = 39485;
    udp::Sender path_b;
    CHECK(path_b.open(to).empty());
    for (std::uint16_t i = 0; i < 12; ++i) {
        const Bytes packet = source_packet(i, 144, static_cast<std::uint8_t>(i + 1));
        if (i == 0 || i % 3 != 0) {
            CHECK(path_a.send(packet));
        }
        if (i == 0 || i % 3 != 1) {
            CHECK(path_b.send(packet));
        }
    }
    const service::Input& input = *s.inputs()[1];
    for (int i = 0; i < 50 && input.packets < 12; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        s.poll(1700000000000);
    }
    CHECK(input.packets == 12 && input.rejected == 0);
    CHECK(input.receiver->stats().lost == 0 && input.receiver->path(0).packets.lost > 0 && input.receiver->path(1).packets.lost > 0);
    CHECK(s.status(1700000000000).find("\"seq_lost\":0") != std::string::npos);
    CHECK(s.status(1700000000000).find("\"paths\":[{") != std::string::npos);

    CHECK(s.tick(1700000000000));
    Bytes one;
    Bytes two;
    CHECK(first.receive(one) && second.receive(two));
    CHECK(one == two && edi::read_frame(edi::EdiConfig(), one).ok());
    return 0;
}

}  // namespace

int test_clock_loss(const std::filesystem::path& dir) {
    save(dir / "mux.conf", kMultiplex);
    service::ServiceConfig c;
    CHECK(service::parse_service_config("multiplex_file = mux.conf\neti_file = clock.eti\nstart_time = 1700000000\n"
                                        "require_synced_clock = on\ntime_holdover_s = 2\n",
                                        c)
              .empty());
    bool synced = false;
    service::Service s;
    s.set_clock_probe([&synced] { return std::optional<bool>(synced); });
    CHECK(!s.open(c, dir.string(), 0).empty());  // refused to start without a synchronised clock
    synced = true;
    CHECK(s.open(c, dir.string(), 0).empty());
    const auto run = [&s](int frames) {
        for (int i = 0; i < frames; ++i) {
            s.tick(s.next_frame_ms());
        }
    };
    run(42);
    CHECK(std::string(s.time_reference()) == "synchronised");
    synced = false;
    run(42);
    CHECK(std::string(s.time_reference()) == "holdover");
    run(84);  // past the two seconds
    CHECK(std::string(s.time_reference()) == "lost");
    CHECK(s.status(0).find("\"time_reference\":\"lost\"") != std::string::npos);
    const Bytes eti = load(dir / "clock.eti");
    CHECK(eti.size() == 168 * dab::kEtiBytes);
    const auto frame_at = [&eti](std::size_t index, dab::LogicalFrame& frame) {
        const auto from = eti.begin() + static_cast<std::ptrdiff_t>(index * dab::kEtiBytes);
        return dab::read_eti_ni(Bytes(from, from + dab::kEtiBytes), frame);
    };
    dab::LogicalFrame frame;
    CHECK(frame_at(100, frame) && frame.has_time);
    CHECK(frame_at(167, frame) && !frame.has_time);
    synced = true;
    run(42);
    CHECK(std::string(s.time_reference()) == "synchronised");
    return 0;
}

int main() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "synwave_mux_service_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    int result = test_settings();
    result = result != 0 ? result : test_files(dir);
    result = result != 0 ? result : test_rolling(dir);
    result = result != 0 ? result : test_splitter();
    result = result != 0 ? result : test_network(dir);
    result = result != 0 ? result : test_two_paths(dir);
    result = result != 0 ? result : test_clock_loss(dir);
    std::filesystem::remove_all(dir);
    return result;
}
