// =============================================================================
// SYNWAVE - tests/test_captures.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// What ODR-AudioEnc and ODR-DabMux really sent, byte for byte (tests/capture_inputs.py), through the readers of the
// inputs of the multiplexer. The sound of the recordings was made by that script.
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "synwave/edi.hpp"
#include "synwave/redundancy.hpp"
#include "synwave/stream.hpp"
#include "synwave/zmq.hpp"

#include "check.hpp"

using namespace synwave::mux;
using Bytes = std::vector<std::uint8_t>;

namespace {

Bytes load(const std::string& name) {
    std::ifstream in(std::string(SYNWAVE_CAPTURES) + "/" + name, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Records of two bytes of length and a datagram.
std::vector<Bytes> datagrams(const Bytes& file) {
    std::vector<Bytes> out;
    std::size_t at = 0;
    while (at + 2 <= file.size()) {
        const std::size_t size = (static_cast<std::size_t>(file[at]) << 8) | file[at + 1];
        at += 2;
        if (size > file.size() - at) {
            break;
        }
        out.emplace_back(file.begin() + static_cast<std::ptrdiff_t>(at), file.begin() + static_cast<std::ptrdiff_t>(at + size));
        at += size;
    }
    return out;
}

bool part_of(const Bytes& whole, const Bytes& part) {
    return std::search(whole.begin(), whole.end(), part.begin(), part.end()) != whole.end();
}

int zeromq(const Bytes& reference) {
    const Bytes stream = load("encoder_zmq.bin");
    CHECK(!stream.empty());
    zmq::Subscriber subscriber;
    Bytes reply;
    std::vector<Bytes> messages;
    for (std::size_t at = 0; at < stream.size(); at += 1000) {  // in pieces, as they arrive
        const Bytes piece(stream.begin() + static_cast<std::ptrdiff_t>(at),
                          stream.begin() + static_cast<std::ptrdiff_t>(std::min(at + 1000, stream.size())));
        CHECK(subscriber.feed(piece, reply, messages));
    }
    CHECK(subscriber.ready() && !reply.empty());
    Bytes audio;
    int loudest = 0;
    for (const Bytes& message : messages) {
        zmq::EncoderMessage read;
        CHECK(zmq::parse_encoder_message(message, read));
        CHECK(read.data.size() % 144 == 0);  // whole logical frames at 48 kbit/s
        loudest = std::max(loudest, read.level_left);
        audio.insert(audio.end(), read.data.begin(), read.data.end());
    }
    CHECK(loudest > 7000 && loudest <= 8000);
    CHECK(audio.size() > reference.size() / 2 && part_of(reference, audio));
    return 0;
}

// The frames of an EDI encoder: their audio is a piece of what the same encoder writes to a file.
int encoder_frames(const std::vector<Bytes>& packets, const Bytes& reference) {
    edi::EdiConfig reader;
    reader.allow_unknown_tags = true;
    reader.allow_sti = true;
    reader.max_payload_bytes = 65535;
    Bytes audio;
    std::size_t levels = 0;
    std::size_t stamps = 0;
    std::string name;
    for (const Bytes& packet : packets) {
        const edi::ReadResult result = edi::read_frame(reader, packet);
        CHECK(result.ok());
        CHECK(result.frame.sti && result.frame.sub_channels.size() == 1);
        CHECK(result.frame.sub_channels[0].data.size() == 144);
        audio.insert(audio.end(), result.frame.sub_channels[0].data.begin(), result.frame.sub_channels[0].data.end());
        levels += result.frame.has_levels ? 1U : 0U;
        stamps += result.frame.has_timestamp ? 1U : 0U;
        if (!result.frame.encoder.empty()) {
            name = result.frame.encoder;
        }
    }
    CHECK(audio.size() > reference.size() / 2 && part_of(reference, audio));
    CHECK(levels > 0 && stamps > 0);
    CHECK(name.find("ODR-AudioEnc") != std::string::npos && name.find("capture") != std::string::npos);
    return 0;
}

int edi_over_tcp(const Bytes& reference) {
    const Bytes stream = load("encoder_edi_tcp.bin");
    CHECK(!stream.empty());
    net::AfSplitter splitter;
    std::vector<Bytes> packets;
    splitter.push(stream, packets);
    CHECK(packets.size() > 60);
    return encoder_frames(packets, reference);
}

// PFT fragments with Reed-Solomon: rebuilt as they came, and again without the second fragment of every packet.
int fragments(const std::string& name, std::vector<Bytes>& whole) {
    const std::vector<Bytes> recorded = datagrams(load(name));
    CHECK(recorded.size() > 100);
    for (const bool lossy : {false, true}) {
        link::ReceiverConfig config;
        config.ordered = true;
        config.window = 8;
        link::Receiver receiver(config);
        std::vector<Bytes> delivered;
        std::size_t dropped = 0;
        for (const Bytes& datagram : recorded) {
            // "PF", the sequence number of the packet (2 bytes) and the index of the fragment (3 bytes).
            CHECK(datagram.size() > 12 && datagram[0] == 'P' && datagram[1] == 'F');
            if (lossy && datagram[4] == 0 && datagram[5] == 0 && datagram[6] == 1) {
                ++dropped;
                continue;
            }
            receiver.feed(0, datagram, delivered);
        }
        receiver.flush(delivered);
        if (!lossy) {
            whole = delivered;
            CHECK(whole.size() > 50);
        } else {
            CHECK(dropped > 50);
            CHECK(delivered.size() + 1 >= whole.size());  // the last one has nothing after it that gives it up
            CHECK(std::equal(delivered.begin(), delivered.end(), whole.begin()));
        }
    }
    return 0;
}

int edi_over_udp(const Bytes& reference) {
    std::vector<Bytes> packets;
    CHECK(fragments("encoder_edi_udp.bin", packets) == 0);
    return encoder_frames(packets, reference);
}

int from_a_multiplexer() {
    std::vector<Bytes> packets;
    CHECK(fragments("mux_edi_udp.bin", packets) == 0);
    Bytes written(64 * 3 * 63);  // the file ODR-DabMux read, as tests/capture_inputs.py makes it
    for (std::size_t i = 0; i < written.size(); ++i) {
        written[i] = static_cast<std::uint8_t>(i * 131 + (i >> 8) * 17);
    }
    edi::EdiConfig reader;
    reader.allow_unknown_tags = true;
    reader.max_payload_bytes = 65535;
    Bytes audio;
    for (const Bytes& packet : packets) {
        const edi::ReadResult result = edi::read_frame(reader, packet);
        CHECK(result.ok());
        CHECK(result.frame.has_deti && result.frame.fic.size() == 96 && result.frame.sub_channels.size() == 1);
        CHECK(result.frame.sub_channels[0].scid == 1 && result.frame.sub_channels[0].data.size() == 192);
        audio.insert(audio.end(), result.frame.sub_channels[0].data.begin(), result.frame.sub_channels[0].data.end());
    }
    CHECK(audio.size() >= 192 * 50 && part_of(written, audio));
    return 0;
}

}  // namespace

int main() {
    const Bytes reference = load("encoder_reference.dabp");
    CHECK(!reference.empty());
    return zeromq(reference) != 0 || edi_over_tcp(reference) != 0 || edi_over_udp(reference) != 0 || from_a_multiplexer() != 0
               ? 1
               : 0;
}
