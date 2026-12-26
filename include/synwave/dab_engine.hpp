// =============================================================================
// SYNWAVE - include/synwave/dab_engine.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "synwave/dab_area.hpp"
#include "synwave/edi_forward.hpp"
#include "synwave/fic.hpp"
#include "synwave/multiplex.hpp"
#include "synwave/redundancy.hpp"
#include "synwave/sfn.hpp"

// The DAB engine: it takes one ensemble as EDI from the network, puts the frames in order by their count, stands in for
// the missing ones, and every 24 ms gives one logical frame for the FPGA (and, when asked, the same frame as EDI again).
// In a single frequency network it holds each frame until the time of its stamp and rewrites nothing. The caller owns the
// sockets and the clock (tools/synwave_signal_dab.cpp), so the tests run on a virtual clock. It drives no device.
//
// The rules of substitution, source choice, drift and counters are a method of this project.

namespace synwave::mux::dabengine {

using Bytes = std::vector<std::uint8_t>;

constexpr std::int64_t kFrameMs = 24;
constexpr std::int64_t kDriftMargin = 10;      // frames above or below the wanted level before it is corrected
constexpr double kLevelWeight = 1.0 / 64.0;    // of each tick in the average level: about 1.5 s
constexpr std::int64_t kDriftStep = 5;         // frames left out or repeated: a DAB+ super frame lasts five
constexpr std::int64_t kMaxHeld = 600;         // frames; more, or an older one, means the source started again
constexpr std::int64_t kArrivingMs = 100;      // the source is delivering now
constexpr std::uint8_t kSubstituteByte = 0x55;  // a DAB+ fire code and a DAB audio header both fail on it
constexpr std::int64_t kUnix2000Ms = 946684800000;
constexpr std::int64_t kAnnouncedMs = 2000;  // after the last FIG 0/0 that announces a change, another table is still taken

struct Config {
    forward::InputKind input = forward::InputKind::None;  // Udp or TcpConnect
    forward::Endpoint source;
    forward::Endpoint second_source;
    std::uint32_t redundancy_window = 8;
    std::string reserve_eti_file;  // the emergency file; empty for none
    std::uint32_t ensemble = 0;    // 0 to 4
    std::uint32_t transmission_mode = 1;  // of the ensemble the equipment is authorised for, 1 to 4
    bool reconfiguration = false;         // follow a multiplex reconfiguration that the source announces
    std::uint32_t buffer_frames = 20;
    std::uint32_t file_after_ms = 2000;     // without input for this long the file plays
    std::uint32_t return_after_ms = 30000;  // the input must be good for this long before it is used again
    std::uint32_t off_after_ms = 10000;     // without input and without a file the frames end
    bool sfn = false;
    std::uint32_t sfn_delay_ms = 0;
    std::uint32_t sfn_lead_ms = 100;   // a frame leaves the engine this long before its emission
    bool simulated_reference = false;  // time_reference = simulated; without a reference a network does not emit
    edi::OutputConfig output;          // EDI of what the engine delivers; off by default
    std::string output_file;
    std::uint32_t max_output_mb = 64;
    std::string status_file;
    std::uint32_t status_interval_ms = 1000;
    std::uint64_t max_frames = 0;
};

// "key = value" lines; '#' starts a comment line. An empty string on success; otherwise `config` stays as it was.
inline std::string parse_config(std::string_view text, Config& config) {
    Config c;
    std::string output_lines;
    std::istringstream lines{std::string(text)};
    std::string raw;
    std::size_t number = 0;
    while (std::getline(lines, raw)) {
        ++number;
        const std::string_view line = synwave::mux::detail::trim(raw);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(number) + ": ";
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            return where + "expected key = value";
        }
        const std::string key(synwave::mux::detail::trim(line.substr(0, equals)));
        const std::string value(synwave::mux::detail::trim(line.substr(equals + 1)));
        const std::string_view view(value);
        unsigned long whole = 0;
        bool ok = true;
        const auto count = [&](std::uint32_t& out, unsigned long lowest, unsigned long highest) {
            ok = synwave::mux::detail::to_unsigned(view, 10, whole) && whole >= lowest && whole <= highest;
            out = static_cast<std::uint32_t>(whole);
        };
        if (key.rfind("udp_", 0) == 0 || key.rfind("udp2_", 0) == 0 || key.rfind("pft_", 0) == 0) {
            output_lines += std::string(line) + "\n";
        } else if (key == "input") {
            if (value.rfind("udp:", 0) == 0) {
                c.input = forward::InputKind::Udp;
                ok = forward::detail::input_endpoint(view.substr(4), c.source, value.front() == 'u');
            } else if (value.rfind("tcp:", 0) == 0) {
                c.input = forward::InputKind::TcpConnect;
                ok = forward::detail::input_endpoint(view.substr(4), c.source, value.front() == 'u');
            } else {
                ok = false;
            }
        } else if (key == "input2") {
            ok = value.rfind("udp:", 0) == 0 && forward::detail::input_endpoint(view.substr(4), c.second_source, true);
        } else if (key == "redundancy_window") {
            count(c.redundancy_window, 0, 64);
        } else if (key == "reserve_eti_file") {
            c.reserve_eti_file = value;
        } else if (key == "ensemble") {
            count(c.ensemble, 0, 4);
        } else if (key == "transmission_mode") {
            count(c.transmission_mode, 1, 4);
        } else if (key == "reconfiguration") {
            ok = synwave::mux::detail::to_bool(view, c.reconfiguration);
        } else if (key == "buffer_frames") {
            count(c.buffer_frames, 8, 400);
        } else if (key == "file_after_ms") {
            count(c.file_after_ms, 100, 600000);
        } else if (key == "return_after_ms") {
            count(c.return_after_ms, 0, 600000);
        } else if (key == "off_after_ms") {
            count(c.off_after_ms, 100, 600000);
        } else if (key == "sfn_enabled") {
            ok = synwave::mux::detail::to_bool(view, c.sfn);
        } else if (key == "sfn_delay_ms") {
            count(c.sfn_delay_ms, 0, 10000);
        } else if (key == "sfn_lead_ms") {
            count(c.sfn_lead_ms, 100, 1000);
        } else if (key == "time_reference") {
            ok = value == "none" || value == "simulated";
            c.simulated_reference = value == "simulated";
        } else if (key == "output_file") {
            c.output_file = value;
        } else if (key == "max_output_mb") {
            count(c.max_output_mb, 1, 1024);
        } else if (key == "status_file") {
            c.status_file = value;
        } else if (key == "status_interval_ms") {
            count(c.status_interval_ms, 100, 60000);
        } else if (key == "max_frames") {
            ok = synwave::mux::detail::to_unsigned(view, 10, whole);
            c.max_frames = whole;
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    const std::string problem = edi::parse_output_config(output_lines, c.output);
    if (!problem.empty()) {
        return "EDI output: " + problem;
    }
    if (c.input == forward::InputKind::None) {
        return "input is missing";
    }
    if (c.second_source.port != 0 && c.input != forward::InputKind::Udp) {
        return "input2 needs a udp input";
    }
    if (c.output.udp_enabled && c.input == forward::InputKind::Udp) {
        for (const forward::Endpoint& to : {forward::Endpoint{c.output.udp_address, c.output.udp_port},
                                            forward::Endpoint{c.output.udp2_address, c.output.udp2_port}}) {
            if (to.port != 0 && (forward::detail::returns(to, c.source) || forward::detail::returns(to, c.second_source))) {
                return "an output leads back to the input";
            }
        }
    }
    config = std::move(c);
    return std::string();
}

// One frame as the engine gives it out.
struct Delivered {
    dabarea::Frame logical;  // for the FPGA
    dab::LogicalFrame edi;   // the same for an EDI output
};

struct Stats {
    std::size_t packets = 0;     // good frames taken in
    std::size_t rejected = 0;    // damaged, not mode I, with an error mark or not the authorised ensemble
    std::size_t duplicated = 0;
    std::size_t late = 0;        // arrived after its place had gone
    std::size_t delivered = 0;   // frames given out, substitutes included
    std::size_t substituted = 0;
    std::size_t dropped = 0;     // left out to correct the drift of the source
    std::size_t repeated = 0;    // sent again for the same reason
    std::size_t restarts = 0;    // the buffer was filled again from the start
    std::size_t to_file = 0;     // changes to the emergency file
};

enum class State { Waiting, Network, File, Off, NoTime };

inline const char* to_string(State state) {
    switch (state) {
        case State::Waiting:
            return "waiting";
        case State::Network:
            return "network";
        case State::File:
            return "file";
        case State::Off:
            return "off";
        case State::NoTime:
            return "no_time_reference";
    }
    return "unknown";
}

// What a FIC says about its ensemble. FIG 0/0, the first FIG of the first FIB, is in the first of every four FICs only;
// without it `has_count` is off. Nothing when the size or a FIB CRC is wrong.
struct FicHead {
    bool has_count = false;
    unsigned eid = 0;
    unsigned cif_count = 0;
    bool changing = false;  // FIG 0/0 announces a multiplex reconfiguration
};

inline std::optional<FicHead> read_fic(const Bytes& fic) {
    if (fic.size() != dabarea::fic_bytes(1) && fic.size() != dabarea::fic_bytes(3)) {
        return std::nullopt;
    }
    for (std::size_t at = 0; at < fic.size(); at += fic::kFibBytes) {
        if (edi::crc16(fic.data() + at, fic::kFibDataBytes) != edi::detail_edi::be16(fic.data() + at + fic::kFibDataBytes)) {
            return std::nullopt;
        }
    }
    if ((fic[0] >> 5) != 0 || (fic[0] & 0x1FU) < 5 || (fic[1] & 0x1FU) != 0) {
        return FicHead{};
    }
    return FicHead{true, edi::detail_edi::be16(fic.data() + 2), (fic[4] & 0x1FU) * 250U + fic[5],
                   (fic[4] & 0xC0U) != 0 && (fic[0] & 0x1FU) >= 6};
}

// Writes another count into FIG 0/0 and makes the CRC of its FIB anew. The "occurrence change" of an announced
// reconfiguration moves with it: by as much as `cif_count` differs from `source_count`, the count of the frame at the
// source (the one FIG 0/0 had, unless written). False when the FIC has no FIG 0/0.
inline bool set_fic_count(Bytes& fic, unsigned cif_count, std::optional<unsigned> source_count = std::nullopt) {
    const std::optional<FicHead> head = read_fic(fic);
    if (!head || !head->has_count) {
        return false;
    }
    if (head->changing) {
        const unsigned from = source_count ? *source_count : head->cif_count;
        const unsigned shift = (cif_count + edi::kFrameCountModulus - from % edi::kFrameCountModulus) % 250U;
        fic[6] = static_cast<std::uint8_t>((fic[6] + shift) % 250U);
    }
    fic[4] = static_cast<std::uint8_t>((fic[4] & 0xE0U) | ((cif_count / 250U) % 20U));
    fic[5] = static_cast<std::uint8_t>(cif_count % 250U);
    const std::uint16_t crc = edi::crc16(fic.data(), fic::kFibDataBytes);
    fic[30] = static_cast<std::uint8_t>(crc >> 8);
    fic[31] = static_cast<std::uint8_t>(crc & 0xFFU);
    return true;
}

// The table of the logical frame for the streams of a frame; nothing when a type and protection level or a size is not one
// of the standard or the sub-channels overlap.
inline std::optional<std::vector<dabarea::SubEntry>> table_of(const std::vector<dab::Stream>& streams) {
    std::vector<dabarea::SubEntry> table;
    for (const dab::Stream& s : streams) {
        if (s.data.empty() || s.data.size() % 24 != 0) {
            return std::nullopt;
        }
        const unsigned bitrate = static_cast<unsigned>(s.data.size() / 3);
        dabarea::SubEntry entry;
        entry.id = s.scid;
        entry.start_cu = s.sad;
        entry.length = static_cast<unsigned>(s.data.size());
        if ((s.tpl & 0x20U) != 0) {
            const unsigned option = (s.tpl >> 2) & 0x07U;
            if (option > 1) {
                return std::nullopt;
            }
            entry.protection = 0x80U | (s.tpl & 0x07U);
            entry.size_cu = fic::capacity_units(bitrate, (s.tpl & 0x03U) + 1,
                                                option == 0 ? fic::Protection::EepA : fic::Protection::EepB);
        } else {
            const int index = uep::table_index(bitrate, (s.tpl & 0x07U) + 1);
            if (index < 0) {
                return std::nullopt;
            }
            entry.protection = static_cast<unsigned>(index);
            entry.size_cu = uep::kRows[static_cast<std::size_t>(index)].size;
        }
        if (entry.size_cu == 0) {
            return std::nullopt;
        }
        table.push_back(entry);
    }
    std::sort(table.begin(), table.end(), [](const auto& a, const auto& b) { return a.start_cu < b.start_cu; });
    unsigned end = 0;
    for (const dabarea::SubEntry& s : table) {
        if (s.start_cu < end || s.start_cu + s.size_cu > fic::kCapacityUnits) {
            return std::nullopt;
        }
        end = s.start_cu + s.size_cu;
    }
    return table;
}

class Engine {
public:
    explicit Engine(const Config& config = Config()) : config_(config), receiver_(receiver_config(config)) {}

    // The emergency file: whole ETI(NI) frames of 6144 bytes, a multiple of five. It is used only while its ensemble is
    // the one that was authorised. An empty string on success.
    std::string set_reserve(const Bytes& eti) {
        if (eti.empty() || eti.size() % (dab::kEtiBytes * static_cast<std::size_t>(kDriftStep)) != 0) {
            return "the file must hold a multiple of five ETI frames";
        }
        std::vector<Source> frames;
        for (std::size_t at = 0; at < eti.size(); at += dab::kEtiBytes) {
            dab::LogicalFrame frame;
            const Bytes one(eti.begin() + static_cast<std::ptrdiff_t>(at),
                            eti.begin() + static_cast<std::ptrdiff_t>(at + dab::kEtiBytes));
            Source source;
            if (!dab::read_eti_ni(one, frame) || frame.mode_id != dab::mid_of(config_.transmission_mode) ||
                !make_source(std::move(frame), source)) {
                return "frame " + std::to_string(at / dab::kEtiBytes) + " of the file is not usable";
            }
            const auto first = std::find_if(frames.begin(), frames.end(), [](const Source& f) { return f.has_eid; });
            if (!frames.empty() && (source.table != frames.front().table ||
                                    (source.has_eid && first != frames.end() && source.eid != first->eid))) {
                return "the ensemble changes inside the file";
            }
            frames.push_back(std::move(source));
        }
        const auto named = std::find_if(frames.begin(), frames.end(), [](const Source& f) { return f.has_eid; });
        if (named == frames.end()) {
            return "no frame of the file names its ensemble";
        }
        reserve_eid_ = named->eid;
        reserve_ = std::move(frames);
        return std::string();
    }

    // A datagram (AF packet or PFT fragment) of a path of the input.
    void datagram(std::size_t path, const Bytes& data, std::int64_t now_ms) {
        std::vector<Bytes> packets;
        receiver_.feed(path, data, packets);
        for (const Bytes& one : packets) {
            packet(one, now_ms);
        }
    }

    // One AF packet, already in order or not.
    void packet(const Bytes& data, std::int64_t now_ms) {
        edi::EdiConfig reader;
        reader.allow_unknown_tags = true;
        reader.max_payload_bytes = 65535;
        reader.fic_bytes = static_cast<std::uint32_t>(dabarea::fic_bytes(config_.transmission_mode));
        edi::ReadResult result = edi::read_frame(reader, data);
        if (!result.ok() || !result.frame.has_deti || result.frame.stat != 0xFF) {
            ++stats_.rejected;
            return;
        }
        edi::Frame& in = result.frame;
        const std::optional<std::int64_t> stamp = sfn::stamp_of(in);
        dab::LogicalFrame frame;
        frame.count = in.frame_counter;
        frame.mode_id = in.mode_id;
        frame.mnsc = in.mnsc;
        frame.fic = std::move(in.fic);
        for (edi::SubChannel& s : in.sub_channels) {
            frame.streams.push_back({s.scid, s.sad, s.tpl, std::move(s.data)});
        }
        if (stamp) {
            frame.has_time = true;
            frame.utco = in.timestamp[0];
            frame.seconds = edi::detail_edi::be32(in.timestamp.data() + 1);
            frame.tsta = edi::detail_edi::be32(in.timestamp.data() + 4) & 0xFFFFFFU;
        }
        Source source;
        if (frame.mode_id != dab::mid_of(config_.transmission_mode) || !make_source(std::move(frame), source) ||
            (authorised_ && source.has_eid && source.eid != eid_) || (!authorised_ && !source.has_eid)) {
            ++stats_.rejected;
            return;
        }
        if (authorised_ && config_.reconfiguration && source.changing) {
            announced_ms_ = now_ms;
        }
        if (authorised_ && source.table != table_) {
            if (!announced(now_ms)) {
                ++stats_.rejected;
                return;
            }
            // the newest frame says which organisation is the authorised one from now on
            if (!highest_ || unwrapped(source.frame.count) > *highest_) {
                table_ = source.table;
            }
        }
        if (!authorised_) {  // the first good frame with an identifier says which ensemble this is
            authorised_ = true;
            eid_ = source.eid;
            table_ = source.table;
        }
        source.stamp = stamp;
        keep(std::move(source), now_ms);
    }

    // The frames that are due now: one every 24 ms. `now_ms` is milliseconds since 1970, UTC.
    std::vector<Delivered> tick(std::int64_t now_ms) {
        std::vector<Delivered> out;
        if (config_.sfn) {
            tick_network(now_ms, out);
        } else {
            tick_free(now_ms, out);
        }
        return out;
    }

    State state() const { return state_; }
    const Stats& stats() const { return stats_; }
    const link::Receiver& receiver() const { return receiver_; }
    std::int64_t held() const { return static_cast<std::int64_t>(buffer_.size()); }

    // One line of JSON. Everything here comes from a simulation.
    std::string status() const {
        std::ostringstream out;
        const link::SequenceStats& s = receiver_.stats();
        out << "{\"service\":\"synwave-signal-dab\",\"origin\":\"SIMULATED\",\"state\":\"" << to_string(state_)
            << "\",\"sfn\":" << (config_.sfn ? "true" : "false") << ",\"held\":" << held() << ",\"packets\":" << stats_.packets
            << ",\"rejected\":" << stats_.rejected << ",\"duplicated\":" << stats_.duplicated << ",\"late\":" << stats_.late
            << ",\"delivered\":" << stats_.delivered << ",\"substituted\":" << stats_.substituted
            << ",\"dropped\":" << stats_.dropped << ",\"repeated\":" << stats_.repeated << ",\"restarts\":" << stats_.restarts
            << ",\"to_file\":" << stats_.to_file << ",\"seq_lost\":" << s.lost << ",\"seq_reordered\":" << s.reordered << "}\n";
        return out.str();
    }

private:
    struct Source {
        dab::LogicalFrame frame;
        std::vector<dabarea::SubEntry> table;
        unsigned eid = 0;
        bool has_eid = false;  // the FIC carries FIG 0/0
        std::optional<std::int64_t> stamp;
        bool changing = false;  // its FIC announces a reconfiguration
    };

    // Capacity units that a sub-channel which shrank or left keeps while the time interleaving empties them.
    struct Held {
        dabarea::SubEntry entry;
        unsigned left = 0;  // frames still to give out
    };

    static link::ReceiverConfig receiver_config(const Config& config) {
        link::ReceiverConfig c;
        c.two_paths = config.second_source.port != 0;
        c.window = config.redundancy_window;
        return c;
    }

    static bool make_source(dab::LogicalFrame&& frame, Source& out) {
        const std::optional<FicHead> head = read_fic(frame.fic);
        const auto table = table_of(frame.streams);
        if (!head || !table || frame.streams.empty()) {
            return false;
        }
        // the data in the order of the table
        std::sort(frame.streams.begin(), frame.streams.end(), [](const auto& a, const auto& b) { return a.sad < b.sad; });
        out.frame = std::move(frame);
        out.table = *table;
        out.eid = head->eid;
        out.has_eid = head->has_count;
        out.changing = head->changing;
        return true;
    }

    bool announced(std::int64_t now_ms) const { return announced_ms_ && now_ms - *announced_ms_ < kAnnouncedMs; }

    // The count of a frame, which goes round every 5000 frames, as a number that goes on: near the newest one taken.
    std::int64_t unwrapped(unsigned count) const {
        const std::int64_t modulus = edi::kFrameCountModulus;
        const std::int64_t index = static_cast<std::int64_t>(count);
        if (!highest_) {
            return index + modulus * 1000;
        }
        return *highest_ + ((index - *highest_ % modulus + modulus + modulus / 2) % modulus) - modulus / 2;
    }

    // Gives the frame its place by its count, which goes round every 5000 frames.
    void keep(Source&& source, std::int64_t now_ms) {
        const std::int64_t modulus = edi::kFrameCountModulus;
        std::int64_t index = unwrapped(source.frame.count);
        if (highest_ && (index - *highest_ > kMaxHeld || *highest_ - index > kMaxHeld)) {
            restart();
            index = static_cast<std::int64_t>(source.frame.count) + modulus * 1000;
        }
        if (buffer_.count(index) != 0) {
            ++stats_.duplicated;
            return;
        }
        if (next_ && index < *next_) {
            ++stats_.late;
            // Only late frames for longer than the buffer: the source went back, so start again with it.
            if (++late_run_ <= config_.buffer_frames) {
                return;
            }
            restart();
        }
        late_run_ = 0;
        ++stats_.packets;
        if (!last_arrival_ms_ || now_ms - *last_arrival_ms_ >= static_cast<std::int64_t>(config_.file_after_ms)) {
            good_since_ms_ = now_ms;
        }
        last_arrival_ms_ = now_ms;
        highest_ = highest_ ? std::max(*highest_, index) : index;
        if (config_.sfn) {
            offer(source, index, now_ms);
        }
        buffer_.emplace(index, std::move(source));
        while (static_cast<std::int64_t>(buffer_.size()) > kMaxHeld) {
            buffer_.erase(buffer_.begin());
        }
    }

    void restart() {
        buffer_.clear();
        highest_.reset();
        next_.reset();
        recent_.clear();
        repeat_.clear();
        releaser_.reset();
        late_run_ = 0;
        held_.clear();
        ++stats_.restarts;
    }

    // ------------------------------------------------------------------------------------------- outside a network

    void tick_free(std::int64_t now_ms, std::vector<Delivered>& out) {
        const std::int64_t quiet = last_arrival_ms_ ? now_ms - *last_arrival_ms_ : 0;
        const bool have_file = !reserve_.empty() && authorised_ && reserve_eid_ == eid_ && reserve_.front().table == table_;
        if (state_ == State::Network &&
            quiet >= static_cast<std::int64_t>(have_file ? config_.file_after_ms : config_.off_after_ms)) {
            state_ = have_file ? State::File : State::Off;
            stats_.to_file += have_file ? 1U : 0U;
            file_at_ = 0;
            buffer_.clear();
            next_.reset();
            repeat_.clear();
        }
        if (state_ == State::File) {
            const bool returned = quiet < static_cast<std::int64_t>(config_.file_after_ms) && good_since_ms_ &&
                                  now_ms - *good_since_ms_ >= static_cast<std::int64_t>(config_.return_after_ms);
            // back to the input at the start of a group of four frames, once the buffer holds what is wanted
            if (returned && output_count_ % 4 == 0 && start_network()) {
                state_ = State::Network;
            } else {
                trim_waiting();
                deliver(reserve_[file_at_], false, now_ms, out);
                file_at_ = (file_at_ + 1) % reserve_.size();
                return;
            }
        }
        if (state_ == State::Waiting || state_ == State::Off) {
            if (quiet >= static_cast<std::int64_t>(config_.file_after_ms) || !start_network()) {
                trim_waiting();
                return;
            }
            state_ = State::Network;
        }
        if (!repeat_.empty()) {
            const Source again = std::move(repeat_.front());
            repeat_.pop_front();
            deliver(again, false, now_ms, out);
            return;
        }
        buffer_.erase(buffer_.begin(), buffer_.lower_bound(*next_));
        const std::int64_t level = *highest_ - *next_ + 1;
        const std::int64_t wanted = config_.buffer_frames;
        const bool arriving = quiet < kArrivingMs;
        const bool steady = arriving && !announced(now_ms);  // the counts stay as they are while a change is made
        // Drift is slow: the average level says it, so that a burst of losses or a late datagram is not taken for it.
        if (arriving) {
            average_level_ += (static_cast<double>(level) - average_level_) * kLevelWeight;
        }
        if (steady && average_level_ > static_cast<double>(wanted + kDriftMargin)) {  // the source is faster than we are
            average_level_ -= static_cast<double>(kDriftStep);
            *next_ += kDriftStep;
            stats_.dropped += static_cast<std::size_t>(kDriftStep);
            buffer_.erase(buffer_.begin(), buffer_.lower_bound(*next_));
        } else if (steady && average_level_ < static_cast<double>(wanted - kDriftMargin) &&
                   recent_.size() == static_cast<std::size_t>(kDriftStep) && now_ms - repeated_ms_ >= 1000) {  // or slower
            average_level_ += static_cast<double>(kDriftStep);
            repeat_ = recent_;
            repeated_ms_ = now_ms;
            stats_.repeated += repeat_.size();
            const Source again = std::move(repeat_.front());
            repeat_.pop_front();
            deliver(again, false, now_ms, out);
            return;
        }
        const auto found = buffer_.find(*next_);
        if (found != buffer_.end()) {
            const Source source = std::move(found->second);
            buffer_.erase(found);
            last_good_[static_cast<std::size_t>(*next_ % 4)] = source;
            recent_.push_back(source);
            while (recent_.size() > static_cast<std::size_t>(kDriftStep)) {
                recent_.pop_front();
            }
            deliver(source, false, now_ms, out);
        } else {
            deliver(substitute(*next_), true, now_ms, out);
        }
        ++*next_;
    }

    // While another source plays, or nothing does, only the newest frames are of use.
    void trim_waiting() {
        while (buffer_.size() > static_cast<std::size_t>(config_.buffer_frames) + 4) {
            buffer_.erase(buffer_.begin());
        }
    }

    // True when the buffer holds enough frames from the start of a group of four: that frame is then the next one.
    bool start_network() {
        for (const auto& entry : buffer_) {
            if (entry.second.frame.count % 4 != 0) {
                continue;
            }
            if (*highest_ - entry.first + 1 < static_cast<std::int64_t>(config_.buffer_frames)) {
                return false;
            }
            // skip to the newest group that still leaves the wanted number of frames
            std::int64_t start = entry.first;
            while (*highest_ - (start + 4) + 1 >= static_cast<std::int64_t>(config_.buffer_frames)) {
                start += 4;
            }
            next_ = start;
            average_level_ = static_cast<double>(*highest_ - start + 1);
            recent_.clear();
            repeat_.clear();
            // every place of the group needs something to stand in with, even one not seen yet
            last_good_.fill(entry.second);
            for (const auto& held : buffer_) {
                last_good_[static_cast<std::size_t>(held.first % 4)] = held.second;
            }
            return true;
        }
        return false;
    }

    // The sub-channels of the newest frame given out, the FIC last seen for the same place in the group of four, and data
    // of 0x55.
    Source substitute(std::int64_t index) const {
        Source source = last_good_[static_cast<std::size_t>(index % 4)];
        source.frame.count = static_cast<unsigned>(index % edi::kFrameCountModulus);
        if (newest_) {
            source.frame.streams = newest_->frame.streams;
            source.table = newest_->table;
        }
        for (dab::Stream& s : source.frame.streams) {
            std::fill(s.data.begin(), s.data.end(), kSubstituteByte);
        }
        source.frame.has_time = false;
        return source;
    }

    // A change of the organisation between two frames given out: a new generation, and the sub-channels that lost capacity
    // units keep them for dab::Multiplexer::kAdvanceCifs frames (EN 300 401 clause 6.5).
    void follow(const Source& source) {
        if (newest_ && newest_->table != source.table) {
            ++generation_;
            recent_.clear();  // a repeat never goes back to the old organisation
            repeat_.clear();
            for (const dabarea::SubEntry& was : newest_->table) {
                const auto now = std::find_if(source.table.begin(), source.table.end(),
                                              [&was](const dabarea::SubEntry& s) { return s.id == was.id; });
                if (now == source.table.end() || (now->start_cu == was.start_cu && now->size_cu < was.size_cu)) {
                    dabarea::SubEntry kept = was;
                    kept.length = 0;
                    held_[was.id] = {kept, dab::Multiplexer::kAdvanceCifs};
                }
            }
        }
        newest_ = source;
    }

    // The table for the FPGA: that of the frame, with what is still held. Units the new organisation has taken are not.
    std::vector<dabarea::SubEntry> with_held(std::vector<dabarea::SubEntry> table) {
        for (auto it = held_.begin(); it != held_.end();) {
            const dabarea::SubEntry& kept = it->second.entry;
            const unsigned end = kept.start_cu + kept.size_cu;
            bool free = true;
            dabarea::SubEntry* own = nullptr;
            for (dabarea::SubEntry& s : table) {
                if (s.id == kept.id) {
                    own = &s;
                } else if (s.start_cu < end && kept.start_cu < s.start_cu + s.size_cu) {
                    free = false;
                }
            }
            if (free && own == nullptr) {
                table.push_back(kept);
            } else if (free && own->start_cu == kept.start_cu) {
                own->size_cu = std::max(own->size_cu, kept.size_cu);
            }
            it = --it->second.left == 0 || !free ? held_.erase(it) : std::next(it);
        }
        std::sort(table.begin(), table.end(), [](const auto& a, const auto& b) { return a.start_cu < b.start_cu; });
        return table;
    }

    void deliver(const Source& source, bool substituted, std::int64_t now_ms, std::vector<Delivered>& out) {
        follow(source);
        Delivered d;
        d.edi = source.frame;
        std::uint64_t emit = 0;
        if (config_.sfn) {  // every site must send the same bits: nothing is rewritten
            emit = emit_units_;
        } else {
            d.edi.count = output_count_;
            d.edi.has_time = false;  // outside a network the time stamp is not used
            // FIG 0/0 belongs to the first CIF of four: after a change of source or a drift correction the place of a
            // frame may differ, and it then takes the FIC last seen for its new place.
            const Source& place = last_good_[output_count_ % 4];
            if (source.frame.count % 4 != output_count_ % 4 && !place.table.empty() && place.frame.count % 4 == output_count_ % 4) {
                d.edi.fic = place.frame.fic;
            }
            set_fic_count(d.edi.fic, output_count_, source.frame.count);
            const std::uint64_t now_units = static_cast<std::uint64_t>(now_ms - kUnix2000Ms) * 6144U;
            if (stats_.delivered == 0 || emit_units_ < now_units || emit_units_ > now_units + 6144000U) {
                emit_units_ = now_units + dabarea::kUnitsPerFrame;
            }
            emit = emit_units_;
            emit_units_ += dabarea::kUnitsPerFrame;
        }
        d.edi.frame_phase = d.edi.count % 8;
        d.logical.ensemble = config_.ensemble;
        d.logical.cif_count = d.edi.count;
        d.logical.mode = config_.transmission_mode;
        d.logical.generation = generation_;
        d.logical.flags = substituted ? dabarea::kSubstitute : 0U;
        d.logical.emit_time = emit;
        d.logical.table = with_held(source.table);
        d.logical.fic = d.edi.fic;
        for (const dab::Stream& s : d.edi.streams) {
            d.logical.payload.insert(d.logical.payload.end(), s.data.begin(), s.data.end());
        }
        output_count_ = (d.edi.count + 1) % edi::kFrameCountModulus;
        ++stats_.delivered;
        stats_.substituted += substituted ? 1U : 0U;
        out.push_back(std::move(d));
    }

    // ------------------------------------------------------------------------------------------- in a network

    static std::int64_t ticks_of(std::int64_t now_ms) { return (now_ms - kUnix2000Ms) * (sfn::kTicksPerSecond / 1000); }

    void offer(const Source& source, std::int64_t index, std::int64_t now_ms) {
        if (!config_.simulated_reference) {
            return;
        }
        if (!releaser_) {
            sfn::ReleaseConfig release;
            release.delay_ticks = static_cast<std::int64_t>(config_.sfn_delay_ms) * (sfn::kTicksPerSecond / 1000);
            release.processing_ticks = static_cast<std::int64_t>(config_.sfn_lead_ms) * (sfn::kTicksPerSecond / 1000);
            release.horizon_ticks = release.delay_ticks + 2 * sfn::kTicksPerSecond;
            releaser_.emplace(release);
        }
        const sfn::Arrival arrival = releaser_->offer(source.stamp, static_cast<std::uint64_t>(index), ticks_of(now_ms));
        stats_.late += arrival == sfn::Arrival::Late ? 1U : 0U;
        stats_.rejected += arrival == sfn::Arrival::NoTimestamp || arrival == sfn::Arrival::TooEarly ? 1U : 0U;
    }

    void tick_network(std::int64_t now_ms, std::vector<Delivered>& out) {
        if (!config_.simulated_reference) {
            state_ = State::NoTime;
            trim_waiting();
            return;
        }
        if (!releaser_) {
            if (state_ != State::Off) {
                state_ = State::Waiting;
            }
            return;
        }
        if (last_arrival_ms_ && now_ms - *last_arrival_ms_ >= static_cast<std::int64_t>(config_.off_after_ms) &&
            releaser_->held() == 0) {
            state_ = State::Off;
            restart();
            return;
        }
        for (const sfn::Slot& slot : releaser_->due(ticks_of(now_ms))) {
            emit_units_ = static_cast<std::uint64_t>(slot.emit_ticks) * 3U / 8U;  // 16.384 MHz to 6.144 MHz
            const auto found = slot.missing ? buffer_.end() : buffer_.find(static_cast<std::int64_t>(slot.id));
            if (found != buffer_.end()) {
                const Source source = std::move(found->second);
                last_index_ = found->first;
                buffer_.erase(found);
                if (state_ != State::Network) {
                    last_good_.fill(source);
                }
                last_good_[static_cast<std::size_t>(last_index_ % 4)] = source;
                state_ = State::Network;
                deliver(source, false, now_ms, out);
            } else if (state_ == State::Network) {
                ++last_index_;
                Source missing = substitute(last_index_);
                set_fic_count(missing.frame.fic, missing.frame.count, missing.frame.count);  // nothing moves here
                deliver(missing, true, now_ms, out);
            }
        }
    }

    std::optional<std::int64_t> announced_ms_;  // the last FIG 0/0 that announced a reconfiguration
    std::optional<Source> newest_;              // the last frame given out
    std::map<unsigned, Held> held_;             // by sub-channel
    std::uint32_t generation_ = 1;
    Config config_;
    link::Receiver receiver_;
    Stats stats_;
    State state_ = State::Waiting;
    bool authorised_ = false;
    unsigned eid_ = 0;
    std::vector<dabarea::SubEntry> table_;
    std::map<std::int64_t, Source> buffer_;  // by the place of each frame
    std::array<Source, 4> last_good_;        // for substitutes, by the place in the group of four
    std::deque<Source> recent_;
    std::deque<Source> repeat_;
    std::vector<Source> reserve_;
    unsigned reserve_eid_ = 0;
    std::optional<sfn::Releaser> releaser_;
    std::optional<std::int64_t> highest_;
    std::optional<std::int64_t> next_;
    std::optional<std::int64_t> last_arrival_ms_;
    std::optional<std::int64_t> good_since_ms_;
    std::int64_t last_index_ = 0;
    double average_level_ = 0.0;  // frames held, while the input arrives
    std::int64_t repeated_ms_ = 0;
    std::size_t file_at_ = 0;
    std::uint64_t emit_units_ = 0;
    std::uint32_t late_run_ = 0;
    unsigned output_count_ = 0;
};

}  // namespace synwave::mux::dabengine
