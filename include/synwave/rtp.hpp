// =============================================================================
// SYNWAVE - include/synwave/rtp.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

// Audio over RTP (RFC 3550) with L16 or L24 samples (RFC 3551, RFC 3190): packet reading and writing, and the input that
// puts the packets of one stream back in order. The state of an input module travels in a one-byte header extension
// (RFC 8285), identifier 1, four bytes. Nothing here opens a socket (see rtp_port.hpp).

namespace synwave::mux::rtp {

constexpr std::size_t kHeaderBytes = 12;
constexpr std::size_t kMaxFramesPerPacket = 480;  // 10 ms at 48 kHz
constexpr std::size_t kMaxChannels = 2;
constexpr std::uint8_t kModulePresent = 0x01;
constexpr std::uint8_t kModuleLocked = 0x02;

struct Format {
    double rate_hz = 48000.0;
    unsigned channels = 2;       // 1 or 2; a mono stream is given on both
    unsigned bits = 24;          // 16 or 24
    unsigned payload_type = 96;  // 96 to 127, or 0 to 95 as agreed with the sender
    double reorder_ms = 10.0;    // how far behind a missing packet may arrive
};

inline const char* validate(const Format& f) {
    if (!(f.rate_hz >= 8000.0 && f.rate_hz <= 192000.0)) {
        return "the RTP sample rate must be between 8000 and 192000 Hz";
    }
    if (f.channels < 1 || f.channels > kMaxChannels) {
        return "RTP channels must be 1 or 2";
    }
    if (f.bits != 16 && f.bits != 24) {
        return "RTP samples must have 16 or 24 bits";
    }
    if (f.payload_type > 127) {
        return "the RTP payload type must be at most 127";
    }
    if (!(f.reorder_ms >= 0.0 && f.reorder_ms <= 200.0)) {
        return "reorder_ms must be between 0 and 200";
    }
    return nullptr;
}

struct Packet {
    std::uint8_t payload_type = 0;
    std::uint16_t sequence = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t ssrc = 0;
    bool module_status = false;  // the extension of an input module is present
    std::uint8_t module_flags = 0;
    const std::uint8_t* payload = nullptr;
    std::size_t payload_bytes = 0;
};

// False when the bytes are not a whole RTP packet of version 2.
inline bool parse(const std::uint8_t* data, std::size_t size, Packet& p) {
    if (data == nullptr || size < kHeaderBytes || (data[0] >> 6) != 2) {
        return false;
    }
    const bool padding = (data[0] & 0x20) != 0;
    const bool extension = (data[0] & 0x10) != 0;
    std::size_t at = kHeaderBytes + 4U * (data[0] & 0x0F);
    p = Packet{};
    p.payload_type = data[1] & 0x7F;
    p.sequence = static_cast<std::uint16_t>((data[2] << 8) | data[3]);
    const auto u32 = [data](std::size_t i) {
        return (std::uint32_t{data[i]} << 24) | (std::uint32_t{data[i + 1]} << 16) | (std::uint32_t{data[i + 2]} << 8) | data[i + 3];
    };
    p.timestamp = u32(4);
    p.ssrc = u32(8);
    if (at > size) {
        return false;
    }
    if (extension) {
        if (at + 4 > size) {
            return false;
        }
        const bool one_byte = data[at] == 0xBE && data[at + 1] == 0xDE;
        const std::size_t length = 4U * ((std::size_t{data[at + 2]} << 8) | data[at + 3]);
        at += 4;
        if (length > size - at) {
            return false;
        }
        for (std::size_t i = at; one_byte && i < at + length;) {
            if (data[i] == 0) {
                ++i;  // padding
                continue;
            }
            const unsigned id = data[i] >> 4;
            const std::size_t bytes = (data[i] & 0x0FU) + 1U;
            if (id == 15 || i + 1 + bytes > at + length) {
                break;
            }
            if (id == 1 && bytes == 4) {
                p.module_status = true;
                p.module_flags = data[i + 1];
            }
            i += 1 + bytes;
        }
        at += length;
    }
    std::size_t end = size;
    if (padding) {
        const std::size_t pad = data[size - 1];
        if (pad == 0 || pad > size - at) {
            return false;
        }
        end -= pad;
    }
    p.payload = data + at;
    p.payload_bytes = end - at;
    return true;
}

// Writes a packet of interleaved samples (-1 to 1); with `module_flags` >= 0 it carries the module extension.
inline void write(std::vector<std::uint8_t>& out, const Format& f, std::uint16_t sequence, std::uint32_t timestamp,
                  std::uint32_t ssrc, const float* samples, std::size_t frames, int module_flags = -1) {
    out.clear();
    const auto put = [&out](std::uint32_t value, int bytes) {
        for (int i = bytes - 1; i >= 0; --i) {
            out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        }
    };
    out.push_back(module_flags >= 0 ? 0x90 : 0x80);
    out.push_back(static_cast<std::uint8_t>(f.payload_type & 0x7F));
    put(sequence, 2);
    put(timestamp, 4);
    put(ssrc, 4);
    if (module_flags >= 0) {
        put(0xBEDE, 2);
        put(2, 2);
        out.push_back(0x13);  // identifier 1, four bytes
        out.push_back(static_cast<std::uint8_t>(module_flags));
        put(0, 3);
        put(0, 3);  // padding to a whole word
    }
    const double full = f.bits == 16 ? 32767.0 : 8388607.0;
    for (std::size_t n = 0; n < frames * f.channels; ++n) {
        const long v = std::lround(std::clamp(static_cast<double>(samples[n]), -1.0, 1.0) * full);
        put(static_cast<std::uint32_t>(v), static_cast<int>(f.bits / 8));
    }
}

struct Stats {
    std::uint64_t packets = 0;     // accepted
    std::uint64_t lost = 0;        // never arrived in time and concealed
    std::uint64_t late = 0;        // arrived after their place
    std::uint64_t duplicates = 0;  // the second path, or a repeat
    std::uint64_t bad = 0;         // not a packet of this stream
    std::uint64_t restarts = 0;    // a new source identifier or a jump of the sequence
};

// One stream. push() takes datagrams from one or two paths; take() gives the samples in order. Nothing is allocated after
// construction.
class Input {
public:
    static constexpr std::size_t kSlots = 256;
    static constexpr int kProbation = 5;            // good packets in a row before a source identifier is believed
    static constexpr double kConcealSeconds = 0.02;  // a longer gap is silence

