// =============================================================================
// SYNWAVE - tests/test_signal_fm.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// The FM signal engine against the SIMULATED FPGA: composite read back from the blocks, the chain of times, restarts, the
// block file and the command line. Synthetic signals on a host; nothing is transmitted.
#include "synwave/signal_fm_run.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "check.hpp"

namespace {

using namespace synwave::mux;
namespace fmrun = synwave::mux::fmrun;
namespace test = synwave::test;
namespace rds = synwave::mux::rds;

fmrun::Audio tone(double rate, double seconds, double left, double right, double hz) {
    fmrun::Audio audio;
    audio.rate_hz = rate;
    const std::size_t frames = static_cast<std::size_t>(rate * seconds);
    audio.stereo.resize(frames * 2);
    for (std::size_t n = 0; n < frames; ++n) {
        const double s = std::sin(test::kTwoPi * hz * static_cast<double>(n) / rate);
        audio.stereo[2 * n] = static_cast<float>(left * s);
        audio.stereo[2 * n + 1] = static_cast<float>(right * s);
    }
    return audio;
}

struct Output {
    std::vector<double> composite;  // 1.0 is 75 kHz
    std::vector<QueueItem> items;
    fmrun::Report report;
};

Output render(const fmrun::Settings& settings, const MpxConfig& mpx, const fmrun::Audio& audio, double seconds) {
    Output out;
    out.report = fmrun::run(settings, mpx, audio, seconds, [&out](const QueueItem& item, const SimFpgaFm::Samples& samples) {
        out.items.push_back(item);
        for (const std::int32_t q : samples) {
            out.composite.push_back(static_cast<double>(q) / 2147483648.0 * 150000.0 / 75000.0);
        }
    });
    return out;
}

double level(const std::vector<double>& x, std::size_t from, double hz) {
    const std::vector<double> window(x.begin() + static_cast<std::ptrdiff_t>(from),
                                     x.begin() + static_cast<std::ptrdiff_t>(from + test::kWindow));
    return std::abs(test::component(window, hz));
}

std::vector<std::uint8_t> wav16(const fmrun::Audio& audio) {
    std::vector<std::uint8_t> out;
    const auto text = [&out](const char* t) { out.insert(out.end(), t, t + 4); };
    const auto put = [&out](std::uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) {
            out.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
        }
    };
    const std::uint32_t data = static_cast<std::uint32_t>(audio.stereo.size() * 2);
    text("RIFF");
    put(36 + data, 4);
    text("WAVE");
    text("fmt ");
    put(16, 4);
    put(1, 2);
    put(2, 2);
    put(static_cast<std::uint32_t>(audio.rate_hz), 4);
    put(static_cast<std::uint32_t>(audio.rate_hz) * 4, 4);
    put(4, 2);
    put(16, 2);
    text("data");
    put(data, 4);
    for (const float v : audio.stereo) {
        put(static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(v * 32767.0F))), 2);
    }
    return out;
}

fmrun::Audio noise(double seconds, unsigned seed) {
    fmrun::Audio audio;
    audio.rate_hz = 48000.0;
    audio.stereo.resize(static_cast<std::size_t>(48000.0 * seconds) * 2);
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> uniform(-1.0F, 1.0F);
    for (float& v : audio.stereo) {
        v = uniform(random);
    }
    return audio;
}

