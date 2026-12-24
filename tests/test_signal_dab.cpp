// =============================================================================
// SYNWAVE - tests/test_signal_dab.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// The DAB engine on a virtual clock: the multiplexer makes a frame every 24 ms, the packets go through simulated faults
// and the engine delivers to the logical frame, the shared area and the SIMULATED FPGA.

#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>

#include "check.hpp"
#include "synwave/dab_engine.hpp"
#include "synwave/dab_time.hpp"
#include "synwave/multiplex_config.hpp"

using namespace synwave::mux;
using dabengine::Bytes;

namespace {

constexpr std::int64_t kStart = 1800000000000;  // ms since 1970, a multiple of 24

std::string read_text(const std::string& name) {
    std::ifstream in(std::string(SYNWAVE_MUX_EXAMPLES) + "/" + name, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

// The multiplex of the example; every sub-channel of source frame n is filled with value(n).
struct Source {
    dab::Multiplexer mux;
    fic::Ensemble ensemble;
    unsigned n = 0;

    bool open() {
        return dab::parse_multiplex_config(read_text("multiplex.conf"), ensemble).empty() && mux.configure(ensemble).empty();
    }
    static std::uint8_t value(unsigned n) { return static_cast<std::uint8_t>(1 + n % 80); }
    dab::LogicalFrame next(std::int64_t stamp_ms) {
        for (const fic::SubChannel& s : ensemble.sub_channels) {
            mux.push(s.id, Bytes(s.bitrate_kbps * 3U, value(n)));
        }
        dab::LogicalFrame frame;
        mux.next(frame);
        dab::stamp(frame, stamp_ms, 37);
        ++n;
        return frame;
    }
};

struct Run {
    std::vector<dabarea::Frame> frames;
    std::vector<dabarea::Bytes> bytes;
    dabarea::SimFpgaDab::Stats fpga;
};

// `deliver` says whether the packet of source frame n arrives. Frames are sent for `sent` ticks and the engine runs for
// `ticks`. Each output goes through the area and the simulated FPGA.
Run run(dabengine::Engine& engine, unsigned sent, unsigned ticks, const std::function<bool(unsigned)>& deliver,
        std::uint32_t stamp_offset_ms = 500) {
    Source source;
    Run out;
    if (!source.open()) {
        return out;
    }
    edi::OutputConfig plain;
    edi::Packetizer packetizer(plain);
    SharedRegion region(dabarea::DabArea::kBytes);
    dabarea::DabArea area(region.data());
    area.format(0, 1, 1);
    dabarea::SimFpgaDab fpga;
    for (unsigned t = 0; t < ticks; ++t) {
        const std::int64_t now = kStart + static_cast<std::int64_t>(t) * 24;
        if (t < sent) {
            const auto packets = packetizer.packetize(source.next(now + stamp_offset_ms));
            if (deliver(t)) {
                for (const auto& packet : packets) {
                    engine.datagram(0, packet, now);
                }
            }
        }
        for (const dabengine::Delivered& d : engine.tick(now)) {
            const dabarea::Bytes bytes = dabarea::write_frame(d.logical);
            QueueItem item;
            item.length = static_cast<std::uint32_t>(bytes.size());
            item.format = dabarea::kFormatDabLogical;
            item.emit_time = d.logical.emit_time;
            area.put_bytes(item, bytes.data(), bytes.size());
            std::vector<dabarea::Bytes> taken;
            fpga.run(area, static_cast<std::uint64_t>(now - dabengine::kUnix2000Ms) * 6144U, taken);
            for (const dabarea::Bytes& one : taken) {
                dabarea::Frame frame;
                if (dabarea::read_frame(one, frame)) {
                    out.frames.push_back(frame);
                    out.bytes.push_back(one);
                }
            }
        }
    }
    out.fpga = fpga.stats();
    return out;
}

dabengine::Config udp_config() {
    dabengine::Config config;
    config.input = forward::InputKind::Udp;
    config.source = {"127.0.0.1", 12000};
    return config;
}

bool substituted(const dabarea::Frame& f) { return (f.flags & dabarea::kSubstitute) != 0; }

bool all_bytes(const Bytes& data, std::uint8_t value) {
    for (const std::uint8_t byte : data) {
        if (byte != value) {
            return false;
        }
    }
    return true;
}

}  // namespace

int main() {
    // settings
    {
        dabengine::Config config;
        CHECK(dabengine::parse_config(read_text("signal_dab.conf"), config).empty());
        CHECK(!config.sfn && !config.output.udp_enabled && !config.simulated_reference && config.output_file.empty());
        CHECK(dabengine::parse_config("ensemble = 1\n", config) == "input is missing");
        CHECK(!dabengine::parse_config("input = udp:127.0.0.1:5000\nbuffer_frames = 1\n", config).empty());
        CHECK(!dabengine::parse_config("input = udp:127.0.0.1:5000\nudp_enabled = on\nudp_port = 5000\n", config).empty());
        CHECK(!dabengine::parse_config("input = tcp:127.0.0.1:5000\ninput2 = udp:127.0.0.1:5001\n", config).empty());
    }
    const std::uint8_t text[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    CHECK(dabarea::crc32c(text, sizeof(text)) == 0xE3069283U);

    // no loss: one frame every 24 ms, in order, with its data, and nothing substituted
    {
        dabengine::Engine engine(udp_config());
        const Run r = run(engine, 200, 200, [](unsigned) { return true; });
        CHECK(r.frames.size() > 170 && r.fpga.bad == 0 && r.fpga.jumps == 0 && r.fpga.late == 0);
        CHECK(engine.stats().substituted == 0 && engine.stats().dropped == 0 && engine.stats().repeated == 0);
        CHECK(r.frames.front().cif_count == 0 && r.frames.front().table.size() == 2);
        CHECK(r.frames.front().table[0].id == 1 && r.frames.front().table[0].protection == 0x82);
        CHECK(r.frames.front().table[1].id == 5 && r.frames.front().table[1].protection == 7);  // index 7 of table 8
        CHECK(r.frames[1].emit_time - r.frames[0].emit_time == dabarea::kUnitsPerFrame);
        for (std::size_t i = 0; i < r.frames.size(); ++i) {
            CHECK(r.frames[i].cif_count == i);
            CHECK(all_bytes(r.frames[i].payload, Source::value(static_cast<unsigned>(i))));
            const auto head = dabengine::read_fic(r.frames[i].fic);
            CHECK(head && head->has_count == (i % 4 == 0));
            CHECK(!head->has_count || (head->cif_count == i && head->eid == 0x4FFF));
        }
    }

    // loss: single packets and a burst become substitutes of 0x55 in their own places; the counter never jumps
    {
        dabengine::Engine engine(udp_config());
        const auto lost = [](unsigned n) { return n % 17 == 3 || (n >= 90 && n < 98); };
        const Run r = run(engine, 200, 200, [&](unsigned n) { return !lost(n); });
        CHECK(r.frames.size() > 170 && r.fpga.bad == 0 && r.fpga.jumps == 0);
        CHECK(engine.stats().dropped == 0 && engine.stats().repeated == 0);
        std::size_t stood_in = 0;
        for (std::size_t i = 0; i < r.frames.size(); ++i) {
            const unsigned n = static_cast<unsigned>(i);
            CHECK(substituted(r.frames[i]) == lost(n));
            CHECK(all_bytes(r.frames[i].payload, lost(n) ? dabengine::kSubstituteByte : Source::value(n)));
            CHECK(dabengine::read_fic(r.frames[i].fic).has_value());
            stood_in += lost(n) ? 1U : 0U;
        }
        CHECK(stood_in > 10 && engine.stats().substituted == stood_in);
    }

    // a source faster or slower than the engine: five frames are left out or repeated, and the counter does not jump
    for (const int every : {20, -20}) {
        dabengine::Engine engine(udp_config());
        Source source;
        CHECK(source.open());
        edi::OutputConfig plain;
        edi::Packetizer packetizer(plain);
        unsigned expected = 0;
        for (int t = 0; t < 1500; ++t) {
            const std::int64_t now = kStart + static_cast<std::int64_t>(t) * 24;
            // one frame more than the ticks every `every` ticks, or one less
            const int count = t % 20 == 19 ? (every > 0 ? 2 : 0) : 1;
            for (int i = 0; i < count; ++i) {
                for (const auto& packet : packetizer.packetize(source.next(now))) {
                    engine.datagram(0, packet, now);
                }
            }
            for (const dabengine::Delivered& d : engine.tick(now)) {
                CHECK(d.logical.cif_count == expected % 5000);
                ++expected;
            }
        }
        CHECK(every > 0 ? engine.stats().dropped >= 40 && engine.stats().repeated == 0
                        : engine.stats().repeated >= 40 && engine.stats().dropped == 0);
        CHECK(engine.stats().substituted == 0 && engine.held() < 40);
    }

    // the input ends: substitutes, then nothing
    {
        dabengine::Config config = udp_config();
        config.off_after_ms = 1000;
        dabengine::Engine engine(config);
        const Run r = run(engine, 100, 400, [](unsigned) { return true; });
        CHECK(engine.state() == dabengine::State::Off && r.frames.size() < 100 + 45 && r.fpga.jumps == 0);
        CHECK(engine.stats().substituted > 0 && substituted(r.frames.back()));
    }

    // the emergency file takes over, and the input comes back after it has been good for return_after_ms
    {
        Source file_source;
        CHECK(file_source.open());
        file_source.n = 0;
        Bytes eti;
        for (int i = 0; i < 10; ++i) {
            const Bytes one = dab::write_eti_ni(file_source.next(kStart));
            eti.insert(eti.end(), one.begin(), one.end());
        }
        dabengine::Config config = udp_config();
        config.file_after_ms = 500;
        config.return_after_ms = 1000;
        dabengine::Engine engine(config);
        CHECK(!engine.set_reserve(Bytes(6144, 0)).empty());
        CHECK(engine.set_reserve(eti).empty());
        const Run r = run(engine, 400, 400, [](unsigned n) { return n < 100 || n >= 200; });
        CHECK(r.fpga.bad == 0 && r.fpga.jumps == 0);
        CHECK(engine.stats().to_file == 1 && engine.state() == dabengine::State::Network);
        CHECK(!substituted(r.frames.back()) && all_bytes(r.frames.back().payload, r.frames.back().payload[0]));
    }

    // another ensemble, and damaged packets, are refused
    {
        dabengine::Engine engine(udp_config());
        run(engine, 50, 50, [](unsigned) { return true; });
        Source other;
        CHECK(other.open());
        other.ensemble.eid = 0x4FFE;
        CHECK(other.mux.configure(other.ensemble).empty());
        edi::OutputConfig plain;
        edi::Packetizer packetizer(plain);
        Bytes packet = packetizer.packetize(other.next(kStart)).front();
        const std::size_t before = engine.stats().rejected;
        engine.datagram(0, packet, kStart + 1200);
        CHECK(engine.stats().rejected == before + 1);
        packet.back() = static_cast<std::uint8_t>(packet.back() ^ 1U);
        engine.datagram(0, packet, kStart + 1200);
        CHECK(engine.stats().rejected == before + 2);
    }

    // a single frequency network without a time reference gives nothing
    {
        dabengine::Config config = udp_config();
        config.sfn = true;
        dabengine::Engine engine(config);
        const Run r = run(engine, 100, 100, [](unsigned) { return true; });
        CHECK(r.frames.empty() && engine.state() == dabengine::State::NoTime);
    }

    // two sites with different losses: the same time and, where neither lost the frame, the same bytes
    {
        dabengine::Config config = udp_config();
        config.sfn = true;
        config.simulated_reference = true;
        config.off_after_ms = 1000;
        dabengine::Engine a(config);
        dabengine::Engine b(config);
        const Run ra = run(a, 200, 260, [](unsigned n) { return n % 13 != 5; });
        const Run rb = run(b, 200, 260, [](unsigned n) { return n % 11 != 7; });
        CHECK(ra.frames.size() > 180 && rb.frames.size() > 180 && ra.fpga.late == 0 && ra.fpga.jumps == 0 && rb.fpga.jumps == 0);
        CHECK(a.stats().substituted > 10 && b.stats().substituted > 10);
        std::map<std::uint64_t, std::size_t> at;
        for (std::size_t i = 0; i < rb.frames.size(); ++i) {
            at[rb.frames[i].emit_time] = i;
        }
        std::size_t compared = 0;
        for (std::size_t i = 0; i < ra.frames.size(); ++i) {
            const auto other = at.find(ra.frames[i].emit_time);
            if (other == at.end() || substituted(ra.frames[i]) || substituted(rb.frames[other->second])) {
                continue;
            }
            CHECK(ra.bytes[i] == rb.bytes[other->second]);
            ++compared;
        }
        CHECK(compared > 130);
        // emission time: the stamp (500 ms after the frame was made)
        CHECK(ra.frames[0].emit_time == static_cast<std::uint64_t>(kStart + 500 - dabengine::kUnix2000Ms) * 6144U);
    }
    return 0;
}
