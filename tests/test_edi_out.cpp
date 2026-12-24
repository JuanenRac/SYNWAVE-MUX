// =============================================================================
// SYNWAVE - tests/test_edi_out.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/edi.hpp"
#include "synwave/edi_out.hpp"
#include "synwave/udp.hpp"

#include <fstream>
#include <iterator>
#include <string>

#include "check.hpp"

using namespace synwave::mux;
using dab::Bytes;

namespace {

fic::Ensemble example() {
    fic::Ensemble e;
    e.eid = 0x4FFF;
    e.label = "SYNWAVE Lab";
    e.short_label = "SYNWAVE";
    e.sub_channels = {{1, 128, 3}, {5, 96, 2}};
    e.services = {{0x4001, "Radio One", "One", {{1, fic::kAsctyDabPlus}}}, {0x4002, "Radio Two", "Two", {{5, fic::kAsctyDabPlus}}}};
    return e;
}

bool same(const edi::Frame& read, const dab::LogicalFrame& frame) {
    if (!read.has_deti || read.frame_counter != frame.count || read.frame_phase != frame.frame_phase || read.mode_id != 1 ||
        read.stat != frame.stat || read.mnsc != frame.mnsc || read.fic != frame.fic ||
        read.sub_channels.size() != frame.streams.size()) {
        return false;
    }
    for (std::size_t i = 0; i < frame.streams.size(); ++i) {
        const edi::SubChannel& s = read.sub_channels[i];
        const dab::Stream& o = frame.streams[i];
        if (s.index != i + 1 || s.scid != o.scid || s.sad != o.sad || s.tpl != o.tpl || s.data != o.data) {
            return false;
        }
    }
    return true;
}

}  // namespace

int main() {
    // The defaults send nothing anywhere.
    const edi::OutputConfig defaults;
    CHECK(!defaults.udp_enabled && !defaults.pft_enabled && edi::validate(defaults).empty());
    {
        udp::Sender sender;
        CHECK(sender.open(defaults).empty() && !sender.is_open() && !sender.send(Bytes(4, 1)));
    }

    // The example file is read, and it leaves sending off.
    std::ifstream file(SYNWAVE_MUX_EXAMPLE_EDI_OUT, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    edi::OutputConfig config;
    CHECK(!text.empty() && edi::parse_output_config(text, config).empty());
    CHECK(!config.udp_enabled && config.udp_port == 12000 && config.pft_enabled && config.pft.fec);
    CHECK(config.pft.recoverable == 2 && config.pft.mtu == 1400 && config.pft.destination == 65535);
    edi::OutputConfig untouched;
    CHECK(!edi::parse_output_config("udp_enabled = true", untouched).empty());  // no port
    CHECK(!edi::parse_output_config("udp_port = 70000", untouched).empty());
    CHECK(!edi::parse_output_config("pft_enabled = true\npft_recoverable = 1", untouched).empty());  // needs FEC
    CHECK(!edi::parse_output_config("colour = red", untouched).empty());
    CHECK(!edi::parse_output_config("udp_port", untouched).empty());
    CHECK(untouched.udp_port == 0 && !untouched.udp_enabled);

    // From the FIC generator and the sub-channel data to AF packets that the reader accepts.
    dab::Multiplexer mux;
    CHECK(mux.configure(example()).empty());
    edi::EdiConfig reading;
    edi::StreamReader reader(reading);
    edi::Packetizer plain(defaults);
    for (unsigned n = 0; n < 300; ++n) {
        CHECK(mux.push(1, Bytes(384, static_cast<std::uint8_t>(n))));
        dab::LogicalFrame frame;
        CHECK(mux.next(frame));
        const std::vector<Bytes> datagrams = plain.packetize(frame);
        CHECK(datagrams.size() == 1);
        const edi::ReadResult read = reader.feed(datagrams[0]);
        CHECK(read.ok() && read.frame.sequence == n && same(read.frame, frame));
    }

    // Over UDP on the loopback address, with PFT and FEC, losing one fragment of every packet.
    udp::Receiver receiver;
    CHECK(receiver.open());
    edi::OutputConfig on = config;
    on.udp_enabled = true;
    on.udp_port = receiver.port();
    on.pft.mtu = 300;
    udp::Sender sender;
    CHECK(sender.open(on).empty() && sender.is_open());
    edi::Packetizer packetizer(on);
    pft::Reassembler reassembler;
    edi::StreamReader over_udp(reading);
    for (unsigned n = 0; n < 20; ++n) {
        dab::LogicalFrame frame;
        CHECK(mux.next(frame));
        const std::vector<Bytes> datagrams = packetizer.packetize(frame);
        CHECK(datagrams.size() > 2);
        bool delivered = false;
        for (std::size_t i = 0; i < datagrams.size(); ++i) {
            CHECK(sender.send(datagrams[i]));
            Bytes got;
            CHECK(receiver.receive(got) && got == datagrams[i]);
            if (i == n % datagrams.size()) {
                continue;  // lost on the way
            }
            const pft::Result result = reassembler.feed(got);
            if (result.status == pft::Status::Complete) {
                const edi::ReadResult read = over_udp.feed(result.packet);
                CHECK(read.ok() && same(read.frame, frame));
                delivered = true;
            }
        }
        CHECK(delivered);
    }
    edi::OutputConfig name = on;
    name.udp_address = "localhost";
    CHECK(!sender.open(name).empty() && !sender.is_open());
    return 0;
}
