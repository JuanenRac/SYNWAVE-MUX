// =============================================================================
// SYNWAVE - include/synwave/multiplex.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "synwave/byte_queue.hpp"
#include "synwave/edi.hpp"
#include "synwave/fic.hpp"

namespace synwave::mux::dab {

// The multiplexer of a DAB ensemble (transmission modes I to IV): every 24 ms one logical frame with the FIC of the carousel and
// the next bytes of each sub-channel of the main service channel, and its form as an ETI(NI) frame of 6144 bytes
// (ETSI ETS 300 799). The sub-channel bytes come already coded (for DAB+, the super frames of the encoder). Channel coding,
// interleaving and modulation belong to the modulator. It makes bytes on a host; no modulator has read them.

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kEtiBytes = 6144;
constexpr std::uint8_t kModeOne = 1;      // MID of transmission mode I
// MID of ETI and EDI: 1, 2 and 3 are modes I, II and III, 0 is mode IV.
constexpr unsigned mid_of(unsigned mode) { return mode % 4U; }
constexpr std::uint32_t kFsyncEven = 0x073AB6;
constexpr std::uint32_t kFsyncOdd = 0xF8C549;
constexpr std::uint8_t kPadByte = 0x55;

struct Stream {
    unsigned scid = 0;  // sub-channel id, 6 bits
    unsigned sad = 0;   // start address in capacity units
    unsigned tpl = 0;   // type and protection level, 6 bits
    Bytes data;         // bit rate times 3 bytes
    unsigned cus = 0;   // capacity units it still occupies in this CIF when more than the data needs (reconfiguration); 0 none
};

struct LogicalFrame {
    unsigned count = 0;          // CIF count, 0 to 4999
    unsigned frame_phase = 0;    // count modulo 8
    unsigned mode_id = kModeOne;
    unsigned stat = 0xFF;        // no error
    unsigned mnsc = 0xFFFF;
    Bytes fic;                   // 96 bytes
    std::vector<Stream> streams;
    // Sub-channels that are going away: no more data, only what their time interleaving still holds (sad, cus). Not written
    // to ETI or EDI; the modulator model uses it.
    std::vector<Stream> draining;
    bool has_time = false;      // the four fields below are sent
    std::uint32_t tsta = 0;     // position in the second, in units of 1/16384000 s (24 bits)
    std::uint32_t seconds = 0;  // seconds since 2000-01-01T00:00:00 UTC, leap seconds counted
    unsigned utco = 0;          // TAI-UTC minus 32
};

constexpr std::uint32_t kTstaPerSecond = 16384000;

struct MultiplexConfig {
    unsigned mnsc = 0xFFFF;
    unsigned stat = 0xFF;
    std::size_t max_queued_frames = 250;  // most data held for one sub-channel (250 frames are 6 s)
};

// Equal error protection, set A: flag 1, option 000, level 1-A to 4-A as 0 to 3.
constexpr unsigned tpl_eep_a(unsigned level) { return 0x20U | (level - 1U); }

// The type and protection level of a sub-channel (ETS 300 799, table 6): for unequal protection 0, a reserved 1, the table
// switch 0 and level - 1; for equal protection 1, the option (set A 000, set B 001) and level - 1.
constexpr unsigned tpl_of(fic::Protection protection, unsigned level) {
    if (protection == fic::Protection::Uep) {
        return 0x10U | (level - 1U);
    }
    return tpl_eep_a(level) | (protection == fic::Protection::EepB ? 0x04U : 0U);
}

class Multiplexer {
public:
    explicit Multiplexer(const MultiplexConfig& config = MultiplexConfig()) : config_(config) {}

    // An empty string on success; otherwise the problem, and the multiplexer stays as it was.
    std::string configure(const fic::Ensemble& ensemble) {
        if (config_.mnsc > 0xFFFF || config_.stat > 0xFF || config_.max_queued_frames < 1) {
            return "mnsc, stat or max_queued_frames is out of range";
        }
        fic::Carousel carousel;
        const std::string problem = carousel.configure(ensemble);
        if (!problem.empty()) {
            return problem;
        }
        std::vector<Input> inputs;
        const std::string layout = lay_out(ensemble, inputs);
        if (!layout.empty()) {
            return layout;
        }
        carousel_ = std::move(carousel);
        inputs_ = std::move(inputs);
        next_inputs_.clear();
        advanced_ = false;
        mode_ = ensemble.mode;
        underruns_ = 0;
        configured_ = true;
        return std::string();
    }

    // Takes new labels and service information without stopping: the CIF count, the queues and the announcements go on.
    // Refused, with nothing changed, when the organisation differs (see fic::same_organisation) or the FIC cannot carry it.
    std::string update(const fic::Ensemble& wanted) {
        return configured_ ? carousel_.update(wanted) : std::string("the multiplexer is not configured");
    }

