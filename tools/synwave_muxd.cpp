// =============================================================================
// SYNWAVE - tools/synwave_muxd.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================

// The DAB multiplex service: synwave-muxd --config FILE [--check]. It runs until SIGINT or SIGTERM (or max_frames) and
// leaves its files complete. --check reads and checks the configuration and stops. See docs/RUNNING.md.

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include "synwave/service.hpp"

#ifndef _WIN32
#include <sys/un.h>
#endif

namespace {

volatile std::sig_atomic_t stop_requested = 0;

void request_stop(int) { stop_requested = 1; }

std::int64_t unix_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// Tells systemd that the service is ready, alive or stopping, when it runs under it (NOTIFY_SOCKET).
void notify(const char* state) {
#ifndef _WIN32
    const char* name = std::getenv("NOTIFY_SOCKET");
    sockaddr_un target{};
    if (name == nullptr || name[0] == '\0' || std::strlen(name) >= sizeof(target.sun_path)) {
        return;
    }
    target.sun_family = AF_UNIX;
    std::memcpy(target.sun_path, name, std::strlen(name));
    if (target.sun_path[0] == '@') {
        target.sun_path[0] = '\0';
    }
    const int handle = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (handle >= 0) {
        const auto length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + std::strlen(name));
        sendto(handle, state, std::strlen(state), MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&target), length);
        close(handle);
    }
#else
    static_cast<void>(state);
#endif
}

}  // namespace

int main(int argc, char** argv) {
    using namespace synwave::mux;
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
        std::fprintf(stderr, "usage: synwave-muxd --config FILE [--check]\n");
        return 2;
    }
    std::ifstream input(file, std::ios::binary);
    std::ostringstream text;
    text << input.rdbuf();
    if (!input) {
        std::fprintf(stderr, "synwave-muxd: cannot read %s\n", file.c_str());
        return 2;
    }
    service::ServiceConfig config;
    std::string problem = service::parse_service_config(text.str(), config);
    service::Service mux;
    if (problem.empty()) {
        std::string directory = std::filesystem::path(file).parent_path().string();
        if (check_only) {  // open nothing: no sockets, no output files
            config.edi_listen.reset();
            config.control_listen.reset();
            config.packets.clear();
            config.eti_listen.reset();
            config.output.udp_enabled = false;
            config.destinations.clear();
            config.eti_file.clear();
            config.edi_file.clear();
            config.iq_file.clear();
            for (auto& entry : config.inputs) {
                if (entry.second.kind == service::InputKind::Tcp || entry.second.kind == service::InputKind::Udp ||
                    entry.second.kind == service::InputKind::Zmq) {
                    entry.second.kind = service::InputKind::Silence;
                }
            }
        }
        problem = mux.open(config, directory.empty() ? "." : directory, unix_ms());
    }
    if (!problem.empty()) {
        std::fprintf(stderr, "synwave-muxd: %s\n", problem.c_str());
        return 1;
    }
    if (check_only) {
        std::printf("configuration ok\n");
        return 0;
    }
    if (const auto synced = dab::clock_synchronised(); synced && !*synced) {
        std::fprintf(stderr, "synwave-muxd: warning: the system clock is not synchronised\n");
    }
    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    notify("READY=1");

    std::int64_t next_report = 0;
    while (stop_requested == 0 && (config.max_frames == 0 || mux.frames() < config.max_frames)) {
        std::int64_t now = unix_ms();
        if (config.realtime) {
            // A frame is due when the clock reaches it. A jump of more than a second (sleep, a corrected clock) moves
            // the multiplex instead of sending a burst.
            const std::int64_t behind = now - mux.next_frame_ms();
            if (behind > 1000 || behind < -1000) {
                mux.resynchronise(now);
            } else if (behind < 0) {
                // Nothing to do before the frame is due but what arrives, which waits in the buffers of the system: the
                // inputs are looked at twice for each frame of 24 ms, not every few milliseconds.
                mux.poll(now);
                std::this_thread::sleep_for(std::chrono::milliseconds(behind < -12 ? 12 : -behind));
                continue;
            }
        } else {
            now = mux.next_frame_ms();
        }
        mux.tick(now);
        if (unix_ms() >= next_report) {
            next_report = unix_ms() + config.status_interval_ms;
            if (!mux.write_status(now)) {
                std::fprintf(stderr, "synwave-muxd: cannot write the status file\n");
            }
            notify("WATCHDOG=1");
        }
    }
    notify("STOPPING=1");
    mux.write_status(config.realtime ? unix_ms() : mux.next_frame_ms());
    std::fprintf(stderr, "synwave-muxd: stopped after %llu frames\n", static_cast<unsigned long long>(mux.frames()));
    return 0;
}
