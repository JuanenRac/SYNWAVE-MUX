// =============================================================================
// SYNWAVE - tests/test_edi.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/edi.hpp"
#include "synwave/edi_synth.hpp"

#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>

#include "check.hpp"

#ifndef SYNWAVE_MUX_EXAMPLE_EDI
#error "SYNWAVE_MUX_EXAMPLE_EDI must name docs/examples/edi.conf"
#endif

using namespace synwave::mux::edi;
using namespace synwave::mux::edi::synth;

namespace {

Bytes tags_payload(std::initializer_list<Bytes> items) {
    Bytes out;
    for (const Bytes& item : items) {
        out.insert(out.end(), item.begin(), item.end());
    }
    return out;
}

Error verdict(const Bytes& frame, const EdiConfig& config = EdiConfig()) { return read_frame(config, frame).error; }

Bytes af_of(const Bytes& payload) { return make_af(0, kArCrcMajor1Minor0, 'T', payload); }

// A TAG item written out byte for byte (the name of an ss<m> item is not text).
Bytes tag_item(const Bytes& name, const Bytes& value) {
    Bytes out = name;
    const std::size_t bits = value.size() * 8;
    out.insert(out.end(), {0, 0, static_cast<std::uint8_t>(bits >> 8), static_cast<std::uint8_t>(bits & 0xFF)});
    out.insert(out.end(), value.begin(), value.end());
    return out;
}

// DSTI frames, written from the figures of ETSI TS 102 693 (4: *ptr, 5: dsti, 7: ss<m>).
int check_sti() {
    EdiConfig sti;
    sti.allow_sti = true;
    const Bytes ptr = tag_item({'*', 'p', 't', 'r'}, {'D', 'S', 'T', 'I', 0, 0, 0, 0});
    const Bytes ss_name = {'s', 's', 0, 1};
    // Frame count 4 * 250 + 3; no STI header, no time stamp.
    const Bytes plain = tag_item({'d', 's', 't', 'i'}, {0x04, 0x03});
    // ISTC: rfa 0, TID 0, TIDext 0, CRCSTF 0, STID 0xABC; then three data bytes.
    const Bytes stream = tag_item(ss_name, {0x00, 0x0A, 0xBC, 1, 2, 3});

    const Bytes good = af_of(tags_payload({ptr, plain, stream}));
    CHECK(verdict(good) == Error::BadProtocolTag);  // off unless the settings allow it
    const ReadResult read = read_frame(sti, good);
    CHECK(read.ok() && read.frame.sti && read.frame.has_dsti && !read.frame.has_deti && !read.frame.has_timestamp);
    CHECK(read.frame.frame_counter == 1003 && read.frame.fic.empty());
    CHECK(read.frame.sub_channels.size() == 1);
    CHECK(read.frame.sub_channels[0].index == 1 && read.frame.sub_channels[0].stream_id == 0xABC);
    CHECK(read.frame.sub_channels[0].scid == kNoSubChannelId);
    CHECK(read.frame.sub_channels[0].data == Bytes({1, 2, 3}));

    // All the fields: STIHF, ATSTF and RFADF; STAT, SPID, 8 bytes of time stamp, 9 bytes of rfa.
    const Bytes full = tag_item({'d', 's', 't', 'i'}, {0xE0, 0x00, 0xFF, 0x12, 0x34, 2, 0, 0, 0, 9, 0xA, 0xB, 0xC,
                                                   0, 0, 0, 0, 0, 0, 0, 0, 0});
    const ReadResult all = read_frame(sti, af_of(tags_payload({ptr, full, stream})));
    CHECK(all.ok() && all.frame.stat == 0xFF && all.frame.spid == 0x1234 && all.frame.has_timestamp);
    CHECK(all.frame.timestamp == Bytes({2, 0, 0, 0, 9, 0xA, 0xB, 0xC}));

    const auto refused = [&](const Bytes& dsti, const Bytes& ss) {
        return verdict(af_of(tags_payload({ptr, dsti, ss})), sti);
    };
    CHECK(verdict(af_of(tags_payload({ptr, stream})), sti) == Error::BadDsti);                // no dsti item
    CHECK(refused(tag_item({'d', 's', 't', 'i'}, {0x14, 0x00}), stream) == Error::BadDsti);       // frame count high 20
    CHECK(refused(tag_item({'d', 's', 't', 'i'}, {0x00, 0xFA}), stream) == Error::BadDsti);       // frame count low 250
    CHECK(refused(tag_item({'d', 's', 't', 'i'}, {0x80, 0x00}), stream) == Error::BadDsti);       // header flag, no header
    CHECK(refused(tag_item({'d', 's', 't', 'i'}, {0x20, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0}), stream) == Error::BadDsti);
    CHECK(refused(plain, tag_item(ss_name, {0x08, 0x00, 0x00, 1})) == Error::BadSubChannel);      // reserved bit
    CHECK(refused(plain, tag_item(ss_name, {0x00, 0x00, 0x00})) == Error::BadSubChannel);         // no data
    CHECK(refused(plain, tag_item({'s', 's', 0, 65}, {0, 0, 0, 1})) == Error::BadSubChannel);     // above the setting
    CHECK(refused(plain, tag_item({'s', 's', 0, 0}, {0, 0, 0, 1})) == Error::UnknownTag);         // not a stream
    CHECK(refused(plain, tag_item({'e', 's', 't', 1}, {0, 0, 0, 1})) == Error::UnknownTag);       // an item of DETI
    CHECK(verdict(af_of(tags_payload({ptr, plain, stream, stream})), sti) == Error::DuplicateTag);
    CHECK(std::string(to_string(Error::BadDsti)) == "bad dsti");
    EdiConfig parsed;
    CHECK(parse_edi_config("allow_sti = on\n", parsed).empty() && parsed.allow_sti);
    return 0;
}

}  // namespace