    // A change of the organisation while running, announced `lead` CIFs ahead (see fic::Carousel::reconfigure). A
    // sub-channel that keeps its identifier and bit rate keeps its queue. An empty string on success.
    std::string reconfigure(const fic::Ensemble& wanted, unsigned lead = fic::kLongestLead) {
        if (!configured_) {
            return "the multiplexer is not configured";
        }
        std::vector<Input> inputs;
        const std::string layout = lay_out(wanted, inputs);
        if (!layout.empty()) {
            return layout;
        }
        const std::string problem = carousel_.reconfigure(wanted, lead);
        if (problem.empty()) {
            next_inputs_ = std::move(inputs);
            advanced_ = false;
        }
        return problem;
    }

    bool reconfiguring() const { return carousel_.reconfiguring(); }
    unsigned switch_at() const { return carousel_.switch_at(); }
    std::size_t generation() const { return carousel_.generation(); }

    // Makes an announced change when the next frame is the first of it. next() calls it; a caller that has to push data of
    // the new organisation for that frame calls it first and looks at generation().
    void begin_frame() {
        const std::size_t before = carousel_.generation();
        carousel_.begin();
        if (carousel_.generation() == before) {
            advance();
            return;
        }
        for (Input& to : next_inputs_) {
            for (Input& from : inputs_) {
                if (from.id == to.id && from.size == to.size) {
                    to.queue = std::move(from.queue);
                }
            }
        }
        inputs_ = std::move(next_inputs_);
        next_inputs_.clear();
        advanced_ = false;
    }

    // The bytes the next frame takes of a sub-channel: it changes kAdvanceCifs before an announced reconfiguration for one
    // that loses capacity units (call begin_frame() first). 0 when the sub-channel is unknown or has already stopped.
    std::size_t frame_bytes(unsigned sub_channel_id) const {
        for (const Input& input : inputs_) {
            if (input.id == sub_channel_id) {
                return input.stopped ? 0 : input.size;
            }
        }
        return 0;
    }

    // Clause 6.5 of EN 300 401: the data of a sub-channel that shrinks changes this many CIFs before the new organisation,
    // so that its time interleaving has left the capacity units it gives up.
    static constexpr unsigned kAdvanceCifs = 15;

    // Appends bytes to the input of a sub-channel. False when the sub-channel is unknown or the data would not fit in its
    // queue; nothing is taken then.
    bool push(unsigned sub_channel_id, const Bytes& data) {
        for (Input& input : inputs_) {
            if (input.id == sub_channel_id && !input.stopped) {
                if (data.size() > input.size * config_.max_queued_frames - input.queue.size()) {
                    return false;
                }
                input.queue.push(data.data(), data.size());
                return true;
            }
        }
        return false;
    }

    // The next 24 ms. A sub-channel without a whole frame of data sends zeros, counts an underrun and keeps what it has.
    // False before a successful configure().
    bool next(LogicalFrame& out) {
        if (!configured_) {
            return false;
        }
        begin_frame();
        LogicalFrame frame;
        frame.mode_id = mid_of(mode_);
        frame.count = carousel_.cif_count();
        frame.frame_phase = frame.count % 8U;
        frame.stat = config_.stat;
        frame.mnsc = config_.mnsc;
        carousel_.next(frame.fic);
        for (Input& input : inputs_) {
            Stream stream;
            stream.scid = input.id;
            stream.sad = input.sad;
            stream.tpl = input.tpl;
            stream.cus = input.held;
            if (input.stopped) {
                frame.draining.push_back(std::move(stream));
                continue;
            }
            if (input.queue.size() >= input.size) {
                input.queue.take(input.size, stream.data);
            } else {
                stream.data.assign(input.size, 0);
                ++underruns_;
            }
            frame.streams.push_back(std::move(stream));
        }
        out = std::move(frame);
        return true;
    }

    std::size_t underruns() const { return underruns_; }

    // For FIG 0/10, FIG 0/17 and FIG 0/19.
    void set_time(const fic::DateTime& time) { carousel_.set_time(time); }
    void clear_time() { carousel_.clear_time(); }
    void set_programme_types(const std::map<std::uint32_t, unsigned>& types) { carousel_.set_programme_types(types); }
    void set_switching(const std::vector<fic::Switching>& active) { carousel_.set_switching(active); }

private:
    struct Input {
        unsigned id = 0;
        unsigned sad = 0;
        unsigned tpl = 0;
        std::size_t size = 0;
        ByteQueue queue;
        unsigned cus = 0;       // capacity units of its data
        unsigned held = 0;      // those it still occupies, in the CIFs before a reconfiguration
        bool stopped = false;   // removed by the announced reconfiguration
    };