int audio_processor() {
    CHECK(!fmrun::Settings().engine.audio_processor);
    MpxConfig mpx;

    // Off, the settings of the processor change nothing.
    fmrun::Settings plain;
    fmrun::Settings unused;
    unused.engine.preset.drive_db = 9.0;
    const fmrun::Audio programme = noise(0.3, 7);
    const Output without = render(plain, mpx, programme, 0.0);
    CHECK(without.composite == render(unused, mpx, programme, 0.0).composite);
    CHECK(!without.report.processed);

    // On: the pilot is as it was, and the pre-emphasis is the one of the engine settings.
    fmrun::Settings on;
    on.engine.audio_processor = true;
    on.engine.preset.phase_rotator = false;
    on.engine.preset.agc_enabled = false;
    on.engine.preset.multiband_compressor = false;
    fmrun::Settings off_emphasis = on;
    off_emphasis.engine.preemphasis_us = 0.0;
    fmrun::Settings americas = on;
    americas.engine.preemphasis_us = 75.0;
    const fmrun::Audio high = tone(48000.0, 0.6, 0.05, 0.05, 10000.0);
    const std::size_t from = 2 * test::kWindow;
    const double flat = level(render(off_emphasis, mpx, high, 0.0).composite, from, 10000.0);
    const Output europe = render(on, mpx, high, 0.0);
    const double lift_50 = test::decibels(level(europe.composite, from, 10000.0) / flat);
    const double lift_75 = test::decibels(level(render(americas, mpx, high, 0.0).composite, from, 10000.0) / flat);
    CHECK(lift_50 > 9.0 && lift_50 < 12.0);
    CHECK(lift_75 > 12.5 && lift_75 < 15.0);
    CHECK(std::fabs(level(europe.composite, from, 19000.0) - 0.09) < 0.001);
    CHECK(europe.report.processed && europe.report.complete && europe.report.errors == 0);
    CHECK(europe.report.processor_latency_ms > 1.0 && europe.report.processor_latency_ms < 20.0);
    CHECK(europe.report.processor.input_peak > 0.04 && europe.report.processor.output_peak > 0.1);

    // Loud noise, driven hard: audio and pilot stay under full deviation, the meters move and a run repeats exactly.
    fmrun::Settings loud;
    loud.engine.audio_processor = true;
    loud.engine.preset.drive_db = 12.0;
    loud.engine.preset.band_agc = true;
    loud.engine.preset.band_agc_down_db_per_s = 20.0;
    const fmrun::Audio wall = noise(1.0, 11);
    const Output first = render(loud, mpx, wall, 0.0);
    double peak = 0.0;
    for (const double v : first.composite) {
        peak = std::max(peak, std::fabs(v));
    }
    CHECK(peak <= mpx.audio_level + mpx.pilot_level + 1e-6 && peak > 0.5);
    CHECK(first.report.processor.clip_percent > 0.0 && first.report.processor.band_reduction_db[4] > 0.0);
    CHECK(first.report.processor.band_agc_gain_db[4] < -1.0);
    CHECK(first.report.ceiling_hits == 0 && first.report.underruns <= 1);
    CHECK(render(loud, mpx, wall, 0.0).composite == first.composite);
    const std::string fields = fmrun::processor_fields(first.report.processor_latency_ms, first.report.processor);
    CHECK(fields.find(" processor=1 ") == 0 && fields.find("band_reduction_db=") != std::string::npos);

    // The settings file and the two files it names.
    fmrun::Settings read;
    CHECK(fmrun::parse_settings("audio_processor = true\nprocessor_file = fm_processor.conf\npreset_file = fm_processor.preset\n",
                                read)
              .empty());
    CHECK(read.engine.audio_processor);
    const std::string examples = SYNWAVE_MUX_EXAMPLES;
    CHECK(fmrun::load_processor(examples + "/signal_fm.conf", read).empty());
    CHECK(read.engine.preset.name == "neutral" && !read.engine.preset.band_agc);
    fmrun::Settings missing;
    missing.preset_file = "no_such.preset";
    CHECK(!fmrun::load_processor(examples + "/signal_fm.conf", missing).empty());
    fmrun::Settings wrong;
    wrong.preset_file = "fm_processor.conf";
    CHECK(!fmrun::load_processor(examples + "/signal_fm.conf", wrong).empty());
    CHECK(!fmrun::parse_settings("audio_processor = perhaps\n", read).empty());
    return 0;
}

}  // namespace

