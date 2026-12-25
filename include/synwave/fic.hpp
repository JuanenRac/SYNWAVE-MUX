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
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "synwave/charset.hpp"
#include "synwave/edi.hpp"
#include "synwave/fic_figs.hpp"
#include "synwave/fic_model.hpp"

namespace synwave::mux::fic {

// The Fast Information Channel of a DAB ensemble in transmission mode I, after ETSI EN 300 401: FIBs of 30 data bytes and a
// CRC (clause 5.2.1). The multiplex configuration (FIG 0/0, 0/1, 0/2, 0/3, 0/7, 0/8, 0/14), the labels FIG 1 and the
// extended labels FIG 2, the service information (FIG 0/5, 0/9, 0/10, 0/13, 0/17, 0/18, 0/19, 0/20) and service following
// (FIG 0/6, 0/21, 0/24), with the repetition rates of ETSI TS 103 176. MSC stream audio (equal error protection of sets A
// and B, and unequal error protection) and the signalling of packet mode components; the packets themselves are made
// elsewhere. It makes bytes on a host; no multiplex has been transmitted or received with them.

constexpr std::size_t kFibBytes = 32;
constexpr std::size_t kFibsPerCif = 3;       // mode I
constexpr std::size_t kCifsPerPeriod = 4;    // one mode I transmission frame, 96 ms
constexpr std::size_t fibs_per_cif(unsigned mode) { return mode == 3 ? 4U : kFibsPerCif; }
constexpr unsigned kLongestLead = 248;    // CIFs a reconfiguration is announced ahead: the low part of the count says when
constexpr unsigned kShortestLead = 24;
constexpr unsigned kLabelPeriods = 10;       // labels and service information go out at least once in this many periods
constexpr std::size_t kConfigurationPeriodsMax = 2;  // the configuration of a large multiplex goes out in two halves
constexpr unsigned kDatabasePeriods = 104;   // service following databases at least once in this many (10 s)
constexpr unsigned kAnnouncementBurst = 52;  // periods of the first 5 s of an announcement, sent in every one
constexpr unsigned kAsctyDab = 0;            // DAB audio (ETSI TS 101 756, table 2a)
constexpr unsigned kAsctyDabPlus = 63;       // DAB+ audio

using Fib = std::array<std::uint8_t, kFibBytes>;
using CifFic = std::vector<std::uint8_t>;  // the FIBs of one CIF: 96 bytes, 128 in mode III

// A label of FIG 1 uses characters of the Complete EBU Latin based repertoire.
inline bool label_character(char32_t c) { return charset::ebu_code(c) >= 0; }

// Gives a service component identifier to every packet mode component that has none.
inline void assign_scids(Ensemble& e) {
    std::set<int> used;
    for (const Service& s : e.services) {
        for (const Component& c : s.components) {
            used.insert(c.scid);
        }
    }
    int next = 0;
    for (Service& s : e.services) {
        for (Component& c : s.components) {
            if (c.packet && c.scid < 0) {
                while (used.count(next) != 0) {
                    ++next;
                }
                c.scid = next;
                used.insert(next);
            }
        }
    }
}

namespace detail {

inline std::string check_label(const std::string& what, const std::string& label, const std::string& short_label) {
    std::vector<std::uint8_t> bytes;
    if (!charset::to_ebu(label, bytes) || bytes.empty() || bytes.size() > kLabelBytes) {
        return what + " label must be 1 to 16 characters of the EBU Latin set";
    }
    unsigned flags = 0;
    if (!character_flags(label, short_label, flags)) {
        return what + " short label must be at most 8 characters of the label, in order";
    }
    return std::string();
}

inline std::string check_extended(const std::string& what, const std::string& text, const std::string& short_text,
                                  bool flag_form) {
    if (text.empty()) {
        return short_text.empty() ? std::string() : what + " has an extended short label without an extended label";
    }
    charset::Extended encoded;
    if (!charset::encode_extended(text, encoded)) {
        return what + " extended label must be 1 to 16 characters and at most 32 bytes";
    }
    unsigned flags = 0;
    if (!short_text.empty() && !flag_form) {
        return what + " extended short label is only sent with extended_label_form = character-flags";
    }
    if (!character_flags(text, short_text, flags)) {
        return what + " extended short label must be at most 8 characters of the extended label, in order";
    }
    return std::string();
}

inline bool in_range(const FrequencyList& f, std::uint32_t khz) {
    switch (f.bearer) {
        case Bearer::Dab: return khz >= 16 && khz <= 8388592 && khz % 16 == 0;
        case Bearer::Fm: return khz >= 87600 && khz <= 107900 && khz % 100 == 0;
        case Bearer::Drm: return khz >= 1 && khz <= 327670 && (khz <= 32767 || khz % 10 == 0);
        case Bearer::Amss: return khz >= 1 && khz <= 32767;
    }
    return false;
}

inline std::string check_following(const Ensemble& e) {
    std::set<std::array<unsigned, 4>> sets;
    std::set<std::pair<std::uint32_t, bool>> active;
    for (const Linkage& l : e.linkages) {
        const bool data_service = l.key > 0xFFFF;
        if (l.lsn < 1 || l.lsn > 0xFFF || find_service(e, l.key) == nullptr) {
            return "a linkage set needs a number from 1 to FFF and a key service of this ensemble";
        }
        if (l.dab.size() + l.fm.size() + l.drm.size() > 127 || (data_service && (!l.fm.empty() || !l.drm.empty()))) {
            return "a linkage set holds up to 128 identifiers, and that of a data service only DAB services";
        }
        const std::uint32_t widest = data_service ? 0xFFFFFFFFU : 0xFFFFU;
        for (const std::vector<LinkId>* list : {&l.dab, &l.fm, &l.drm}) {
            for (const LinkId& id : *list) {
                const std::uint32_t most = list == &l.drm ? 0xFFFFFFU : list == &l.fm ? 0xFFFFU : widest;
                if (id.id == 0 || id.id > most || id.ecc > 0xFF) {
                    return "an identifier of a linkage set is out of range";
                }
            }
        }
        const bool abroad = international(e, l);
        if (abroad && e.ecc == 0) {
            return "an international linkage set needs the country code of the ensemble";
        }
        if (!sets.insert({l.lsn, l.hard ? 1U : 0U, abroad ? 1U : 0U, data_service ? 1U : 0U}).second) {
            return "two linkage sets have the same number and kind";
        }
        if (l.active && !active.insert({l.key, l.hard}).second) {
            return "only one hard and one soft linkage set of a service may be active";
        }
    }
    std::set<std::pair<int, std::uint32_t>> lists;
    for (const FrequencyList& f : e.frequencies) {
        const std::uint32_t most = f.bearer == Bearer::Dab || f.bearer == Bearer::Fm ? 0xFFFFU : 0xFFFFFFU;
        if (f.id == 0 || f.id > most || !lists.insert({static_cast<int>(f.bearer), f.id}).second) {
            return "frequency information needs one list for each ensemble or service identifier";
        }
        if (f.khz.empty() || f.khz.size() > 32 ||
            !std::all_of(f.khz.begin(), f.khz.end(), [&f](std::uint32_t khz) { return in_range(f, khz); })) {
            return "a frequency is out of range or not on the step of its system";
        }
    }
    std::set<std::uint32_t> others;
    for (const OtherService& o : e.other_services) {
        std::set<std::uint16_t> eids(o.eids.begin(), o.eids.end());
        if (o.sid == 0 || !others.insert(o.sid).second || o.eids.empty() || o.eids.size() > 32 || eids.size() != o.eids.size() ||
            eids.count(0) != 0 || eids.count(e.eid) != 0) {
            return "a service in other ensembles needs their identifiers, each once and not that of this ensemble";
        }
    }
    std::set<std::pair<std::uint32_t, unsigned>> changes;
    for (const ServiceChange& c : e.changes) {
        if (c.sid == 0 || c.scids > 15 || !changes.insert({c.sid, c.scids}).second || c.mjd > 0x1FFFF || c.hours > 23 ||
            c.minutes > 59 || c.seconds > 59 || c.transfer_eid > 0xFFFF ||
            (c.transfer_sid != 0 && (c.transfer_sid > 0xFFFF) != (c.sid > 0xFFFF))) {
            return "a change of a service component is out of range";
        }
    }
    return std::string();
}

}  // namespace detail

// An empty string when the FIC can describe the ensemble, otherwise the first problem found. Packet mode components without
// a service component identifier are accepted; assign_scids() gives them one.
inline std::string validate(const Ensemble& e) {
    if (e.mode < 1 || e.mode > 4) {
        return "the transmission mode is 1 to 4";
    }
    if (e.eid == 0) {
        return "ensemble id must not be 0";
    }
    std::string problem = detail::check_label("ensemble", e.label, e.short_label);
    if (problem.empty()) {
        problem = detail::check_extended("ensemble", e.extended_label, e.extended_short, e.extended_character_flags);
    }
    if (!problem.empty()) {
        return problem;
    }
    if (e.sub_channels.empty() || e.sub_channels.size() > 64 || e.services.empty() || e.services.size() > 63) {
        return "the ensemble needs 1 to 64 sub-channels and 1 to 63 services";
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
    if (e.ecc > 0xFF || e.lto_half_hours < -24 || e.lto_half_hours > 24 || e.international_table > 0xFF ||
        e.reconfiguration_count > 1023) {
        return "country code, local time offset, table or configuration count out of range";
    }
    std::set<std::uint32_t> service_ids;
    std::set<int> scids;
    std::set<std::pair<unsigned, unsigned>> addresses;
    std::set<unsigned> audio;
    std::set<unsigned> packet;
    for (const Service& service : e.services) {
        const bool data_service = is_data_service(service);
        if (service.language > 0xFF || service.programme_type > 31 || service.announcement_support > 0xFFFF) {
            return "language, programme type or announcement flags out of range";
        }
        if ((service.announcement_support & kAlarmFlag) != 0) {
            return "alarm announcements are enabled for the whole ensemble with alarm = on, not for a service";
        }
        if (service.clusters.size() > 7 || (service.announcement_support != 0) != !service.clusters.empty()) {
            return "announcements need their flags and 1 to 7 clusters";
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
        if (problem.empty()) {
            problem = detail::check_extended("service", service.extended_label, service.extended_short,
                                             e.extended_character_flags);
        }
        if (!problem.empty()) {
            return problem;
        }
        if (data_service && (service.programme_type >= 0 || service.announcement_support != 0 || service.slideshow ||
                             service.ecc != 0)) {
            return "a data service has no programme type, announcements, slideshow or country code of its own";
        }
        if (service.ecc > 0xFF || (service.ecc != 0 && e.ecc == 0)) {
            return "the country code of a service needs that of the ensemble";
        }
        if (service.components.empty() || service.components.size() > (data_service ? 11U : 12U)) {
            return "a service needs 1 to 12 components, a data service at most 11";
        }
        if (service.components.front().packet != data_service) {
            return "the primary component of a programme service (16-bit id) is audio, that of a data service packet data";
        }
        for (std::size_t i = 0; i < service.components.size(); ++i) {
            const Component& component = service.components[i];
            if (sub_channel_ids.count(component.subchannel_id) == 0) {
                return "a component names a sub-channel that does not exist";
            }
            if (i == 0 && (!component.label.empty() || !component.extended_label.empty() || component.language >= 0)) {
                return "the primary component uses the labels and language of its service";
            }
            if (!component.label.empty() || !component.short_label.empty()) {
                problem = detail::check_label("component", component.label, component.short_label);
            }
            if (problem.empty()) {
                problem = detail::check_extended("component", component.extended_label, component.extended_short,
                                                 e.extended_character_flags);
            }
            if (!problem.empty()) {
                return problem;
            }
            if (component.language > 0xFF) {
                return "language, programme type or announcement flags out of range";
            }
            if (component.packet) {
                if (component.scid > 4095 || (component.scid >= 0 && !scids.insert(component.scid).second)) {
                    return "service component identifiers are 0 to 4095 and unique";
                }
                if (component.packet_address < 1 || component.packet_address > 1023 ||
                    !addresses.insert({component.subchannel_id, component.packet_address}).second) {
                    return "packet addresses are 1 to 1023 and unique in their sub-channel";
                }
                if (component.dscty > 63 || component.user_application > 0x7FF) {
                    return "data type or user application out of range";
                }
                packet.insert(component.subchannel_id);
            } else {
                if (component.ascty > 63) {
                    return "audio service component type must be between 0 and 63";
                }
                audio.insert(component.subchannel_id);
            }
            // Clause 6.2.1: DAB+ uses equal protection; DAB audio uses unequal protection at the bit rates of table 8.
            for (const SubChannel& s : e.sub_channels) {
                if (s.id != component.subchannel_id) {
                    continue;
                }
                if (component.packet && s.protection == Protection::Uep) {
                    return "packet mode needs equal error protection";
                }
                if (!component.packet && component.ascty == kAsctyDabPlus && s.protection == Protection::Uep) {
                    return "DAB+ audio needs equal error protection";
                }
                if (!component.packet && component.ascty == kAsctyDab && s.protection != Protection::Uep &&
                    uep::has_bitrate(s.bitrate_kbps)) {
                    return "DAB audio at this bit rate needs unequal error protection";
                }
            }
        }
    }
    for (const SubChannel& s : e.sub_channels) {
        if (audio.count(s.id) != 0 && packet.count(s.id) != 0) {
            return "a sub-channel carries either audio or packet data";
        }
        if (s.fec_scheme > 1 || (s.fec_scheme != 0 && packet.count(s.id) == 0)) {
            return "fec_scheme is 0 or 1, on a packet mode sub-channel";
        }
    }
    if (country_exceptions(e).size() > 25) {
        return "too many services with a country code of their own";
    }
    return detail::check_following(e);
}

// An empty string when these announcements may be on in the ensemble (ETSI TS 103 176, clause 7.2.5): one announcement in a
// cluster, of one type, carried by an audio sub-channel; alarms in cluster 255 only, and only when the ensemble enables them.
inline std::string check_switching(const Ensemble& e, const std::vector<Switching>& active) {
    std::set<unsigned> clusters;
    for (const Switching& s : active) {
        if (s.cluster < 1 || s.cluster > kAlarmCluster || !clusters.insert(s.cluster).second) {
            return "each announcement has a cluster of its own, 1 to 255";
        }
        if (s.flags == 0 || s.flags > 0xFFFF || (s.flags & (s.flags - 1)) != 0) {
            return "an announcement has one type";
        }
        if ((s.cluster == kAlarmCluster) != (s.flags == kAlarmFlag) || (s.flags == kAlarmFlag && !e.alarm)) {
            return "alarms use cluster 255 and need alarm = on";
        }
        const bool carried = std::any_of(e.services.begin(), e.services.end(), [&s](const Service& service) {
            return std::any_of(service.components.begin(), service.components.end(), [&s](const Component& c) {
                return !c.packet && c.subchannel_id == s.subchannel_id;
            });
        });
        if (!carried) {
            return "an announcement is carried by an audio sub-channel";
        }
    }
    return std::string();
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

// The carousel. Every period of 96 ms carries FIG 0/0 first (and FIG 0/7 second), then the whole multiplex configuration.
// The room left goes to the labels, the service information and the service following databases, the most overdue first, so
// that each label and piece of service information goes out at least once every kLabelPeriods periods and each database at
// least once every kDatabasePeriods. An ensemble that cannot meet that is refused by configure().
// Whether two ensembles have the same multiplex organisation: the same ensemble, sub-channels, services and components.
// Labels and service information may differ. A change of the organisation is a reconfiguration: Carousel::reconfigure
// announces it ahead (EN 300 401 clause 6.5) and makes it at the announced CIF.
inline bool same_organisation(Ensemble a, Ensemble b) {
    assign_scids(a);
    assign_scids(b);
    if (a.eid != b.eid || a.mode != b.mode || a.sub_channels.size() != b.sub_channels.size() || a.services.size() != b.services.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.sub_channels.size(); ++i) {
        const SubChannel& x = a.sub_channels[i];
        const SubChannel& y = b.sub_channels[i];
        if (x.id != y.id || x.bitrate_kbps != y.bitrate_kbps || x.level != y.level || x.protection != y.protection ||
            x.fec_scheme != y.fec_scheme) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a.services.size(); ++i) {
        const Service& x = a.services[i];
        const Service& y = b.services[i];
        if (x.sid != y.sid || x.components.size() != y.components.size()) {
            return false;
        }
        for (std::size_t c = 0; c < x.components.size(); ++c) {
            const Component& p = x.components[c];
            const Component& q = y.components[c];
            if (p.subchannel_id != q.subchannel_id || p.ascty != q.ascty || p.packet != q.packet ||
                (p.packet && (p.scid != q.scid || p.packet_address != q.packet_address || p.dscty != q.dscty ||
                              p.data_groups != q.data_groups))) {
                return false;
            }
        }
    }
    return true;
}

class Carousel {
public:
    // An empty string on success; otherwise the problem, and the carousel stays as it was.
    std::string configure(const Ensemble& wanted) {
        const std::string problem = validate(wanted);
        if (!problem.empty()) {
            return problem;
        }
        Ensemble ensemble = wanted;
        assign_scids(ensemble);
        const std::vector<Bytes> mci = configuration(ensemble);
        std::vector<Item> items = rotating(ensemble);
        // The whole configuration in every period of 96 ms; a multiplex too large for that sends it in two halves, so
        // the whole of it every 192 ms, which leaves room for the labels.
        std::vector<std::vector<Bytes>> groups;
        std::string refusal;
        for (std::size_t parts = 1; parts <= kConfigurationPeriodsMax; ++parts) {
            groups = split(mci, parts);
            refusal = trial(ensemble, groups, items);
            if (refusal.empty()) {
                break;
            }
        }
        if (!refusal.empty()) {
            return refusal;
        }
        ensemble_ = std::move(ensemble);
        mci_ = std::move(groups);
        items_ = std::move(items);
        cif_count_ = 0;
        periods_ = 0;
        active_.clear();
        ending_.clear();
        pending_.reset();
        next_mci_.clear();
        configured_ = true;
        return std::string();
    }

    // New labels and service information while running; the CIF count and the announcements go on. An empty string on
    // success; otherwise the problem, and the carousel stays as it was.
    std::string update(const Ensemble& wanted) {
        if (pending_) {
            return "a reconfiguration is under way";
        }
        if (!configured_ || !same_organisation(ensemble_, wanted)) {
            return "the organisation of the multiplex changes: it needs a restart, or a reconfiguration";
        }
        Carousel next;
        const std::string problem = next.configure(wanted);
        if (!problem.empty()) {
            return problem;
        }
        ensemble_ = std::move(next.ensemble_);
        mci_ = std::move(next.mci_);
        items_ = std::move(next.items_);
        for (Item& item : items_) {
            item.last = static_cast<long>(periods_) - 1;
        }
        return std::string();
    }

    // A change of the organisation while running. It is announced in FIG 0/0 and the whole configuration to come is sent,
    // marked as the next one, during `lead` CIFs (24 to 248, taken to the start of a period of four); the CIF count goes on
    // and the new configuration applies from then. An empty string on success; otherwise nothing changes. The 15 CIFs by
    // which clause 6.5 delays or advances the data of a sub-channel that changes its size belong to the transmitter.
    std::string reconfigure(const Ensemble& wanted, unsigned lead = kLongestLead) {
        if (!configured_) {
            return "the multiplexer is not configured";
        }
        if (pending_) {
            return "a reconfiguration is under way";
        }
        if (same_organisation(ensemble_, wanted)) {
            return "the organisation does not change: it is an update";
        }
        if (wanted.eid != ensemble_.eid || wanted.mode != ensemble_.mode) {
            return "the identifier and the transmission mode of the ensemble only change with a restart";
        }
        auto next = std::make_shared<Carousel>();
        Ensemble to = wanted;
        if (ensemble_.reconfiguration_count >= 0 && to.reconfiguration_count == ensemble_.reconfiguration_count) {
            to.reconfiguration_count = (to.reconfiguration_count + 1) % 1024;  // FIG 0/7 counts the changes
        }
        const std::string problem = next->configure(to);
        if (!problem.empty()) {
            return problem;
        }
        unsigned change = 0;
        const Ensemble& a = ensemble_;
        const Ensemble& b = next->ensemble_;
        if (!std::equal(a.sub_channels.begin(), a.sub_channels.end(), b.sub_channels.begin(), b.sub_channels.end(),
                        [](const SubChannel& x, const SubChannel& y) {
                            return x.id == y.id && x.bitrate_kbps == y.bitrate_kbps && x.level == y.level &&
                                   x.protection == y.protection && x.fec_scheme == y.fec_scheme;
                        })) {
            change |= 1U;
        }
        Ensemble services = a;
        services.sub_channels = b.sub_channels;
        if (!same_organisation(services, b)) {
            change |= 2U;
        }
        for (const std::vector<Bytes>& group : mci_) {  // FIG 0/0 grows by one byte while the change is announced
            std::vector<Bytes> fibs;
            if (!place(ensemble_, fig_0_0(ensemble_, 0, change, 0), group, fibs)) {
                return "the FIC has no room to announce the change";
            }
        }
        lead = std::min(std::max(lead, kShortestLead), kLongestLead);
        const unsigned at = cif_count_ + lead;
        switch_at_ = (at - at % static_cast<unsigned>(kCifsPerPeriod)) % kCifCountModulus;
        change_ = change;
        next_mci_ = configuration(next->ensemble_);
        for (Bytes& figure : next_mci_) {
            figure[1] = static_cast<std::uint8_t>(figure[1] | 0x80U);  // C/N: the next configuration
        }
        next_at_ = 0;
        pending_ = std::move(next);
        return std::string();
    }

    bool reconfiguring() const { return pending_ != nullptr; }
    unsigned switch_at() const { return switch_at_; }  // the CIF count the announced configuration applies from
    std::size_t generation() const { return generation_; }  // counts the reconfigurations made

    // Makes the announced change when its CIF is the next one. next() calls it; a caller that has to change the data of
    // the sub-channels with it calls it first.
    void begin() {
        if (!pending_ || cif_count_ != switch_at_) {
            return;
        }
        ensemble_ = std::move(pending_->ensemble_);
        mci_ = std::move(pending_->mci_);
        items_ = std::move(pending_->items_);
        for (Item& item : items_) {
            item.last = static_cast<long>(periods_) - 1;
        }
        pending_.reset();
        next_mci_.clear();
        const auto gone = [this](const Announcement& a) { return !check_switching(ensemble_, {a.s}).empty(); };
        active_.erase(std::remove_if(active_.begin(), active_.end(), gone), active_.end());
        ending_.clear();
        ++generation_;
    }

    // The FIC of the next CIF (24 ms). False before a successful configure().
    bool next(CifFic& out) {
        if (!configured_) {
            return false;
        }
        begin();
        const std::size_t phase = cif_count_ % kCifsPerPeriod;
        if (phase == 0 || period_.empty()) {
            build_period();
        }
        const std::size_t count = fibs_per_cif(ensemble_.mode);
        out.resize(count * kFibBytes);
        for (std::size_t i = 0; i < count; ++i) {
            const Fib fib = make_fib(period_[phase * count + i]);
            std::copy(fib.begin(), fib.end(), out.begin() + static_cast<std::ptrdiff_t>(i * kFibBytes));
        }
        cif_count_ = (cif_count_ + 1) % kCifCountModulus;
        return true;
    }

    unsigned cif_count() const { return cif_count_; }

    // In how many periods of 96 ms the whole configuration goes out: 1, or 2 for a large multiplex.
    std::size_t configuration_periods() const { return mci_.size(); }

    // The configured ensemble, with the identifiers given to its packet components.
    const Ensemble& ensemble() const { return ensemble_; }

    // The time of the frames that follow; used by FIG 0/10 when the ensemble asks for it. clear_time() stops sending it.
    void set_time(const DateTime& time) {
        time_ = time;
        has_time_ = true;
    }
    void clear_time() { has_time_ = false; }

    // The programme types that follow what is on, by SId, over the configured ones (FIG 0/17 with the dynamic flag). Only for
    // services that have a programme type; a service that is not in the map goes back to its configured one.
    void set_programme_types(const std::map<std::uint32_t, unsigned>& dynamic) {
        for (Item& item : items_) {
            if (item.programme_of == 0) {
                continue;
            }
            const Service* service = find_service(ensemble_, item.programme_of);
            const auto now = dynamic.find(item.programme_of);
            item.fig = now != dynamic.end() && now->second <= 31
                           ? fig_0_17(item.programme_of, now->second, true)
                           : fig_0_17(item.programme_of, static_cast<unsigned>(service->programme_type), false);
        }
    }

    // The announcements that are on now, sent in every period for their first 5 s and then once a second. One that
    // disappears is signalled as ended (flags 0) in every period for two seconds.
    void set_switching(const std::vector<Switching>& active) {
        std::vector<Announcement> next;
        for (const Switching& s : active) {
            if (next.size() >= 8) {
                break;
            }
            long started = static_cast<long>(periods_);
            for (const Announcement& old : active_) {
                if (old.s.cluster == s.cluster && old.s.flags == s.flags && old.s.subchannel_id == s.subchannel_id) {
                    started = old.periods;
                }
            }
            next.push_back({s, started});
        }
        const auto present = [&next](unsigned cluster) {
            return std::any_of(next.begin(), next.end(), [cluster](const Announcement& a) { return a.s.cluster == cluster; });
        };
        for (const Announcement& old : active_) {
            if (!present(old.s.cluster)) {
                ending_.push_back({Switching{old.s.cluster, 0, old.s.subchannel_id}, 2 * kLabelPeriods});
            }
        }
        ending_.erase(std::remove_if(ending_.begin(), ending_.end(),
                                     [&present](const Announcement& e) { return present(e.s.cluster); }),
                      ending_.end());
        active_ = std::move(next);
    }

private:
    struct Item {
        Bytes fig;
        unsigned every = kLabelPeriods;  // the longest wait between two of them, in periods
        std::uint32_t programme_of = 0;  // the service of a FIG 0/17
        long last = -1;
    };

    struct Announcement {
        Switching s;
        long periods = 0;  // the period it started in, or the periods its end is still sent
    };

    // The multiplex configuration that goes out in every period.
    static std::vector<Bytes> configuration(const Ensemble& e) {
        std::vector<Bytes> mci = fig_0_1(e);
        for (std::vector<Bytes> more : {fig_0_2(e), fig_0_3(e)}) {
            for (Bytes& figure : more) {
                mci.push_back(std::move(figure));
            }
        }
        if (Bytes fec = fig_0_14(e); !fec.empty()) {
            mci.push_back(std::move(fec));
        }
        for (const Service& s : e.services) {
            for (std::size_t i = 1; i < s.components.size(); ++i) {
                if (!s.components[i].packet) {
                    mci.push_back(fig_0_8(s, i));
                }
            }
        }
        return mci;
    }

    // The configuration in `parts` groups of about the same size, in order.
    static std::vector<std::vector<Bytes>> split(const std::vector<Bytes>& mci, std::size_t parts) {
        std::size_t total = 0;
        for (const Bytes& figure : mci) {
            total += figure.size();
        }
        std::vector<std::vector<Bytes>> groups(parts);
        std::size_t done = 0;
        for (const Bytes& figure : mci) {
            const std::size_t at = std::min(parts - 1, (done + figure.size() / 2) * parts / std::max<std::size_t>(total, 1));
            groups[at].push_back(figure);
            done += figure.size();
        }
        return groups;
    }

    // A trial of the schedule, with FIG 0/10 once in kLabelPeriods. An empty string when everything goes out in time.
    static std::string trial(const Ensemble& e, const std::vector<std::vector<Bytes>>& groups, std::vector<Item> items) {
        std::vector<std::vector<Bytes>> placed(groups.size());
        for (std::size_t i = 0; i < groups.size(); ++i) {
            if (!place(e, fig_0_0(e, 0), groups[i], placed[i])) {
                return "the multiplex configuration does not fit in 96 ms of FIC";
            }
        }
        for (long period = 0; period < 3L * kDatabasePeriods; ++period) {
            std::vector<Bytes> used = placed[static_cast<std::size_t>(period) % groups.size()];
            if (e.date_time && period % kLabelPeriods == 0 && !fill(used, {fig_0_10(DateTime())})) {
                return "the multiplex configuration does not fit in 96 ms of FIC";
            }
            schedule(used, items, period);
            for (const Item& item : items) {
                if (period - item.last >= static_cast<long>(item.every)) {
                    return item.every == kLabelPeriods
                               ? "the labels do not fit in the FIC at one repetition per second"
                               : "the service following information does not fit in the FIC at one repetition in 10 s";
                }
            }
        }
        return std::string();
    }

    static std::vector<Item> rotating(const Ensemble& e) {
        std::vector<Item> out;
        const auto add = [&out](Bytes figure, unsigned every = kLabelPeriods) { out.push_back({std::move(figure), every, 0, -1}); };
        const auto extended = [&](unsigned extension, const Bytes& identifier, const std::string& text,
                                  const std::string& short_text) {
            std::vector<Bytes> segments;
            detail::extended_label_figs(segments, extension, identifier, text, short_text, e.extended_character_flags);
            for (Bytes& segment : segments) {
                add(std::move(segment));
            }
        };
        Bytes eid;
        detail::put16(eid, e.eid);
        add(detail::label_fig(0, eid, e.label, e.short_label));
        extended(0, eid, e.extended_label, e.extended_short);
        for (const Service& s : e.services) {
            Bytes sid;
            detail::put_sid(sid, s.sid);
            const unsigned extension = is_data_service(s) ? 5 : 1;
            add(detail::label_fig(extension, sid, s.label, s.short_label));
            extended(extension, sid, s.extended_label, s.extended_short);
            for (std::size_t i = 1; i < s.components.size(); ++i) {
                const Component& c = s.components[i];
                Bytes component = {static_cast<std::uint8_t>((is_data_service(s) ? 0x80U : 0U) | i)};
                detail::put_sid(component, s.sid);
                if (!c.label.empty()) {
                    add(detail::label_fig(4, component, c.label, c.short_label));
                }
                extended(4, component, c.extended_label, c.extended_short);
            }
        }
        if (e.ecc != 0) {
            add(fig_0_9(e));
        }
        for (const Service& s : e.services) {
            for (std::size_t i = 0; i < s.components.size(); ++i) {
                const Component& c = s.components[i];
                const int language = i == 0 ? s.language : c.language;
                if (language >= 0) {
                    add(fig_0_5(c, static_cast<unsigned>(language)));
                }
                if (needs_global_definition(s, i) && (i == 0 || c.packet)) {  // secondary audio is in the configuration
                    add(fig_0_8(s, i));
                }
                if (c.packet ? c.user_application >= 0 : i == 0 && s.slideshow) {
                    add(fig_0_13(s, i));
                }
            }
            if (s.programme_type >= 0) {
                out.push_back({fig_0_17(s.sid, static_cast<unsigned>(s.programme_type), false), kLabelPeriods, s.sid, -1});
            }
            if (s.announcement_support != 0) {
                add(fig_0_18(s));
            }
        }
        for (const ServiceChange& change : e.changes) {
            add(fig_0_20(e, change));
        }
        for (const Linkage& l : e.linkages) {
            for (Bytes& figure : fig_0_6(e, l)) {
                add(std::move(figure), kDatabasePeriods);
            }
        }
        for (const FrequencyList& f : e.frequencies) {
            for (Bytes& figure : fig_0_21(e, f)) {
                add(std::move(figure), kDatabasePeriods);
            }
        }
        for (const OtherService& o : e.other_services) {
            for (Bytes& figure : fig_0_24(e, o)) {
                add(std::move(figure), kDatabasePeriods);
            }
        }
        return out;
    }

    static bool place(const Ensemble& e, const Bytes& first, const std::vector<Bytes>& mci, std::vector<Bytes>& fibs) {
        fibs.assign(fibs_per_cif(e.mode) * kCifsPerPeriod, Bytes());
        fibs[0] = first;
        // Alarm announcements ask for the configuration information too (ETSI TS 103 176, clause 7.2.4).
        if (e.reconfiguration_count >= 0 || e.alarm) {
            const Bytes information = fig_0_7(e);
            fibs[0].insert(fibs[0].end(), information.begin(), information.end());
        }
        std::size_t at = 0;
        for (const Bytes& figure : mci) {
            while (at < fibs.size() && fibs[at].size() + figure.size() > kFibDataBytes) {
                ++at;
            }
            if (at == fibs.size()) {
                return false;
            }
            fibs[at].insert(fibs[at].end(), figure.begin(), figure.end());
        }
        return true;
    }

    // Puts a FIG in the first FIB that has room for it. False when none has.
    static bool put(std::vector<Bytes>& fibs, const Bytes& figure) {
        const auto fib = std::find_if(fibs.begin(), fibs.end(),
                                      [&figure](const Bytes& f) { return f.size() + figure.size() <= kFibDataBytes; });
        if (fib == fibs.end()) {
            return false;
        }
        fib->insert(fib->end(), figure.begin(), figure.end());
        return true;
    }

    // Puts FIGs wherever there is room, first FIB first. False when one of them did not fit.
    static bool fill(std::vector<Bytes>& fibs, const std::vector<Bytes>& figs) {
        bool all = true;
        for (const Bytes& figure : figs) {
            all = put(fibs, figure) && all;
        }
        return all;
    }

    // Fills the room left with the rotating FIGs, each at most once, the one that has waited the largest part of its time
    // first.
    static void schedule(std::vector<Bytes>& fibs, std::vector<Item>& items, long period) {
        std::vector<std::size_t> order(items.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::stable_sort(order.begin(), order.end(), [&items, period](std::size_t a, std::size_t b) {
            return (period - items[a].last) * static_cast<long>(items[b].every) >
                   (period - items[b].last) * static_cast<long>(items[a].every);
        });
        for (const std::size_t index : order) {
            if (put(fibs, items[index].fig)) {
                items[index].last = period;
            }
        }
    }

    void build_period() {
        place(ensemble_,
              pending_ ? fig_0_0(ensemble_, cif_count_, change_, switch_at_ % 250U) : fig_0_0(ensemble_, cif_count_),
              mci_[periods_ % mci_.size()], period_);
        // The configuration to come, in turn, in the room that is left, before the labels.
        for (std::size_t sent = 0; pending_ && sent < next_mci_.size() && put(period_, next_mci_[next_at_]); ++sent) {
            next_at_ = (next_at_ + 1) % next_mci_.size();
        }
        const long now = static_cast<long>(periods_);
        std::vector<Switching> announced;
        for (const Announcement& a : active_) {
            const long age = now - a.periods;
            if (age < static_cast<long>(kAnnouncementBurst) || age % kLabelPeriods == 0) {
                announced.push_back(a.s);
            }
        }
        for (Announcement& ended : ending_) {
            announced.push_back(ended.s);
            --ended.periods;
        }
        ending_.erase(std::remove_if(ending_.begin(), ending_.end(), [](const Announcement& e) { return e.periods <= 0; }),
                      ending_.end());
        fill(period_, fig_0_19(announced));
        if (ensemble_.date_time && has_time_ && periods_ % kLabelPeriods == 0) {
            put(period_, fig_0_10(time_));
        }
        schedule(period_, items_, now);
        ++periods_;
    }

    Ensemble ensemble_;
    std::vector<std::vector<Bytes>> mci_;  // one group for each period, in turn
    std::vector<Item> items_;
    std::vector<Bytes> period_;
    std::shared_ptr<Carousel> pending_;  // the configuration announced and not yet in use
    std::vector<Bytes> next_mci_;
    std::size_t next_at_ = 0;
    unsigned switch_at_ = 0;
    unsigned change_ = 0;
    std::size_t generation_ = 0;
    unsigned cif_count_ = 0;
    bool configured_ = false;
    DateTime time_;
    bool has_time_ = false;
    std::size_t periods_ = 0;
    std::vector<Announcement> active_;
    std::vector<Announcement> ending_;
};

}  // namespace synwave::mux::fic
