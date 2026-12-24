// =============================================================================
// SYNWAVE - tools/synwave_ediforward.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================

// The EDI forwarder: synwave-ediforward --config FILE [--check]. It runs until SIGINT or SIGTERM (or max_packets). --check
// reads and checks the settings and stops without opening a socket. See docs/RUNNING.md.

#include <chrono>
#include <csignal>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>

#include "synwave/edi_forward.hpp"

namespace {

volatile std::sig_atomic_t stop_requested = 0;

void request_stop(int) { stop_requested = 1; }

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Replaces the file in one step, so a reader never sees half of it.
void write_status(const std::filesystem::path& file, const std::string& text) {
    const std::filesystem::path temporary = file.string() + ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out << text;
        if (!out) {
            return;
        }
    }
    std::error_code ignored;
    std::filesystem::rename(temporary, file, ignored);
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
        std::fprintf(stderr, "usage: synwave-ediforward --config FILE [--check]\n");
        return 2;
    }
    std::ifstream input(file, std::ios::binary);
    std::ostringstream text;
    text << input.rdbuf();
    if (!input) {
        std::fprintf(stderr, "synwave-ediforward: cannot read %s\n", file.c_str());
        return 2;
    }
    forward::ForwardConfig config;
    std::string problem = forward::parse_forward_config(text.str(), config);
    forward::Forwarder relay;
    if (problem.empty() && !check_only) {
        problem = relay.open(config);
    }
    if (!problem.empty()) {
        std::fprintf(stderr, "synwave-ediforward: %s\n", problem.c_str());
        return 2;
    }
    if (check_only) {
        std::printf("synwave-ediforward: the settings are valid\n");
        return 0;
    }
    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    std::filesystem::path status;
    if (!config.status_file.empty()) {
        status = std::filesystem::path(file).parent_path() / config.status_file;
    }
    std::int64_t last_status = steady_ms();
    while (stop_requested == 0 && !relay.done()) {
        const std::int64_t now = steady_ms();
        relay.poll(now);
        if (!status.empty() && now - last_status >= config.status_interval_ms) {
            write_status(status, relay.status());
            last_status = now;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!status.empty()) {
        write_status(status, relay.status());
    }
    std::printf("%s", relay.status().c_str());
    return 0;
}
