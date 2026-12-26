// =============================================================================
// SYNWAVE - tests/test_edi_limits.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Boundary, ordering and failure cases of the EDI input reader that the main EDI test does not pin down. The frames are
// synthetic and follow the project's own model of the transport; nothing here says the model matches a real EDI source.
#include "synwave/edi.hpp"
#include "synwave/edi_synth.hpp"

#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#include "check.hpp"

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

Bytes af_of(const Bytes& payload) { return make_af(0, kArCrcMajor1Minor0, 'T', payload); }

Error verdict(const Bytes& frame, const EdiConfig& config = EdiConfig()) { return read_frame(config, frame).error; }

Bytes est_named(unsigned index, const Bytes& value) {
    std::string name = "est";
    name.push_back(static_cast<char>(index));
    return make_tag(name, value);
}

}  // namespace

int main() {
    const EdiConfig strict;

    // --- CRC-16 and the shortest inputs ---
    CHECK(crc16(nullptr, 0) == 0x0000);  // the register starts at 0xFFFF and the result is inverted
    CHECK(read_frame(strict, static_cast<const std::uint8_t*>(nullptr), 0).error == Error::TooShort);
    CHECK(read_frame(strict, static_cast<const std::uint8_t*>(nullptr), 100).error == Error::TooShort);
    Bytes header_only(kAfHeaderBytes + kCrcBytes, 0);  // the CRC field is there even when unused
    CHECK(verdict(header_only) == Error::BadSync);
    header_only[0] = 'A';
    header_only[1] = 'F';
    header_only[9] = 'T';
    header_only[8] = 0x10;  // no CRC, major 1, minor 0, empty payload
    CHECK(verdict(header_only) == Error::CrcMissing);
    EdiConfig lenient = strict;
    lenient.require_crc = false;
    CHECK(verdict(header_only, lenient) == Error::MissingProtocolTag);  // an empty packet still has no protocol item
    Bytes unused_field_set = header_only;
    unused_field_set.back() = 1;  // without a CRC the field is 0000
    CHECK(verdict(unused_field_set, lenient) == Error::BadCrc);
    Bytes crc_flag_without_crc(header_only.begin(), header_only.begin() + static_cast<std::ptrdiff_t>(kAfHeaderBytes));
    crc_flag_without_crc[8] = 0x90;  // the flag promises two CRC bytes that are not there
    CHECK(verdict(crc_flag_without_crc) == Error::LengthMismatch);

    // --- Order of the AF checks ---
    Params base;
    const Bytes good = make_frame(base);
    CHECK(read_frame(strict, good).ok());
    Params no_crc;
    no_crc.with_crc = false;
    Bytes no_crc_frame = make_frame(no_crc);
    CHECK(verdict(no_crc_frame) == Error::CrcMissing);
    no_crc_frame.push_back(0);
    no_crc_frame.push_back(0);
    CHECK(verdict(no_crc_frame) == Error::LengthMismatch);  // the length is checked before the missing CRC is noticed
    CHECK(verdict(no_crc_frame, lenient) == Error::LengthMismatch);
    // The CRC is checked when present even if the settings do not require it.
    CHECK(verdict(make_af(0, kArCrcMajor1Minor0, 'T', tags_payload({protocol_tag()}), 1), lenient) == Error::BadCrc);
    // The CRC comes before the version, and the version before the payload type.
    CHECK(verdict(make_af(0, 0x80 | 0x20, 'T', tags_payload({protocol_tag()}), 1)) == Error::BadCrc);
    CHECK(verdict(make_af(0, 0x80 | 0x20, 'P', tags_payload({protocol_tag()}))) == Error::UnsupportedVersion);
    // A payload size of 0xFFFFFFFF is a size error, not an overflow.
    Bytes max_len = good;
    max_len[2] = 0xFF;
    max_len[3] = 0xFF;
    max_len[4] = 0xFF;
    max_len[5] = 0xFF;
    CHECK(verdict(max_len) == Error::PayloadTooLarge);

    // --- Versions at the edges of the 3-bit major and 4-bit minor fields ---
    EdiConfig major7 = strict;
    major7.major = 7;
    CHECK(validate(major7).empty());
    const ReadResult seven = read_frame(major7, make_af(0, 0x80 | 0x70, 'T', tags_payload({protocol_tag()})));
    CHECK(seven.ok() && seven.frame.major == 7 && seven.frame.minor == 0);
    CHECK(verdict(make_af(0, 0x80 | 0x70, 'T', tags_payload({protocol_tag()}))) == Error::UnsupportedVersion);
    EdiConfig minor15 = strict;
    minor15.max_minor = 15;
    CHECK(validate(minor15).empty());
    const ReadResult fifteen = read_frame(minor15, make_af(0, 0x80 | 0x1F, 'T', tags_payload({protocol_tag()})));
    CHECK(fifteen.ok() && fifteen.frame.major == 1 && fifteen.frame.minor == 15);

    // --- Payload size and tag count limits are exact ---
    const std::size_t payload_size = make_payload(base).size();
    EdiConfig exact_size = strict;
    exact_size.max_payload_bytes = static_cast<std::uint32_t>(payload_size);
    CHECK(validate(exact_size).empty());
    CHECK(read_frame(exact_size, good).ok());
    exact_size.max_payload_bytes = static_cast<std::uint32_t>(payload_size - 1);
    CHECK(verdict(good, exact_size) == Error::PayloadTooLarge);
    EdiConfig four_tags = strict;
    four_tags.max_tags = 4;  // ptr, deti, est1, est2
    CHECK(read_frame(four_tags, good).ok() && read_frame(four_tags, good).frame.tag_count == 4);
    four_tags.max_tags = 3;
    CHECK(verdict(good, four_tags) == Error::TooManyTags);
    EdiConfig one_tag = strict;
    one_tag.max_tags = 1;
    CHECK(read_frame(one_tag, af_of(tags_payload({protocol_tag()}))).ok());
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("*dmy", Bytes())})), one_tag) == Error::TooManyTags);

    // --- Tag headers and lengths ---
    Bytes seven_extra = protocol_tag();
    seven_extra.insert(seven_extra.end(), 7, 0);
    CHECK(verdict(af_of(seven_extra)) == Error::None);  // zeros that fill to a multiple of 8, as ODR-DabMux sends
    seven_extra.back() = 1;
    CHECK(verdict(af_of(seven_extra)) == Error::TagTruncated);  // fewer bytes than a tag header
    CHECK(read_frame(strict, af_of(tags_payload({protocol_tag(), make_tag("*dmy", Bytes())}))).ok());  // a header alone is fine
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("zzzz", Bytes(3, 1), 32)}))) == Error::TagTruncated);  // one byte short
    EdiConfig tolerant = strict;
    tolerant.allow_unknown_tags = true;
    const ReadResult empty_unknown = read_frame(tolerant, af_of(tags_payload({protocol_tag(), make_tag("zzzz", Bytes())})));
    CHECK(empty_unknown.ok() && empty_unknown.frame.tag_count == 2);
    // An unknown item cannot take the place of the protocol item, even when unknown items are allowed.
    CHECK(verdict(af_of(tags_payload({make_tag("zzzz", Bytes(3, 1)), protocol_tag()})), tolerant) == Error::MissingProtocolTag);
    CHECK(verdict(af_of(tags_payload({make_tag("*dmy", Bytes(3, 1)), protocol_tag()}))) == Error::MissingProtocolTag);
    CHECK(verdict(af_of(tags_payload({make_tag("*ptr", Bytes())}))) == Error::BadProtocolTag);
    CHECK(verdict(af_of(tags_payload({make_tag("*ptr", Bytes(9, 0))}))) == Error::BadProtocolTag);
    const ReadResult versioned = read_frame(strict, af_of(tags_payload({protocol_tag(3, 5)})));
    CHECK(versioned.ok() && versioned.frame.protocol_major == 3 && versioned.frame.protocol_minor == 5);

    // --- DETI item ---
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("deti", Bytes())}))) == Error::BadDeti);
    Bytes short_timestamp = {0x80, 0x00, 1, 2, 3, 4, 5, 6, 7};  // the timestamp flag needs 8 bytes after the two flag bytes
    CHECK(verdict(af_of(tags_payload({protocol_tag(), make_tag("deti", short_timestamp)}))) == Error::BadDeti);
    Params stamp_only;
    stamp_only.with_fic = false;
    stamp_only.with_timestamp = true;
    stamp_only.sub_channels = 0;
    const ReadResult stamp = read_frame(strict, make_frame(stamp_only));
    CHECK(stamp.ok() && stamp.frame.has_timestamp && stamp.frame.fic.empty());
    CHECK(stamp.frame.timestamp.size() == kTimestampBytes && stamp.frame.timestamp[0] == 0xA0 && stamp.frame.timestamp[7] == 0xA7);
    Params last_counter;
    last_counter.frame_counter = 4999;
    const ReadResult counted = read_frame(strict, make_frame(last_counter));
    CHECK(counted.ok() && counted.frame.frame_counter == 4999);
    CHECK(counted.frame.fic.size() == 96 && counted.frame.fic[1] == static_cast<std::uint8_t>(7 + 4999));
    EdiConfig wide_fic = strict;
    wide_fic.fic_bytes = 128;
    Params wide;
    wide.fic_bytes = 128;
    wide.mode_id = 3;
    wide.with_timestamp = true;
    const ReadResult wide_read = read_frame(wide_fic, make_frame(wide));
    CHECK(wide_read.ok() && wide_read.frame.fic.size() == 128 && wide_read.frame.timestamp.size() == kTimestampBytes);
    Params no_fic;
    no_fic.with_fic = false;
    CHECK(read_frame(wide_fic, make_frame(no_fic)).ok());  // without the FIC flag the FIC size does not matter
    CHECK(verdict(make_frame(wide), wide_fic) == Error::None);

    // --- Sub-channel items ---
    CHECK(verdict(af_of(tags_payload({protocol_tag(), est_named(1, Bytes())}))) == Error::BadSubChannel);
    const ReadResult five = read_frame(strict, af_of(tags_payload({protocol_tag(), make_est(5, 8)})));
    CHECK(five.ok() && five.frame.sub_channels.size() == 1);
    CHECK(five.frame.sub_channels[0].index == 5 && five.frame.sub_channels[0].scid == 5);
    CHECK(five.frame.sub_channels[0].sad == 185 && five.frame.sub_channels[0].tpl == 5);
    CHECK(five.frame.sub_channels[0].data.size() == 8 && five.frame.sub_channels[0].data[0] == 5);
    Params all_streams;
    all_streams.sub_channels = 64;
    all_streams.sub_channel_bytes = 4;
    const ReadResult sixty_four = read_frame(strict, make_frame(all_streams));
    CHECK(sixty_four.ok() && sixty_four.frame.sub_channels.size() == 64);
    CHECK(sixty_four.frame.sub_channels[63].index == 64 && sixty_four.frame.sub_channels[63].sad == 320);
    CHECK(sixty_four.frame.tag_count == 66);
    EdiConfig sixty_six = strict;
    sixty_six.max_tags = 66;
    CHECK(read_frame(sixty_six, make_frame(all_streams)).ok());
    sixty_six.max_tags = 65;
    CHECK(verdict(make_frame(all_streams), sixty_six) == Error::TooManyTags);
    Params too_many;
    too_many.sub_channels = 65;
    too_many.sub_channel_bytes = 4;
    CHECK(verdict(make_frame(too_many)) == Error::BadSubChannel);  // index 65 is above the highest stream index
    // Items arrive in the order they are sent, not sorted.
    const ReadResult reversed = read_frame(strict, af_of(tags_payload({protocol_tag(), make_est(2, 8), make_est(1, 8)})));
    CHECK(reversed.ok() && reversed.frame.sub_channels[0].index == 2 && reversed.frame.sub_channels[1].index == 1);

    // --- Names of the rejections ---
    const Error all[] = {Error::None, Error::TooShort, Error::BadSync, Error::LengthMismatch, Error::PayloadTooLarge,
                         Error::CrcMissing, Error::BadCrc, Error::UnsupportedVersion, Error::UnsupportedPayloadType,
                         Error::TagTruncated, Error::TagLengthNotBytes, Error::TooManyTags, Error::MissingProtocolTag,
                         Error::BadProtocolTag, Error::DuplicateTag, Error::UnknownTag, Error::BadDeti, Error::BadSubChannel,
                         Error::BadSequence};
    std::set<std::string> names;
    for (const Error error : all) {
        const std::string name = to_string(error);
        CHECK(!name.empty() && name != "unknown");
        names.insert(name);
    }
    CHECK(names.size() == sizeof(all) / sizeof(all[0]));  // every reason has its own name
    CHECK(std::string(to_string(static_cast<Error>(999))) == "unknown");

    // --- Stream reader ---
    {
        StreamReader reader(strict);
        CHECK(!reader.feed(Bytes()).ok());  // a frame that does not read does not start the stream
        CHECK(reader.accepted() == 0 && reader.rejected() == 1);
        Params at;
        at.sequence = 500;
        CHECK(reader.feed(make_frame(at)).ok());  // the first frame may carry any number
        at.sequence = 501;
        CHECK(reader.feed(make_frame(at)).ok());
        at.sequence = 500;
        const ReadResult back = reader.feed(make_frame(at));  // one step back is a gap too
        CHECK(back.error == Error::BadSequence);
        CHECK(back.frame.tag_count == 0 && back.frame.sub_channels.empty() && back.frame.sequence == 0);  // nothing is returned
        at.sequence = 501;
        CHECK(reader.feed(make_frame(at)).ok());  // the reader now expects the number after the one it saw
        CHECK(reader.accepted() == 3 && reader.rejected() == 2);
    }
    {
        StreamReader reader(strict);
        Params at;
        at.sequence = 5;
        CHECK(reader.feed(make_frame(at)).ok());
        at.sequence = 9;
        CHECK(reader.feed(make_frame(at)).error == Error::BadSequence);
        at.sequence = 10;
        CHECK(reader.feed(make_frame(at)).ok());
        CHECK(reader.accepted() == 2 && reader.rejected() == 1);
    }
    {
        StreamReader reader(strict);
        Params at;
        at.sequence = 65535;
        CHECK(reader.feed(make_frame(at)).ok());
        at.sequence = 0;
        CHECK(reader.feed(make_frame(at)).ok());  // 65535 is followed by 0
    }
    {
        EdiConfig loose_config = strict;
        loose_config.strict_sequence = false;
        StreamReader reader(loose_config);
        Params at;
        at.sequence = 7;
        CHECK(reader.feed(make_frame(at)).ok());
        CHECK(reader.feed(make_frame(at)).ok());  // a repeat is fine when the sequence is not checked
        at.sequence = 6;
        CHECK(reader.feed(make_frame(at)).ok());
        CHECK(reader.accepted() == 3 && reader.rejected() == 0);
        CHECK(!reader.feed(Bytes(3, 0)).ok() && reader.rejected() == 1);  // damaged frames are still counted
    }

    // --- Settings text ---
    EdiConfig parsed;
    CHECK(parse_edi_config("max_tags = 10\r\nfic_bytes = 128\r\n", parsed).empty());  // Windows line ends
    CHECK(parsed.max_tags == 10 && parsed.fic_bytes == 128);
    CHECK(parse_edi_config("# comment\n\n   \t max_tags=7", parsed).empty());  // no spaces around '=', no final newline
    CHECK(parsed.max_tags == 7 && parsed.fic_bytes == 96);  // keys not named keep the defaults, not the earlier values
    CHECK(parse_edi_config("max_tags = 3\nmax_tags = 9\n", parsed).empty() && parsed.max_tags == 9);  // the last one wins
    CHECK(parse_edi_config("max_payload_bytes = 16\nmax_tags = 1\nmax_sub_channels = 1\nedi_major = 7\nedi_max_minor = 15\n", parsed).empty());
    CHECK(parsed.max_payload_bytes == 16 && parsed.max_tags == 1 && parsed.max_sub_channels == 1);
    CHECK(parsed.major == 7 && parsed.max_minor == 15);
    CHECK(parse_edi_config("max_payload_bytes = 65535\nmax_tags = 1024\nmax_sub_channels = 64\n", parsed).empty());
    CHECK(parsed.max_payload_bytes == 65535 && parsed.max_tags == 1024 && parsed.max_sub_channels == 64);
    const std::string untouched = "max_tags = 11\nfic_bytes = 128\nrequire_crc = no\n";
    CHECK(parse_edi_config(untouched, parsed).empty());
    const EdiConfig kept = parsed;
    const char* const bad_texts[] = {
        "max_payload_bytes = 15\n",   "max_payload_bytes = 65536\n", "max_tags = 1025\n",        "max_sub_channels = 0\n",
        "edi_major = 8\n",            "edi_max_minor = 16\n",        "max_tags = 1000001\n",     "max_tags =\n",
        "max_tags = 5 # five\n",      "max_tags = 0x10\n",           "max_tags = 1.5\n",         "= 5\n",
        "max_tags\n",                 "strict_sequence = 2\n",       "allow_unknown_tags = y\n", "max_tags = 3\nnonsense\n",
        "max_tags = 3\nfic_bytes = 64\n",
    };
    for (const char* text : bad_texts) {
        CHECK(!parse_edi_config(text, parsed).empty());
        CHECK(parsed.max_tags == kept.max_tags && parsed.fic_bytes == kept.fic_bytes && parsed.require_crc == kept.require_crc);  // all or nothing
    }
    CHECK(parse_edi_config("max_tags = 3\nfoo = 1\n", parsed) == "line 2: unknown key foo");
    CHECK(parse_edi_config("# one\nmax_tags = x\n", parsed) == "line 2: bad value for max_tags");
    CHECK(parse_edi_config("junk\n", parsed) == "line 1: expected key = value");
    CHECK(parse_edi_config("fic_bytes = 100\n", parsed) == "fic_bytes must be 96 or 128");

    // --- Seeded fuzz with a valid CRC, so that the TAG parser (not the CRC) is what gets exercised ---
    Xorshift random(424242U);
    const Bytes base_payload = make_payload(base);
    for (int run = 0; run < 3000; ++run) {
        Bytes payload;
        if (run % 3 == 0) {
            payload.resize(random.next() % 120);
            for (std::uint8_t& b : payload) {
                b = static_cast<std::uint8_t>(random.next());
            }
        } else {
            payload = base_payload;
            const unsigned hits = 1 + random.next() % 3;
            for (unsigned i = 0; i < hits; ++i) {
                payload[random.next() % payload.size()] = static_cast<std::uint8_t>(random.next());
            }
            if (run % 3 == 2) {
                payload.resize(random.next() % (payload.size() + 1));
            }
        }
        const EdiConfig* const configs[] = {&strict, &tolerant};
        for (const EdiConfig* config : configs) {
            const ReadResult result = read_frame(*config, make_af(static_cast<unsigned>(run), kArCrcMajor1Minor0, 'T', payload));
            if (result.ok()) {
                CHECK(result.frame.tag_count >= 1 && result.frame.tag_count <= config->max_tags);
                std::set<unsigned> seen;
                for (const SubChannel& sub : result.frame.sub_channels) {
                    CHECK(sub.index >= 1 && sub.index <= config->max_sub_channels && !sub.data.empty());
                    CHECK(seen.insert(sub.index).second);
                }
            } else {
                CHECK(result.error != Error::None);
                CHECK(result.frame.tag_count == 0 && result.frame.sub_channels.empty() && result.frame.fic.empty());
                CHECK(result.frame.timestamp.empty() && !result.frame.has_deti);
            }
        }
    }
    return 0;
}