int main() {
    if (audio_processor() != 0) {
        return 1;
    }
    fmrun::Settings flat;
    flat.engine.preemphasis_us = 0.0;
    MpxConfig mpx;

    // Pilot, mono sum and stereo difference read back from the blocks, with the source at 48 kHz.
    {
        const Output out = render(flat, mpx, tone(48000.0, 1.0, 0.8, 0.0, 1000.0), 0.0);
        CHECK(out.report.complete && out.report.errors == 0 && out.report.late == 0 && out.report.empty == 0);
        CHECK(out.report.underruns <= 1 && out.report.restarts == 0);
        CHECK(out.items.size() > 190 && out.items.size() < 230);
        CHECK((out.items.front().flags & kFlagStart) != 0 && (out.items.back().flags & kFlagEnd) != 0);
        for (std::size_t i = 1; i < out.items.size(); ++i) {
            CHECK(out.items[i].emit_time == out.items[i - 1].emit_time + kTimeUnitsPerBlock);
            CHECK(out.items[i].sequence == out.items[i - 1].sequence + 1);
        }
        const std::size_t from = 2 * test::kWindow;
        CHECK(std::fabs(level(out.composite, from, 19000.0) - 0.09) < 0.0001);
        CHECK(std::fabs(level(out.composite, from, 1000.0) - 0.85 * 0.4) < 0.001);
        CHECK(std::fabs(level(out.composite, from, 37000.0) - 0.85 * 0.2) < 0.001);
        CHECK(std::fabs(level(out.composite, from, 39000.0) - 0.85 * 0.2) < 0.001);
        CHECK(out.report.peak_deviation_hz < 75000.0);
    }

    // Pre-emphasis of 50 us lifts 10 kHz by about 10 dB; above 19 kHz the audio is gone.
    {
        fmrun::Settings emphasised;
        const Output high = render(emphasised, mpx, tone(48000.0, 0.6, 0.1, 0.1, 10000.0), 0.0);
        const Output low = render(flat, mpx, tone(48000.0, 0.6, 0.1, 0.1, 10000.0), 0.0);
        const double lift = test::decibels(level(high.composite, 2 * test::kWindow, 10000.0) / level(low.composite, 2 * test::kWindow, 10000.0));
        CHECK(lift > 9.0 && lift < 12.0);
        const Output above = render(flat, mpx, tone(48000.0, 0.6, 0.5, 0.5, 21000.0), 0.0);
        CHECK(level(above.composite, 2 * test::kWindow, 21000.0) < 1e-4);
        CHECK(level(above.composite, 2 * test::kWindow, 27000.0) < 1e-4);
    }

    // A 44.1 kHz source and RDS: the groups are read back from the blocks and the levels stay under full deviation.
    {
        MpxConfig with_rds;
        with_rds.rds_enabled = true;
        with_rds.rds_pi = 0x2C01;
        with_rds.rds_ps = "SYNWAVE";
        const Output out = render(flat, with_rds, tone(44100.0, 2.0, 0.0, 0.0, 1000.0), 0.0);
        CHECK(out.report.complete);
        double peak = 0.0;
        for (const double v : out.composite) {
            peak = std::max(peak, std::fabs(v));
        }
        CHECK(peak > 0.09 && peak <= 0.12 + 1e-6);
        const std::size_t count = out.composite.size();
        const double per_sample = 19000.0 / 192000.0 / rds::kPilotCyclesPerBit;
        std::vector<double> sums(static_cast<std::size_t>(static_cast<double>(count) * per_sample) + 2, 0.0);
        for (std::size_t n = 0; n < count; ++n) {
            const double bits = static_cast<double>(n) * per_sample;
            const std::size_t bit = static_cast<std::size_t>(bits);
            sums[bit] += out.composite[n] * std::sin(test::kTwoPi * 3.0 * 19000.0 / 192000.0 * static_cast<double>(n)) *
                         std::sin(test::kTwoPi * (bits - static_cast<double>(bit)));
        }
        rds::GroupDecoder decoder;
        for (std::size_t k = 0; k + 2 < sums.size(); ++k) {
            decoder.push(sums[k] > 0.0 ? 1 : 0);
        }
        CHECK(decoder.synced() && decoder.bad_blocks() == 0 && decoder.groups().size() >= 20);
        CHECK(decoder.groups().front()[0] == 0x2C01);
    }

    // A looped source 50 ppm off for two minutes: the loop follows and nothing is late or empty.
    {
        fmrun::Settings drifting = flat;
        drifting.loop = true;
        drifting.source_drift_ppm = 50.0;
        std::uint64_t blocks = 0;
        const fmrun::Report report = fmrun::run(drifting, mpx, tone(48000.0, 1.0, 0.3, 0.3, 1000.0), 120.0,
                                                [&blocks](const QueueItem&, const SimFpgaFm::Samples&) { ++blocks; });
        CHECK(report.complete && report.late == 0 && report.empty == 0 && report.underruns == 0 && report.restarts == 0);
        CHECK(blocks > 23900);
        CHECK(report.trim_ppm > 20.0 && report.trim_ppm <= 100.0);
    }

    // A lost clock starts a new chain; three in a minute leave the engine in error.
    {
        SharedRegion region;
        FmArea area(region.data());
        area.format(0, 9, 1);
        SignalFm engine(flat.engine, mpx, 48000.0, area);
        std::vector<std::uint16_t> flags;
        SimFpgaFm fpga(area, [&flags](const QueueItem& i, const SimFpgaFm::Samples&) { flags.push_back(i.flags); });
        const std::vector<float> audio(2 * 240, 0.0F);
        std::uint64_t ns = 0;
        const auto run_for = [&](int ticks) {
            for (int i = 0; i < ticks; ++i) {
                engine.push_audio(audio.data(), 240);
                fpga.advance(0.005);
                ns += 5000000;
                engine.step(ns);
            }
        };
        engine.start();
        run_for(100);
        CHECK(engine.state() == EngineState::Run && fpga.state() == ChannelState::Run);
        fpga.lose_clock();
        run_for(100);
        CHECK(engine.state() == EngineState::Run && engine.restarts() == 1 && fpga.state() == ChannelState::Run);
        std::size_t starts = 0;
        for (const std::uint16_t f : flags) {
            starts += (f & kFlagStart) != 0 ? 1U : 0U;
        }
        CHECK(starts == 2);
        fpga.lose_clock();
        run_for(100);
        fpga.lose_clock();
        run_for(100);
        CHECK(engine.state() == EngineState::Error && area.engine_state() == EngineState::Error);
    }

    // Settings and WAV files that are not usable.
    {
        fmrun::Settings s;
        CHECK(fmrun::parse_settings("preemphasis_us = 75\nbuffer_ms = 40\n", s).empty() && s.engine.preemphasis_us == 75.0);
        CHECK(!fmrun::parse_settings("preemphasis_us = 60\n", s).empty());
        CHECK(!fmrun::parse_settings("rf_enable = 1\n", s).empty());
        CHECK(s.engine.preemphasis_us == 75.0);
        fmrun::Audio audio;
        std::vector<std::uint8_t> file = wav16(tone(48000.0, 0.01, 0.5, -0.5, 1000.0));
        CHECK(fmrun::parse_wav(file, audio).empty() && audio.frames() == 480 && audio.rate_hz == 48000.0);
        CHECK(std::fabs(audio.stereo[24] - 0.5F) < 0.001F && std::fabs(audio.stereo[25] + 0.5F) < 0.001F);
        file.resize(file.size() - 10);
        CHECK(!fmrun::parse_wav(file, audio).empty());
        CHECK(!fmrun::parse_wav(std::vector<std::uint8_t>(4, 0), audio).empty());
    }

    // The multiplex power: measured always, and turned down only when asked, on the audio alone.
    {
        MpxConfig mpx;
        mpx.rds_enabled = true;
        mpx.rds_pi = 0x1234;
        mpx.rds_ps = "SYNWAVE";
        fmrun::Settings settings;
        settings.loop = true;
        settings.engine.preemphasis_us = 0.0;
        const fmrun::Audio loud = tone(48000.0, 1.0, 1.0, 1.0, 1000.0);
        const Output off = render(settings, mpx, loud, 30.0);
        CHECK(!fmrun::Settings().engine.mpx_power_control);
        CHECK(off.report.mpx_gain_db == 0.0 && off.report.mpx_power_dbr > 6.0);
        CHECK(fmrun::parse_settings("mpx_power_control = true\n", settings).empty() && settings.engine.mpx_power_control);
        settings.loop = true;
        settings.engine.preemphasis_us = 0.0;
        const Output on = render(settings, mpx, loud, 30.0);
        CHECK(on.report.mpx_gain_db < -5.0 && on.report.mpx_power_dbr < off.report.mpx_power_dbr - 2.0);
        const std::size_t late = 28 * 192000;
        CHECK(level(on.composite, late, 1000.0) < 0.6 * level(off.composite, late, 1000.0));
        CHECK(std::fabs(level(on.composite, late, 19000.0) - level(off.composite, late, 19000.0)) < 1e-3);
        CHECK(std::fabs(level(on.composite, late, 19000.0) - mpx.pilot_level) < 2e-3);
        // RDS: what is left around 57 kHz is the same with and without the control
        for (const double hz : {55810.0, 57000.0 + 1190.0}) {
            CHECK(std::fabs(level(on.composite, late, hz) - level(off.composite, late, hz)) < 1e-3);
        }
    }

    // The command line: a WAV file in, a block file out, marked as simulated.
    {
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / "synwave_signal_fm_test";
        std::filesystem::create_directories(folder);
        const std::string config = (folder / "fm.conf").string();
        const std::string input = (folder / "in.wav").string();
        const std::string output = (folder / "out.swfb").string();
        std::ofstream(config) << "preemphasis_us = 50\n";
        const std::vector<std::uint8_t> file = wav16(tone(48000.0, 0.5, 0.5, 0.5, 1000.0));
        std::ofstream(input, std::ios::binary).write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        CHECK(fmrun::main_program({"--config", config, "--input", input, "--output", output}) == 0);
        std::vector<std::uint8_t> blocks;
        CHECK(fmrun::read_file(output, 1U << 26, blocks).empty());
        CHECK(blocks.size() > 32 + 90 * (32 + kFmBlockBytes) && (blocks.size() - 32) % (32 + kFmBlockBytes) == 0);
        CHECK(std::string(blocks.begin(), blocks.begin() + 4) == "SWFB" && blocks[6] == 1);
        CHECK(fmrun::main_program({"--config", config, "--input", input, "--output", input}) == 2);
        CHECK(fmrun::main_program({"--config", config, "--check"}) == 0);
        CHECK(fmrun::main_program({"--nope"}) == 2);
        std::filesystem::remove_all(folder);
    }
    return 0;
}
