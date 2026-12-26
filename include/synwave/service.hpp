// =============================================================================
// SYNWAVE - include/synwave/service.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "synwave/byte_queue.hpp"
#include "synwave/dab_time.hpp"
#include "synwave/destination.hpp"
#include "synwave/edi_out.hpp"
#include "synwave/multiplex.hpp"
#include "synwave/multiplex_config.hpp"
#include "synwave/ofdm.hpp"
#include "synwave/packet.hpp"
#include "synwave/pft.hpp"
#include "synwave/redundancy.hpp"
#include "synwave/stream.hpp"
#include "synwave/zmq.hpp"

namespace synwave::mux::service {

// The multiplexer as a service: it reads its configuration, takes the data of each sub-channel from a file or from the
// network, makes one logical frame every 24 ms and writes it to files and to the network, and reports its state. The
// caller owns the clock and calls tick() once for each frame (tools/synwave_muxd.cpp does it in real time). Nothing is
// emitted: every network input and output is off unless the configuration turns it on, and no device is driven.

using Bytes = std::vector<std::uint8_t>;

enum class InputKind { Silence, File, Tcp, Udp, Zmq, Packets };
enum class IqFormat { Cf32, Cs16, Cu8 };

struct Endpoint {
    std::string address;
    std::uint32_t port = 0;
};

struct InputSpec {
    InputKind kind = InputKind::Silence;
    std::string path;
    Endpoint endpoint;
    std::optional<Endpoint> second;  // a second UDP path of the same source
};

// Where the data groups of one packet address come from: a UDP port (one data group in each datagram) or a folder whose
// files are one data group each, sent in the order of their names and again from the first.
struct PacketSpec {
    unsigned subchannel = 0;
    unsigned address = 0;
    bool folder = false;
    std::string path;
    Endpoint endpoint;
};

using out::Destination;
using out::kMaxDestinations;

struct ServiceConfig {
    std::string multiplex_file;
    std::vector<Destination> destinations;  // destination.N
    bool zmq_enabled = false;               // the switch of every zmq input
    bool watch_multiplex = false;           // take a changed multiplex file without stopping
    bool reconfiguration = false;           // announce a change of the organisation and make it while running
    std::uint32_t reconfiguration_lead_cifs = fic::kLongestLead;
    std::vector<PacketSpec> packets;        // packet.N.ADDRESS
    std::optional<Endpoint> control_listen;  // remote control; off without it
    std::string control_token;               // asked for before any command; needed off the loopback address
    std::map<unsigned, InputSpec> inputs;  // by sub-channel id; one without an entry is silent
    std::string eti_file;
    std::string edi_file;
    std::string iq_file;
    IqFormat iq_format = IqFormat::Cf32;
    std::uint32_t file_max_mb = 100;  // each output file; then it is renamed to *.1 and started again
    std::optional<Endpoint> edi_listen;
    std::optional<Endpoint> eti_listen;  // live ETI(NI): each client gets the frames of 6144 bytes, one after another
    edi::OutputConfig output;  // UDP and PFT
    std::string status_file;
    std::uint32_t status_interval_ms = 1000;
    std::string control_file;  // announcements that are on
    bool realtime = true;
    std::uint64_t max_frames = 0;  // 0 runs until stopped
    bool time_stamps = true;
    unsigned tai_utc = 37;
    std::string tai_utc_file;       // a leap second bulletin that says tai_utc instead
    bool mnsc_time = false;         // the date and time in MNSC, for readers of ETI
    std::uint32_t reorder_window = 0;  // packets held on a network input of one path for a missing or late one; 0 none
    std::uint32_t tist_offset_ms = 0;  // added to the time of each frame
    bool require_synced_clock = false;
    std::uint32_t time_holdover_s = 0;  // with the above: how long time stamps go on after the clock loses its source
    std::int64_t start_time = 0;  // Unix seconds of the first frame; 0 takes the clock of the system
    std::uint32_t prebuffer_frames = 5;
    std::uint32_t buffer_frames = 100;
    std::uint32_t stale_ms = 500;
    std::uint32_t redundancy_window = 8;  // packets held for a missing one, with two paths
};

namespace detail {

inline bool endpoint(std::string_view text, Endpoint& out) {
    const std::size_t colon = text.rfind(':');
    unsigned long port = 0;
    if (colon == std::string_view::npos || colon == 0 || !synwave::mux::detail::to_unsigned(text.substr(colon + 1), 10, port) ||
        port > 65535) {
        return false;
    }
    out = Endpoint{std::string(text.substr(0, colon)), static_cast<std::uint32_t>(port)};
    sockaddr_in ignored{};
    return udp::detail::endpoint(out.address, out.port, ignored);
}

// An input: also "[IPv6]:port" and, for datagrams, a multicast group to join (see udp::Address).
inline bool input_endpoint(std::string_view text, Endpoint& out, bool datagrams) {
    udp::Address found;
    return udp::split_endpoint(text, out.address, out.port) && udp::resolve(out.address, out.port, found) &&
           (datagrams || !found.multicast);
}

}  // namespace detail

// Reads "key = value" lines ('#' starts a comment line). An empty string on success; otherwise `config` is left unchanged
// and the string names the line and the problem. See docs/examples/muxd.conf.
inline std::string parse_service_config(std::string_view text, ServiceConfig& config) {
    ServiceConfig c;
    std::string output_lines;  // the keys of the EDI output are read by its own parser
    std::map<unsigned, Endpoint> second_paths;
    out::DestinationLines destinations;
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
        unsigned long whole = 0;
        bool ok = true;
        const auto count = [&](std::uint32_t& out, unsigned long lowest, unsigned long highest) {
            ok = synwave::mux::detail::to_unsigned(value, 10, whole) && whole >= lowest && whole <= highest;
            out = static_cast<std::uint32_t>(whole);
        };
        if (key.rfind("udp_", 0) == 0 || key.rfind("udp2_", 0) == 0 || key.rfind("pft_", 0) == 0) {
            output_lines += std::string(line) + "\n";
        } else if (key == "multiplex_file") {
            c.multiplex_file = value;
        } else if (key.rfind("input.", 0) == 0) {
            InputSpec spec;
            ok = synwave::mux::detail::to_unsigned(std::string_view(key).substr(6), 10, whole) && whole <= 63 &&
                 c.inputs.count(static_cast<unsigned>(whole)) == 0;
            if (value.rfind("file:", 0) == 0 && value.size() > 5) {
                spec.kind = InputKind::File;
                spec.path = value.substr(5);
            } else if (value.rfind("tcp:", 0) == 0) {
                spec.kind = InputKind::Tcp;
                ok = ok && detail::input_endpoint(std::string_view(value).substr(4), spec.endpoint, false);
            } else if (value.rfind("udp:", 0) == 0) {
                spec.kind = InputKind::Udp;
                ok = ok && detail::input_endpoint(std::string_view(value).substr(4), spec.endpoint, true);
            } else if (value.rfind("zmq:", 0) == 0) {
                spec.kind = InputKind::Zmq;
                ok = ok && detail::input_endpoint(std::string_view(value).substr(4), spec.endpoint, false);
            } else if (value == "packets") {
                spec.kind = InputKind::Packets;
            } else {
                ok = ok && value == "silence";
            }
            if (ok) {
                c.inputs[static_cast<unsigned>(whole)] = spec;
            }
        } else if (key.rfind("input2.", 0) == 0) {
            Endpoint e;
            ok = synwave::mux::detail::to_unsigned(std::string_view(key).substr(7), 10, whole) && whole <= 63 &&
                 second_paths.count(static_cast<unsigned>(whole)) == 0 && value.rfind("udp:", 0) == 0 &&
                 detail::input_endpoint(std::string_view(value).substr(4), e, true);
            if (ok) {
                second_paths[static_cast<unsigned>(whole)] = e;
            }
        } else if (key == "zmq_enabled") {
            ok = synwave::mux::detail::to_bool(value, c.zmq_enabled);
        } else if (out::DestinationLines::mine(key)) {
            ok = destinations.take(key, value);
        } else if (key == "reorder_window") {
            count(c.reorder_window, 0, 64);
        } else if (key == "mnsc_time") {
            ok = synwave::mux::detail::to_bool(value, c.mnsc_time);
        } else if (key == "tai_utc_file") {
            c.tai_utc_file = value;
        } else if (key.rfind("packet.", 0) == 0) {
            PacketSpec p;
            const std::size_t dot = key.find('.', 7);
            unsigned long address = 0;
            ok = dot != std::string::npos &&
                 synwave::mux::detail::to_unsigned(std::string_view(key).substr(7, dot - 7), 10, whole) && whole <= 63 &&
                 synwave::mux::detail::to_unsigned(std::string_view(key).substr(dot + 1), 10, address) && address >= 1 &&
                 address <= packet::kMaxAddress;
            p.subchannel = static_cast<unsigned>(whole);
            p.address = static_cast<unsigned>(address);
            if (value.rfind("dir:", 0) == 0 && value.size() > 4) {
                p.folder = true;
                p.path = value.substr(4);
            } else {
                ok = ok && value.rfind("udp:", 0) == 0 && detail::input_endpoint(std::string_view(value).substr(4), p.endpoint, true);
            }
            for (const PacketSpec& other : c.packets) {
                ok = ok && (other.subchannel != p.subchannel || other.address != p.address);
            }
            if (ok) {
                c.packets.push_back(p);
            }
        } else if (key == "reconfiguration") {
            ok = synwave::mux::detail::to_bool(value, c.reconfiguration);
        } else if (key == "reconfiguration_lead_cifs") {
            count(c.reconfiguration_lead_cifs, fic::kShortestLead, fic::kLongestLead);
        } else if (key == "control_listen") {
            Endpoint e;
            ok = detail::endpoint(value, e);
            c.control_listen = e;
        } else if (key == "control_token") {
            c.control_token = value;
            ok = value.size() >= 12 && value.size() <= 128 && value.find(' ') == std::string::npos;
        } else if (key == "watch_multiplex") {
            ok = synwave::mux::detail::to_bool(value, c.watch_multiplex);
        } else if (key == "redundancy_window") {
            count(c.redundancy_window, 0, 64);
        } else if (key == "eti_file") {
            c.eti_file = value;
        } else if (key == "edi_file") {
            c.edi_file = value;
        } else if (key == "iq_file") {
            c.iq_file = value;
        } else if (key == "iq_format") {
            ok = value == "cf32" || value == "cs16" || value == "cu8";
            c.iq_format = value == "cs16" ? IqFormat::Cs16 : value == "cu8" ? IqFormat::Cu8 : IqFormat::Cf32;
        } else if (key == "file_max_mb") {
            count(c.file_max_mb, 1, 100000);
        } else if (key == "edi_tcp_listen") {
            Endpoint e;
            ok = detail::endpoint(value, e);
            c.edi_listen = e;
        } else if (key == "eti_tcp_listen") {
            Endpoint e;
            ok = detail::endpoint(value, e);
            c.eti_listen = e;
        } else if (key == "status_file") {
            c.status_file = value;
        } else if (key == "status_interval_ms") {
            count(c.status_interval_ms, 100, 60000);
        } else if (key == "control_file") {
            c.control_file = value;
        } else if (key == "pace") {
            ok = value == "realtime" || value == "fast";
            c.realtime = value != "fast";
        } else if (key == "max_frames") {
            ok = synwave::mux::detail::to_unsigned(value, 10, whole);
            c.max_frames = whole;
        } else if (key == "time_stamps") {
            ok = synwave::mux::detail::to_bool(value, c.time_stamps);
        } else if (key == "tai_utc") {
            std::uint32_t seconds = 0;
            count(seconds, 32, 255);
            c.tai_utc = seconds;
        } else if (key == "tist_offset_ms") {
            count(c.tist_offset_ms, 0, 600000);
        } else if (key == "require_synced_clock") {
            ok = synwave::mux::detail::to_bool(value, c.require_synced_clock);
        } else if (key == "time_holdover_s") {
            count(c.time_holdover_s, 0, 86400);
        } else if (key == "start_time") {
            ok = synwave::mux::detail::to_unsigned(value, 10, whole) && (whole == 0 || whole >= 946684800UL);
            c.start_time = static_cast<std::int64_t>(whole);
        } else if (key == "prebuffer_frames") {
            count(c.prebuffer_frames, 1, 250);
        } else if (key == "buffer_frames") {
            count(c.buffer_frames, 2, 2000);
        } else if (key == "stale_ms") {
            count(c.stale_ms, 24, 60000);
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    for (const auto& entry : second_paths) {
        const auto first = c.inputs.find(entry.first);
        if (first == c.inputs.end() || first->second.kind != InputKind::Udp) {
            return "input2." + std::to_string(entry.first) + " needs a udp input." + std::to_string(entry.first);
        }
        first->second.second = entry.second;
    }
    if (const std::string wrong = destinations.finish(c.destinations); !wrong.empty()) {
        return wrong;
    }
    const std::string problem = edi::parse_output_config(output_lines, c.output);
    if (!problem.empty()) {
        return "EDI output: " + problem;
    }
    for (const PacketSpec& p : c.packets) {
        const auto input = c.inputs.find(p.subchannel);
        if (input == c.inputs.end() || input->second.kind != InputKind::Packets) {
            return "packet." + std::to_string(p.subchannel) + " needs input." + std::to_string(p.subchannel) + " = packets";
        }
    }
    if (c.control_listen && c.control_token.empty() && c.control_listen->address.rfind("127.", 0) != 0) {
        return "control_listen off the loopback address needs control_token";
    }
    if (c.multiplex_file.empty()) {
        return "multiplex_file is missing";
    }
    if (c.prebuffer_frames > c.buffer_frames) {
        return "prebuffer_frames is larger than buffer_frames";
    }
    config = std::move(c);
    return std::string();
}

// The control file, one line for each thing that is on now: "cluster type sub-channel" for an announcement, for example
// "1 traffic 1", and "pty SID code" for the programme type that follows what a service is playing, for example
// "pty 4001 4". False, and `out` and `types` untouched, when a line is not one of them or the announcements are not allowed
// together (ETSI TS 103 176, clause 7.2.5); the types of service and cluster are checked against the ensemble.
inline bool parse_control(std::string_view text, const fic::Ensemble& ensemble, std::vector<fic::Switching>& out,
                          std::map<std::uint32_t, unsigned>& types) {
    std::vector<fic::Switching> found;
    std::map<std::uint32_t, unsigned> dynamic;
    std::istringstream lines{std::string(text)};
    std::string raw;
    while (std::getline(lines, raw)) {
        const std::string_view line = synwave::mux::detail::trim(raw);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        std::istringstream words{std::string(line)};
        std::string first;
        std::string second;
        std::string third;
        std::string rest;
        if (!(words >> first >> second >> third) || (words >> rest)) {
            return false;
        }
        unsigned long one = 0;
        unsigned long two = 0;
        if (first == "pty") {
            if (!synwave::mux::detail::to_unsigned(second, 16, one) || !synwave::mux::detail::to_unsigned(third, 10, two) ||
                two > 31) {
                return false;
            }
            const fic::Service* service = fic::find_service(ensemble, static_cast<std::uint32_t>(one));
            if (service == nullptr || service->programme_type < 0 ||
                !dynamic.emplace(service->sid, static_cast<unsigned>(two)).second) {
                return false;
            }
            continue;
        }
        fic::Switching s;
        if (!synwave::mux::detail::to_unsigned(first, 10, one) || one > fic::kAlarmCluster ||
            !synwave::mux::detail::to_unsigned(third, 10, two) || two > 63 ||
            !dab::parse_announcement_types(second, s.flags) || found.size() >= 8) {
            return false;
        }
        s.cluster = static_cast<unsigned>(one);
        s.subchannel_id = static_cast<unsigned>(two);
        found.push_back(s);
    }
    if (!fic::check_switching(ensemble, found).empty()) {
        return false;
    }
    out = std::move(found);
    types = std::move(dynamic);
    return true;
}

// An output file that never grows past its limit: it is then renamed to *.1 and started again.
class RollingFile {
public:
    bool open(const std::string& path, std::uint64_t limit) {
        path_ = path;
        limit_ = limit;
        written_ = 0;
        stream_.open(path, std::ios::binary | std::ios::trunc);
        return static_cast<bool>(stream_);
    }

    void write(const std::uint8_t* data, std::size_t size) {
        if (path_.empty()) {
            return;
        }
        if (written_ != 0 && written_ + size > limit_) {
            stream_.close();
            std::error_code ignored;
            std::filesystem::rename(path_, path_ + ".1", ignored);
            stream_.clear();
            stream_.open(path_, std::ios::binary | std::ios::trunc);
            written_ = 0;
        }
        if (!stream_) {  // a full disk or a lost directory: count it and try again with the next frame
            ++errors_;
            stream_.clear();
            stream_.close();
            stream_.open(path_, std::ios::binary | std::ios::app);
            return;
        }
        stream_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        stream_.flush();
        if (stream_) {
            written_ += size;
        } else {
            ++errors_;
        }
    }

    std::size_t errors() const { return errors_; }

private:
    std::string path_;
    std::ofstream stream_;
    std::uint64_t limit_ = 0;
    std::uint64_t written_ = 0;
    std::size_t errors_ = 0;
};

// The data of one sub-channel and what is known about its source.
struct Input {
    unsigned id = 0;
    std::size_t frame = 0;  // bytes of one logical frame
    InputSpec spec;
    ByteQueue buffer;
    std::size_t next_frame = 0;  // bytes of a frame after the announced reconfiguration, 0 none or the same
    ByteQueue next_buffer;       // data that already has that size
    bool muted = false;          // by remote control: zeros go out, the source is still read
    std::unique_ptr<packet::Packetiser> packets_of;
    std::vector<std::pair<PacketSpec, std::unique_ptr<net::UdpSource>>> data_sources;
    std::map<unsigned, std::size_t> next_file;  // of a folder, by address
    std::unique_ptr<net::TcpSource> tcp;
    std::unique_ptr<net::UdpSource> udp;
    std::unique_ptr<net::UdpSource> udp_second;
    std::unique_ptr<zmq::Source> zmq;
    bool disabled = false;  // a zmq input with zmq_enabled off: nothing is opened and it sends zeros
    int level_left = -1;  // the audio levels an encoder reports over ZeroMQ, 0 to 32767; -1 none
    int level_right = -1;
    std::string encoder;        // name and version an EDI encoder sends
    bool has_stamp = false;     // its packets carry a time stamp,
    std::int64_t ahead_ms = 0;  // this far ahead of the clock when the last one arrived
    net::AfSplitter splitter;
    std::unique_ptr<link::Receiver> receiver;  // network inputs only
    Bytes file;
    std::size_t at = 0;  // in the file
    bool primed = false;
    std::int64_t last_data_ms = -1;
    std::size_t packets = 0;
    std::size_t rejected = 0;
    std::size_t underruns = 0;
    std::size_t overflows = 0;  // bytes dropped because the source is faster than the multiplex
    std::size_t silent_frames = 0;  // frames in a row made of zeros
    std::size_t connections = 0;
    std::size_t fragments_seen = 0;  // bad PFT fragments already counted
};

class Service {
public:
    // Asked whether the clock of the system is synchronised; the tests give their own answer. Set it before open().
    void set_clock_probe(std::function<std::optional<bool>()> probe) { clock_probe_ = std::move(probe); }

    // `directory` is where relative paths start. An empty string on success; otherwise the problem and nothing runs.
    std::string open(const ServiceConfig& config, const std::string& directory, std::int64_t unix_ms) {
        config_ = config;
        directory_ = directory;
        std::string text;
        if (!read_file(path(config.multiplex_file), text)) {
            return "cannot read " + config.multiplex_file;
        }
        fic::Ensemble ensemble;
        std::string problem = dab::parse_multiplex_config(text, ensemble);
        if (!problem.empty()) {
            return config.multiplex_file + ": " + problem;
        }
        dab::MultiplexConfig mux_config;
        mux_config.max_queued_frames = 2;
        multiplexer_ = dab::Multiplexer(mux_config);
        problem = multiplexer_.configure(ensemble);
        if (!problem.empty()) {
            return problem;
        }
        for (const auto& entry : config.inputs) {
            bool known = config.reconfiguration;  // it may appear with a later configuration
            for (const fic::SubChannel& s : ensemble.sub_channels) {
                known = known || s.id == entry.first;
            }
            if (!known) {
                return "input." + std::to_string(entry.first) + " names a sub-channel that does not exist";
            }
        }
        if (config.require_synced_clock && clock_probe_() != std::optional<bool>(true)) {
            return "the system clock is not synchronised (require_synced_clock)";
        }
        bulletin_ = dab::LeapBulletin();
        if (!config.tai_utc_file.empty() && (!read_bulletin() || bulletin_.at(unix_ms / 1000) == 0)) {
            return "no TAI-UTC difference for now in " + config.tai_utc_file;
        }
        ensemble_ = ensemble;
        inputs_.clear();
        next_inputs_.clear();
        for (const fic::SubChannel& s : ensemble.sub_channels) {
            std::unique_ptr<Input> input;
            problem = open_input(s, input);
            if (!problem.empty()) {
                return problem;
            }
            inputs_.push_back(std::move(input));
        }
        if (config.control_listen) {
            remote_ = std::make_unique<net::TcpSource>();
            if (!remote_->open(config.control_listen->address, config.control_listen->port)) {
                return "cannot listen on TCP port " + std::to_string(config.control_listen->port);
            }
        } else {
            remote_.reset();
        }
        const std::uint64_t limit = static_cast<std::uint64_t>(config.file_max_mb) << 20;
        const std::pair<const std::string*, RollingFile*> files[3] = {
            {&config.eti_file, &eti_}, {&config.edi_file, &edi_}, {&config.iq_file, &iq_}};
        for (const auto& file : files) {
            if (!file.first->empty() && !file.second->open(path(*file.first), limit)) {
                return "cannot write " + *file.first;
            }
        }
        if (config.edi_listen && !fanout_.open(config.edi_listen->address, config.edi_listen->port)) {
            return "cannot listen on TCP port " + std::to_string(config.edi_listen->port);
        }
        if (config.eti_listen && !eti_fanout_.open(config.eti_listen->address, config.eti_listen->port)) {
            return "cannot listen on TCP port " + std::to_string(config.eti_listen->port);
        }
        problem = sender_.open(config.output);
        if (!problem.empty()) {
            return problem;
        }
        edi::OutputConfig second = config.output;
        second.udp_enabled = config.output.udp_enabled && config.output.udp2_port != 0;
        second.udp_address = config.output.udp2_address;
        second.udp_port = config.output.udp2_port;
        problem = sender_second_.open(second);
        if (!problem.empty()) {
            return "second path: " + problem;
        }
        packetizer_ = std::make_unique<edi::Packetizer>(config.output);
        edi::OutputConfig plain;  // files, TCP and the destinations start from AF packets without PFT
        stream_packetizer_ = std::make_unique<edi::Packetizer>(plain);
        outputs_.clear();
        for (const Destination& d : config.destinations) {
            auto output = std::make_unique<out::Output>(d);  // one that is off opens nothing and is listed in the state
            problem = output->open();
            if (!problem.empty()) {
                return "destination." + std::to_string(d.id) + ": " + problem;
            }
            outputs_.push_back(std::move(output));
        }
        multiplex_text_ = text;
        updates_ = 0;
        refused_.clear();
        start_ms_ = config.start_time != 0 ? config.start_time * 1000 : unix_ms;
        start_ms_ -= start_ms_ % dab::kFrameMs;
        frames_ = 0;
        destination_packetizer_ = edi::Packetizer(edi::OutputConfig());
        clock_lost_ms_.reset();
        open_ = true;
        return std::string();
    }

    // Time of the next frame on the clock of the multiplex.
    std::int64_t next_frame_ms() const { return start_ms_ + static_cast<std::int64_t>(frames_) * dab::kFrameMs; }

    // Moves the clock of the multiplex, after the computer slept or its time was changed.
    void resynchronise(std::int64_t unix_ms) {
        start_ms_ = unix_ms - unix_ms % dab::kFrameMs - static_cast<std::int64_t>(frames_) * dab::kFrameMs;
        ++resyncs_;
    }

    // Takes what has arrived from the network. Cheap; may be called more often than tick().
    void poll(std::int64_t unix_ms) {
        for (auto& input : inputs_) {
            receive(*input, unix_ms);
        }
        for (auto& input : next_inputs_) {  // new sub-channels of an announced reconfiguration
            if (input) {
                receive(*input, unix_ms);
            }
        }
        serve_remote(unix_ms);
    }

    // One command of the remote control and its answer, a line of JSON. See docs/RUNNING.md.
    std::string command(const std::string& line, std::int64_t unix_ms) {
        std::vector<std::string> words;
        std::string word;
        bool quoted = false;
        bool any = false;
        for (const char c : line) {
            if (c == '"') {
                quoted = !quoted;
                any = true;
            } else if (!quoted && (c == ' ' || c == '\t' || c == '\r')) {
                if (any) {
                    words.push_back(word);
                }
                word.clear();
                any = false;
            } else {
                word += c;
                any = true;
            }
        }
        if (any) {
            words.push_back(word);
        }
        if (words.empty() || quoted) {
            return answer("a command, with its quotes closed, is expected");
        }
        const std::string& verb = words[0];
        unsigned long one = 0;
        unsigned long two = 0;
        bool on = false;
        if (verb == "help") {
            return "{\"ok\":true,\"commands\":[\"status\",\"show\",\"label ensemble|SID TEXT [SHORT]\",\"pty SID CODE|off\","
                   "\"announce CLUSTER TYPE SUBCHANNEL\",\"announce CLUSTER off\",\"input N on|off\",\"destination N on|off\","
                   "\"reload\",\"reconfigure\",\"settings\",\"set KEY VALUE\",\"packet SUBCHANNEL ADDRESS on|off\"]}\n";
        }
        if (verb == "status") {
            return status(unix_ms);
        }
        if (verb == "show") {
            return show();
        }
        if (verb == "settings") {
            return settings(unix_ms);
        }
        if (verb == "set" && words.size() == 3) {
            return answer(set_value(words[1], words[2], unix_ms));
        }
        if (verb == "packet" && words.size() == 4 && synwave::mux::detail::to_unsigned(words[1], 10, one) &&
            synwave::mux::detail::to_unsigned(words[2], 10, two) && synwave::mux::detail::to_bool(words[3], on)) {
            for (auto& input : inputs_) {
                for (const auto& source : input->data_sources) {
                    if (input->id == one && source.first.address == two) {
                        input->packets_of->pause(source.first.address, !on);
                        return answer("");
                    }
                }
            }
            return answer("there is no packet address " + words[2] + " on sub-channel " + words[1]);
        }
        if (verb == "label" && (words.size() == 3 || words.size() == 4)) {
            fic::Ensemble wanted = ensemble_;
            const std::string short_label = words.size() == 4 ? words[3] : std::string();
            if (words[1] == "ensemble") {
                wanted.label = words[2];
                wanted.short_label = short_label;
            } else {
                bool found = false;
                if (synwave::mux::detail::to_unsigned(words[1], 16, one)) {
                    for (fic::Service& s : wanted.services) {
                        if (s.sid == one) {
                            s.label = words[2];
                            s.short_label = short_label;
                            found = true;
                        }
                    }
                }
                if (!found) {
                    return answer("there is no service " + words[1]);
                }
            }
            const std::string problem = multiplexer_.update(wanted);
            if (problem.empty()) {
                ensemble_ = wanted;
                ++updates_;
            }
            return answer(problem);
        }
        if ((verb == "pty" && words.size() == 3) || (verb == "announce" && (words.size() == 3 || words.size() == 4))) {
            if (!config_.control_file.empty()) {
                return answer("announcements and programme types come from control_file");
            }
            std::map<unsigned, std::string> announced = remote_announcements_;
            std::map<std::uint32_t, unsigned> types = remote_types_;
            if (verb == "pty") {
                if (!synwave::mux::detail::to_unsigned(words[1], 16, one)) {
                    return answer("a service identifier in hexadecimal is expected");
                }
                if (words[2] == "off") {
                    types.erase(static_cast<std::uint32_t>(one));
                } else if (synwave::mux::detail::to_unsigned(words[2], 10, two) && two <= 31) {
                    types[static_cast<std::uint32_t>(one)] = static_cast<unsigned>(two);
                } else {
                    return answer("a programme type is 0 to 31 or off");
                }
            } else {
                if (!synwave::mux::detail::to_unsigned(words[1], 10, one) || one < 1 || one > 255) {
                    return answer("a cluster is 1 to 255");
                }
                if (words.size() == 3 && words[2] == "off") {
                    announced.erase(static_cast<unsigned>(one));
                } else if (words.size() == 4) {
                    announced[static_cast<unsigned>(one)] = words[1] + " " + words[2] + " " + words[3];
                } else {
                    return answer("announce CLUSTER TYPE SUBCHANNEL or announce CLUSTER off");
                }
            }
            std::string text;
            for (const auto& entry : announced) {
                text += entry.second + "\n";
            }
            for (const auto& entry : types) {
                std::ostringstream one_line;
                one_line << "pty " << std::hex << entry.first << std::dec << " " << entry.second << "\n";
                text += one_line.str();
            }
            std::vector<fic::Switching> active;
            std::map<std::uint32_t, unsigned> dynamic;
            if (!parse_control(text, ensemble_, active, dynamic)) {
                return answer("the multiplex does not allow it");
            }
            multiplexer_.set_switching(active);
            multiplexer_.set_programme_types(dynamic);
            remote_announcements_ = std::move(announced);
            remote_types_ = std::move(types);
            return answer("");
        }
        if ((verb == "input" || verb == "destination") && words.size() == 3 &&
            synwave::mux::detail::to_unsigned(words[1], 10, one) && synwave::mux::detail::to_bool(words[2], on)) {
            if (verb == "input") {
                for (auto& input : inputs_) {
                    if (input->id == one) {
                        input->muted = !on;
                        return answer("");
                    }
                }
                return answer("there is no sub-channel " + words[1]);
            }
            for (auto& output : outputs_) {
                if (output->spec().id == one) {
                    return answer(output->set(on));
                }
            }
            return answer("there is no destination " + words[1]);
        }
        if (verb == "reload" || verb == "reconfigure") {
            const std::size_t before = updates_;
            multiplex_text_.clear();
            read_multiplex(verb == "reconfigure" || config_.reconfiguration);
            if (!refused_.empty()) {
                return answer(refused_);
            }
            return "{\"ok\":true,\"updated\":" + std::string(updates_ != before ? "true" : "false") +
                   ",\"reconfiguring\":" + (multiplexer_.reconfiguring() ? "true" : "false") + "}\n";
        }
        return answer("unknown command or wrong arguments; try help");
    }

    // Makes and writes one logical frame. False before a successful open().
    bool tick(std::int64_t unix_ms) {
        if (!open_) {
            return false;
        }
        poll(unix_ms);
        const std::size_t generation = multiplexer_.generation();
        multiplexer_.begin_frame();
        if (multiplexer_.generation() != generation) {
            take_over_inputs();
        }
        for (auto& input : inputs_) {
            // A sub-channel that loses capacity units changes before the rest of an announced reconfiguration.
            if (input->next_frame != 0 && multiplexer_.frame_bytes(input->id) == input->next_frame) {
                switch_frame(*input);
            }
            feed(*input);
        }
        const std::int64_t frame_ms = next_frame_ms() + config_.tist_offset_ms;
        // FIG 0/10 is only sent while the time of the multiplex can be trusted.
        if (std::string_view(time_reference()) != "lost") {
            multiplexer_.set_time(dab::date_time(next_frame_ms()));
        } else {
            multiplexer_.clear_time();
        }
        if (config_.watch_multiplex && frames_ % 42 == 0) {
            read_multiplex(config_.reconfiguration);
        }
        for (auto& output : outputs_) {
            output->maintain(unix_ms);
        }
        if (!config_.tai_utc_file.empty() && frames_ % 150000 == 149999) {  // about once an hour
            read_bulletin();
        }
        if (!config_.control_file.empty() && frames_ % 42 == 0) {
            read_control();
        }
        dab::LogicalFrame frame;
        if (!multiplexer_.next(frame)) {
            return false;
        }
        if (config_.require_synced_clock && frames_ % 42 == 0) {  // about once a second
            if (clock_probe_() == std::optional<bool>(true)) {
                clock_lost_ms_.reset();
            } else if (!clock_lost_ms_) {
                clock_lost_ms_ = next_frame_ms();
            }
        }
        if (config_.time_stamps && std::string_view(time_reference()) != "lost") {
            dab::stamp(frame, frame_ms, tai_utc(frame_ms));
            if (config_.mnsc_time) {
                frame.mnsc = dab::mnsc_time(frame.frame_phase, frame_ms);
            }
        }
        write(frame);
        ++frames_;
        return true;
    }

    // "not_required" without require_synced_clock; otherwise "synchronised", "holdover" or, past time_holdover_s,
    // "lost": the frames then carry no time stamp, so that a network of transmitters does not follow a wrong one.
    const char* time_reference() const {
        if (!config_.require_synced_clock) {
            return "not_required";
        }
        if (!clock_lost_ms_) {
            return "synchronised";
        }
        const std::int64_t held = static_cast<std::int64_t>(config_.time_holdover_s) * 1000;
        return next_frame_ms() - *clock_lost_ms_ < held ? "holdover" : "lost";
    }

    std::uint64_t frames() const { return frames_; }
    const std::vector<std::unique_ptr<Input>>& inputs() const { return inputs_; }
    const net::TcpFanout& fanout() const { return fanout_; }

    // The state as JSON, for the status file.
    std::string status(std::int64_t unix_ms) const {
        std::ostringstream out;
        const auto synced = dab::clock_synchronised();
        std::size_t alarms = std::string_view(time_reference()) == "lost" ? 1U : 0U;
        std::ostringstream list;
        bool first = true;
        for (const auto& in : inputs_) {
            const char* state = "ok";
            if (in->spec.kind == InputKind::Silence) {
                state = in->disabled ? "disabled" : "silence";
            } else if (in->spec.kind != InputKind::File && in->spec.kind != InputKind::Packets &&
                       (in->last_data_ms < 0 || unix_ms - in->last_data_ms > static_cast<std::int64_t>(config_.stale_ms))) {
                state = "stale";
                ++alarms;
            } else if (!in->primed) {
                state = "buffering";
            } else if (in->silent_frames >= 125) {  // three seconds of zeros
                state = "silent";
                ++alarms;
            }
            list << (first ? "" : ",") << "{\"subchannel\":" << in->id << ",\"state\":\"" << state
                 << "\",\"muted\":" << (in->muted ? "true" : "false")
                 << ",\"buffered_frames\":" << in->buffer.size() / in->frame << ",\"packets\":" << in->packets
                 << ",\"rejected\":" << in->rejected << ",\"underruns\":" << in->underruns
                 << ",\"overflow_bytes\":" << in->overflows << ",\"connections\":" << in->connections;
            if (in->udp) {
                list << ",\"pft_recovered_fragments\":" << in->receiver->pft_recovered()
                     << ",\"pft_lost_packets\":" << in->receiver->pft_lost();
            }
            if (in->has_stamp) {
                list << ",\"timestamp_ahead_ms\":" << in->ahead_ms;
            }
            if (!in->encoder.empty()) {
                list << ",\"encoder\":\"" << in->encoder << "\"";
            }
            if (in->packets_of) {
                list << ",\"packet_addresses\":[";
                for (std::size_t i = 0; i < in->data_sources.size(); ++i) {
                    const unsigned address = in->data_sources[i].first.address;
                    list << (i == 0 ? "" : ",") << "{\"address\":" << address
                         << ",\"waiting\":" << in->packets_of->waiting(address) << ",\"sent\":" << in->packets_of->sent(address)
                         << ",\"on\":" << (in->packets_of->paused(address) ? "false" : "true") << "}";
                }
                list << "]";
            }
            if (in->receiver) {
                const link::SequenceStats& s = in->receiver->stats();
                list << ",\"seq_lost\":" << s.lost << ",\"seq_duplicated\":" << s.duplicated
                     << ",\"seq_reordered\":" << s.reordered << ",\"seq_restarts\":" << s.restarts << ",\"paths\":[";
                for (std::size_t p = 0; p < (in->receiver->two_paths() ? 2U : 1U); ++p) {
                    const link::PathStats& path_stats = in->receiver->path(p);
                    list << (p == 0 ? "" : ",") << "{\"datagrams\":" << path_stats.datagrams
                         << ",\"damaged\":" << path_stats.damaged << ",\"packets\":" << path_stats.packets.received
                         << ",\"lost\":" << path_stats.packets.lost << "}";
                }
                list << "]";
            }
            if (in->level_left >= 0) {
                list << ",\"level_left\":" << in->level_left << ",\"level_right\":" << in->level_right;
            }
            list << "}";
            first = false;
        }
        std::ostringstream destinations;
        std::size_t destination_errors = 0;
        for (const auto& output : outputs_) {
            destinations << (destinations.tellp() > 0 ? "," : "") << output->json();
            alarms += output->alarm() ? 1U : 0U;
            destination_errors += output->errors();
        }
        const std::size_t errors = eti_.errors() + edi_.errors() + iq_.errors() + send_errors_ + destination_errors;
        out << "{\"service\":\"synwave-muxd\",\"frames\":" << frames_ << ",\"alarms\":" << alarms
            << ",\"tai_utc\":" << tai_utc(next_frame_ms())
            << ",\"tai_bulletin\":\"" << bulletin_state(unix_ms) << "\",\"clock_synchronised\":" << (synced ? (*synced ? "true" : "false") : "null") << ",\"time_reference\":\"" << time_reference() << "\",\"resyncs\":" << resyncs_
            << ",\"output_errors\":" << errors << ",\"tcp_clients\":" << fanout_.clients()
            << ",\"tcp_clients_dropped\":" << fanout_.dropped() << ",\"eti_tcp_clients\":" << eti_fanout_.clients()
            << ",\"eti_tcp_clients_dropped\":" << eti_fanout_.dropped() << ",\"control_errors\":" << control_errors_
            << ",\"reconfiguring\":" << (multiplexer_.reconfiguring() ? "true" : "false")
            << ",\"reconfigurations\":" << multiplexer_.generation()
            << ",\"multiplex_updates\":" << updates_ << ",\"multiplex_refused\":\"" << refused_
            << "\",\"destinations\":[" << destinations.str() << "],\"inputs\":[" << list.str() << "]}\n";
        return out.str();
    }

    // Writes the status file in one step, so a reader never sees half of it.
    bool write_status(std::int64_t unix_ms) const {
        if (config_.status_file.empty()) {
            return true;
        }
        const std::string target = path(config_.status_file);
        {
            std::ofstream out(target + ".tmp", std::ios::binary | std::ios::trunc);
            out << status(unix_ms);
            if (!out) {
                return false;
            }
        }
        std::error_code error;
        std::filesystem::rename(target + ".tmp", target, error);
        return !error;
    }

private:
    std::string path(const std::string& name) const {
        return (std::filesystem::path(directory_) / std::filesystem::path(name)).string();
    }

    static bool read_file(const std::string& name, std::string& out) {
        std::ifstream in(name, std::ios::binary);
        if (!in) {
            return false;
        }
        std::ostringstream data;
        data << in.rdbuf();
        out = data.str();
        return true;
    }

    // One AF packet of a source: its sub-channel data goes to the buffer.
    void take(Input& input, const Bytes& packet, std::int64_t unix_ms) {
        edi::EdiConfig reader;
        reader.allow_unknown_tags = true;  // other encoders add items of their own
        reader.allow_sti = true;           // an audio encoder sends STI-D (DSTI); the first stream is then the one taken
        reader.max_payload_bytes = 65535;
        reader.fic_bytes = ensemble_.mode == 3 ? 128U : 96U;
        const edi::ReadResult result = edi::read_frame(reader, packet);
        if (result.ok()) {
            if (result.frame.has_levels) {
                input.level_left = result.frame.level_left;
                input.level_right = result.frame.level_right;
            }
            if (!result.frame.encoder.empty()) {
                input.encoder = result.frame.encoder;
            }
            if (result.frame.has_timestamp) {  // UTCO, seconds since 2000 and TSTA in units of 1/16384 ms
                const Bytes& t = result.frame.timestamp;
                const std::int64_t seconds = edi::detail_edi::be32(t.data() + 1);
                const std::int64_t tsta = (static_cast<std::int64_t>(t[5]) << 16) | edi::detail_edi::be16(t.data() + 6);
                if (seconds != 0) {
                    input.has_stamp = true;
                    input.ahead_ms = (seconds + dab::kUnix2000 - t[0]) * 1000 + tsta / 16384 - unix_ms;
                }
            }
        }
        const edi::SubChannel* found = nullptr;
        if (result.ok()) {
            for (const edi::SubChannel& s : result.frame.sub_channels) {
                if (s.scid == input.id || found == nullptr) {
                    found = &s;
                }
            }
        }
        if (found == nullptr ||
            (found->data.size() != input.frame && (input.next_frame == 0 || found->data.size() != input.next_frame))) {
            ++input.rejected;
            return;
        }
        accept(input, found->data, unix_ms);
    }

    // Data of a source into the buffer of its sub-channel.
    void accept(Input& input, const Bytes& data, std::int64_t unix_ms) {
        ++input.packets;
        input.last_data_ms = unix_ms;
        const bool ahead = input.next_frame != 0 && data.size() % input.next_frame == 0 && data.size() % input.frame != 0;
        ByteQueue& buffer = ahead ? input.next_buffer : input.buffer;
        const std::size_t frame = ahead ? input.next_frame : input.frame;
        buffer.push(data.data(), data.size());
        while (buffer.size() > frame * config_.buffer_frames) {
            buffer.drop(frame);
            input.overflows += frame;
        }
    }

    void receive(Input& input, std::int64_t unix_ms) {
        if (input.udp && input.receiver->ordered() &&
            unix_ms - input.last_data_ms > static_cast<std::int64_t>(config_.stale_ms)) {
            std::vector<Bytes> delivered;  // the stream stopped: what waits for a missing packet is let go
            input.receiver->flush(delivered);
            for (const Bytes& packet : delivered) {
                take(input, packet, unix_ms);
            }
        }
        for (auto& source : input.data_sources) {
            Bytes group;
            for (unsigned i = 0; source.second && i < 64 && source.second->receive(group); ++i) {
                if (input.packets_of->push(source.first.address, group)) {
                    ++input.packets;
                    input.last_data_ms = unix_ms;
                } else {
                    ++input.rejected;
                }
            }
        }
        if (input.tcp) {
            Bytes data;
            input.tcp->poll(data);
            if (input.tcp->connections() != input.connections) {
                input.connections = input.tcp->connections();
                input.splitter.reset();
            }
            std::vector<Bytes> packets;
            input.splitter.push(data, packets);
            std::vector<Bytes> delivered;
            for (const Bytes& packet : packets) {
                input.receiver->feed(0, packet, delivered);
            }
            for (const Bytes& packet : delivered) {
                take(input, packet, unix_ms);
            }
        } else if (input.udp) {
            receive_udp(input, unix_ms);
        } else if (input.zmq) {
            std::vector<Bytes> messages;
            input.zmq->poll(messages);
            input.connections = input.zmq->connections();
            for (const Bytes& message : messages) {
                zmq::EncoderMessage audio;
                if (!zmq::parse_encoder_message(message, audio) ||
                    (audio.data.size() % input.frame != 0 &&
                     (input.next_frame == 0 || audio.data.size() % input.next_frame != 0))) {
                    ++input.rejected;  // damaged, or coded at another bit rate than the sub-channel
                    continue;
                }
                input.level_left = audio.level_left;
                input.level_right = audio.level_right;
                accept(input, audio.data, unix_ms);
            }
        }
    }

    // One or two UDP paths, taken in turns so that neither runs far ahead of the other.
    void receive_udp(Input& input, std::int64_t unix_ms) {
        Bytes datagram;
        std::vector<Bytes> delivered;
        bool more = true;
        for (unsigned i = 0; i < 256 && more; ++i) {
            more = false;
            if (input.udp->receive(datagram)) {
                input.receiver->feed(0, datagram, delivered);
                more = true;
            }
            if (input.udp_second && input.udp_second->receive(datagram)) {
                input.receiver->feed(1, datagram, delivered);
                more = true;
            }
        }
        for (const Bytes& packet : delivered) {
            take(input, packet, unix_ms);
        }
        // With one path, a bad fragment or a packet that could not be rebuilt counts as rejected.
        if (!input.receiver->two_paths()) {
            input.rejected += input.receiver->path(0).bad_fragments - input.fragments_seen;
            input.fragments_seen = input.receiver->path(0).bad_fragments;
        }
    }

    // Hands the multiplexer one frame of this input, when it has one.
    void feed(Input& input) {
        Bytes data;
        if (input.spec.kind == InputKind::File) {
            data.reserve(input.frame);
            while (data.size() < input.frame) {
                const std::size_t take_bytes = std::min(input.frame - data.size(), input.file.size() - input.at);
                const auto from = input.file.begin() + static_cast<std::ptrdiff_t>(input.at);
                data.insert(data.end(), from, from + static_cast<std::ptrdiff_t>(take_bytes));
                input.at = (input.at + take_bytes) % input.file.size();
            }
            input.primed = true;
        } else if (input.spec.kind == InputKind::Packets) {
            refill(input);
            data = input.packets_of->frame(input.frame);
            input.primed = true;
        } else if (input.spec.kind != InputKind::Silence) {
            // A few frames are kept back first, to take up the jitter of the network.
            input.primed = input.primed ? input.buffer.size() >= input.frame
                                        : input.buffer.size() >= input.frame * config_.prebuffer_frames;
            if (input.primed) {
                input.buffer.take(input.frame, data);
            } else if (input.packets != 0) {
                ++input.underruns;
            }
        }
        bool zero = true;
        for (const std::uint8_t byte : data) {
            zero = zero && byte == 0;
        }
        input.silent_frames = zero ? input.silent_frames + 1 : 0;
        if (!data.empty() && !input.muted) {
            multiplexer_.push(input.id, data);
        }
    }

    // A folder of data groups starts again when everything of it has gone out.
    void refill(Input& input) {
        for (auto& source : input.data_sources) {
            const PacketSpec& spec = source.first;
            if (!spec.folder || input.packets_of->waiting(spec.address) != 0) {
                continue;
            }
            std::size_t& at = input.next_file[spec.address];
            std::vector<std::string> names;
            std::error_code error;
            for (const auto& entry : std::filesystem::directory_iterator(path(spec.path), error)) {
                if (entry.is_regular_file(error) && names.size() < 1000) {
                    names.push_back(entry.path().string());
                }
            }
            std::sort(names.begin(), names.end());
            std::string group;
            if (!names.empty() && read_file(names[at++ % names.size()], group) &&
                input.packets_of->push(spec.address, Bytes(group.begin(), group.end()))) {
                ++input.packets;
            }
        }
    }

    // The input of one sub-channel with its sockets. An empty string on success.
    std::string open_input(const fic::SubChannel& s, std::unique_ptr<Input>& out) {
        auto input = std::make_unique<Input>();
        input->id = s.id;
        input->frame = static_cast<std::size_t>(s.bitrate_kbps) * 3U;
        const auto spec = config_.inputs.find(s.id);
        if (spec != config_.inputs.end()) {
            input->spec = spec->second;
        }
        if (input->spec.kind == InputKind::Zmq && !config_.zmq_enabled) {
            input->disabled = true;
            input->spec.kind = InputKind::Silence;
        }
        const InputSpec& in = input->spec;
        if (in.kind == InputKind::File) {
            std::string data;
            if (!read_file(path(in.path), data) || data.size() < input->frame) {
                return "cannot read a whole frame from " + in.path;
            }
            input->file.assign(data.begin(), data.end());
        } else if (in.kind == InputKind::Tcp) {
            input->tcp = std::make_unique<net::TcpSource>();
            if (!input->tcp->open(in.endpoint.address, in.endpoint.port)) {
                return "cannot listen on TCP port " + std::to_string(in.endpoint.port);
            }
        } else if (in.kind == InputKind::Udp) {
            input->udp = std::make_unique<net::UdpSource>();
            if (!input->udp->open(in.endpoint.address, in.endpoint.port)) {
                return "cannot listen on UDP port " + std::to_string(in.endpoint.port);
            }
            if (in.second) {
                input->udp_second = std::make_unique<net::UdpSource>();
                if (!input->udp_second->open(in.second->address, in.second->port)) {
                    return "cannot listen on UDP port " + std::to_string(in.second->port);
                }
            }
        } else if (in.kind == InputKind::Zmq) {
            input->zmq = std::make_unique<zmq::Source>();
            if (!input->zmq->open(in.endpoint.address, in.endpoint.port)) {
                return "cannot listen on TCP port " + std::to_string(in.endpoint.port);
            }
        } else if (in.kind == InputKind::Packets) {
            input->packets_of = std::make_unique<packet::Packetiser>(s.fec_scheme == 1);
            for (const PacketSpec& p : config_.packets) {
                if (p.subchannel != s.id) {
                    continue;
                }
                std::unique_ptr<net::UdpSource> socket;
                if (!p.folder) {
                    socket = std::make_unique<net::UdpSource>();
                    if (!socket->open(p.endpoint.address, p.endpoint.port)) {
                        return "cannot listen on UDP port " + std::to_string(p.endpoint.port);
                    }
                }
                input->data_sources.emplace_back(p, std::move(socket));
            }
        }
        if (input->tcp || input->udp) {
            link::ReceiverConfig receiving;
            receiving.two_paths = input->udp_second != nullptr;
            receiving.ordered = input->udp && config_.reorder_window != 0;
            receiving.window = receiving.two_paths ? std::max(config_.redundancy_window, config_.reorder_window)
                                                   : config_.reorder_window;
            input->receiver = std::make_unique<link::Receiver>(receiving);
        }
        out = std::move(input);
        return std::string();
    }

    // Announces a new organisation and opens what its new sub-channels need, so that their sources can connect before.
    std::string announce(const fic::Ensemble& wanted) {
        std::vector<std::unique_ptr<Input>> added;
        for (const fic::SubChannel& s : wanted.sub_channels) {
            const bool kept = std::any_of(inputs_.begin(), inputs_.end(), [&s](const auto& in) { return in->id == s.id; });
            added.emplace_back();
            if (!kept) {
                const std::string problem = open_input(s, added.back());
                if (!problem.empty()) {
                    return problem;
                }
            }
        }
        const std::string problem = multiplexer_.reconfigure(wanted, config_.reconfiguration_lead_cifs);
        if (!problem.empty()) {
            return problem;
        }
        for (auto& input : inputs_) {
            for (const fic::SubChannel& s : wanted.sub_channels) {
                const std::size_t frame = static_cast<std::size_t>(s.bitrate_kbps) * 3U;
                if (s.id == input->id && frame != input->frame) {
                    input->next_frame = frame;
                }
            }
        }
        next_inputs_ = std::move(added);
        next_ensemble_ = wanted;
        return std::string();
    }

    // The sub-channel takes the size of the organisation to come, with what its source already sent in that size.
    static void switch_frame(Input& input) {
        input.frame = input.next_frame;
        input.buffer = std::move(input.next_buffer);
        input.next_buffer.clear();
        input.next_frame = 0;
    }

    // The announced organisation is now on air: the inputs that stay keep their sockets, those that go are closed.
    void take_over_inputs() {
        std::vector<std::unique_ptr<Input>> now;
        for (std::size_t i = 0; i < next_ensemble_.sub_channels.size(); ++i) {
            const fic::SubChannel& s = next_ensemble_.sub_channels[i];
            if (next_inputs_[i]) {
                now.push_back(std::move(next_inputs_[i]));
                continue;
            }
            for (auto& input : inputs_) {
                if (input && input->id == s.id) {
                    if (input->next_frame != 0) {
                        switch_frame(*input);
                    }
                    if (input->packets_of && input->packets_of->fec() != (s.fec_scheme == 1)) {
                        input->packets_of = std::make_unique<packet::Packetiser>(s.fec_scheme == 1);
                    }
                    now.push_back(std::move(input));
                    break;
                }
            }
        }
        inputs_ = std::move(now);
        next_inputs_.clear();
        ensemble_ = next_ensemble_;
        remote_announcements_.clear();
        remote_types_.clear();
    }

    static std::string json_text(const std::string& text) {  // for the state and the answers
        std::string out;
        for (const char c : text) {
            out += c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
        }
        return out;
    }

    static std::string answer(const std::string& problem) {
        return problem.empty() ? std::string("{\"ok\":true}\n") : "{\"ok\":false,\"error\":\"" + json_text(problem) + "\"}\n";
    }

    std::string show() const {
        std::ostringstream out;
        out << "{\"ok\":true,\"ensemble\":{\"id\":" << ensemble_.eid << ",\"label\":\"" << json_text(ensemble_.label)
            << "\",\"mode\":" << ensemble_.mode << "},\"subchannels\":[";
        for (std::size_t i = 0; i < ensemble_.sub_channels.size(); ++i) {
            const fic::SubChannel& s = ensemble_.sub_channels[i];
            out << (i == 0 ? "" : ",") << "{\"id\":" << s.id << ",\"bitrate_kbps\":" << s.bitrate_kbps
                << ",\"level\":" << s.level << "}";
        }
        out << "],\"services\":[";
        for (std::size_t i = 0; i < ensemble_.services.size(); ++i) {
            const fic::Service& s = ensemble_.services[i];
            out << (i == 0 ? "" : ",") << "{\"sid\":" << s.sid << ",\"label\":\"" << json_text(s.label) << "\",\"components\":[";
            for (std::size_t c = 0; c < s.components.size(); ++c) {
                const fic::Component& part = s.components[c];
                out << (c == 0 ? "" : ",") << "{\"subchannel\":" << part.subchannel_id << ",\"packet\":"
                    << (part.packet ? "true" : "false");
                if (part.packet) {
                    out << ",\"address\":" << part.packet_address;
                }
                out << "}";
            }
            out << "]}";
        }
        out << "],\"destinations\":[";
        for (std::size_t i = 0; i < outputs_.size(); ++i) {
            out << (i == 0 ? "" : ",") << outputs_[i]->json();
        }
        out << "]}\n";
        return out.str();
    }

    // One line from the client of the remote control at a time; with a token, nothing is done before "auth TOKEN".
    void serve_remote(std::int64_t unix_ms) {
        if (!remote_) {
            return;
        }
        Bytes data;
        remote_->poll(data, 4096);
        if (remote_->connections() != remote_connections_) {
            remote_connections_ = remote_->connections();
            remote_line_.clear();
            remote_trusted_ = config_.control_token.empty();
        }
        for (const std::uint8_t byte : data) {
            if (byte != '\n') {
                remote_line_ += static_cast<char>(byte);
                if (remote_line_.size() > 512) {
                    remote_->disconnect();
                    remote_line_.clear();
                    return;
                }
                continue;
            }
            if (!remote_line_.empty() && remote_line_.back() == '\r') {
                remote_line_.pop_back();
            }
            std::string reply;
            if (remote_trusted_) {
                reply = command(remote_line_, unix_ms);
            } else {
                const std::string wanted = "auth " + config_.control_token;
                unsigned difference = remote_line_.size() == wanted.size() ? 0U : 1U;
                for (std::size_t i = 0; i < remote_line_.size() && i < wanted.size(); ++i) {
                    difference |= static_cast<unsigned>(remote_line_[i] ^ wanted[i]);
                }
                remote_trusted_ = difference == 0;
                reply = answer(remote_trusted_ ? "" : "not authorised");
            }
            remote_->reply(Bytes(reply.begin(), reply.end()));
            remote_line_.clear();
            if (!remote_trusted_) {
                remote_->disconnect();
                return;
            }
        }
    }

    // A changed multiplex file while running: labels and service information are taken at once, without stopping. A change
    // of the organisation is announced and made later when `may_reconfigure`; otherwise it is refused and needs a restart.
    void read_multiplex(bool may_reconfigure) {
        if (multiplexer_.reconfiguring()) {
            return;  // the file is read again when the change has been made
        }
        std::string text;
        if (!read_file(path(config_.multiplex_file), text) || text == multiplex_text_) {
            return;
        }
        multiplex_text_ = text;
        fic::Ensemble wanted;
        std::string problem = dab::parse_multiplex_config(text, wanted);
        if (problem.empty()) {
            if (may_reconfigure && !fic::same_organisation(ensemble_, wanted)) {
                problem = announce(wanted);
            } else {
                problem = multiplexer_.update(wanted);
                if (problem.empty()) {
                    ensemble_ = wanted;
                }
            }
        }
        if (problem.empty()) {
            ++updates_;
        }
        refused_ = json_text(problem);  // it goes into the JSON of the state
    }

    void read_control() {
        std::string text;
        std::vector<fic::Switching> active;
        std::map<std::uint32_t, unsigned> types;
        if (read_file(path(config_.control_file), text) && !parse_control(text, ensemble_, active, types)) {
            ++control_errors_;  // a damaged file keeps what was on
            return;
        }
        multiplexer_.set_switching(active);  // no file: nothing is on
        multiplexer_.set_programme_types(types);
    }

    void write(const dab::LogicalFrame& frame) {
        if (!config_.eti_file.empty() || config_.eti_listen) {
            const Bytes eti = dab::write_eti_ni(frame);
            eti_.write(eti.data(), eti.size());  // does nothing without eti_file
            eti_fanout_.send(eti);
        }
        if (!config_.edi_file.empty() || config_.edi_listen) {
            for (const Bytes& packet : stream_packetizer_->packetize(frame)) {
                edi_.write(packet.data(), packet.size());
                fanout_.send(packet);
            }
        }
        if (sender_.is_open()) {
            for (const Bytes& datagram : packetizer_->packetize(frame)) {
                if (!sender_.send(datagram)) {
                    ++send_errors_;
                }
                if (sender_second_.is_open() && !sender_second_.send(datagram)) {
                    ++send_errors_;
                }
            }
        }
        if (!outputs_.empty()) {
            for (const Bytes& packet : destination_packetizer_.packetize(frame)) {
                for (auto& output : outputs_) {
                    output->send(packet);
                }
            }
        }
        if (!config_.iq_file.empty()) {
            std::vector<dab::Sample> samples;
            if (modulator_.push(frame, samples) == dab::ModulatorResult::Complete) {
                write_iq(samples);
            }
        }
    }

    // Little-endian hosts. The mean power of a symbol is 1; the integer formats leave room for the peaks.
    void write_iq(const std::vector<dab::Sample>& samples) {
        Bytes out;
        for (const dab::Sample& s : samples) {
            for (const float v : {s.real(), s.imag()}) {
                if (config_.iq_format == IqFormat::Cf32) {
                    const auto* raw = reinterpret_cast<const std::uint8_t*>(&v);
                    out.insert(out.end(), raw, raw + sizeof(v));
                } else if (config_.iq_format == IqFormat::Cs16) {
                    const auto n = static_cast<std::int16_t>(std::clamp(v * 6000.0F, -32767.0F, 32767.0F));
                    out.push_back(static_cast<std::uint8_t>(n & 0xFF));
                    out.push_back(static_cast<std::uint8_t>((n >> 8) & 0xFF));
                } else {
                    out.push_back(static_cast<std::uint8_t>(std::clamp(v * 32.0F + 127.5F, 0.0F, 255.0F)));
                }
            }
        }
        iq_.write(out.data(), out.size());
    }

    unsigned tai_utc(std::int64_t unix_ms) const {
        const unsigned listed = config_.tai_utc_file.empty() ? 0U : bulletin_.at(unix_ms / 1000);
        return listed >= 32 ? listed : config_.tai_utc;
    }

    // A file that cannot be read or holds nothing keeps what was read before.
    bool read_bulletin() {
        std::string text;
        return read_file(path(config_.tai_utc_file), text) && dab::parse_leap_bulletin(text, bulletin_);
    }

    const char* bulletin_state(std::int64_t unix_ms) const {
        if (config_.tai_utc_file.empty()) {
            return "none";
        }
        return bulletin_.expires != 0 && unix_ms / 1000 >= bulletin_.expires ? "expired" : "current";
    }

    // The switches and figures that "set" changes.
    std::string settings(std::int64_t unix_ms) const {
        const auto word = [](bool on) { return on ? "true" : "false"; };
        std::ostringstream out;
        out << "{\"ok\":true,\"time_stamps\":" << word(config_.time_stamps) << ",\"mnsc_time\":" << word(config_.mnsc_time)
            << ",\"tist_offset_ms\":" << config_.tist_offset_ms << ",\"tai_utc\":" << tai_utc(unix_ms)
            << ",\"tai_bulletin\":\"" << bulletin_state(unix_ms) << "\",\"watch_multiplex\":" << word(config_.watch_multiplex)
            << ",\"reconfiguration\":" << word(config_.reconfiguration)
            << ",\"reconfiguration_lead_cifs\":" << config_.reconfiguration_lead_cifs
            << ",\"zmq_enabled\":" << word(config_.zmq_enabled) << ",\"reorder_window\":" << config_.reorder_window << "}\n";
        return out.str();
    }

    // An empty string when the setting was changed. It lasts until the service starts again.
    std::string set_value(const std::string& key, const std::string& value, std::int64_t unix_ms) {
        unsigned long number = 0;
        bool on = false;
        const auto in_range = [&value, &number](unsigned long lowest, unsigned long highest) {
            return synwave::mux::detail::to_unsigned(value, 10, number) && number >= lowest && number <= highest;
        };
        bool* flag = key == "time_stamps"       ? &config_.time_stamps
                     : key == "mnsc_time"       ? &config_.mnsc_time
                     : key == "watch_multiplex" ? &config_.watch_multiplex
                     : key == "reconfiguration" ? &config_.reconfiguration
                                                : nullptr;
        if (flag != nullptr) {
            if (!synwave::mux::detail::to_bool(value, on)) {
                return "on or off is expected";
            }
            *flag = on;
        } else if (key == "tist_offset_ms" && in_range(0, 600000)) {
            config_.tist_offset_ms = static_cast<std::uint32_t>(number);
        } else if (key == "tai_utc" && in_range(32, 255)) {
            if (!config_.tai_utc_file.empty() && bulletin_.at(unix_ms / 1000) != 0) {
                return "tai_utc comes from tai_utc_file";
            }
            config_.tai_utc = static_cast<unsigned>(number);
        } else if (key == "reconfiguration_lead_cifs" && in_range(fic::kShortestLead, fic::kLongestLead)) {
            config_.reconfiguration_lead_cifs = static_cast<std::uint32_t>(number);
        } else {
            return "unknown setting or value out of range";
        }
        return std::string();
    }

    ServiceConfig config_;
    std::string directory_;
    dab::Multiplexer multiplexer_;
    fic::Ensemble ensemble_;  // of the multiplex, to check what the control file asks for
    dab::Modulator modulator_;
    std::vector<std::unique_ptr<Input>> inputs_;
    std::vector<std::unique_ptr<Input>> next_inputs_;  // by sub-channel of next_ensemble_, empty for those that stay
    fic::Ensemble next_ensemble_;
    std::unique_ptr<net::TcpSource> remote_;
    std::string remote_line_;
    std::size_t remote_connections_ = 0;
    bool remote_trusted_ = false;
    std::map<unsigned, std::string> remote_announcements_;  // by cluster
    std::map<std::uint32_t, unsigned> remote_types_;
    RollingFile eti_;
    RollingFile edi_;
    RollingFile iq_;
    net::TcpFanout fanout_;
    net::TcpFanout eti_fanout_;
    udp::Sender sender_;
    udp::Sender sender_second_;
    std::unique_ptr<edi::Packetizer> packetizer_;
    std::unique_ptr<edi::Packetizer> stream_packetizer_;
    std::vector<std::unique_ptr<out::Output>> outputs_;
    edi::Packetizer destination_packetizer_{edi::OutputConfig()};  // the AF packets of every destination
    dab::LeapBulletin bulletin_;
    std::string multiplex_text_;  // the last one read
    std::string refused_;         // why the last changed multiplex file was not taken
    std::size_t updates_ = 0;
    std::function<std::optional<bool>()> clock_probe_ = dab::clock_synchronised;
    std::optional<std::int64_t> clock_lost_ms_;
    std::int64_t start_ms_ = 0;
    std::uint64_t frames_ = 0;
    std::size_t resyncs_ = 0;
    std::size_t send_errors_ = 0;
    std::size_t control_errors_ = 0;
    bool open_ = false;
};

}  // namespace synwave::mux::service