int main() {
    const EdiConfig strict;
    CHECK(validate(strict).empty());

    // The CRC check value.
    const std::string check_text = "123456789";
    CHECK(crc16(reinterpret_cast<const std::uint8_t*>(check_text.data()), check_text.size()) == 0xD64E);

    // A valid frame is accepted and read back.
    Params params;
    params.sequence = 7;
    params.frame_counter = 1234;
    params.with_timestamp = true;
    params.with_padding = true;
    const Bytes good = make_frame(params);
    const ReadResult accepted = read_frame(strict, good);
    CHECK(accepted.ok());
    CHECK(accepted.frame.sequence == 7);
    CHECK(accepted.frame.major == 1 && accepted.frame.minor == 0);
    CHECK(accepted.frame.has_crc);
    CHECK(accepted.frame.protocol_major == 0 && accepted.frame.protocol_minor == 0);
    CHECK(accepted.frame.has_deti && accepted.frame.has_timestamp);
    CHECK(accepted.frame.frame_counter == 1234);
    CHECK(accepted.frame.timestamp.size() == kTimestampBytes);
    CHECK(accepted.frame.fic.size() == 96);
    CHECK(accepted.frame.sub_channels.size() == 2);
    CHECK(accepted.frame.sub_channels[0].index == 1 && accepted.frame.sub_channels[1].index == 2);
    CHECK(accepted.frame.sub_channels[1].data.size() == 24);
    CHECK(accepted.frame.tag_count == 5);  // ptr, deti, est1, est2, dmy

    // Variants of a valid frame.
    Params no_extras;
    no_extras.with_fic = false;
    no_extras.sub_channels = 0;
    CHECK(read_frame(strict, make_frame(no_extras)).ok());
    Params no_deti;
    no_deti.with_deti = false;
    CHECK(read_frame(strict, make_frame(no_deti)).ok());
    Params no_crc;
    no_crc.with_crc = false;
    CHECK(verdict(make_frame(no_crc)) == Error::CrcMissing);
    EdiConfig lenient = strict;
    lenient.require_crc = false;
    CHECK(read_frame(lenient, make_frame(no_crc)).ok());
    EdiConfig wide_fic = strict;
    wide_fic.fic_bytes = 128;
    Params wide;
    wide.fic_bytes = 128;
    wide.mode_id = 3;
    CHECK(read_frame(wide_fic, make_frame(wide)).ok());
    CHECK(verdict(make_frame(wide)) == Error::BadDeti);  // a 128-byte FIC against a reader set for 96

    // Rejections of the AF layer.
    CHECK(verdict(Bytes()) == Error::TooShort);
    CHECK(verdict(Bytes(9, 'A')) == Error::TooShort);
    Bytes bad_sync = good;
    bad_sync[1] = 'X';
    CHECK(verdict(bad_sync) == Error::BadSync);
    Bytes truncated = good;
    truncated.pop_back();
    CHECK(verdict(truncated) == Error::LengthMismatch);
    Bytes trailing = good;
    trailing.push_back(0);
    CHECK(verdict(trailing) == Error::LengthMismatch);
    Bytes huge = good;
    huge[2] = 0x7F;
    CHECK(verdict(huge) == Error::PayloadTooLarge);
    CHECK(verdict(make_af(0, kArCrcMajor1Minor0, 'T', tags_payload({protocol_tag()}), 1)) == Error::BadCrc);
    CHECK(verdict(make_af(0, 0x80 | 0x20, 'T', tags_payload({protocol_tag()}))) == Error::UnsupportedVersion);  // major 2
    CHECK(verdict(make_af(0, 0x80 | 0x00, 'T', tags_payload({protocol_tag()}))) == Error::UnsupportedVersion);  // major 0
    CHECK(verdict(make_af(0, 0x80 | 0x11, 'T', tags_payload({protocol_tag()}))) == Error::UnsupportedVersion);  // minor 1
    CHECK(verdict(make_af(0, kArCrcMajor1Minor0, 'P', tags_payload({protocol_tag()}))) == Error::UnsupportedPayloadType);
    EdiConfig minor_ok = strict;
    minor_ok.max_minor = 1;
    CHECK(read_frame(minor_ok, make_af(0, 0x80 | 0x11, 'T', tags_payload({protocol_tag()}))).ok());
    EdiConfig small = strict;
    small.max_payload_bytes = 64;
    CHECK(verdict(good, small) == Error::PayloadTooLarge);

    // Rejections of the TAG items.
    CHECK(verdict(af_of(Bytes())) == Error::MissingProtocolTag);  // an empty packet has no protocol item
    CHECK(verdict(af_of(Bytes(5, 0))) == Error::TagTruncated);
    CHECK(verdict(af_of(tags_payload({make_tag("deti", Bytes(2, 0))}))) == Error::MissingProtocolTag);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), protocol_tag()}))) == Error::DuplicateTag);
    CHECK(verdict(af_of(tags_payload({make_tag("*ptr", Bytes{'D', 'E', 'T', 'X', 0, 0, 0, 0})}))) == Error::BadProtocolTag);
    CHECK(verdict(af_of(tags_payload({make_tag("*ptr", Bytes{'D', 'E', 'T', 'I'})}))) == Error::BadProtocolTag);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("zzzz", Bytes(3, 1))}))) == Error::UnknownTag);
    EdiConfig tolerant = strict;
    tolerant.allow_unknown_tags = true;
    CHECK(read_frame(tolerant, af_of(tags_payload({protocol_tag(), make_tag("zzzz", Bytes(3, 1))}))).ok());
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("zzzz", Bytes(3, 1), 7)}))) == Error::TagLengthNotBytes);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("zzzz", Bytes(3, 1), 400)}))) == Error::TagTruncated);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("zzzz", Bytes(3, 1), 0xFFFFFFF8U)}))) == Error::TagTruncated);

    // DETI item.
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("deti", Bytes(1, 0))}))) == Error::BadDeti);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("deti", Bytes{0x40, 0x00})}))) == Error::BadDeti);  // FIC flag, no FIC
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("deti", Bytes{0x80, 0x00, 1, 2})}))) == Error::BadDeti);
    Bytes deti_long(6 + 96 + 1, 0);
    deti_long[0] = 0x40;
    deti_long[3] = 0x40;  // mode I
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("deti", deti_long)}))) == Error::BadDeti);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_deti(Params()), make_deti(Params())}))) == Error::DuplicateTag);

    // The fields of the ETI header, laid out as in TS 102 693 figure 6: ATSTF 0, FICF 0, RFUDF 1, FCTH 3, FCT 4, STAT,
    // MID 1, FP 5, MNSC, then the three RFUD bytes.
    const Bytes header = {0x23, 0x04, 0xFF, 0x68, 0x12, 0x34, 0xAA, 0xBB, 0xCC};
    const ReadResult fields = read_frame(strict, af_of(tags_payload({protocol_tag(), make_tag("deti", header)})));
    CHECK(fields.ok());
    CHECK(fields.frame.frame_counter == 3 * 250 + 4);
    CHECK(fields.frame.stat == 0xFF && fields.frame.mode_id == 1 && fields.frame.frame_phase == 5 && fields.frame.mnsc == 0x1234);
    CHECK((fields.frame.rfud == Bytes{0xAA, 0xBB, 0xCC}) && !fields.frame.has_timestamp && fields.frame.fic.empty());
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("deti", Bytes{20, 0, 0, 0x40, 0, 0})}))) == Error::BadDeti);   // FCTH 20
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("deti", Bytes{0, 250, 0, 0x40, 0, 0})}))) == Error::BadDeti);  // FCT 250
    Params mode_three;  // mode III has a 128-byte FIC, so 96 bytes under it are wrong
    mode_three.mode_id = 3;
    CHECK(verdict(make_frame(mode_three)) == Error::BadDeti);
    for (const char* optional : {"info", "nasc", "frpd"}) {
        CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag(optional, Bytes(3, 1))}))) == Error::None);
    }

    // Sub-channel items.
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_est(1, 8), make_est(1, 8)}))) == Error::DuplicateTag);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag(std::string("est") + '\0', Bytes(8, 0))}))) == Error::BadSubChannel);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag(std::string("est") + '\x41', Bytes(8, 0))}))) == Error::BadSubChannel);
    EdiConfig few = strict;
    few.max_sub_channels = 1;
    CHECK(read_frame(few, af_of(tags_payload({protocol_tag(), make_est(1, 8)}))).ok());
    CHECK(read_frame(few, af_of(tags_payload({protocol_tag(), make_est(2, 8)}))).error == Error::BadSubChannel);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag(std::string("est") + '\x01', Bytes{1, 2, 3})}))) == Error::BadSubChannel);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag(std::string("est") + '\x01', Bytes{1, 2, 4, 4})}))) == Error::None);
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag(std::string("est") + '\x01', Bytes{1, 2, 0x01, 4})}))) == Error::BadSubChannel);
    EdiConfig two_tags = strict;
    two_tags.max_tags = 2;
    CHECK(verdict(good, two_tags) == Error::TooManyTags);

    // Every cut of a valid frame is rejected, and so is every single flipped bit (the CRC catches the ones in the payload).
    for (std::size_t cut = 0; cut < good.size(); ++cut) {
        const Bytes piece(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(cut));
        CHECK(!read_frame(strict, piece).ok());
    }
    for (std::size_t byte = 0; byte < good.size(); ++byte) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            Bytes flipped = good;
            flipped[byte] = static_cast<std::uint8_t>(flipped[byte] ^ (1U << bit));
            CHECK(!read_frame(strict, flipped).ok());
        }
    }

    // Fixed-seed fuzz: random bytes and random damage to valid frames never crash, and random bytes are never accepted.
    Xorshift random(20260101U);
    for (int run = 0; run < 500; ++run) {
        Bytes noise(random.next() % 200);
        for (std::uint8_t& b : noise) {
            b = static_cast<std::uint8_t>(random.next());
        }
        CHECK(!read_frame(strict, noise).ok());
        Bytes damaged = good;
        const unsigned hits = 2 + random.next() % 4;
        for (unsigned i = 0; i < hits; ++i) {
            damaged[random.next() % damaged.size()] = static_cast<std::uint8_t>(random.next());
        }
        if (damaged != good) {
            CHECK(!read_frame(strict, damaged).ok());
        }
    }

    // Stream: consecutive numbers pass, a gap costs one rejection, the number wraps at 65536, a damaged frame does not move it.
    StreamReader stream(strict);
    Params first;
    first.sequence = 65533;
    const std::vector<Bytes> frames = make_stream(first, 6);  // 65533, 65534, 65535, 0, 1, 2
    for (std::size_t i = 0; i < 4; ++i) {
        CHECK(stream.feed(frames[i]).ok());
    }
    Bytes damaged_frame = frames[4];
    damaged_frame[12] = static_cast<std::uint8_t>(damaged_frame[12] ^ 0xFF);
    CHECK(!stream.feed(damaged_frame).ok());
    CHECK(stream.feed(frames[4]).ok());
    CHECK(stream.feed(frames[5]).ok());
    CHECK(stream.accepted() == 6 && stream.rejected() == 1);
    Params skipped;
    skipped.sequence = 10;
    CHECK(stream.feed(make_frame(skipped)).error == Error::BadSequence);
    skipped.sequence = 11;
    CHECK(stream.feed(make_frame(skipped)).ok());
    CHECK(stream.feed(make_frame(skipped)).error == Error::BadSequence);  // a repeat
    EdiConfig relaxed = strict;
    relaxed.strict_sequence = false;
    StreamReader loose(relaxed);
    skipped.sequence = 5;
    CHECK(loose.feed(make_frame(skipped)).ok());
    skipped.sequence = 900;
    CHECK(loose.feed(make_frame(skipped)).ok());

    // Settings text.
    EdiConfig parsed;
    std::ifstream file(SYNWAVE_MUX_EXAMPLE_EDI);
    std::ostringstream text;
    text << file.rdbuf();
    CHECK(!text.str().empty());
    CHECK(parse_edi_config(text.str(), parsed).empty());
    CHECK(parsed.require_crc && !parsed.allow_unknown_tags && parsed.strict_sequence);
    CHECK(parsed.max_payload_bytes == 16384 && parsed.fic_bytes == 96 && parsed.major == 1);
    CHECK(parse_edi_config("", parsed).empty());
    CHECK(parse_edi_config("require_crc = off\nfic_bytes = 128\nmax_tags = 4\n", parsed).empty());
    CHECK(!parsed.require_crc && parsed.fic_bytes == 128 && parsed.max_tags == 4);
    const EdiConfig kept = parsed;
    CHECK(!parse_edi_config("fic_bytes = 100\n", parsed).empty());
    CHECK(!parse_edi_config("max_tags = 0\n", parsed).empty());
    CHECK(!parse_edi_config("max_payload_bytes = 4\n", parsed).empty());
    CHECK(!parse_edi_config("max_sub_channels = 65\n", parsed).empty());
    CHECK(!parse_edi_config("edi_major = 0\n", parsed).empty());
    CHECK(!parse_edi_config("edi_max_minor = 16\n", parsed).empty());
    CHECK(!parse_edi_config("require_crc = maybe\n", parsed).empty());
    CHECK(!parse_edi_config("max_tags = -3\n", parsed).empty());
    CHECK(!parse_edi_config("nonsense\n", parsed).empty());
    CHECK(!parse_edi_config("unknown_key = 1\n", parsed).empty());
    CHECK(parsed.require_crc == kept.require_crc && parsed.fic_bytes == kept.fic_bytes && parsed.max_tags == kept.max_tags);
    CHECK(std::string(to_string(Error::BadCrc)) == "bad crc");
    CHECK(check_sti() == 0);
    return 0;
}
