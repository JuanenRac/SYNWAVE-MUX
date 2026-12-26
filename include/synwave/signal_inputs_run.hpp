// =============================================================================
// SYNWAVE - include/synwave/signal_inputs_run.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "synwave/input_bank.hpp"
#include "synwave/signal_fm_run.hpp"
#include "synwave/sim_input_module.hpp"

// synwave-signal-fm --scenario: the engine with its input bank, fed by two SIMULATED input modules, against the SIMULATED
// FPGA on a virtual clock. A scenario file says how long it lasts and what happens to each input.

namespace synwave::mux::fmrun {

struct Action {
    double at_s = 0.0;
    int input = -1;  // 0 primary, 1 backup, -1 an operator order
    SimState state = SimState::On;
    std::optional<OnAir> order;  // nullopt: automatic
};

struct Scenario {
    double seconds = 60.0;
    std::string emergency_file;  // WAV, relative to the scenario file; empty for none
    std::string notice_file;
    double loss = 0.0;
    double primary_ppm = 0.0;
    double backup_ppm = 0.0;
    double silent_off_s = 600.0;
    std::vector<Action> actions;  // in order of time
};

// "key = value" and "at SECONDS primary|backup STATE" or "at SECONDS order primary|backup|file|silence|auto" lines; '#'
// starts a comment line. Empty on success.
inline std::string parse_scenario(std::string_view text, Scenario& scenario) {
    Scenario s;
    std::size_t number = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = detail::trim(text.substr(start, end - start));
        start = end + 1;
        ++number;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(number) + ": ";
        if (line.substr(0, 3) == "at ") {
            std::vector<std::string_view> words;
            for (std::size_t at = 3; at < line.size();) {
                const std::size_t stop = std::min(line.find(' ', at), line.size());
                if (stop > at) {
                    words.push_back(line.substr(at, stop - at));
                }
                at = stop + 1;
            }
            Action action;
            if (words.size() != 3 || !detail::to_double(words[0], action.at_s) || !(action.at_s >= 0.0 && action.at_s <= 86400.0)) {
                return where + "expected: at SECONDS primary|backup|order WHAT";
            }
            if (words[1] == "order") {
                bool found = words[2] == "auto";
                for (const OnAir o : {OnAir::Primary, OnAir::Backup, OnAir::File, OnAir::Silence}) {
                    if (words[2] == name(o)) {
                        action.order = o;
                        found = true;
                    }
                }
                if (!found) {
                    return where + "unknown order";
                }
            } else {
                action.input = words[1] == "primary" ? 0 : words[1] == "backup" ? 1 : -1;
                constexpr const char* kStates[] = {"on", "lost", "no_signal", "unlocked", "silent", "frozen", "inverted"};
                const auto* found = std::find(std::begin(kStates), std::end(kStates), words[2]);
                if (action.input < 0 || found == std::end(kStates)) {
                    return where + "unknown input or state";
                }
                action.state = static_cast<SimState>(found - std::begin(kStates));
            }
            if (!s.actions.empty() && action.at_s < s.actions.back().at_s) {
                return where + "the times must not go back";
            }
            if (s.actions.size() >= 1000) {
                return where + "too many actions";
            }
            s.actions.push_back(action);
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            return where + "expected key = value";
        }
        const std::string key(detail::trim(line.substr(0, equals)));
        const std::string_view value = detail::trim(line.substr(equals + 1));
        bool ok = true;
        if (key == "seconds") {
            ok = detail::to_double(value, s.seconds) && s.seconds > 0.0 && s.seconds <= 86400.0;
        } else if (key == "emergency_file") {
            s.emergency_file = std::string(value);
        } else if (key == "notice_file") {
            s.notice_file = std::string(value);
        } else if (key == "packet_loss") {
            ok = detail::to_double(value, s.loss) && s.loss >= 0.0 && s.loss <= 0.5;
        } else if (key == "primary_drift_ppm") {
            ok = detail::to_double(value, s.primary_ppm) && std::fabs(s.primary_ppm) <= 1000.0;
        } else if (key == "backup_drift_ppm") {
            ok = detail::to_double(value, s.backup_ppm) && std::fabs(s.backup_ppm) <= 1000.0;
        } else if (key == "silent_off_s") {
            ok = detail::to_double(value, s.silent_off_s) && s.silent_off_s >= 1.0 && s.silent_off_s <= 86400.0;
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    scenario = s;
    return std::string();
}

struct InputsReport {
    std::vector<SwitchEvent> events;
    std::uint64_t blocks = 0;
    std::uint32_t late = 0;
    std::uint32_t empty = 0;
    std::uint32_t errors = 0;
    std::uint64_t underruns = 0;  // times a live input ran dry, both inputs together
    OnAir on_air = OnAir::Silence;
    EngineState engine = EngineState::Idle;
    double mpx_power_dbr = -120.0;
    double mpx_gain_db = 0.0;
    bool complete = false;  // the chain ended with its END block
    bool processed = false;  // the audio went through the multiband processor, which gives the two below
    double processor_latency_ms = 0.0;
    encoder::ProcessorMeters processor;
};

// Runs the scenario in steps of 5 ms. `file` and `notice` may hold no audio.
inline InputsReport run_inputs(const Settings& settings, const MpxConfig& mpx, const Scenario& scenario, const Audio& file,
                               const Audio& notice, const SimFpgaFm::Sink& sink) {
    SharedRegion region;
    if (region.data() == nullptr) {
        throw std::runtime_error("the shared memory could not be made");
    }
    FmArea area(region.data());
    area.format(0, 1, 1);
    SimModuleSettings first;
    SimModuleSettings second;
    first.clock_ppm = scenario.primary_ppm;
    second.clock_ppm = scenario.backup_ppm;
    second.tone_hz = 1499.0;
    second.ssrc = 0x53494D32;
    first.loss = second.loss = scenario.loss;
    SimInputModule modules[2] = {SimInputModule(first), SimInputModule(second)};
    SwitchRules rules;
    rules.silent_off_s = scenario.silent_off_s;
    InputBank bank(first.format, second.format, settings.engine.buffer_ms, rules);
    for (const auto& [clip, audio] : {std::pair<Clip*, const Audio*>{&bank.emergency_file(), &file}, {&bank.notice(), &notice}}) {
        if (audio->frames() != 0) {
            const std::string problem = clip->set(audio->stereo, audio->rate_hz);
            if (!problem.empty()) {
                throw std::invalid_argument(problem);
            }
        }
    }
    SignalFm engine(settings.engine, mpx, 48000.0, area);
    engine.set_feed(&bank);
    SimFpgaFm fpga(area, sink);
    constexpr double kTick = 0.005;
    const auto ticks = static_cast<std::uint64_t>(scenario.seconds / kTick);
    std::size_t next = 0;
    bool stopping = false;
    engine.start();
    for (std::uint64_t tick = 0; tick < ticks + 2000; ++tick) {
        const double now = static_cast<double>(tick) * kTick;
        while (next < scenario.actions.size() && scenario.actions[next].at_s <= now) {
            const Action& a = scenario.actions[next++];
            if (a.input < 0) {
                bank.order(a.order);
            } else {
                modules[a.input].set_state(a.state);
            }
        }
        for (int i = 0; i < 2; ++i) {
            rtp::Input& stream = bank.input(i == 0 ? OnAir::Primary : OnAir::Backup).stream();
            modules[i].advance(kTick, [&stream](const std::vector<std::uint8_t>& packet) { stream.push(packet.data(), packet.size()); });
        }
        fpga.advance(kTick);
        engine.step(tick * 5000000ULL + 5000000ULL);
        if (!stopping && tick >= ticks) {
            engine.stop();
            stopping = true;
        }
        const bool ended = engine.state() == EngineState::Idle || engine.state() == EngineState::Held;
        if (engine.state() == EngineState::Error || (stopping && ended && area.empty() && fpga.state() == ChannelState::Off)) {
            break;
        }
    }
    InputsReport report;
    report.events = bank.events();
    report.blocks = fpga.emitted();
    report.late = fpga.late();
    report.empty = fpga.empties();
    report.errors = fpga.errors();
    report.underruns = bank.input(OnAir::Primary).underruns() + bank.input(OnAir::Backup).underruns();
    report.on_air = bank.on_air();
    report.engine = engine.state();
    report.mpx_power_dbr = engine.mpx_power_dbr();
    report.mpx_gain_db = engine.mpx_gain_db();
    report.processed = engine.processing();
    report.processor_latency_ms = engine.processor_latency_ms();
    report.processor = engine.processor_meters();
    report.complete = fpga.state() == ChannelState::Off && (engine.state() == EngineState::Idle || engine.state() == EngineState::Held);
    return report;
}

// The --scenario form of the command line tool: same exit codes as main_program().
inline int scenario_program(const std::vector<std::string>& arguments) {
    std::string config_path;
    std::string scenario_path;
    std::string output;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const std::string& a = arguments[i];
        std::string* target = a == "--config" ? &config_path : a == "--scenario" ? &scenario_path : a == "--output" ? &output : nullptr;
        if (target == nullptr || i + 1 >= arguments.size()) {
            target = nullptr;
        } else {
            *target = arguments[++i];
        }
        if (target == nullptr) {
            std::fprintf(stderr, "usage: synwave-signal-fm --config FILE --scenario FILE [--output OUT.swfb]\n");
            return 2;
        }
    }
    const auto fail = [](const std::string& problem) {
        std::fprintf(stderr, "synwave-signal-fm: %s\n", problem.c_str());
        return 2;
    };
    std::vector<std::uint8_t> bytes;
    const auto text = [&bytes] { return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()); };
    std::string problem = read_file(config_path, 65536, bytes);
    Settings settings;
    if (problem.empty()) {
        problem = parse_settings(text(), settings);
    }
    if (!problem.empty()) {
        return fail(config_path + ": " + problem);
    }
    problem = load_processor(config_path, settings);
    if (!problem.empty()) {
        return fail(problem);
    }
    MpxConfig mpx;
    if (!settings.mpx_config.empty()) {
        const std::filesystem::path path = std::filesystem::path(config_path).parent_path() / settings.mpx_config;
        problem = read_file(path, 65536, bytes);
        if (problem.empty()) {
            problem = parse_mpx_config(text(), mpx);
        }
        if (!problem.empty()) {
            return fail(path.string() + ": " + problem);
        }
    }
    problem = read_file(scenario_path, 65536, bytes);
    Scenario scenario;
    if (problem.empty()) {
        problem = parse_scenario(text(), scenario);
    }
    if (!problem.empty()) {
        return fail(scenario_path + ": " + problem);
    }
    // A clip that is missing or broken is a warning: the station goes on without it.
    const auto load = [&](const std::string& relative, Audio& audio) {
        if (relative.empty()) {
            return;
        }
        std::vector<std::uint8_t> data;
        std::string error = read_file(std::filesystem::path(scenario_path).parent_path() / relative, Clip::kMaxBytes, data);
        if (error.empty()) {
            error = parse_wav(data, audio);
        }
        if (error.empty() && static_cast<double>(audio.frames()) < 0.1 * audio.rate_hz) {
            error = "shorter than 100 ms";
        }
        if (!error.empty()) {
            std::fprintf(stderr, "synwave-signal-fm: warning: %s not used: %s\n", relative.c_str(), error.c_str());
            audio = Audio{};
        }
    };
    Audio file;
    Audio notice;
    load(scenario.emergency_file, file);
    load(scenario.notice_file, notice);
    if (!output.empty() && scenario.seconds * 200.0 * static_cast<double>(sizeof(QueueItem) + kFmBlockBytes) / 1e6 > settings.max_output_mb) {
        return fail("the block file would pass max_output_mb");
    }
    std::ofstream out;
    if (!output.empty()) {
        out.open(output, std::ios::binary | std::ios::trunc);
        const auto header = block_file_header();
        out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
        if (!out) {
            return fail("cannot write " + output);
        }
    }
    const InputsReport report = run_inputs(settings, mpx, scenario, file, notice,
                                           [&out](const QueueItem& item, const SimFpgaFm::Samples& samples) {
                                               if (out.is_open()) {
                                                   out.write(reinterpret_cast<const char*>(&item), sizeof(item));
                                                   out.write(reinterpret_cast<const char*>(samples.data()),
                                                             static_cast<std::streamsize>(kFmBlockBytes));
                                               }
                                           });
    for (const SwitchEvent& e : report.events) {
        std::printf("simulated=1 event at_s=%.2f from=%s to=%s reason=\"%s\" lasted_s=%.2f\n", e.at_s, name(e.from), name(e.to),
                    e.reason, e.lasted_s);
    }
    std::printf("simulated=1 blocks=%llu late=%u empty=%u errors=%u underruns=%llu on_air=%s held=%d mpx_power_dbr=%.1f mpx_gain_db=%.1f%s\n",
                static_cast<unsigned long long>(report.blocks), report.late, report.empty, report.errors,
                static_cast<unsigned long long>(report.underruns), name(report.on_air),
                report.engine == EngineState::Held ? 1 : 0, report.mpx_power_dbr, report.mpx_gain_db,
                report.processed ? processor_fields(report.processor_latency_ms, report.processor).c_str() : "");
    out.flush();
    if ((out.is_open() && !out) || !report.complete || report.errors != 0) {
        std::fprintf(stderr, "synwave-signal-fm: the run did not finish cleanly\n");
        return 1;
    }
    return 0;
}

}  // namespace synwave::mux::fmrun