    void advance() {
        if (advanced_ || !carousel_.reconfiguring()) {
            return;
        }
        const unsigned left = (carousel_.switch_at() + fic::kCifCountModulus - carousel_.cif_count()) % fic::kCifCountModulus;
        if (left > kAdvanceCifs) {
            return;
        }
        advanced_ = true;
        for (Input& input : inputs_) {
            const auto to = std::find_if(next_inputs_.begin(), next_inputs_.end(),
                                         [&input](const Input& other) { return other.id == input.id; });
            if (to == next_inputs_.end()) {
                input.held = input.cus;
                input.stopped = true;
                input.queue.clear();
            } else if (to->cus < input.cus) {
                input.held = input.cus;
                input.cus = to->cus;
                input.tpl = to->tpl;
                if (to->size != input.size) {
                    input.size = to->size;
                    input.queue.clear();
                }
            }
        }
    }

    // The place of each sub-channel in the main service channel. An empty string when an ETI frame can carry them.
    static std::string lay_out(const fic::Ensemble& ensemble, std::vector<Input>& inputs) {
        unsigned start = 0;
        std::size_t bytes = 0;
        for (const fic::SubChannel& s : ensemble.sub_channels) {
            Input input;
            input.id = s.id;
            input.sad = start;
            input.tpl = tpl_of(s.protection, s.level);
            input.size = static_cast<std::size_t>(s.bitrate_kbps) * 3U;
            input.cus = fic::capacity_units(s.bitrate_kbps, s.level, s.protection);
            start += input.cus;
            bytes += input.size;
            inputs.push_back(std::move(input));
        }
        // SYNC, FC, STC, EOH, FIC, data, EOF and TIST.
        if (4 + 4 + 4 * inputs.size() + 4 + fic::fibs_per_cif(ensemble.mode) * fic::kFibBytes + bytes + 8 > kEtiBytes) {
            return "the ensemble does not fit in an ETI frame";
        }
        return std::string();
    }