    explicit Input(const Format& format) : format_(format) {
        if (const char* problem = validate(format)) {
            throw std::invalid_argument(problem);
        }
        for (Slot& slot : slots_) {
            slot.samples.assign(kMaxFramesPerPacket * 2, 0.0F);
        }
        previous_.assign(kMaxFramesPerPacket * 2, 0.0F);
    }

    const Format& format() const { return format_; }
    const Stats& stats() const { return stats_; }
    // What the input module says; true for senders without the extension.
    bool signal_present() const { return (flags_ & kModulePresent) != 0; }
    bool locked() const { return (flags_ & kModuleLocked) != 0; }
    // Seconds since the last accepted packet, moved by age().
    double silent_for() const { return since_packet_; }
    void age(double seconds) { since_packet_ += seconds; }

    void push(const std::uint8_t* data, std::size_t size) {
        Packet p;
        const std::size_t frame_bytes = std::size_t{format_.channels} * (format_.bits / 8U);
        if (!parse(data, size, p) || p.payload_type != format_.payload_type || p.payload_bytes == 0 ||
            p.payload_bytes % frame_bytes != 0 || p.payload_bytes / frame_bytes > kMaxFramesPerPacket) {
            ++stats_.bad;
            return;
        }
        if (!locked_on_ || p.ssrc != ssrc_) {
            if (p.ssrc != candidate_ || p.sequence != static_cast<std::uint16_t>(candidate_sequence_ + 1)) {
                candidate_count_ = 0;
            }
            candidate_ = p.ssrc;
            candidate_sequence_ = p.sequence;
            if (++candidate_count_ < kProbation) {
                return;
            }
            if (locked_on_) {
                ++stats_.restarts;
            }
            locked_on_ = true;
            ssrc_ = p.ssrc;
            restart_at(p.sequence);
        }
        candidate_count_ = 0;
        const auto ahead = static_cast<std::int16_t>(static_cast<std::uint16_t>(p.sequence - static_cast<std::uint16_t>(next_)));
        std::int64_t sequence = static_cast<std::int64_t>(next_) + ahead;
        if (ahead < 0) {
            ++stats_.late;
            return;
        }
        if (static_cast<std::size_t>(ahead) >= kSlots) {
            ++stats_.restarts;
            restart_at(p.sequence);
            sequence = static_cast<std::int64_t>(next_);
        }
        Slot& slot = slots_[static_cast<std::size_t>(sequence) % kSlots];
        if (slot.used && slot.sequence == static_cast<std::uint64_t>(sequence)) {
            ++stats_.duplicates;
            return;
        }
        slot.used = true;
        slot.sequence = static_cast<std::uint64_t>(sequence);
        slot.frames = p.payload_bytes / frame_bytes;
        decode(p.payload, slot);
        newest_ = std::max(newest_, slot.sequence);
        flags_ = p.module_status ? p.module_flags : static_cast<std::uint8_t>(kModulePresent | kModuleLocked);
        since_packet_ = 0.0;
        ++stats_.packets;
    }

