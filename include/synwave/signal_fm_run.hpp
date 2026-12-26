// =============================================================================
// SYNWAVE - include/synwave/signal_fm_run.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "synwave/signal_fm.hpp"
#include "synwave/sim_fpga_fm.hpp"

// What synwave-signal-fm does: settings file, WAV input, a run of the engine against the SIMULATED FPGA on a virtual
// clock, and the block file.

namespace synwave::mux::fmrun {

constexpr std::size_t kMaxWavBytes = 256U * 1024U * 1024U;
constexpr std::size_t kBlockFileHeaderBytes = 32;
constexpr std::uint16_t kBlockFileSimulated = 1;

struct Settings {
    SignalFmConfig engine;
    std::string mpx_config;  // path of the composite settings; empty for the defaults
    bool loop = false;
    double max_output_mb = 256.0;
    double source_drift_ppm = 0.0;  // simulated error of the clock of the source
    std::string processor_file;     // station settings of the audio processor; empty for the defaults
    std::string preset_file;        // its sound; empty for the neutral preset
};

// "key = value" lines over the defaults; '#' starts a comment line. Empty on success.
inline std::string parse_settings(std::string_view text, Settings& settings) {
    Settings s;
    std::size_t line_number = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = detail::trim(text.substr(start, end - start));
        start = end + 1;
        ++line_number;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(line_number) + ": ";
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            return where + "expected key = value";
        }
        const std::string key(detail::trim(line.substr(0, equals)));
        const std::string_view value = detail::trim(line.substr(equals + 1));
        bool ok = true;
        if (key == "preemphasis_us") {
            ok = detail::to_double(value, s.engine.preemphasis_us);
        } else if (key == "input_gain_db") {
            ok = detail::to_double(value, s.engine.input_gain_db);
        } else if (key == "buffer_ms") {
            ok = detail::to_double(value, s.engine.buffer_ms);
        } else if (key == "mpx_power_control") {
            ok = detail::to_bool(value, s.engine.mpx_power_control);
        } else if (key == "audio_processor") {
            ok = detail::to_bool(value, s.engine.audio_processor);
        } else if (key == "processor_file") {
            s.processor_file = std::string(value);
        } else if (key == "preset_file") {
            s.preset_file = std::string(value);
        } else if (key == "mpx_config") {
            s.mpx_config = std::string(value);
        } else if (key == "loop") {
            ok = detail::to_bool(value, s.loop);
        } else if (key == "max_output_mb") {
            ok = detail::to_double(value, s.max_output_mb) && s.max_output_mb > 0.0 && s.max_output_mb <= 4096.0;
        } else if (key == "source_drift_ppm") {
            ok = detail::to_double(value, s.source_drift_ppm) && std::fabs(s.source_drift_ppm) <= 1000.0;
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    const std::string problem = validate(s.engine);
    if (!problem.empty()) {
        return problem;
    }
    settings = s;
    return std::string();
}

struct Audio {
    double rate_hz = 0.0;
    std::vector<float> stereo;  // interleaved; a mono file gives the same on both
    std::size_t frames() const { return stereo.size() / 2; }
};

// RIFF/WAVE with PCM of 16, 24 or 32 bits or float of 32 bits, one or two channels. Empty on success.
inline std::string parse_wav(const std::vector<std::uint8_t>& bytes, Audio& audio) {
    const auto u16 = [&](std::size_t at) { return static_cast<std::uint32_t>(bytes[at]) | (static_cast<std::uint32_t>(bytes[at + 1]) << 8); };
    const auto u32 = [&](std::size_t at) { return u16(at) | (u16(at + 2) << 16); };
    const auto tag = [&](std::size_t at, const char* name) { return std::memcmp(&bytes[at], name, 4) == 0; };
    if (bytes.size() < 12 || !tag(0, "RIFF") || !tag(8, "WAVE")) {
        return "not a RIFF/WAVE file";
    }
    std::uint32_t format = 0;
    std::uint32_t channels = 0;
    std::uint32_t rate = 0;
    std::uint32_t bits = 0;
    std::size_t at = 12;
    while (at + 8 <= bytes.size()) {
        const std::size_t size = u32(at + 4);
        const std::size_t body = at + 8;
        if (size > bytes.size() - body) {
            return "a chunk is longer than the file";
        }
        if (tag(at, "fmt ")) {
            if (size < 16) {
                return "the format chunk is too short";
            }
            format = u16(body);
            channels = u16(body + 2);
            rate = u32(body + 4);
            bits = u16(body + 14);
            if (format == 0xFFFE && size >= 40) {
                format = u16(body + 24);  // extensible: the first word of the sub-format
            }
        } else if (tag(at, "data")) {
            const bool pcm = format == 1 && (bits == 16 || bits == 24 || bits == 32);
            const bool real = format == 3 && bits == 32;
            if (!(pcm || real)) {
                return "only PCM of 16, 24 or 32 bits and float of 32 bits are read";
            }
            if (channels < 1 || channels > 2) {
                return "only one or two channels are read";
            }
            if (rate < 8000 || rate > 192000) {
                return "the sample rate must be between 8000 and 192000 Hz";
            }
            const std::size_t width = bits / 8;
            const std::size_t frames = size / (width * channels);
            if (frames == 0) {
                return "the file has no audio";
            }
            audio.rate_hz = rate;
            audio.stereo.assign(frames * 2, 0.0F);
            for (std::size_t n = 0; n < frames; ++n) {
                for (std::size_t c = 0; c < channels; ++c) {
                    const std::size_t p = body + (n * channels + c) * width;
                    float value = 0.0F;
                    if (real) {
                        const std::uint32_t raw = u32(p);
                        std::memcpy(&value, &raw, 4);
                        value = std::isfinite(value) ? value : 0.0F;
                    } else {
                        std::uint32_t raw = 0;
                        for (std::size_t b = 0; b < width; ++b) {
                            raw |= static_cast<std::uint32_t>(bytes[p + b]) << (8 * (4 - width + b));
                        }
                        value = static_cast<float>(static_cast<double>(static_cast<std::int32_t>(raw)) / 2147483648.0);
                    }
                    audio.stereo[2 * n + c] = value;
                }
                if (channels == 1) {
                    audio.stereo[2 * n + 1] = audio.stereo[2 * n];
                }
            }
            return std::string();
        }
        at = body + size + (size & 1U);
    }
    return "the file has no data chunk";
}

struct Report {
    std::uint64_t blocks = 0;
    std::uint64_t underruns = 0;
    std::uint64_t ceiling_hits = 0;
    std::uint64_t restarts = 0;
    std::uint32_t late = 0;
    std::uint32_t empty = 0;
    std::uint32_t errors = 0;
    double peak_deviation_hz = 0.0;
    double trim_ppm = 0.0;
    double mpx_power_dbr = -120.0;
    double mpx_gain_db = 0.0;
    bool drift_alarm = false;
    bool complete = false;  // the chain ended with its END block
    bool processed = false;  // the audio went through the multiband processor, which gives the two below
    double processor_latency_ms = 0.0;
    encoder::ProcessorMeters processor;
};

// Runs the engine and the simulated FPGA in steps of 5 ms of virtual time. The source gives audio at its own rate (with
// the simulated clock error) until `seconds` have passed or, with seconds = 0, until the file ends; then the engine
// stops. Every block the simulated FPGA emits goes to `sink`.
inline Report run(const Settings& settings, const MpxConfig& mpx, const Audio& audio, double seconds, const SimFpgaFm::Sink& sink) {
    SharedRegion region;
    if (region.data() == nullptr) {
        throw std::runtime_error("the shared memory could not be made");
    }
    FmArea area(region.data());
    area.format(0, 1, 1);
    SignalFm engine(settings.engine, mpx, audio.rate_hz, area);
    SimFpgaFm fpga(area, sink);
    constexpr double kTick = 0.005;
    const double per_tick = audio.rate_hz * kTick * (1.0 + settings.source_drift_ppm * 1e-6);
    const double length = seconds > 0.0 ? seconds : 0.0;  // 0: the file plays once, looped or not
    double owed = audio.rate_hz * settings.engine.buffer_ms / 1000.0 + per_tick;
    std::size_t position = 0;
    std::uint64_t tick = 0;
    bool stopping = false;
    engine.start();
    for (;;) {
        std::size_t wanted = static_cast<std::size_t>(owed);
        owed -= static_cast<double>(wanted);
        while (wanted > 0 && !stopping) {
            if (position == audio.frames()) {
                if (!settings.loop) {
                    break;
                }
                position = 0;
            }
            const std::size_t take = std::min(wanted, audio.frames() - position);
            engine.push_audio(audio.stereo.data() + 2 * position, take);
            position += take;
            wanted -= take;
        }
        owed += per_tick;
        fpga.advance(kTick);
        engine.step(tick * 5000000ULL + 5000000ULL);
        ++tick;
        const double now = static_cast<double>(tick) * kTick;
        const bool file_done = position == audio.frames() && !settings.loop && engine.waiting_ms() < 1.0;
        const bool single_pass = settings.loop && length == 0.0 && position == audio.frames();
        if (!stopping && ((length > 0.0 && now >= length) || (length == 0.0 && (file_done || single_pass)))) {
            engine.stop();
            stopping = true;
        }
        if (engine.state() == EngineState::Error || (stopping && engine.state() == EngineState::Idle && area.empty() &&
                                                     fpga.state() != ChannelState::Run && fpga.state() != ChannelState::Ready &&
                                                     fpga.state() != ChannelState::Fill)) {
            break;
        }
        if (now > length + static_cast<double>(audio.frames()) / audio.rate_hz + 30.0) {
            break;  // never hang
        }
    }
    Report report;
    report.blocks = fpga.emitted();
    report.underruns = engine.underruns();
    report.ceiling_hits = engine.ceiling_hits();
    report.restarts = engine.restarts();
    report.late = fpga.late();
    report.empty = fpga.empties();
    report.errors = fpga.errors();
    report.peak_deviation_hz = engine.peak_deviation_hz();
    report.trim_ppm = engine.trim_ppm();
    report.mpx_power_dbr = engine.mpx_power_dbr();
    report.mpx_gain_db = engine.mpx_gain_db();
    report.drift_alarm = engine.drift_alarm();
    report.processed = engine.processing();
    report.processor_latency_ms = engine.processor_latency_ms();
    report.processor = engine.processor_meters();
    report.complete = stopping && engine.state() == EngineState::Idle && fpga.state() == ChannelState::Off;
    return report;
}

// Block file: a header of 32 bytes ("SWFB", version 1, flags with bit 0 = simulated, sample rate, samples per block and
// the deviation of full scale), then for each block its 32 byte queue item and 960 samples of 32 bits.
inline std::array<std::uint8_t, kBlockFileHeaderBytes> block_file_header() {
    std::array<std::uint8_t, kBlockFileHeaderBytes> header{};
    std::memcpy(header.data(), "SWFB", 4);
    const std::uint16_t version = 1;
    const std::uint16_t flags = kBlockFileSimulated;
    const std::uint32_t rate = 192000;
    const std::uint32_t samples = static_cast<std::uint32_t>(kFmBlockSamples);
    const std::uint32_t full_scale = static_cast<std::uint32_t>(kFullScaleDeviationHz);
    std::memcpy(&header[4], &version, 2);
    std::memcpy(&header[6], &flags, 2);
    std::memcpy(&header[8], &rate, 4);
    std::memcpy(&header[12], &samples, 4);
    std::memcpy(&header[16], &full_scale, 4);
    return header;
}

inline std::string read_file(const std::filesystem::path& path, std::size_t limit, std::vector<std::uint8_t>& out) {
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(path, error);
    if (error || !std::filesystem::is_regular_file(path, error)) {
        return "cannot read " + path.string();
    }
    if (size > limit) {
        return path.string() + " is larger than the limit";
    }
    out.resize(static_cast<std::size_t>(size));
    std::ifstream in(path, std::ios::binary);
    in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
    return in ? std::string() : "cannot read " + path.string();
}

// The meters of the audio processor as fields of the last line of a run.
inline std::string processor_fields(double latency_ms, const encoder::ProcessorMeters& m) {
    char text[512];
    std::snprintf(text, sizeof(text),
                  " processor=1 latency_ms=%.2f input_peak=%.3f output_peak=%.3f agc_gain_db=%.1f"
                  " band_agc_gain_db=%.1f/%.1f/%.1f/%.1f/%.1f band_reduction_db=%.1f/%.1f/%.1f/%.1f/%.1f"
                  " hf_reduction_db=%.1f clip_percent=%.2f bad_samples=%llu",
                  latency_ms, m.input_peak, m.output_peak, m.agc_gain_db, m.band_agc_gain_db[0], m.band_agc_gain_db[1],
                  m.band_agc_gain_db[2], m.band_agc_gain_db[3], m.band_agc_gain_db[4], m.band_reduction_db[0],
                  m.band_reduction_db[1], m.band_reduction_db[2], m.band_reduction_db[3], m.band_reduction_db[4], m.hf_reduction_db,
                  m.clip_percent, m.bad_samples);
    return text;
}

// Reads the two files of the audio processor, named from the folder of the settings file. They are checked whether or not
// the processor is on. Empty on success.
inline std::string load_processor(const std::string& config_path, Settings& settings) {
    const std::filesystem::path folder = std::filesystem::path(config_path).parent_path();
    std::vector<std::uint8_t> bytes;
    const auto text = [&bytes] { return std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()); };
    for (const bool station : {true, false}) {
        const std::string& name = station ? settings.processor_file : settings.preset_file;
        if (name.empty()) {
            continue;
        }
        const std::filesystem::path path = folder / name;
        std::string problem = read_file(path, 65536, bytes);
        if (!problem.empty()) {
            return problem;
        }
        problem = station ? encoder::parse_station(text(), settings.engine.station)
                          : encoder::parse_preset(text(), settings.engine.preset);
        if (!problem.empty()) {
            return path.string() + ": " + problem;
        }
    }
    return std::string();
}

