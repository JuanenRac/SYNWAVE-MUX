// =============================================================================
// SYNWAVE - tools/synwave_signal_dab.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================

// The DAB signal engine: synwave-signal-dab --config FILE [--check]. It takes one ensemble as EDI and hands logical frames
// to a SIMULATED FPGA through the shared area; it runs until SIGINT or SIGTERM (or max_frames). Nothing is transmitted and
// no device is driven. See docs/RUNNING.md.

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

#include "synwave/dab_engine.hpp"

namespace {

using namespace synwave::mux;

volatile std::sig_atomic_t stop_requested = 0;

void request_stop(int) { stop_requested = 1; }

std::int64_t unix_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool read_file(const std::string& name, std::string& out) {
    std::ifstream in(name, std::ios::binary);
    std::ostringstream data;
    data << in.rdbuf();
    out = data.str();
    return static_cast<bool>(in);
}

// The status file is replaced in one step, so a reader never sees half of it.
bool write_status(const std::string& target, const std::string& text) {
    {
        std::ofstream out(target + ".tmp", std::ios::binary | std::ios::trunc);
        out << text;
        if (!out) {
            return false;
        }
    }
    std::error_code error;
    std::filesystem::rename(target + ".tmp", target, error);
    return !error;
}

void put_le(std::string& out, std::uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) {
        out.push_back(static_cast<char>(value >> (8 * i)));
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string file;
    bool check_only = false;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--config" && i + 1 < argc) {
            file = argv[++i];
        } else if (argument == "--check") {
            check_only = true;
        } else {
            file.clear();
            break;
        }
    }
    if (file.empty()) {
        std::fprintf(stderr, "usage: synwave-signal-dab --config FILE [--check]\n");
        return 2;
    }
    std::string text;
    if (!read_file(file, text)) {
        std::fprintf(stderr, "synwave-signal-dab: cannot read %s\n", file.c_str());
        return 2;
    }
    dabengine::Config config;
    std::string problem = dabengine::parse_config(text, config);
    const std::filesystem::path directory = std::filesystem::path(file).parent_path();
    const auto path = [&directory](const std::string& name) { return (directory / std::filesystem::path(name)).string(); };
    dabengine::Engine engine(config);
    if (problem.empty() && !config.reserve_eti_file.empty()) {
        std::string eti;
        if (!read_file(path(config.reserve_eti_file), eti) || eti.size() > 64U * 1024U * 1024U) {
            problem = "cannot read " + config.reserve_eti_file + " (at most 64 MiB)";
        } else {
            problem = engine.set_reserve(dabengine::Bytes(eti.begin(), eti.end()));
        }
    }
    if (!problem.empty()) {
        std::fprintf(stderr, "synwave-signal-dab: %s\n", problem.c_str());
        return 1;
    }
    if (check_only) {  // nothing is opened
        std::printf("configuration ok\n");
        return 0;
    }

    net::UdpSource udp;
    net::UdpSource udp_second;
    net::TcpClient upstream;
    net::AfSplitter splitter;
    std::size_t connections = 0;
    if (config.input == forward::InputKind::Udp) {
        if (!udp.open(config.source.address, config.source.port) ||
            (config.second_source.port != 0 && !udp_second.open(config.second_source.address, config.second_source.port))) {
            std::fprintf(stderr, "synwave-signal-dab: cannot listen on the UDP input\n");
            return 1;
        }
    } else if (!upstream.open(config.source.address, config.source.port)) {
        std::fprintf(stderr, "synwave-signal-dab: input is not an IPv4 address and port\n");
        return 1;
    }

    udp::Sender sender;
    udp::Sender sender_second;
    edi::OutputConfig second = config.output;
    second.udp_enabled = config.output.udp_enabled && config.output.udp2_port != 0;
    second.udp_address = config.output.udp2_address;
    second.udp_port = config.output.udp2_port;
    problem = sender.open(config.output);
    if (problem.empty()) {
        problem = sender_second.open(second);
    }
    if (!problem.empty()) {
        std::fprintf(stderr, "synwave-signal-dab: EDI output: %s\n", problem.c_str());
        return 1;
    }
    edi::Packetizer packetizer(config.output);

    SharedRegion region(dabarea::DabArea::kBytes);
    if (region.data() == nullptr) {
        std::fprintf(stderr, "synwave-signal-dab: cannot make the shared area\n");
        return 1;
    }
    dabarea::DabArea area(region.data());
    area.format(0, static_cast<std::uint64_t>(unix_ms()), 1);
    area.set_engine_state(EngineState::Run);
    dabarea::SimFpgaDab fpga;

    // Frames file (little-endian): "SWDB", version 1, flags (bit 0 = simulated), 24 zero bytes; then for each frame the
    // queue item of 32 bytes and the logical frame.
    std::ofstream frames_file;
    std::uint64_t written = 0;
    const std::uint64_t limit = static_cast<std::uint64_t>(config.max_output_mb) << 20;
    if (!config.output_file.empty()) {
        frames_file.open(path(config.output_file), std::ios::binary | std::ios::trunc);
        std::string header = "SWDB";
        put_le(header, 1, 2);
        put_le(header, 1, 2);
        header.resize(32, '\0');
        frames_file.write(header.data(), static_cast<std::streamsize>(header.size()));
        written = header.size();
        if (!frames_file) {
            std::fprintf(stderr, "synwave-signal-dab: cannot write %s\n", config.output_file.c_str());
            return 1;
        }
    }

    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    // In a network the time of day says when a frame leaves. Outside one only intervals matter, so the clock of the engine
    // does not move when the time of the computer is corrected.
    const std::int64_t started = unix_ms() - steady_ms();
    const auto clock = [&config, started] { return config.sfn ? unix_ms() : started + steady_ms(); };
    std::int64_t next_tick = clock();
    std::int64_t next_report = 0;
    std::uint32_t sequence = 0;
    std::size_t send_errors = 0;
    while (stop_requested == 0 && (config.max_frames == 0 || engine.stats().delivered < config.max_frames)) {
        const std::int64_t now = clock();
        if (config.input == forward::InputKind::Udp) {
            dabengine::Bytes datagram;
            for (unsigned i = 0; i < 256 && udp.receive(datagram); ++i) {
                engine.datagram(0, datagram, now);
            }
            for (unsigned i = 0; i < 256 && udp_second.receive(datagram); ++i) {
                engine.datagram(1, datagram, now);
            }
        } else {
            upstream.maintain(now);
            dabengine::Bytes data;
            upstream.receive(data);
            if (upstream.connections() != connections) {
                connections = upstream.connections();
                splitter.reset();
            }
            std::vector<dabengine::Bytes> packets;
            splitter.push(data, packets);
            for (const dabengine::Bytes& packet : packets) {
                engine.datagram(0, packet, now);
            }
        }
        if (now - next_tick > 1000 || next_tick - now > 1000) {  // the computer slept or its clock was changed
            next_tick = now;
        }
        if (now < next_tick) {
            std::this_thread::sleep_for(std::chrono::milliseconds(next_tick - now < 3 ? next_tick - now : 3));
            continue;
        }
        next_tick += dabengine::kFrameMs;
        for (const dabengine::Delivered& d : engine.tick(now)) {
            const dabarea::Bytes bytes = dabarea::write_frame(d.logical);
            QueueItem item;
            item.length = static_cast<std::uint32_t>(bytes.size());
            item.format = dabarea::kFormatDabLogical;
            item.sequence = sequence++;
            item.generation = d.logical.generation;
            item.emit_time = d.logical.emit_time;
            area.put_bytes(item, bytes.data(), bytes.size());
            std::vector<dabarea::Bytes> taken;
            fpga.run(area, static_cast<std::uint64_t>(now - dabengine::kUnix2000Ms) * 6144U, taken);
            for (const dabarea::Bytes& frame : taken) {
                if (frames_file.is_open() && written + 32 + frame.size() <= limit) {
                    std::string record(reinterpret_cast<const char*>(&item), sizeof(item));
                    record.append(frame.begin(), frame.end());
                    frames_file.write(record.data(), static_cast<std::streamsize>(record.size()));
                    frames_file.flush();
                    written += record.size();
                }
            }
            if (sender.is_open()) {
                for (const dabarea::Bytes& datagram : packetizer.packetize(d.edi)) {
                    send_errors += sender.send(datagram) ? 0U : 1U;
                    if (sender_second.is_open()) {
                        send_errors += sender_second.send(datagram) ? 0U : 1U;
                    }
                }
            }
        }
        if (!config.status_file.empty() && now >= next_report) {
            next_report = now + config.status_interval_ms;
            if (!write_status(path(config.status_file), engine.status())) {
                std::fprintf(stderr, "synwave-signal-dab: cannot write the status file\n");
            }
        }
    }
    area.set_engine_state(EngineState::Idle);
    if (!config.status_file.empty()) {
        write_status(path(config.status_file), engine.status());
    }
    const dabengine::Stats& s = engine.stats();
    const dabarea::SimFpgaDab::Stats& f = fpga.stats();
    std::printf("simulated=1 delivered=%zu substituted=%zu rejected=%zu late=%zu dropped=%zu repeated=%zu fpga_frames=%zu "
                "fpga_bad=%zu fpga_jumps=%zu fpga_late=%zu send_errors=%zu\n",
                s.delivered, s.substituted, s.rejected, s.late, s.dropped, s.repeated, f.frames, f.bad, f.jumps, f.late,
                send_errors);
    return 0;
}