    MultiplexConfig config_;
    fic::Carousel carousel_;
    std::vector<Input> inputs_;
    std::vector<Input> next_inputs_;  // of the announced reconfiguration
    unsigned mode_ = 1;
    bool advanced_ = false;
    std::size_t underruns_ = 0;
    bool configured_ = false;
};

namespace detail {

inline void put16(Bytes& out, unsigned value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

}  // namespace detail

// The bytes of FIC of a frame with that MID.
constexpr std::size_t fic_bytes(unsigned mode_id) { return fic::fibs_per_cif(mode_id == 3 ? 3 : 1) * fic::kFibBytes; }

// True when a frame can be written: a FIC of 96 bytes (128 in mode III), at most 64 streams of whole 64-bit words, every field in range.
inline bool usable(const LogicalFrame& f) {
    if (f.mode_id > 3 || f.fic.size() != fic_bytes(f.mode_id) || f.streams.size() > 64 ||
        f.count >= fic::kCifCountModulus || f.frame_phase > 7 || f.stat > 0xFF || f.mnsc > 0xFFFF ||
        (f.has_time && (f.tsta >= kTstaPerSecond || f.utco > 0xFF))) {
        return false;
    }
    std::size_t bytes = 0;
    for (const Stream& s : f.streams) {
        if (s.scid > 63 || s.sad >= fic::kCapacityUnits || s.tpl > 63 || s.data.empty() || s.data.size() % 8 != 0 ||
            s.data.size() / 8 > 1023) {
            return false;
        }
        bytes += s.data.size();
    }
    return 4 + 4 + 4 * f.streams.size() + 4 + f.fic.size() + bytes + 8 <= kEtiBytes;
}

// The ETI(NI) frame of a logical frame, with its time stamp (TIST) when the frame has a time, otherwise a null one. An empty result when the frame is not usable.
inline Bytes write_eti_ni(const LogicalFrame& f) {
    if (!usable(f)) {
        return {};
    }
    const std::uint32_t sync = f.frame_phase % 2 == 0 ? kFsyncEven : kFsyncOdd;
    std::size_t words = f.streams.size() + 1 + f.fic.size() / 4;  // FL: STC, EOH and MST in words
    for (const Stream& s : f.streams) {
        words += s.data.size() / 4;
    }
    Bytes out;
    out.reserve(kEtiBytes);
    out.push_back(static_cast<std::uint8_t>(f.stat));
    out.push_back(static_cast<std::uint8_t>(sync >> 16));
    detail::put16(out, sync & 0xFFFFU);
    const std::size_t header = out.size();
    out.push_back(static_cast<std::uint8_t>(f.count % 250U));
    out.push_back(static_cast<std::uint8_t>(0x80U | f.streams.size()));  // FICF and NST
    detail::put16(out, static_cast<unsigned>((f.frame_phase << 13) | (f.mode_id << 11) | words));
    for (const Stream& s : f.streams) {
        detail::put16(out, (s.scid << 10) | s.sad);
        detail::put16(out, (s.tpl << 10) | static_cast<unsigned>(s.data.size() / 8));
    }
    detail::put16(out, f.mnsc);
    detail::put16(out, edi::crc16(out.data() + header, out.size() - header));
    const std::size_t main_stream = out.size();
    out.insert(out.end(), f.fic.begin(), f.fic.end());
    for (const Stream& s : f.streams) {
        out.insert(out.end(), s.data.begin(), s.data.end());
    }
    detail::put16(out, edi::crc16(out.data() + main_stream, out.size() - main_stream));
    detail::put16(out, 0xFFFF);  // reserved
    if (f.has_time) {  // TIST (ETS 300 799, table C.2): a reserved byte FF, then the 24 bits of the time stamp
        out.push_back(0xFF);
        out.push_back(static_cast<std::uint8_t>(f.tsta >> 16));
        detail::put16(out, f.tsta & 0xFFFFU);
    } else {
        out.insert(out.end(), 4, 0xFF);  // null time stamp
    }
    out.resize(kEtiBytes, kPadByte);
    return out;
}

// Reads an ETI(NI) frame with a FIC, checking the sync word, both CRCs, the lengths and the padding. The count of
// the result is the frame count of the ETI (0 to 249). False, and `out` untouched, for anything else.
inline bool read_eti_ni(const Bytes& in, LogicalFrame& out) {
    if (in.size() != kEtiBytes) {
        return false;
    }
    const std::uint32_t sync = (static_cast<std::uint32_t>(in[1]) << 16) | (static_cast<std::uint32_t>(in[2]) << 8) | in[3];
    if (sync != kFsyncEven && sync != kFsyncOdd) {
        return false;
    }
    LogicalFrame f;
    f.stat = in[0];
    f.count = in[4];
    const bool has_fic = (in[5] & 0x80U) != 0;
    const std::size_t streams = in[5] & 0x7FU;
    f.frame_phase = in[6] >> 5;
    f.mode_id = (in[6] >> 3) & 0x03U;
    const std::size_t words = (static_cast<std::size_t>(in[6] & 0x07U) << 8) | in[7];
    const std::size_t fic_size = fic_bytes(f.mode_id);
    if (f.count >= 250 || !has_fic || streams > 64) {
        return false;
    }
    std::size_t at = 8;
    std::size_t data = 0;
    for (std::size_t i = 0; i < streams; ++i, at += 4) {
        Stream s;
        s.scid = in[at] >> 2;
        s.sad = ((in[at] & 0x03U) << 8) | in[at + 1];
        s.tpl = in[at + 2] >> 2;
        const std::size_t length = ((static_cast<std::size_t>(in[at + 2] & 0x03U) << 8) | in[at + 3]) * 8;
        s.data.resize(length);
        data += length;
        f.streams.push_back(std::move(s));
    }
    if (words != streams + 1 + fic_size / 4 + data / 4 || at + 4 + fic_size + data + 8 > kEtiBytes) {
        return false;
    }
    f.mnsc = edi::detail_edi::be16(in.data() + at);
    if (edi::crc16(in.data() + 4, at + 2 - 4) != edi::detail_edi::be16(in.data() + at + 2)) {
        return false;
    }
    at += 4;
    const std::size_t main_stream = at;
    f.fic.assign(in.begin() + static_cast<std::ptrdiff_t>(at), in.begin() + static_cast<std::ptrdiff_t>(at + fic_size));
    at += fic_size;
    for (Stream& s : f.streams) {
        std::copy_n(in.begin() + static_cast<std::ptrdiff_t>(at), s.data.size(), s.data.begin());
        at += s.data.size();
    }
    if (edi::crc16(in.data() + main_stream, at - main_stream) != edi::detail_edi::be16(in.data() + at)) {
        return false;
    }
    at += 4;  // EOF
    const std::uint32_t tsta = (static_cast<std::uint32_t>(in[at + 1]) << 16) | edi::detail_edi::be16(in.data() + at + 2);
    if (tsta < kTstaPerSecond) {
        f.has_time = true;  // ETI carries no seconds
        f.tsta = tsta;
    }
    at += 4;
    if (!std::all_of(in.begin() + static_cast<std::ptrdiff_t>(at), in.end(), [](std::uint8_t b) { return b == kPadByte; })) {
        return false;
    }
    out = std::move(f);
    return true;
}

}  // namespace synwave::mux::dab