    // Interleaved stereo frames of the next packet in order; 0 when none is due. `out` holds kMaxFramesPerPacket frames.
    std::size_t take(float* out) {
        if (!locked_on_ || next_ > newest_) {
            return 0;
        }
        Slot& slot = slots_[static_cast<std::size_t>(next_) % kSlots];
        if (slot.used && slot.sequence == next_) {
            std::copy(slot.samples.begin(), slot.samples.begin() + static_cast<std::ptrdiff_t>(2 * slot.frames), out);
            std::copy(slot.samples.begin(), slot.samples.begin() + static_cast<std::ptrdiff_t>(2 * slot.frames), previous_.begin());
            previous_frames_ = slot.frames;
            concealed_ = 0.0;
            slot.used = false;
            ++next_;
            return slot.frames;
        }
        const double waited_ms = static_cast<double>((newest_ - next_) * previous_frames_) / format_.rate_hz * 1000.0;
        if (waited_ms < format_.reorder_ms) {
            return 0;
        }
        // Lost: the previous packet again, fading away, and silence once the gap is long.
        ++stats_.lost;
        ++next_;
        concealed_ += static_cast<double>(previous_frames_) / format_.rate_hz;
        const float gain = concealed_ > kConcealSeconds ? 0.0F : 0.5F;
        for (std::size_t n = 0; n < 2 * previous_frames_; ++n) {
            previous_[n] *= gain;
            out[n] = previous_[n];
        }
        return previous_frames_;
    }

private:
    struct Slot {
        bool used = false;
        std::uint64_t sequence = 0;
        std::size_t frames = 0;
        std::vector<float> samples;
    };

    void restart_at(std::uint16_t sequence) {
        for (Slot& slot : slots_) {
            slot.used = false;
        }
        next_ = 65536U + sequence;
        newest_ = next_;
        concealed_ = 0.0;
        previous_frames_ = 0;
    }

    void decode(const std::uint8_t* data, Slot& slot) const {
        const std::size_t width = format_.bits / 8;
        for (std::size_t n = 0; n < slot.frames; ++n) {
            for (std::size_t c = 0; c < format_.channels; ++c) {
                const std::uint8_t* at = data + (n * format_.channels + c) * width;
                std::uint32_t raw = 0;
                for (std::size_t b = 0; b < width; ++b) {
                    raw |= std::uint32_t{at[b]} << (24 - 8 * b);
                }
                slot.samples[2 * n + c] = static_cast<float>(static_cast<double>(static_cast<std::int32_t>(raw)) / 2147483648.0);
            }
            if (format_.channels == 1) {
                slot.samples[2 * n + 1] = slot.samples[2 * n];
            }
        }
    }

    Format format_;
    Stats stats_;
    std::array<Slot, kSlots> slots_;
    std::vector<float> previous_;
    std::size_t previous_frames_ = 0;
    std::uint64_t next_ = 0;
    std::uint64_t newest_ = 0;
    double concealed_ = 0.0;
    double since_packet_ = 1e9;
    std::uint32_t ssrc_ = 0;
    std::uint32_t candidate_ = 0;
    std::uint16_t candidate_sequence_ = 0;
    int candidate_count_ = 0;
    std::uint8_t flags_ = kModulePresent | kModuleLocked;
    bool locked_on_ = false;
};

}  // namespace synwave::mux::rtp
