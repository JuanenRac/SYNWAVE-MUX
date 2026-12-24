// =============================================================================
// SYNWAVE - include/synwave/fic.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "synwave/edi.hpp"
#include "synwave/uep.hpp"

namespace synwave::mux::fic {

// The Fast Information Channel of a DAB ensemble in transmission mode I, after ETSI EN 300 401: FIBs of 30 data bytes and a
// CRC (clause 5.2.1), FIG 0/0 ensemble information, FIG 0/1 sub-channel organisation, FIG 0/2 service organisation and the
// labels FIG 1/0 and FIG 1/1. When the ensemble asks for them it also carries FIG 0/5 (language), 0/7 (configuration),
// 0/8 (component identifier), 0/9 (country and local time offset), 0/10 (date and time), 0/13 (user applications),
// 0/17 (programme type), 0/18 (announcement support) and 0/19 (announcement switching). Only MSC stream audio (equal error
// protection of sets A and B, and unequal error protection) and 16-bit service identifiers.
// It makes bytes on a host; no multiplex has been transmitted or received with them.

constexpr std::size_t kFibBytes = 32;
constexpr std::size_t kFibDataBytes = 30;
constexpr std::size_t kFibsPerCif = 3;       // mode I
constexpr std::size_t kCifsPerPeriod = 4;    // one mode I transmission frame, 96 ms
constexpr std::size_t kFibsPerPeriod = kFibsPerCif * kCifsPerPeriod;
constexpr std::size_t kLabelPeriods = 10;    // every label is sent at least once in this many periods (about one second)
constexpr unsigned kCifCountModulus = 5000;
constexpr unsigned kCapacityUnits = 864;
constexpr std::size_t kLabelBytes = 16;
constexpr unsigned kAsctyDab = 0;            // DAB audio (ETSI TS 101 756, table 2a)
constexpr unsigned kAsctyDabPlus = 63;       // DAB+ audio

using Bytes = std::vector<std::uint8_t>;
using Fib = std::array<std::uint8_t, kFibBytes>;
using CifFic = std::array<std::uint8_t, kFibsPerCif * kFibBytes>;

// Error protection of a sub-channel (clause 11.3): equal, set A or set B, or unequal.
enum class Protection { EepA, EepB, Uep };

struct SubChannel {
    unsigned id = 0;            // 0 to 63
    unsigned bitrate_kbps = 0;  // multiple of 8; of 32 with set B; one of table 8 with unequal protection
    unsigned level = 3;         // protection level 1 to 4, or 1 to 5 with unequal protection
    Protection protection = Protection::EepA;
};

struct Component {
    unsigned subchannel_id = 0;
    unsigned ascty = kAsctyDabPlus;
};

struct Service {
    std::uint16_t sid = 0;
    std::string label;
    std::string short_label;
    std::vector<Component> components;  // the first one is the primary
    int language = -1;                  // FIG 0/5 code of ETSI TS 101 756 for the primary component; -1 not sent
    int programme_type = -1;            // FIG 0/17 international code 0 to 31; -1 not sent
    unsigned announcement_support = 0;  // FIG 0/18 flags; 0 not sent
    std::vector<unsigned> clusters = {};  // announcement clusters 1 to 254
    bool slideshow = false;             // FIG 0/13: MOT slideshow in the X-PAD of the primary component
};

struct Ensemble {
    std::uint16_t eid = 0;
    std::string label;
    std::string short_label;
    bool alarm = false;
    std::vector<SubChannel> sub_channels;  // placed one after the other from capacity unit 0, in this order
    std::vector<Service> services;
    unsigned ecc = 0;                  // extended country code; 0 sends no FIG 0/9
    int lto_half_hours = 0;            // local time offset from UTC in half hours, -24 to 24
    unsigned international_table = 1;  // of the programme types, FIG 0/9
    bool date_time = false;            // FIG 0/10, when the caller gives the time
    int reconfiguration_count = -1;    // FIG 0/7, 0 to 1023; -1 not sent
};

// The time of a FIG 0/10, in UTC.
struct DateTime {
    unsigned mjd = 0;  // modified Julian date, 17 bits
    unsigned hours = 0;
    unsigned minutes = 0;
    unsigned seconds = 0;
    unsigned milliseconds = 0;
};

// An announcement that is on: cluster, type flags (as in FIG 0/18) and the sub-channel that carries it.
struct Switching {
    unsigned cluster = 0;
    unsigned flags = 0;
    unsigned subchannel_id = 0;
};

constexpr unsigned kUserAppSlideshow = 0x002;

// Capacity units of a sub-channel (tables 8, 9 and 10); 0 when the standard has no such profile.
constexpr unsigned capacity_units(unsigned bitrate_kbps, unsigned level, Protection protection = Protection::EepA) {
    if (protection == Protection::Uep) {
        const int index = uep::table_index(bitrate_kbps, level);
        return index < 0 ? 0 : uep::kRows[static_cast<std::size_t>(index)].size;
    }
    constexpr unsigned factor_a[4] = {12, 8, 6, 4};
    constexpr unsigned factor_b[4] = {27, 21, 18, 15};
    const unsigned step = protection == Protection::EepA ? 8 : 32;
    if (level < 1 || level > 4 || bitrate_kbps % step != 0) {
        return 0;
    }
    return (bitrate_kbps / step) * (protection == Protection::EepA ? factor_a : factor_b)[level - 1];
}

// A label uses the characters that have the same code in ASCII and in the EBU Latin repertoire (ETSI TS 101 756, annex C).
inline bool label_character(char c) {
    const int code = static_cast<unsigned char>(c);
    return code >= 0x20 && code <= 0x7A && c != '$' && c != '\\' && c != '^' && c != '`';
}

// The character flag field: bit 15 stands for the first character. False when the short label is not made of characters of
// the label in order, or is longer than 8.
inline bool character_flags(std::string_view label, std::string_view short_label, unsigned& flags) {
    if (label.size() > kLabelBytes || short_label.size() > 8) {
        return false;
    }
    unsigned out = 0;
    std::size_t at = 0;
    for (const char c : short_label) {
        at = label.find(c, at);
        if (at == std::string_view::npos) {
            return false;
        }
        out |= 0x8000U >> at;
        ++at;
    }
    flags = out;
    return true;
}

namespace detail {

inline std::string check_label(const std::string& what, const std::string& label, const std::string& short_label) {
    if (label.empty() || label.size() > kLabelBytes || !std::all_of(label.begin(), label.end(), label_character)) {
        return what + " label must be 1 to 16 characters of the common ASCII and EBU Latin set";
    }
    unsigned flags = 0;
    if (!character_flags(label, short_label, flags)) {
        return what + " short label must be at most 8 characters of the label, in order";
    }
    return std::string();
}

inline void put16(Bytes& out, unsigned value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

// A FIG: header (type, length of the data field) and data field.
inline Bytes fig(unsigned type, const Bytes& data) {
    Bytes out;
    out.reserve(data.size() + 1);
    out.push_back(static_cast<std::uint8_t>((type << 5) | (data.size() & 0x1FU)));
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

constexpr std::size_t kMaxFigData = kFibDataBytes - 1;

inline Bytes label_fig(unsigned extension, unsigned identifier, const std::string& label, const std::string& short_label) {
    Bytes data = {static_cast<std::uint8_t>(extension)};  // character set 0: EBU Latin
    put16(data, identifier);
    for (std::size_t i = 0; i < kLabelBytes; ++i) {
        data.push_back(static_cast<std::uint8_t>(i < label.size() ? label[i] : 0));
    }
    unsigned flags = 0;
    character_flags(label, short_label, flags);
    put16(data, flags);
    return fig(1, data);
}

}  // namespace detail

// An empty string when the FIC can describe the ensemble, otherwise the first problem found.
inline std::string validate(const Ensemble& e) {
    if (e.eid == 0) {
        return "ensemble id must not be 0";
    }
    std::string problem = detail::check_label("ensemble", e.label, e.short_label);
    if (!problem.empty()) {
        return problem;
    }
    if (e.sub_channels.empty() || e.sub_channels.size() > 64 || e.services.empty()) {
        return "the ensemble needs 1 to 64 sub-channels and at least one service";
    }
    std::set<unsigned> sub_channel_ids;
    unsigned units = 0;
    for (const SubChannel& s : e.sub_channels) {
        if (s.id > 63 || !sub_channel_ids.insert(s.id).second) {
            return "sub-channel ids must be 0 to 63 and unique";
        }
        if (s.protection == Protection::EepA &&
            (s.bitrate_kbps < 8 || s.bitrate_kbps > 1728 || s.bitrate_kbps % 8 != 0 || s.level < 1 || s.level > 4)) {
            return "a sub-channel needs a bit rate that is a multiple of 8 kbit/s and a protection level from 1 to 4";
        }
        if (s.protection == Protection::EepB &&
            (s.bitrate_kbps < 32 || s.bitrate_kbps > 1824 || capacity_units(s.bitrate_kbps, s.level, s.protection) == 0)) {
            return "set B needs a bit rate that is a multiple of 32 kbit/s and a protection level from 1 to 4";
        }
        if (s.protection == Protection::Uep && uep::table_index(s.bitrate_kbps, s.level) < 0) {
            return "unequal error protection has no profile for this bit rate and level";
        }
        units += capacity_units(s.bitrate_kbps, s.level, s.protection);
        if (units > kCapacityUnits) {
            return "the sub-channels need more than 864 capacity units";
        }
    }
    std::set<unsigned> service_ids;
    if (e.ecc > 0xFF || e.lto_half_hours < -24 || e.lto_half_hours > 24 || e.international_table > 0xFF ||
        e.reconfiguration_count > 1023) {
        return "country code, local time offset, table or configuration count out of range";
    }
    for (const Service& service : e.services) {
        if (service.language > 0xFF || service.programme_type > 31 || service.announcement_support > 0xFFFF) {
            return "language, programme type or announcement flags out of range";
        }
        if (service.clusters.size() > 23 || (service.announcement_support != 0) != !service.clusters.empty()) {
            return "announcements need their flags and 1 to 23 clusters";
        }
        for (const unsigned cluster : service.clusters) {
            if (cluster < 1 || cluster > 254) {
                return "announcement clusters are 1 to 254";
            }
        }
        if (service.sid == 0 || !service_ids.insert(service.sid).second) {
            return "service ids must be non-zero and unique";
        }
        problem = detail::check_label("service", service.label, service.short_label);
        if (!problem.empty()) {
            return problem;
        }
        if (service.components.empty() || service.components.size() > 12) {
            return "a service needs 1 to 12 components";
        }
        for (const Component& component : service.components) {
            if (sub_channel_ids.count(component.subchannel_id) == 0) {
                return "a component names a sub-channel that does not exist";
            }
            if (component.ascty > 63) {
                return "audio service component type must be between 0 and 63";
            }
            // Clause 6.2.1: DAB+ uses equal protection; DAB audio uses unequal protection at the bit rates of table 8.
            for (const SubChannel& s : e.sub_channels) {
                if (s.id != component.subchannel_id) {
                    continue;
                }
                if (component.ascty == kAsctyDabPlus && s.protection == Protection::Uep) {
                    return "DAB+ audio needs equal error protection";
                }
                if (component.ascty == kAsctyDab && s.protection != Protection::Uep && uep::has_bitrate(s.bitrate_kbps)) {
                    return "DAB audio at this bit rate needs unequal error protection";
                }
            }
        }
    }
    return std::string();
}

inline Bytes fig_0_0(const Ensemble& e, unsigned cif_count) {
    const unsigned count = cif_count % kCifCountModulus;
    Bytes data = {0x00};
    detail::put16(data, e.eid);
    data.push_back(static_cast<std::uint8_t>((e.alarm ? 0x20U : 0U) | (count / 250U)));  // change flags 00
    data.push_back(static_cast<std::uint8_t>(count % 250U));
    return detail::fig(0, data);
}

// FIG 0/1, the short form for unequal protection and the long form for equal protection, as many FIGs as the sub-channels
// need. The ensemble must have been validated.
inline std::vector<Bytes> fig_0_1(const Ensemble& e) {
    std::vector<Bytes> out;
    Bytes data = {0x01};
    unsigned start = 0;
    for (const SubChannel& s : e.sub_channels) {
        const bool short_form = s.protection == Protection::Uep;
        if (data.size() + (short_form ? 3U : 4U) > detail::kMaxFigData) {
            out.push_back(detail::fig(0, data));
            data = {0x01};
        }
        const unsigned size = capacity_units(s.bitrate_kbps, s.level, s.protection);
        detail::put16(data, (s.id << 10) | start);
        if (short_form) {  // short/long 0, table switch 0, table index of table 8
            data.push_back(static_cast<std::uint8_t>(uep::table_index(s.bitrate_kbps, s.level)));
        } else {
            const unsigned option = s.protection == Protection::EepB ? 1U : 0U;
            detail::put16(data, 0x8000U | (option << 12) | ((s.level - 1U) << 10) | size);
        }
        start += size;
    }
    out.push_back(detail::fig(0, data));
    return out;
}

// FIG 0/2: each service whole in one FIG, several services per FIG when they fit. The ensemble must have been validated.
inline std::vector<Bytes> fig_0_2(const Ensemble& e) {
    std::vector<Bytes> out;
    Bytes data = {0x02};
    for (const Service& service : e.services) {
        const std::size_t need = 3 + 2 * service.components.size();
        if (data.size() + need > detail::kMaxFigData) {
            out.push_back(detail::fig(0, data));
            data = {0x02};
        }
        detail::put16(data, service.sid);
        data.push_back(static_cast<std::uint8_t>(service.components.size()));
        for (std::size_t i = 0; i < service.components.size(); ++i) {
            const Component& c = service.components[i];
            data.push_back(static_cast<std::uint8_t>(c.ascty));  // transport mechanism 00: stream audio
            data.push_back(static_cast<std::uint8_t>((c.subchannel_id << 2) | (i == 0 ? 0x02U : 0U)));
        }
    }
    out.push_back(detail::fig(0, data));
    return out;
}

inline Bytes fig_0_7(const Ensemble& e) {
    const unsigned count = static_cast<unsigned>(e.reconfiguration_count < 0 ? 0 : e.reconfiguration_count);
    return detail::fig(0, {0x07, static_cast<std::uint8_t>((e.services.size() << 2) | (count >> 8)),
                           static_cast<std::uint8_t>(count & 0xFFU)});
}

inline Bytes fig_0_9(const Ensemble& e) {
    const int offset = e.lto_half_hours;
    const unsigned lto = static_cast<unsigned>(offset < 0 ? 0x20 - offset : offset);  // sense bit and half hours
    return detail::fig(0, {0x09, static_cast<std::uint8_t>(lto), static_cast<std::uint8_t>(e.ecc),
                           static_cast<std::uint8_t>(e.international_table)});
}

// FIG 0/10 in its long form (with seconds and milliseconds).
inline Bytes fig_0_10(const DateTime& t) {
    const std::uint32_t word = ((t.mjd & 0x1FFFFU) << 14) | (1U << 11) | (t.hours << 6) | t.minutes;
    Bytes data = {0x0A};
    detail::put16(data, word >> 16);
    detail::put16(data, word & 0xFFFFU);
    detail::put16(data, (t.seconds << 10) | t.milliseconds);
    return detail::fig(0, data);
}

inline Bytes fig_0_19(const Switching& s) {
    Bytes data = {0x13, static_cast<std::uint8_t>(s.cluster)};
    detail::put16(data, s.flags);
    data.push_back(static_cast<std::uint8_t>((s.flags != 0 ? 0x80U : 0U) | (s.subchannel_id & 0x3FU)));
    return detail::fig(0, data);
}

// The service information that does not change: FIG 0/9 and, for each service, 0/5, 0/8, 0/13, 0/17 and 0/18.
inline std::vector<Bytes> service_information(const Ensemble& e) {
    std::vector<Bytes> out;
    if (e.ecc != 0) {
        out.push_back(fig_0_9(e));
    }
    for (const Service& s : e.services) {
        const std::uint8_t high = static_cast<std::uint8_t>(s.sid >> 8);
        const std::uint8_t low = static_cast<std::uint8_t>(s.sid & 0xFF);
        const std::uint8_t primary = static_cast<std::uint8_t>(s.components.front().subchannel_id);
        if (s.language >= 0) {
            out.push_back(detail::fig(0, {0x05, primary, static_cast<std::uint8_t>(s.language)}));
        }
        if (s.slideshow) {
            out.push_back(detail::fig(0, {0x08, high, low, 0x00, primary}));
            // one user application: type, length 2, then X-PAD application type 12 with data groups, MOT (DSCTy 60)
            out.push_back(detail::fig(0, {0x0D, high, low, 0x01, static_cast<std::uint8_t>(kUserAppSlideshow >> 3),
                                          static_cast<std::uint8_t>(((kUserAppSlideshow & 7U) << 5) | 2U), 0x0C, 0x3C}));
        }
        if (s.programme_type >= 0) {
            out.push_back(detail::fig(0, {0x11, high, low, 0x00, static_cast<std::uint8_t>(s.programme_type)}));
        }
        if (s.announcement_support != 0) {
            Bytes data = {0x12, high, low};
            detail::put16(data, s.announcement_support);
            data.push_back(static_cast<std::uint8_t>(s.clusters.size()));
            for (const unsigned cluster : s.clusters) {
                data.push_back(static_cast<std::uint8_t>(cluster));
            }
            out.push_back(detail::fig(0, data));
        }
    }
    return out;
}

// A FIB from whole FIGs: end marker and zero padding when there is room, then the inverted CRC. The FIGs must fit.
inline Fib make_fib(const Bytes& figs) {
    Fib fib{};
    const std::size_t size = std::min(figs.size(), kFibDataBytes);
    std::copy_n(figs.begin(), size, fib.begin());
    if (size < kFibDataBytes) {
        fib[size] = 0xFF;
    }
    const std::uint16_t crc = edi::crc16(fib.data(), kFibDataBytes);
    fib[30] = static_cast<std::uint8_t>(crc >> 8);
    fib[31] = static_cast<std::uint8_t>(crc & 0xFF);
    return fib;
}

// One FIG read back: its type and its data field.
struct Fig {
    unsigned type = 0;
    Bytes data;
};

// Checks the CRC of a FIB of 32 bytes and splits it into its FIGs. False on a bad CRC or a FIG that does not fit.
inline bool read_fib(const std::uint8_t* fib, std::vector<Fig>& out) {
    const std::uint16_t crc = edi::crc16(fib, kFibDataBytes);
    if (fib[30] != (crc >> 8) || fib[31] != (crc & 0xFF)) {
        return false;
    }
    std::vector<Fig> figs;
    std::size_t at = 0;
    while (at < kFibDataBytes && fib[at] != 0xFF) {
        const unsigned type = fib[at] >> 5;
        const std::size_t length = fib[at] & 0x1FU;
        if (length == 0 || length > kFibDataBytes - at - 1) {
            return false;
        }
        figs.push_back({type, Bytes(fib + at + 1, fib + at + 1 + length)});
        at += 1 + length;
    }
    out = std::move(figs);
    return true;
}

// The carousel. Every period of 96 ms carries FIG 0/0 first, then the whole of FIG 0/1 and FIG 0/2; labels take the room
// that is left, in turn, so that each one is sent at least once every kLabelPeriods periods. An ensemble that cannot meet
// that is refused by configure().
class Carousel {
public:
    // An empty string on success; otherwise the problem, and the carousel stays as it was.
    std::string configure(const Ensemble& ensemble) {
        const std::string problem = validate(ensemble);
        if (!problem.empty()) {
            return problem;
        }
        std::vector<Bytes> mci = fig_0_1(ensemble);
        for (Bytes& figure : fig_0_2(ensemble)) {
            mci.push_back(std::move(figure));
        }
        std::vector<Bytes> labels = {detail::label_fig(0, ensemble.eid, ensemble.label, ensemble.short_label)};
        for (const Service& s : ensemble.services) {
            labels.push_back(detail::label_fig(1, s.sid, s.label, s.short_label));
        }
        for (Bytes& figure : service_information(ensemble)) {
            labels.push_back(std::move(figure));
        }
        std::array<Bytes, kFibsPerPeriod> fibs;
        if (!place(fig_0_0(ensemble, 0), mci, fibs)) {
            return "the multiplex configuration does not fit in 96 ms of FIC";
        }
        // Every label and piece of service information must go out within kLabelPeriods, with the FIGs of each period in place.
        std::vector<Bytes> fixed;
        if (ensemble.reconfiguration_count >= 0) {
            fixed.push_back(fig_0_7(ensemble));
        }
        if (ensemble.date_time) {
            fixed.push_back(fig_0_10(DateTime()));
        }
        std::size_t next = 0;
        std::size_t total = 0;
        if (!fill(fibs, fixed)) {
            return "the multiplex configuration does not fit in 96 ms of FIC";
        }
        for (std::size_t period = 0; period < kLabelPeriods; ++period) {
            std::array<Bytes, kFibsPerPeriod> trial = fibs;
            total += rotate(trial, labels, next);
        }
        if (total < labels.size()) {
            return "the labels do not fit in the FIC at one repetition per second";
        }
        ensemble_ = ensemble;
        mci_ = std::move(mci);
        labels_ = std::move(labels);
        next_label_ = 0;
        cif_count_ = 0;
        periods_ = 0;
        active_.clear();
        ending_.clear();
        configured_ = true;
        return std::string();
    }

    // The FIC of the next CIF (24 ms). False before a successful configure().
    bool next(CifFic& out) {
        if (!configured_) {
            return false;
        }
        const std::size_t phase = cif_count_ % kCifsPerPeriod;
        if (phase == 0) {
            build_period();
        }
        for (std::size_t i = 0; i < kFibsPerCif; ++i) {
            const Fib fib = make_fib(period_[phase * kFibsPerCif + i]);
            std::copy(fib.begin(), fib.end(), out.begin() + static_cast<std::ptrdiff_t>(i * kFibBytes));
        }
        cif_count_ = (cif_count_ + 1) % kCifCountModulus;
        return true;
    }

    unsigned cif_count() const { return cif_count_; }

    // The time of the frames that follow; used by FIG 0/10 when the ensemble asks for it.
    void set_time(const DateTime& time) {
        time_ = time;
        has_time_ = true;
    }

    // The announcements that are on now. One that disappears is signalled as ended (flags 0) for two seconds.
    void set_switching(const std::vector<Switching>& active) {
        for (const Switching& old : active_) {
            const auto same = [&old](const Switching& s) { return s.cluster == old.cluster; };
            if (std::none_of(active.begin(), active.end(), same)) {
                ending_.push_back({Switching{old.cluster, 0, old.subchannel_id}, 2 * kLabelPeriods});
            }
        }
        ending_.erase(std::remove_if(ending_.begin(), ending_.end(),
                                     [&active](const std::pair<Switching, std::size_t>& e) {
                                         return std::any_of(active.begin(), active.end(),
                                                            [&e](const Switching& s) { return s.cluster == e.first.cluster; });
                                     }),
                      ending_.end());
        active_ = active;
        if (active_.size() > 8) {
            active_.resize(8);
        }
    }

private:
    static bool place(const Bytes& first, const std::vector<Bytes>& mci, std::array<Bytes, kFibsPerPeriod>& fibs) {
        fibs = {};
        fibs[0] = first;
        std::size_t at = 0;
        for (const Bytes& figure : mci) {
            while (at < kFibsPerPeriod && fibs[at].size() + figure.size() > kFibDataBytes) {
                ++at;
            }
            if (at == kFibsPerPeriod) {
                return false;
            }
            fibs[at].insert(fibs[at].end(), figure.begin(), figure.end());
        }
        return true;
    }

    // Puts FIGs wherever there is room, first FIB first. False when one of them did not fit.
    static bool fill(std::array<Bytes, kFibsPerPeriod>& fibs, const std::vector<Bytes>& figs) {
        bool all = true;
        for (const Bytes& figure : figs) {
            const auto fib = std::find_if(fibs.begin(), fibs.end(),
                                          [&figure](const Bytes& f) { return f.size() + figure.size() <= kFibDataBytes; });
            if (fib == fibs.end()) {
                all = false;
            } else {
                fib->insert(fib->end(), figure.begin(), figure.end());
            }
        }
        return all;
    }

    // Fills the room left with the rotating FIGs, in turn, each one at most once. Returns how many went in.
    static std::size_t rotate(std::array<Bytes, kFibsPerPeriod>& fibs, const std::vector<Bytes>& figs, std::size_t& next) {
        std::size_t sent = 0;
        for (Bytes& fib : fibs) {
            while (sent < figs.size() && fib.size() + figs[next].size() <= kFibDataBytes) {
                fib.insert(fib.end(), figs[next].begin(), figs[next].end());
                next = (next + 1) % figs.size();
                ++sent;
            }
        }
        return sent;
    }

    void build_period() {
        place(fig_0_0(ensemble_, cif_count_), mci_, period_);
        std::vector<Bytes> now;
        if (ensemble_.reconfiguration_count >= 0) {
            now.push_back(fig_0_7(ensemble_));
        }
        for (const Switching& s : active_) {
            now.push_back(fig_0_19(s));
        }
        for (auto& ended : ending_) {
            now.push_back(fig_0_19(ended.first));
            --ended.second;
        }
        ending_.erase(std::remove_if(ending_.begin(), ending_.end(),
                                     [](const std::pair<Switching, std::size_t>& e) { return e.second == 0; }),
                      ending_.end());
        if (ensemble_.date_time && has_time_ && periods_ % kLabelPeriods == 0) {
            now.push_back(fig_0_10(time_));
        }
        fill(period_, now);
        rotate(period_, labels_, next_label_);
        ++periods_;
    }

    Ensemble ensemble_;
    std::vector<Bytes> mci_;
    std::vector<Bytes> labels_;
    std::array<Bytes, kFibsPerPeriod> period_;
    std::size_t next_label_ = 0;
    unsigned cif_count_ = 0;
    bool configured_ = false;
    DateTime time_;
    bool has_time_ = false;
    std::size_t periods_ = 0;
    std::vector<Switching> active_;
    std::vector<std::pair<Switching, std::size_t>> ending_;  // and the periods left
};

}  // namespace synwave::mux::fic
