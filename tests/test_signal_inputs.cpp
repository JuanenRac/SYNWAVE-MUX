// =============================================================================
// SYNWAVE - tests/test_signal_inputs.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// RTP inputs, the detectors, the choice of the source and the emergency file, up to the blocks of the engine against the
// SIMULATED FPGA. Simulated input modules on a virtual clock and the loopback address; nothing is transmitted.
#include "synwave/signal_inputs_run.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "check.hpp"
#include "synwave/rtp_port.hpp"

namespace {

using namespace synwave::mux;
namespace fmrun = synwave::mux::fmrun;
namespace test = synwave::test;

struct Output {
    std::vector<double> composite;  // 1.0 is 75 kHz
    fmrun::InputsReport report;
};

fmrun::Audio tone(double rate, double seconds, double hz) {
    fmrun::Audio audio;
    audio.rate_hz = rate;
    audio.stereo.resize(2 * static_cast<std::size_t>(rate * seconds));
    for (std::size_t n = 0; n < audio.frames(); ++n) {
        const float v = static_cast<float>(0.3 * std::sin(test::kTwoPi * hz * static_cast<double>(n) / rate));
        audio.stereo[2 * n] = audio.stereo[2 * n + 1] = v;
    }
    return audio;
}

Output render(const std::string& text, const fmrun::Audio& file = fmrun::Audio{}) {
    fmrun::Settings settings;
    settings.engine.preemphasis_us = 0.0;
    fmrun::Scenario scenario;
    Output out;
    if (!fmrun::parse_scenario(text, scenario).empty()) {
        return out;
    }
    out.report = fmrun::run_inputs(settings, MpxConfig{}, scenario, file, fmrun::Audio{},
                                   [&out](const QueueItem&, const SimFpgaFm::Samples& samples) {
                                       for (const std::int32_t q : samples) {
                                           out.composite.push_back(static_cast<double>(q) / 2147483648.0 * 2.0);
                                       }
                                   });
    return out;
}

// Level of the mono sum at `hz` in the 0.1 s that start at `seconds`.
double level(const Output& out, double seconds, double hz) {
    const auto from = static_cast<std::ptrdiff_t>(seconds * test::kSampleRate);
    if (static_cast<std::size_t>(from) + test::kWindow > out.composite.size()) {
        return -1.0;
    }
    const std::vector<double> window(out.composite.begin() + from,
                                     out.composite.begin() + from + static_cast<std::ptrdiff_t>(test::kWindow));
    return std::abs(test::component(window, hz));
}

bool event(const fmrun::InputsReport& r, std::size_t i, OnAir from, OnAir to, const char* reason, double low, double high) {
    if (i >= r.events.size()) {
        std::printf("no event %zu\n", i);
        return false;
    }
    const SwitchEvent& e = r.events[i];
    std::printf("event %zu: %.2f %s -> %s (%s)\n", i, e.at_s, name(e.from), name(e.to), e.reason);
    return e.from == from && e.to == to && std::string(e.reason) == reason && e.at_s >= low && e.at_s <= high;
}

bool clean(const fmrun::InputsReport& r) { return r.complete && r.late == 0 && r.empty == 0 && r.errors == 0; }

// The primary carries 997 Hz and the backup 1499 Hz; 0.85 * 0.3 of each reaches the mono sum.
constexpr double kOnAir = 0.85 * 0.3;

int packets() {
    rtp::Format format;
    const float samples[4] = {0.5F, -0.5F, 0.25F, -0.25F};
    std::vector<std::uint8_t> packet;
    rtp::write(packet, format, 7, 96, 0x1234, samples, 2, rtp::kModulePresent);
    rtp::Packet p;
    CHECK(rtp::parse(packet.data(), packet.size(), p));
    CHECK(p.sequence == 7 && p.timestamp == 96 && p.ssrc == 0x1234 && p.payload_bytes == 12);
    CHECK(p.module_status && p.module_flags == rtp::kModulePresent);
    for (std::size_t size = 0; size < 24; ++size) {
        CHECK(!rtp::parse(packet.data(), size, p));
    }
    packet[0] = 0x40;
    CHECK(!rtp::parse(packet.data(), packet.size(), p));

    // Order, loss, late and repeated packets; a new sender is believed only after five in a row.
    rtp::Input input(format);
    std::vector<float> out(2 * rtp::kMaxFramesPerPacket);
    std::vector<float> audio(2 * 48, 0.5F);
    const auto push = [&](std::uint16_t sequence, std::uint32_t ssrc = 1) {
        rtp::write(packet, format, sequence, 48U * sequence, ssrc, audio.data(), 48);
        input.push(packet.data(), packet.size());
    };
    for (std::uint16_t s = 65530; s != 65534; ++s) {
        push(s);
    }
    CHECK(input.take(out.data()) == 0 && input.stats().packets == 0);
    push(65534);
    CHECK(input.take(out.data()) == 48 && std::fabs(out[0] - 0.5F) < 1e-4F);
    push(0);  // 65535 comes after, over the wrap of the sequence
    CHECK(input.take(out.data()) == 0);
    push(65535);
    push(65535);
    CHECK(input.stats().duplicates == 1);
    CHECK(input.take(out.data()) == 48 && input.take(out.data()) == 48 && input.take(out.data()) == 0);
    push(65534);
    CHECK(input.stats().late == 1);
    for (std::uint16_t s = 2; s < 13; ++s) {
        push(s);  // packet 1 is lost
    }
    CHECK(input.take(out.data()) == 48 && std::fabs(out[0] - 0.25F) < 1e-4F && input.stats().lost == 1);
    push(100, 2);
    push(13);
    CHECK(input.stats().restarts == 0 && input.stats().bad == 0);
    push(1000, 1234);
    CHECK(input.stats().restarts == 0);
    input.push(packet.data(), 5);
    CHECK(input.stats().bad == 1);
    return 0;
}

int port() {
    rtp::Format format;
    rtp::Input input(format);
    rtp::Port off;
    CHECK(off.open(rtp::PortSettings{}).empty() && !off.is_open() && !off.poll(input));
    rtp::PortSettings settings;
    settings.enabled = true;
    settings.port = 0;
    settings.allowed_source = "127.0.0.1";
    rtp::Port in;
    CHECK(in.open(settings).empty() && in.is_open());
    edi::OutputConfig target;
    target.udp_enabled = true;
    target.udp_address = "127.0.0.1";
    target.udp_port = in.port();
    udp::Sender sender;
    CHECK(sender.open(target).empty());
    std::vector<std::uint8_t> packet;
    const std::vector<float> audio(2 * 48, 0.5F);
    for (std::uint16_t s = 0; s < 8; ++s) {
        rtp::write(packet, format, s, 48U * s, 9, audio.data(), 48);
        CHECK(sender.send(packet));
        CHECK(in.poll(input));
    }
    CHECK(input.stats().packets == 4 && in.refused() == 0);
    settings.allowed_source = "192.0.2.1";
    CHECK(in.open(settings).empty());
    target.udp_port = in.port();
    CHECK(sender.open(target).empty() && sender.send(packet) && in.poll(input));
    CHECK(in.refused() == 1 && input.stats().packets == 4);
    return 0;
}

int detectors() {
    const auto feed = [](Detectors& d, double seconds, double left, double right, double hz) {
        static std::uint64_t n = 0;
        std::vector<float> block(2 * 240);
        for (int b = 0; b < static_cast<int>(seconds * 200.0); ++b) {
            for (std::size_t i = 0; i < 240; ++i, ++n) {
                const double s = std::sin(test::kTwoPi * static_cast<double>((n * static_cast<std::uint64_t>(hz)) % 48000U) / 48000.0);
                block[2 * i] = static_cast<float>(left * s);
                block[2 * i + 1] = static_cast<float>(right * s);
            }
            d.push(block.data(), 240);
        }
    };
    Detectors d;
    feed(d, 9.9, 0.0, 0.0, 997.0);
    CHECK(!d.silent() && !d.frozen());
    feed(d, 0.2, 0.0, 0.0, 997.0);
    CHECK(d.silent() && !d.frozen());  // digital silence is silence, not frozen audio
    feed(d, 0.5, 0.3, 0.3, 997.0);
    CHECK(d.silent());
    feed(d, 0.6, 0.3, 0.3, 997.0);
    CHECK(!d.silent());
    feed(d, 6.0, 0.3, 0.3, 1000.0);  // a whole number of periods in each window: every window is the same
    CHECK(d.frozen());
    feed(d, 0.2, 0.3, 0.3, 997.0);
    CHECK(!d.frozen() && !d.opposite_phase());
    feed(d, 29.0, 0.3, -0.3, 997.0);
    CHECK(!d.opposite_phase());
    feed(d, 3.0, 0.3, -0.3, 997.0);
    CHECK(d.opposite_phase() && d.correlation() < -0.99);
    feed(d, 2.0, 0.3, 0.3, 997.0);
    CHECK(!d.opposite_phase());
    return 0;
}

int clips() {
    Clip clip;
    CHECK(!clip.loaded() && !clip.set(std::vector<float>(2 * 100, 0.0F), 48000.0).empty());
    CHECK(!clip.set(std::vector<float>(2 * 48000, 0.0F), 4000.0).empty());
    std::vector<float> ramp(2 * 9600);
    for (std::size_t n = 0; n < 9600; ++n) {
        ramp[2 * n] = ramp[2 * n + 1] = static_cast<float>(n) / 9600.0F;
    }
    CHECK(clip.set(ramp, 48000.0).empty() && clip.loaded());
    std::vector<float> out(2 * 30000);
    clip.read(out.data(), 30000);
    CHECK(out[0] == 0.0F && std::fabs(out[2 * 100] - 100.0F / 9600.0F) < 1e-6F);
    for (std::size_t n = 1; n < 30000; ++n) {
        CHECK(std::fabs(out[2 * n] - out[2 * (n - 1)]) < 0.001F);  // no step at the loop
    }
    CHECK(clip.set(tone(44100.0, 0.5, 440.0).stereo, 44100.0).empty());
    return 0;
}

int switching() {
    // Primary on air; lost: the backup after 2 s; back: the primary after 30 s good.
    {
        const Output out = render("seconds = 50\nprimary_drift_ppm = 50\npacket_loss = 0.001\nat 5 primary lost\nat 10 primary on\n");
        CHECK(clean(out.report) && out.report.events.size() == 3);
        CHECK(event(out.report, 0, OnAir::Silence, OnAir::Primary, "start", 0.0, 0.2));
        CHECK(event(out.report, 1, OnAir::Primary, OnAir::Backup, "lost", 6.8, 7.4));
        CHECK(event(out.report, 2, OnAir::Backup, OnAir::Primary, "primary back", 39.8, 40.5));
        CHECK(std::fabs(level(out, 3.0, 997.0) - kOnAir) < 0.01 && level(out, 3.0, 1499.0) < 0.01);
        CHECK(std::fabs(level(out, 20.0, 1499.0) - kOnAir) < 0.01 && level(out, 20.0, 997.0) < 0.01);
        CHECK(std::fabs(level(out, 45.0, 997.0) - kOnAir) < 0.01);
        CHECK(std::fabs(level(out, 45.0, 19000.0) - 0.09) < 0.001);
    }
    // Two minutes with the clocks of the modules apart and some packets lost: no input runs dry and nothing changes.
    {
        const Output out = render("seconds = 120\nprimary_drift_ppm = 80\nbackup_drift_ppm = -80\npacket_loss = 0.01\n");
        CHECK(clean(out.report) && out.report.underruns == 0 && out.report.events.size() == 1);
        CHECK(std::fabs(level(out, 110.0, 997.0) - kOnAir) < 0.02);
    }
    // An input module without signal or lock is not a valid source, even with packets arriving.
    for (const char* state : {"no_signal", "unlocked"}) {
        const Output out = render(std::string("seconds = 12\nat 4 primary ") + state + "\n");
        CHECK(clean(out.report));
        CHECK(event(out.report, 1, OnAir::Primary, OnAir::Backup, "lost", 5.8, 6.4));
    }
    // Silence and frozen audio are found by listening.
    {
        const Output out = render("seconds = 20\nat 4 primary silent\n");
        CHECK(clean(out.report));
        CHECK(event(out.report, 1, OnAir::Primary, OnAir::Backup, "silence", 13.8, 14.5));
        const Output frozen = render("seconds = 14\nat 4 primary frozen\n");
        CHECK(event(frozen.report, 1, OnAir::Primary, OnAir::Backup, "frozen", 8.8, 9.6));
        const Output inverted = render("seconds = 40\nat 2 primary inverted\n");
        CHECK(inverted.report.events.size() == 1);  // opposite phase only warns
    }
    // Neither input: the emergency file after 10 s, and back after 30 s good.
    {
        const Output out = render("seconds = 55\nat 5 primary lost\nat 5 backup lost\nat 20 backup on\n", tone(44100.0, 1.0, 440.0));
        CHECK(clean(out.report));
        CHECK(event(out.report, 1, OnAir::Primary, OnAir::File, "no source", 14.8, 15.4));
        CHECK(event(out.report, 2, OnAir::File, OnAir::Backup, "backup back", 49.8, 50.5));
        CHECK(std::fabs(level(out, 18.0, 440.0) - kOnAir) < 0.02);
        CHECK(std::fabs(level(out, 30.0, 440.0) - kOnAir) < 0.02);
    }
    // Nothing to play at all: pilot without audio, then the chain ends and the engine is held.
    {
        const Output out = render("seconds = 30\nsilent_off_s = 5\nat 3 primary lost\nat 3 backup lost\n");
        CHECK(out.report.complete && out.report.errors == 0 && out.report.late == 0);
        CHECK(out.report.engine == EngineState::Held && out.report.on_air == OnAir::Silence);
        CHECK(out.composite.size() < static_cast<std::size_t>(20.0 * test::kSampleRate));
        CHECK(level(out, 10.0, 997.0) < 0.001 && std::fabs(level(out, 10.0, 19000.0) - 0.09) < 0.001);
    }
    // Operator orders are immediate and kept; a failed ordered source gives the emergency file.
    {
        const Output out = render("seconds = 34\nat 4 order backup\nat 8 backup lost\nat 14 order auto\n", tone(48000.0, 1.0, 440.0));
        CHECK(clean(out.report));
        CHECK(event(out.report, 1, OnAir::Primary, OnAir::Backup, "order", 3.9, 4.2));
        CHECK(event(out.report, 2, OnAir::Backup, OnAir::File, "lost", 9.8, 10.4));
        CHECK(event(out.report, 3, OnAir::File, OnAir::Primary, "primary back", 29.9, 30.6));  // once it has been good for 30 s
    }
    return 0;
}

int command_line() {
    fmrun::Scenario scenario;
    CHECK(fmrun::parse_scenario("at 1 order auto\n", scenario).empty() && !scenario.actions[0].order);
    for (const char* bad : {"at 1 primary", "at 1 other lost", "at 1 primary odd", "at 1 order notice", "at 2 primary on\nat 1 primary on",
                            "rf = 1", "packet_loss = 2", "seconds"}) {
        CHECK(!fmrun::parse_scenario(bad, scenario).empty());
    }
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "synwave_signal_inputs_test";
    std::filesystem::create_directories(folder);
    const std::string config = (folder / "fm.conf").string();
    const std::string plan = (folder / "scenario.conf").string();
    const std::string output = (folder / "out.swfb").string();
    std::ofstream(config) << "preemphasis_us = 50\n";
    std::ofstream(plan) << "seconds = 2\nemergency_file = missing.wav\n";
    CHECK(fmrun::scenario_program({"--config", config, "--scenario", plan, "--output", output}) == 0);
    CHECK(std::filesystem::file_size(output) > 32 + 300 * (32 + kFmBlockBytes));
    CHECK(fmrun::scenario_program({"--config", config, "--scenario", config}) == 2);
    CHECK(fmrun::scenario_program({"--scenario"}) == 2);
    std::filesystem::remove_all(folder);
    return 0;
}

}  // namespace

int main() {
    return packets() || port() || detectors() || clips() || switching() || command_line();
}
