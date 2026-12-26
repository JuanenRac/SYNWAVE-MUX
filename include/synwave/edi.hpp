// =============================================================================
// SYNWAVE - include/synwave/edi.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "synwave/mpx_config.hpp"

namespace synwave::mux::edi {

// Model of the EDI input (a frame from an external DAB+ encoder or multiplexer): the AF layer (header, TAG packet, CRC)
// and the TAG items of a DETI frame (what a multiplexer sends) or, when the settings allow it, of a DSTI frame (STI-D, what
// an audio encoder sends to a multiplexer). It is a strict reader written for the simulator: any frame that is not exactly
// what the settings allow is rejected with a named reason. The items follow ETSI TS 102 693 (clauses 5.1.2 to 5.1.5);
// the tests replay what ODR-AudioEnc and ODR-DabMux send
// (tests/test_captures.cpp).

constexpr std::size_t kAfHeaderBytes = 10;  // SYNC(2) LEN(4) SEQ(2) AR(1) PT(1)
constexpr std::size_t kCrcBytes = 2;
constexpr std::size_t kTagHeaderBytes = 8;  // name(4) length in bits(4)
constexpr std::size_t kTimestampBytes = 8;      // ATST: UTCO(1) seconds(4) TSTA(3)
constexpr std::size_t kDetiHeaderBytes = 6;     // flags and frame count(2), STAT, MID/FP, MNSC(2)
constexpr std::size_t kRfudBytes = 3;
constexpr std::size_t kDstiHeaderBytes = 2;     // flags and frame count
constexpr std::size_t kStiHeaderBytes = 3;      // STAT(1) SPID(2)
constexpr std::size_t kRfadBytes = 9;
constexpr unsigned kMaxStreamIndex = 2047;      // of an ss<m> item
constexpr unsigned kNoSubChannelId = 64;        // scid of an STI-D stream, which has none
constexpr unsigned kFrameCountModulus = 5000;   // FCTH (modulo 20) times 250 plus FCT (modulo 250)

// Settings of the reader. The defaults are the strictest usable ones. Every value can be set from a configuration text
// (see parse_edi_config and docs/examples/edi.conf).
struct EdiConfig {
    std::uint32_t max_payload_bytes = 16384;  // largest TAG packet accepted
    std::uint32_t max_tags = 128;             // most TAG items in one frame
    std::uint32_t fic_bytes = 96;             // size of the FIC data in a DETI item: 96 or 128
    std::uint32_t max_sub_channels = 64;      // highest sub-channel stream index accepted (1 to 64)
    bool require_crc = true;                  // a frame without a CRC is rejected
    bool allow_unknown_tags = false;          // unknown TAG names are rejected unless this is on
    bool strict_sequence = true;              // the stream reader wants each sequence number to follow the last one
    std::uint32_t major = 1;                  // the only AF major version accepted
    std::uint32_t max_minor = 0;              // the highest AF minor version accepted
    bool allow_sti = false;                   // DSTI (STI-D) frames are rejected unless this is on
};

// Why a frame was rejected. None means it was accepted.
enum class Error {
    None,
    TooShort,
    BadSync,
    LengthMismatch,       // the declared payload length does not match the bytes received
    PayloadTooLarge,
    CrcMissing,           // no CRC and the settings require one
    BadCrc,
    UnsupportedVersion,
    UnsupportedPayloadType,
    TagTruncated,         // a TAG item runs past the end of the payload
    TagLengthNotBytes,    // a TAG length in bits that is not a multiple of 8
    TooManyTags,
    MissingProtocolTag,   // the first TAG item is not the protocol item
    BadProtocolTag,
    DuplicateTag,
    UnknownTag,
    BadDeti,
    BadSubChannel,
    BadSequence,
    BadDsti,
};

inline const char* to_string(Error error) {
    switch (error) {
        case Error::None:
            return "none";
        case Error::TooShort:
            return "too short";
        case Error::BadSync:
            return "bad sync";
        case Error::LengthMismatch:
            return "length mismatch";
        case Error::PayloadTooLarge:
            return "payload too large";
        case Error::CrcMissing:
            return "crc missing";
        case Error::BadCrc:
            return "bad crc";
        case Error::UnsupportedVersion:
            return "unsupported version";
        case Error::UnsupportedPayloadType:
            return "unsupported payload type";
        case Error::TagTruncated:
            return "tag truncated";
        case Error::TagLengthNotBytes:
            return "tag length not a whole number of bytes";
        case Error::TooManyTags:
            return "too many tags";
        case Error::MissingProtocolTag:
            return "missing protocol tag";
        case Error::BadProtocolTag:
            return "bad protocol tag";
        case Error::DuplicateTag:
            return "duplicate tag";
        case Error::UnknownTag:
            return "unknown tag";
        case Error::BadDeti:
            return "bad deti";
        case Error::BadSubChannel:
            return "bad sub-channel";
        case Error::BadSequence:
            return "bad sequence";
        case Error::BadDsti:
            return "bad dsti";
    }
    return "unknown";
}

// CRC-16 of the AF layer: polynomial 0x1021, initial value 0xFFFF, result inverted. Check value of "123456789": 0xD64E.
inline std::uint16_t crc16(const std::uint8_t* data, std::size_t size) {
    // A table of the 256 values of the top byte: every frame goes through here several times.
    static constexpr auto kTable = [] {
        std::array<std::uint16_t, 256> table{};
        for (unsigned i = 0; i < 256; ++i) {
            std::uint16_t value = static_cast<std::uint16_t>(i << 8);
            for (int bit = 0; bit < 8; ++bit) {
                value = static_cast<std::uint16_t>((value & 0x8000) != 0 ? (value << 1) ^ 0x1021 : value << 1);
            }
            table[i] = value;
        }
        return table;
    }();
    std::uint16_t crc = 0xFFFF;
    for (std::size_t i = 0; i < size; ++i) {
        crc = static_cast<std::uint16_t>((crc << 8) ^ kTable[static_cast<std::uint8_t>((crc >> 8) ^ data[i])]);
    }
    return static_cast<std::uint16_t>(~crc);
}

// One sub-channel stream item.
struct SubChannel {
    unsigned index = 0;  // 1 to 64
    unsigned scid = 0;   // 6 bits
    unsigned sad = 0;    // 10 bits
    unsigned tpl = 0;    // 6 bits
    unsigned stream_id = 0;  // STID of an STI-D stream, 12 bits; its index is then 1 to 2047 and it has no scid
    std::vector<std::uint8_t> data;
};

// The result of reading one accepted frame.
struct Frame {
    std::uint16_t sequence = 0;
    unsigned major = 0;
    unsigned minor = 0;
    bool has_crc = false;
    unsigned protocol_major = 0;
    unsigned protocol_minor = 0;
    bool has_deti = false;
    bool sti = false;       // a DSTI frame: no FIC, and the sub_channels are its STI-D streams
    bool has_dsti = false;
    unsigned spid = 0;      // service provider identifier of the STI header, when there is one
    bool has_timestamp = false;
    unsigned frame_counter = 0;  // frame count of the DETI item, 0 to 4999
    unsigned stat = 0;           // error field of the ETI header
    unsigned mode_id = 0;        // MID: 1, 2, 3 are modes I, II, III and 0 is mode IV
    unsigned frame_phase = 0;    // FP, 0 to 7
    unsigned mnsc = 0;
    std::vector<std::uint8_t> rfud;
    std::vector<std::uint8_t> timestamp;
    std::vector<std::uint8_t> fic;
    std::vector<SubChannel> sub_channels;
    std::size_t tag_count = 0;
    // What ODR-AudioEnc adds in items of its own (read when unknown items are allowed): the highest sample of the audio of
    // each channel, 0 to 32767 (ODRa), and the name and version of the program (ODRv, sent every ten seconds).
    bool has_levels = false;
    int level_left = 0;
    int level_right = 0;
    std::string encoder;
};

struct ReadResult {
    Error error = Error::None;
    Frame frame;
    bool ok() const { return error == Error::None; }
};

// An empty string when the settings are usable, otherwise the first problem found.
inline std::string validate(const EdiConfig& c) {
    if (c.max_payload_bytes < 16 || c.max_payload_bytes > 65535) {
        return "max_payload_bytes must be between 16 and 65535";
    }
    if (c.max_tags < 1 || c.max_tags > 1024) {
        return "max_tags must be between 1 and 1024";
    }
    if (c.fic_bytes != 96 && c.fic_bytes != 128) {
        return "fic_bytes must be 96 or 128";
    }
    if (c.max_sub_channels < 1 || c.max_sub_channels > 64) {
        return "max_sub_channels must be between 1 and 64";
    }
    if (c.major < 1 || c.major > 7) {
        return "edi_major must be between 1 and 7";
    }
    if (c.max_minor > 15) {
        return "edi_max_minor must be between 0 and 15";
    }
    return std::string();
}

// Reads "key = value" lines ('#' starts a comment line) over the defaults. On success the result is stored in `config` and the
// returned string is empty; otherwise `config` is left unchanged and the string names the line and the problem.
inline std::string parse_edi_config(std::string_view text, EdiConfig& config) {
    EdiConfig c;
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
        unsigned long whole = 0;
        if (key == "max_payload_bytes") {
            ok = detail::to_unsigned(value, 10, whole) && whole <= 1000000UL;
            c.max_payload_bytes = static_cast<std::uint32_t>(whole);
        } else if (key == "max_tags") {
            ok = detail::to_unsigned(value, 10, whole) && whole <= 1000000UL;
            c.max_tags = static_cast<std::uint32_t>(whole);
        } else if (key == "fic_bytes") {
            ok = detail::to_unsigned(value, 10, whole) && whole <= 1000000UL;
            c.fic_bytes = static_cast<std::uint32_t>(whole);
        } else if (key == "max_sub_channels") {
            ok = detail::to_unsigned(value, 10, whole) && whole <= 1000000UL;
            c.max_sub_channels = static_cast<std::uint32_t>(whole);
        } else if (key == "require_crc") {
            ok = detail::to_bool(value, c.require_crc);
        } else if (key == "allow_unknown_tags") {
            ok = detail::to_bool(value, c.allow_unknown_tags);
        } else if (key == "allow_sti") {
            ok = detail::to_bool(value, c.allow_sti);
        } else if (key == "strict_sequence") {
            ok = detail::to_bool(value, c.strict_sequence);
        } else if (key == "edi_major") {
            ok = detail::to_unsigned(value, 10, whole) && whole <= 1000UL;
            c.major = static_cast<std::uint32_t>(whole);
        } else if (key == "edi_max_minor") {
            ok = detail::to_unsigned(value, 10, whole) && whole <= 1000UL;
            c.max_minor = static_cast<std::uint32_t>(whole);
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    const std::string problem = validate(c);
    if (!problem.empty()) {
        return problem;
    }
    config = c;
    return std::string();
}

namespace detail_edi {

inline std::uint32_t be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

inline unsigned be16(const std::uint8_t* p) { return (static_cast<unsigned>(p[0]) << 8) | static_cast<unsigned>(p[1]); }

}  // namespace detail_edi

// Reads one complete AF frame (`size` bytes, exactly one frame). Every deviation from the settings is a rejection; nothing is
// repaired. The sequence number is not checked here (see StreamReader).
inline ReadResult read_frame(const EdiConfig& config, const std::uint8_t* data, std::size_t size) {
    using detail_edi::be16;
    using detail_edi::be32;
    ReadResult result;
    const auto reject = [&result](Error error) {
        result.error = error;
        result.frame = Frame();
        return result;
    };
    if (data == nullptr || size < kAfHeaderBytes) {
        return reject(Error::TooShort);
    }
    if (data[0] != 'A' || data[1] != 'F') {
        return reject(Error::BadSync);
    }
    const std::uint32_t payload = be32(data + 2);
    if (payload > config.max_payload_bytes) {
        return reject(Error::PayloadTooLarge);
    }
    const bool has_crc = (data[8] & 0x80) != 0;
    const std::size_t expected = kAfHeaderBytes + payload + kCrcBytes;  // the CRC field is there even when unused
    if (size != expected) {
        return reject(Error::LengthMismatch);
    }
    if (!has_crc && config.require_crc) {
        return reject(Error::CrcMissing);
    }
    if (has_crc) {
        const std::size_t covered = kAfHeaderBytes + payload;
        if (crc16(data, covered) != be16(data + covered)) {
            return reject(Error::BadCrc);
        }
    }
    if (!has_crc && be16(data + kAfHeaderBytes + payload) != 0) {  // TS 102 821 clause 6.1: 0000 when not used
        return reject(Error::BadCrc);
    }
    Frame frame;
    frame.sequence = static_cast<std::uint16_t>(be16(data + 6));
    frame.has_crc = has_crc;
    frame.major = (static_cast<unsigned>(data[8]) >> 4) & 0x07U;
    frame.minor = static_cast<unsigned>(data[8]) & 0x0FU;
    if (frame.major != config.major || frame.minor > config.max_minor) {
        return reject(Error::UnsupportedVersion);
    }
    if (data[9] != 'T') {
        return reject(Error::UnsupportedPayloadType);
    }

    const std::uint8_t* tags = data + kAfHeaderBytes;
    std::size_t offset = 0;
    bool seen_ptr = false;
    while (offset < payload) {
        if (payload - offset < kTagHeaderBytes) {
            // A TAG packet may end in up to 7 zero bytes that bring it to a multiple of 8 (TS 102 821 clause 5.1), as
            // ODR-DabMux sends it.
            if (std::all_of(tags + offset, tags + payload, [](std::uint8_t byte) { return byte == 0; })) {
                break;
            }
            return reject(Error::TagTruncated);
        }
        const std::uint8_t* name = tags + offset;
        const std::uint32_t bits = be32(name + 4);
        if (bits % 8 != 0) {
            return reject(Error::TagLengthNotBytes);
        }
        const std::size_t length = bits / 8;
        if (length > payload - offset - kTagHeaderBytes) {
            return reject(Error::TagTruncated);
        }
        const std::uint8_t* value = name + kTagHeaderBytes;
        if (frame.tag_count + 1 > config.max_tags) {
            return reject(Error::TooManyTags);
        }
        const std::string_view tag_name(reinterpret_cast<const char*>(name), 4);
        if (frame.tag_count == 0 && tag_name != "*ptr") {
            return reject(Error::MissingProtocolTag);
        }
        if (tag_name == "*ptr") {
            if (seen_ptr) {
                return reject(Error::DuplicateTag);
            }
            const std::string_view protocol(reinterpret_cast<const char*>(value), length >= 4 ? 4U : 0U);
            if (length != 8 || (protocol != "DETI" && !(config.allow_sti && protocol == "DSTI"))) {
                return reject(Error::BadProtocolTag);
            }
            frame.sti = protocol == "DSTI";
            seen_ptr = true;
            frame.protocol_major = be16(value + 4);
            frame.protocol_minor = be16(value + 6);
        } else if (frame.sti && tag_name == "dsti") {
            if (frame.has_dsti) {
                return reject(Error::DuplicateTag);
            }
            if (length < kDstiHeaderBytes) {
                return reject(Error::BadDsti);
            }
            const unsigned flags = be16(value);
            const bool header = (flags & 0x8000U) != 0;     // STIHF
            const bool timestamp = (flags & 0x4000U) != 0;  // ATSTF
            const bool rfad = (flags & 0x2000U) != 0;       // RFADF, only with the STI header
            const unsigned high = (flags >> 8) & 0x1FU;
            const unsigned low = flags & 0xFFU;
            const std::size_t need = kDstiHeaderBytes + (header ? kStiHeaderBytes : 0) + (timestamp ? kTimestampBytes : 0) +
                                     (rfad ? kRfadBytes : 0);
            if (high >= 20 || low >= 250 || (rfad && !header) || length != need) {
                return reject(Error::BadDsti);
            }
            frame.has_dsti = true;
            frame.has_timestamp = timestamp;
            frame.frame_counter = high * 250U + low;
            std::size_t at = kDstiHeaderBytes;
            if (header) {
                frame.stat = value[at];
                frame.spid = be16(value + at + 1);
                at += kStiHeaderBytes;
            }
            if (timestamp) {
                frame.timestamp.assign(value + at, value + at + kTimestampBytes);
            }
        } else if (frame.sti && tag_name[0] == 's' && tag_name[1] == 's' && be16(name + 2) >= 1 &&
                   be16(name + 2) <= kMaxStreamIndex) {
            const unsigned index = be16(name + 2);
            if (index > config.max_sub_channels) {
                return reject(Error::BadSubChannel);
            }
            for (const SubChannel& known : frame.sub_channels) {
                if (known.index == index) {
                    return reject(Error::DuplicateTag);
                }
            }
            // ISTC: rfa(5) TID(3) TIDext(3) CRCSTF(1) STID(12), then at least one data byte.
            if (length < 4 || (value[0] & 0xF8U) != 0) {
                return reject(Error::BadSubChannel);
            }
            SubChannel sub;
            sub.index = index;
            sub.scid = kNoSubChannelId;
            sub.stream_id = ((static_cast<unsigned>(value[1]) & 0x0FU) << 8) | static_cast<unsigned>(value[2]);
            sub.data.assign(value + 3, value + length);
            frame.sub_channels.push_back(std::move(sub));
        } else if (!frame.sti && tag_name == "deti") {
            if (frame.has_deti) {
                return reject(Error::DuplicateTag);
            }
            if (length < kDetiHeaderBytes) {
                return reject(Error::BadDeti);
            }
            const unsigned flags = be16(value);
            const bool timestamp = (flags & 0x8000U) != 0;
            const bool fic = (flags & 0x4000U) != 0;
            const bool rfud = (flags & 0x2000U) != 0;
            const unsigned high = (flags >> 8) & 0x1FU;
            const unsigned low = flags & 0xFFU;
            const unsigned mode_id = static_cast<unsigned>(value[3]) >> 6;
            const std::size_t fic_size = mode_id == 3 ? 128U : 96U;  // the mode sets the size of the FIC
            if (high >= 20 || low >= 250 || (fic && fic_size != config.fic_bytes)) {
                return reject(Error::BadDeti);
            }
            const std::size_t need = kDetiHeaderBytes + (timestamp ? kTimestampBytes : 0) + (fic ? fic_size : 0) + (rfud ? kRfudBytes : 0);
            if (length != need) {
                return reject(Error::BadDeti);
            }
            frame.has_deti = true;
            frame.has_timestamp = timestamp;
            frame.frame_counter = high * 250U + low;
            frame.stat = value[2];
            frame.mode_id = mode_id;
            frame.frame_phase = (static_cast<unsigned>(value[3]) >> 3) & 0x07U;
            frame.mnsc = be16(value + 4);
            std::size_t at = kDetiHeaderBytes;
            if (timestamp) {
                frame.timestamp.assign(value + at, value + at + kTimestampBytes);
                at += kTimestampBytes;
            }
            if (fic) {
                frame.fic.assign(value + at, value + at + fic_size);
                at += fic_size;
            }
            if (rfud) {
                frame.rfud.assign(value + at, value + at + kRfudBytes);
            }
        } else if (!frame.sti && tag_name[0] == 'e' && tag_name[1] == 's' && tag_name[2] == 't') {
            const unsigned index = static_cast<unsigned char>(tag_name[3]);
            if (index < 1 || index > config.max_sub_channels) {
                return reject(Error::BadSubChannel);
            }
            for (const SubChannel& known : frame.sub_channels) {
                if (known.index == index) {
                    return reject(Error::DuplicateTag);
                }
            }
            if (length < 4) {  // 3 header bytes and at least one data byte
                return reject(Error::BadSubChannel);
            }
            SubChannel sub;
            sub.index = index;
            sub.scid = static_cast<unsigned>(value[0]) >> 2;
            sub.sad = ((static_cast<unsigned>(value[0]) & 0x03U) << 8) | static_cast<unsigned>(value[1]);
            sub.tpl = static_cast<unsigned>(value[2]) >> 2;
            if ((value[2] & 0x03U) != 0) {  // reserved bits
                return reject(Error::BadSubChannel);
            }
            sub.data.assign(value + 3, value + length);
            frame.sub_channels.push_back(std::move(sub));
        } else if (tag_name == "*dmy" || tag_name == "info" || tag_name == "nasc" || tag_name == "frpd") {
            // padding, and the optional items of TS 102 693 clause 5.2 that this reader does not use
        } else if (!config.allow_unknown_tags) {
            return reject(Error::UnknownTag);
        } else if (tag_name == "ODRa" && length == 4) {
            frame.has_levels = true;
            frame.level_left = static_cast<std::int16_t>(be16(value));
            frame.level_right = static_cast<std::int16_t>(be16(value + 2));
        } else if (tag_name == "ODRv" && length > 4) {  // the text, then the seconds the program has run
            frame.encoder.clear();
            for (std::size_t i = 0; i + 4 < length && i < 64; ++i) {
                const bool plain = value[i] >= 0x20 && value[i] < 0x7F && value[i] != '"' && value[i] != '\\';
                frame.encoder += plain ? static_cast<char>(value[i]) : ' ';
            }
        }
        ++frame.tag_count;
        offset += kTagHeaderBytes + length;
    }
    if (!seen_ptr) {
        return reject(Error::MissingProtocolTag);
    }
    if (frame.sti && !frame.has_dsti) {  // clause 5.1.2: in every packet that carries STI-D
        return reject(Error::BadDsti);
    }
    result.frame = std::move(frame);
    return result;
}

inline ReadResult read_frame(const EdiConfig& config, const std::vector<std::uint8_t>& bytes) {
    return read_frame(config, bytes.data(), bytes.size());
}

// Reads a series of frames and checks that the sequence numbers follow each other (modulo 65536) when strict_sequence is on.
// A frame that fails to read does not move the expected number. A frame out of sequence is rejected and the reader then
// expects the number after it, so one gap costs one rejection.
class StreamReader {
public:
    explicit StreamReader(const EdiConfig& config) : config_(config) {}

    ReadResult feed(const std::vector<std::uint8_t>& bytes) {
        ReadResult result = read_frame(config_, bytes);
        if (!result.ok()) {
            ++rejected_;
            return result;
        }
        if (config_.strict_sequence && started_ && result.frame.sequence != expected_) {
            ++rejected_;
            expected_ = static_cast<std::uint16_t>(result.frame.sequence + 1);  // resynchronise on the frame just seen
            result.error = Error::BadSequence;
            result.frame = Frame();
            return result;
        }
        started_ = true;
        expected_ = static_cast<std::uint16_t>(result.frame.sequence + 1);
        ++accepted_;
        return result;
    }

    std::size_t accepted() const { return accepted_; }
    std::size_t rejected() const { return rejected_; }

private:
    EdiConfig config_;
    bool started_ = false;
    std::uint16_t expected_ = 0;
    std::size_t accepted_ = 0;
    std::size_t rejected_ = 0;
};

}  // namespace synwave::mux::edi