// The command line tool: 0 on success, 1 when the run failed, 2 on a usage or settings error.
inline int main_program(const std::vector<std::string>& arguments) {
    std::string config_path;
    std::string input;
    std::string output;
    double seconds = 0.0;
    bool check = false;
    const auto usage = [] {
        std::fprintf(stderr, "usage: synwave-signal-fm --config FILE [--check] [--input IN.wav --output OUT.swfb] [--seconds N]\n");
        return 2;
    };
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const std::string& a = arguments[i];
        const bool more = i + 1 < arguments.size();
        if (a == "--check") {
            check = true;
        } else if (a == "--config" && more) {
            config_path = arguments[++i];
        } else if (a == "--input" && more) {
            input = arguments[++i];
        } else if (a == "--output" && more) {
            output = arguments[++i];
        } else if (a == "--seconds" && more) {
            if (!detail::to_double(arguments[++i], seconds) || !(seconds > 0.0 && seconds <= 86400.0)) {
                return usage();
            }
        } else {
            return usage();
        }
    }
    if (config_path.empty() || (!check && (input.empty() || output.empty()))) {
        return usage();
    }
    const auto fail = [](const std::string& problem) {
        std::fprintf(stderr, "synwave-signal-fm: %s\n", problem.c_str());
        return 2;
    };

    std::vector<std::uint8_t> bytes;
    std::string problem = read_file(config_path, 65536, bytes);
    if (!problem.empty()) {
        return fail(problem);
    }
    Settings settings;
    problem = parse_settings(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), settings);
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
        if (!problem.empty()) {
            return fail(problem);
        }
        problem = parse_mpx_config(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), mpx);
        if (!problem.empty()) {
            return fail(path.string() + ": " + problem);
        }
    }
    if (mpx.sample_rate_hz != SignalFm::kMpxRate) {
        return fail("sample_rate_hz of the composite must be 192000");
    }
    if (check) {
        std::printf("settings ok\n");
        return 0;
    }

    std::error_code error;
    if (std::filesystem::exists(output, error) && std::filesystem::equivalent(input, output, error)) {
        return fail("the output is the input file");
    }
    problem = read_file(input, kMaxWavBytes, bytes);
    if (!problem.empty()) {
        return fail(problem);
    }
    Audio audio;
    problem = parse_wav(bytes, audio);
    if (!problem.empty()) {
        return fail(input + ": " + problem);
    }
    const double planned = seconds > 0.0 ? seconds : static_cast<double>(audio.frames()) / audio.rate_hz;
    const double megabytes = planned * 200.0 * static_cast<double>(sizeof(QueueItem) + kFmBlockBytes) / 1e6;
    if (megabytes > settings.max_output_mb) {
        return fail("the block file would pass max_output_mb");
    }
    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    const auto header = block_file_header();
    out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (!out) {
        return fail("cannot write " + output);
    }
    const Report report = run(settings, mpx, audio, seconds, [&out](const QueueItem& item, const SimFpgaFm::Samples& samples) {
        out.write(reinterpret_cast<const char*>(&item), sizeof(item));
        out.write(reinterpret_cast<const char*>(samples.data()), static_cast<std::streamsize>(kFmBlockBytes));
    });
    out.flush();
    std::printf("simulated=1 blocks=%llu underruns=%llu late=%u empty=%u errors=%u restarts=%llu ceiling_hits=%llu "
                "peak_deviation_hz=%.0f trim_ppm=%.1f drift_alarm=%d mpx_power_dbr=%.1f mpx_gain_db=%.1f%s\n",
                static_cast<unsigned long long>(report.blocks), static_cast<unsigned long long>(report.underruns), report.late,
                report.empty, report.errors, static_cast<unsigned long long>(report.restarts),
                static_cast<unsigned long long>(report.ceiling_hits), report.peak_deviation_hz, report.trim_ppm,
                report.drift_alarm ? 1 : 0, report.mpx_power_dbr, report.mpx_gain_db,
                report.processed ? processor_fields(report.processor_latency_ms, report.processor).c_str() : "");
    if (!out || !report.complete || report.errors != 0) {
        std::fprintf(stderr, "synwave-signal-fm: the run did not finish cleanly\n");
        return 1;
    }
    return 0;
}

}  // namespace synwave::mux::fmrun
