// =============================================================================
// SYNWAVE - include/synwave/fic_figs.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "synwave/charset.hpp"
#include "synwave/fic_model.hpp"
#include "synwave/uep.hpp"

namespace synwave::mux::fic {

// The FIGs of an ensemble, byte by byte (ETSI EN 300 401 clauses 5.2, 6 and 8). The builders expect a validated ensemble.

constexpr std::size_t kFibDataBytes = 30;
constexpr std::size_t kLabelBytes = 16;
constexpr unsigned kCifCountModulus = 5000;
constexpr unsigned kCapacityUnits = 864;

using Bytes = std::vector<std::uint8_t>;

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

// The character flag field: bit 15 stands for the first character. False when the short label is not made of characters of
// the label in order, or is longer than 8.
inline bool character_flags(std::string_view label, std::string_view short_label, unsigned& flags) {
    std::u32string full;
    std::u32string abbreviated;
    if (!charset::decode_utf8(label, full) || !charset::decode_utf8(short_label, abbreviated) || full.size() > kLabelBytes ||
        abbreviated.size() > 8) {
        return false;
    }
    unsigned out = 0;
    std::size_t at = 0;
    for (const char32_t c : abbreviated) {
        at = full.find(c, at);
        if (at == std::u32string::npos) {
            return false;
        }
        out |= 0x8000U >> at;
        ++at;
    }
    flags = out;
    return true;
}

inline bool is_data_service(const Service& s) { return s.sid > 0xFFFF; }

inline const Service* find_service(const Ensemble& e, std::uint32_t sid) {
    for (const Service& s : e.services) {
        if (s.sid == sid) {
            return &s;
        }
    }
    return nullptr;
}

namespace detail {

inline void put16(Bytes& out, unsigned value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

inline void put_byte(Bytes& out, unsigned value) { out.push_back(static_cast<std::uint8_t>(value & 0xFFU)); }

// A service identifier of 16 or 32 bits.
inline void put_sid(Bytes& out, std::uint32_t sid) {
    if (sid > 0xFFFF) {
        put16(out, sid >> 16);
    }
    put16(out, sid & 0xFFFFU);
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

// The first byte of the data field of a FIG type 0: C/N, OE, P/D and extension.
inline std::uint8_t head0(unsigned extension, bool data_service = false, bool other = false, bool next = false) {
    return static_cast<std::uint8_t>((next ? 0x80U : 0U) | (other ? 0x40U : 0U) | (data_service ? 0x20U : 0U) | extension);
}

// Entries of one extension in as few FIGs as they need.
inline void pack(std::vector<Bytes>& out, std::uint8_t head, const std::vector<Bytes>& entries) {
    Bytes data = {head};
    for (const Bytes& entry : entries) {
        if (data.size() > 1 && data.size() + entry.size() > kMaxFigData) {
            out.push_back(fig(0, data));
            data = {head};
        }
        data.insert(data.end(), entry.begin(), entry.end());
    }
    if (data.size() > 1) {
        out.push_back(fig(0, data));
    }
}

inline Bytes label_fig(unsigned extension, const Bytes& identifier, const std::string& label, const std::string& short_label) {
    Bytes data = {static_cast<std::uint8_t>(extension)};  // character set 0: EBU Latin
    data.insert(data.end(), identifier.begin(), identifier.end());
    Bytes text;
    charset::to_ebu(label, text);
    text.resize(kLabelBytes, 0);  // 0x00 fills what the label does not use (clause 5.2.2.2)
    data.insert(data.end(), text.begin(), text.end());
    unsigned flags = 0;
    character_flags(label, short_label, flags);
    put16(data, flags);
    return fig(1, data);
}

// FIG type 2 (clause 5.2.2.3): the extended label in one segment, or two when it is longer than 16 bytes. In the current
// form (ETSI TS 103 176, clause 8.3.3.1) the Rfu bit is set and a text control field takes the place of the character
// flags; the older form keeps the flags.
inline void extended_label_figs(std::vector<Bytes>& out, unsigned extension, const Bytes& identifier, const std::string& text,
                                const std::string& short_text, bool flag_form) {
    charset::Extended encoded;
    if (text.empty() || !charset::encode_extended(text, encoded)) {
        return;
    }
    constexpr std::size_t kSegment = 16;
    const std::size_t segments = encoded.bytes.size() > kSegment ? 2 : 1;
    for (std::size_t segment = 0; segment < segments; ++segment) {
        Bytes data = {static_cast<std::uint8_t>((segment << 4) | (flag_form ? 0U : 0x08U) | extension)};  // toggle 0
        data.insert(data.end(), identifier.begin(), identifier.end());
        if (segment == 0) {
            put_byte(data, (encoded.utf16 ? 0x80U : 0U) | static_cast<unsigned>((segments - 1) << 4) |
                               (flag_form ? 0U : encoded.control));
            if (flag_form) {
                unsigned flags = 0;
                character_flags(text, short_text, flags);
                put16(data, flags);
            }
        }
        const std::size_t from = segment * kSegment;
        const std::size_t to = std::min(from + kSegment, encoded.bytes.size());
        data.insert(data.end(), encoded.bytes.begin() + static_cast<std::ptrdiff_t>(from),
                    encoded.bytes.begin() + static_cast<std::ptrdiff_t>(to));
        out.push_back(fig(2, data));
    }
}

}  // namespace detail

// With `change` not 0 a reconfiguration is announced: 1 the sub-channel organisation, 2 the service organisation, 3 both;
// `occurrence` is the low part of the CIF count from which the new configuration applies (EN 300 401 clause 6.5).
inline Bytes fig_0_0(const Ensemble& e, unsigned cif_count, unsigned change = 0, unsigned occurrence = 0) {
    const unsigned count = cif_count % kCifCountModulus;
    Bytes data = {0x00};
    detail::put16(data, e.eid);
    data.push_back(static_cast<std::uint8_t>(((change & 3U) << 6) | (e.alarm ? 0x20U : 0U) | (count / 250U)));
    data.push_back(static_cast<std::uint8_t>(count % 250U));
    if (change != 0) {
        data.push_back(static_cast<std::uint8_t>(occurrence % 250U));
    }
    return detail::fig(0, data);
}

// FIG 0/1, the short form for unequal protection and the long form for equal protection, as many FIGs as the sub-channels
// need.
inline std::vector<Bytes> fig_0_1(const Ensemble& e) {
    std::vector<Bytes> entries;
    unsigned start = 0;
    for (const SubChannel& s : e.sub_channels) {
        const unsigned size = capacity_units(s.bitrate_kbps, s.level, s.protection);
        Bytes entry;
        detail::put16(entry, (s.id << 10) | start);
        if (s.protection == Protection::Uep) {  // short/long 0, table switch 0, table index of table 8
            detail::put_byte(entry, static_cast<unsigned>(uep::table_index(s.bitrate_kbps, s.level)));
        } else {
            const unsigned option = s.protection == Protection::EepB ? 1U : 0U;
            detail::put16(entry, 0x8000U | (option << 12) | ((s.level - 1U) << 10) | size);
        }
        start += size;
        entries.push_back(std::move(entry));
    }
    std::vector<Bytes> out;
    detail::pack(out, detail::head0(1), entries);
    return out;
}

// FIG 0/2: each service whole in one FIG, several services per FIG when they fit; data services (32-bit SId) in FIGs of
// their own with the P/D flag.
inline std::vector<Bytes> fig_0_2(const Ensemble& e) {
    std::vector<Bytes> out;
    for (const bool data_services : {false, true}) {
        std::vector<Bytes> entries;
        for (const Service& service : e.services) {
            if (is_data_service(service) != data_services) {
                continue;
            }
            Bytes entry;
            detail::put_sid(entry, service.sid);
            detail::put_byte(entry, static_cast<unsigned>(service.components.size()));
            for (std::size_t i = 0; i < service.components.size(); ++i) {
                const Component& c = service.components[i];
                const unsigned primary = i == 0 ? 0x02U : 0U;
                if (c.packet) {  // transport mechanism 11: packet mode, named by its SCId
                    const unsigned scid = static_cast<unsigned>(c.scid);
                    detail::put_byte(entry, 0xC0U | (scid >> 6));
                    detail::put_byte(entry, ((scid & 0x3FU) << 2) | primary);
                } else {  // transport mechanism 00: stream audio
                    detail::put_byte(entry, c.ascty);
                    detail::put_byte(entry, (c.subchannel_id << 2) | primary);
                }
            }
            entries.push_back(std::move(entry));
        }
        detail::pack(out, detail::head0(2, data_services), entries);
    }
    return out;
}

// FIG 0/3: the packet mode components.
inline std::vector<Bytes> fig_0_3(const Ensemble& e) {
    std::vector<Bytes> entries;
    for (const Service& service : e.services) {
        for (const Component& c : service.components) {
            if (!c.packet) {
                continue;
            }
            Bytes entry;
            detail::put16(entry, static_cast<unsigned>(c.scid) << 4);                    // no CAOrg
            detail::put_byte(entry, (c.data_groups ? 0U : 0x80U) | (c.dscty & 0x3FU));  // DG flag 0: data groups used
            detail::put16(entry, (c.subchannel_id << 10) | c.packet_address);
            entries.push_back(std::move(entry));
        }
    }
    std::vector<Bytes> out;
    detail::pack(out, detail::head0(3), entries);
    return out;
}

inline Bytes fig_0_7(const Ensemble& e) {
    const unsigned count = static_cast<unsigned>(e.reconfiguration_count < 0 ? 0 : e.reconfiguration_count);
    return detail::fig(0, {0x07, static_cast<std::uint8_t>((e.services.size() << 2) | (count >> 8)),
                           static_cast<std::uint8_t>(count & 0xFFU)});
}

// The extended field of FIG 0/9: the services whose country code is not that of the ensemble, up to three per code.
inline Bytes country_exceptions(const Ensemble& e) {
    std::map<unsigned, std::vector<std::uint32_t>> by_code;
    for (const Service& s : e.services) {
        if (!is_data_service(s) && s.ecc != 0 && s.ecc != e.ecc) {
            by_code[s.ecc].push_back(s.sid);
        }
    }
    Bytes out;
    for (const auto& entry : by_code) {
        for (std::size_t from = 0; from < entry.second.size(); from += 3) {
            const std::size_t count = std::min<std::size_t>(3, entry.second.size() - from);
            detail::put_byte(out, static_cast<unsigned>(count << 6));
            detail::put_byte(out, entry.first);
            for (std::size_t i = 0; i < count; ++i) {
                detail::put16(out, entry.second[from + i]);
            }
        }
    }
    return out;
}

inline Bytes fig_0_9(const Ensemble& e) {
    const int offset = e.lto_half_hours;
    const unsigned lto = static_cast<unsigned>(offset < 0 ? 0x20 - offset : offset);  // sense bit and half hours
    const Bytes exceptions = country_exceptions(e);
    Bytes data = {0x09, static_cast<std::uint8_t>(lto | (exceptions.empty() ? 0U : 0x80U)), static_cast<std::uint8_t>(e.ecc),
                  static_cast<std::uint8_t>(e.international_table)};
    data.insert(data.end(), exceptions.begin(), exceptions.end());
    return detail::fig(0, data);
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

// FIG 0/19, all the announcements in as few FIGs as they need. The New flag is always set (ETSI TS 103 176, clause 7.2.8).
inline std::vector<Bytes> fig_0_19(const std::vector<Switching>& announcements) {
    std::vector<Bytes> entries;
    for (const Switching& s : announcements) {
        Bytes entry = {static_cast<std::uint8_t>(s.cluster)};
        detail::put16(entry, s.flags);
        detail::put_byte(entry, 0x80U | (s.subchannel_id & 0x3FU));
        entries.push_back(std::move(entry));
    }
    std::vector<Bytes> out;
    detail::pack(out, detail::head0(19), entries);
    return out;
}

// FIG 0/17 of a service; `dynamic` says the code follows the programme that is on.
inline Bytes fig_0_17(std::uint32_t sid, unsigned code, bool dynamic) {
    Bytes data = {0x11};
    detail::put16(data, sid);
    detail::put_byte(data, dynamic ? 0x80U : 0U);
    detail::put_byte(data, code);
    return detail::fig(0, data);
}

// The components that need FIG 0/8 (clause 6.3.5): every secondary one, and a primary one that carries a data application.
inline bool needs_global_definition(const Service& s, std::size_t scids) {
    const Component& c = s.components[scids];
    return scids != 0 || c.packet || s.slideshow;
}

inline Bytes fig_0_8(const Service& s, std::size_t scids) {
    const Component& c = s.components[scids];
    Bytes data = {detail::head0(8, is_data_service(s))};
    detail::put_sid(data, s.sid);
    detail::put_byte(data, static_cast<unsigned>(scids));
    if (c.packet) {  // long form, by SCId
        detail::put16(data, 0x8000U | static_cast<unsigned>(c.scid));
    } else {
        detail::put_byte(data, c.subchannel_id);
    }
    return detail::fig(0, data);
}

// FIG 0/13 of one component, with one user application.
inline Bytes fig_0_13(const Service& s, std::size_t scids) {
    const Component& c = s.components[scids];
    Bytes data = {detail::head0(13, is_data_service(s))};
    detail::put_sid(data, s.sid);
    detail::put_byte(data, static_cast<unsigned>(scids << 4) | 1U);
    if (c.packet) {
        detail::put16(data, static_cast<unsigned>(c.user_application) << 5);  // no application data
    } else {
        // Length 2: X-PAD application type 12, data groups used, MOT (DSCTy 60).
        detail::put16(data, (kUserAppSlideshow << 5) | 2U);
        detail::put16(data, 0x0C3CU);
    }
    return detail::fig(0, data);
}

inline Bytes fig_0_5(const Component& c, unsigned language) {
    Bytes data = {0x05};
    if (c.packet) {  // long form, by SCId
        detail::put16(data, 0x8000U | static_cast<unsigned>(c.scid));
    } else {
        detail::put_byte(data, c.subchannel_id);
    }
    detail::put_byte(data, language);
    return detail::fig(0, data);
}

inline Bytes fig_0_18(const Service& s) {
    Bytes data = {0x12};
    detail::put16(data, s.sid);
    detail::put16(data, s.announcement_support);
    detail::put_byte(data, static_cast<unsigned>(s.clusters.size()));
    for (const unsigned cluster : s.clusters) {
        detail::put_byte(data, cluster);
    }
    return detail::fig(0, data);
}

inline Bytes fig_0_14(const Ensemble& e) {
    Bytes data = {0x0E};
    for (const SubChannel& s : e.sub_channels) {
        bool packet = false;
        for (const Service& service : e.services) {
            for (const Component& c : service.components) {
                packet = packet || (c.packet && c.subchannel_id == s.id);
            }
        }
        if (packet) {
            detail::put_byte(data, (s.id << 2) | s.fec_scheme);
        }
    }
    return data.size() > 1 ? detail::fig(0, data) : Bytes();
}

// FIG 0/20: one change of a service component that is coming.
inline Bytes fig_0_20(const Ensemble& e, const ServiceChange& change) {
    const bool data_service = change.sid > 0xFFFF;
    const Service* service = find_service(e, change.sid);
    const bool described = service != nullptr && change.scids < service->components.size();
    Bytes data = {detail::head0(20, data_service)};
    detail::put_sid(data, change.sid);
    detail::put_byte(data, (change.scids << 4) | (static_cast<unsigned>(change.kind) << 2) | (change.part_time ? 2U : 0U) |
                               (described ? 1U : 0U));
    if (described) {  // CA flag 0, A/D flag and the type of the component
        const Component& c = service->components[change.scids];
        detail::put_byte(data, c.packet ? 0x40U | c.dscty : c.ascty);
    }
    const bool dated = change.mjd >= 0;
    const unsigned date = dated ? static_cast<unsigned>(change.mjd) & 0x1FU : 0U;
    const unsigned hours = dated ? change.hours : 31U;
    const unsigned minutes = dated ? change.minutes : 63U;
    const unsigned seconds = dated ? change.seconds : 63U;
    const std::uint32_t word = (date << 19) | (hours << 14) | (minutes << 8) | (seconds << 2) |
                               (change.transfer_sid != 0 ? 2U : 0U) | (change.transfer_eid != 0 ? 1U : 0U);
    detail::put_byte(data, word >> 16);
    detail::put16(data, word & 0xFFFFU);
    if (change.transfer_sid != 0) {
        detail::put_sid(data, change.transfer_sid);
    }
    if (change.transfer_eid != 0) {
        detail::put16(data, change.transfer_eid);
    }
    return detail::fig(0, data);
}

// True when the linkage set names a service of another country or a DRM service: 24-bit identifiers with their ECC.
inline bool international(const Ensemble& e, const Linkage& l) {
    if (l.key > 0xFFFF) {
        return false;
    }
    const auto foreign = [&e](const LinkId& id) { return id.ecc != 0 && id.ecc != e.ecc; };
    return !l.drm.empty() || std::any_of(l.dab.begin(), l.dab.end(), foreign) || std::any_of(l.fm.begin(), l.fm.end(), foreign);
}

// FIG 0/6 of one linkage set, in the order of ETSI TS 103 176 clause 5.2: DAB services, then RDS, then DRM. The first FIG
// starts the database entry, the others continue it.
inline std::vector<Bytes> fig_0_6(const Ensemble& e, const Linkage& l) {
    const bool data_service = l.key > 0xFFFF;
    const bool abroad = international(e, l);
    const std::size_t most = data_service ? 6 : abroad ? 8 : 12;
    constexpr unsigned kDab = 0, kRds = 1, kDrm = 3;  // identifier list qualifiers
    std::vector<std::pair<unsigned, std::vector<LinkId>>> lists;
    const LinkId key{l.key, 0};
    std::vector<LinkId> dab = {key};
    dab.insert(dab.end(), l.dab.begin(), l.dab.end());
    std::vector<LinkId> fm = l.fm;
    std::vector<LinkId> drm = l.drm;
    if (l.dab.empty() && (!fm.empty() || drm.empty())) {  // key and RDS in one list; alone it is a dead link
        fm.insert(fm.begin(), key);
        lists.push_back({kRds, fm});
        if (!drm.empty()) {
            lists.push_back({kDrm, drm});
        }
    } else if (l.dab.empty()) {
        drm.insert(drm.begin(), key);
        lists.push_back({kDrm, drm});
    } else {
        lists.push_back({kDab, dab});
        if (!fm.empty()) {
            lists.push_back({kRds, fm});
        }
        if (!drm.empty()) {
            lists.push_back({kDrm, drm});
        }
    }
    std::vector<Bytes> out;
    for (const auto& list : lists) {
        for (std::size_t from = 0; from < list.second.size(); from += most) {
            const std::size_t count = std::min(most, list.second.size() - from);
            Bytes data = {detail::head0(6, data_service, false, !out.empty())};
            detail::put16(data, 0x8000U | (l.active ? 0x4000U : 0U) | (l.hard ? 0x2000U : 0U) | (abroad ? 0x1000U : 0U) | l.lsn);
            detail::put_byte(data, static_cast<unsigned>((list.first << 5) | count));
            for (std::size_t i = 0; i < count; ++i) {
                const LinkId& id = list.second[from + i];
                if (data_service) {
                    detail::put16(data, id.id >> 16);
                    detail::put16(data, id.id & 0xFFFFU);
                    continue;
                }
                if (abroad) {  // ECC, or the most significant byte of a DRM identifier; the key service is a DAB one
                    const bool drm_id = list.first == kDrm && !(out.empty() && i == 0);
                    detail::put_byte(data, drm_id ? id.id >> 16 : id.ecc != 0 ? id.ecc : e.ecc);
                }
                detail::put16(data, id.id & 0xFFFFU);
            }
            out.push_back(detail::fig(0, data));
        }
    }
    return out;
}

// The OE flag of a frequency list (ETSI TS 103 176 clause 5.4.3): 0 for the tuned ensemble and for services it carries.
inline bool other_ensemble(const Ensemble& e, const FrequencyList& f) {
    if (f.other >= 0) {
        return f.other != 0;
    }
    if (f.bearer == Bearer::Dab) {
        return f.id != e.eid;
    }
    if (f.bearer == Bearer::Fm && find_service(e, f.id) != nullptr) {
        return false;  // implicit linking: PI code equal to the SId
    }
    for (const Linkage& l : e.linkages) {
        const std::vector<LinkId>& ids = f.bearer == Bearer::Fm ? l.fm : l.drm;
        if (std::any_of(ids.begin(), ids.end(), [&f](const LinkId& id) { return id.id == f.id; })) {
            return false;
        }
    }
    return true;
}

// FIG 0/21 of one frequency list: the first FIG starts the database entry, the others continue it.
inline std::vector<Bytes> fig_0_21(const Ensemble& e, const FrequencyList& f) {
    constexpr unsigned kRangeDab = 0x0, kRangeDrm = 0x6, kRangeFm = 0x8, kRangeAmss = 0xE;
    const bool extended = f.bearer == Bearer::Drm || f.bearer == Bearer::Amss;
    const unsigned range = f.bearer == Bearer::Dab ? kRangeDab : f.bearer == Bearer::Fm ? kRangeFm
                           : f.bearer == Bearer::Drm ? kRangeDrm : kRangeAmss;
    // The frequency list field holds at most 7 bytes.
    const std::size_t most = f.bearer == Bearer::Dab ? 2 : f.bearer == Bearer::Fm ? 7 : 3;
    std::vector<Bytes> out;
    for (std::size_t from = 0; from < f.khz.size(); from += most) {
        const std::size_t count = std::min(most, f.khz.size() - from);
        Bytes list;
        if (extended) {
            detail::put_byte(list, f.id >> 16);
        }
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint32_t khz = f.khz[from + i];
            if (f.bearer == Bearer::Dab) {  // control field: mode I, adjacent or not; then 19 bits in steps of 16 kHz
                const std::uint32_t value = ((f.adjacent ? 0x02U : 0x03U) << 19) | (khz / 16U);
                detail::put_byte(list, value >> 16);
                detail::put16(list, value & 0xFFFFU);
            } else if (f.bearer == Bearer::Fm) {
                detail::put_byte(list, (khz - 87500U) / 100U);
            } else if (f.bearer == Bearer::Drm && khz > 32767) {
                detail::put16(list, 0x8000U | (khz / 10U));
            } else {
                detail::put16(list, khz);
            }
        }
        Bytes data = {detail::head0(21, false, other_ensemble(e, f), from != 0)};
        detail::put16(data, static_cast<unsigned>(3 + list.size()));  // Rfa and the length of the FI list
        detail::put16(data, f.id & 0xFFFFU);
        detail::put_byte(data, (range << 4) | (f.continuity ? 0x08U : 0U) | static_cast<unsigned>(list.size()));
        data.insert(data.end(), list.begin(), list.end());
        out.push_back(detail::fig(0, data));
    }
    return out;
}

// FIG 0/24 of one service.
inline std::vector<Bytes> fig_0_24(const Ensemble& e, const OtherService& o) {
    const bool data_service = o.sid > 0xFFFF;
    const bool elsewhere = find_service(e, o.sid) == nullptr;
    const std::size_t most = data_service ? 11 : 12;
    std::vector<Bytes> out;
    for (std::size_t from = 0; from < o.eids.size(); from += most) {
        const std::size_t count = std::min(most, o.eids.size() - from);
        Bytes data = {detail::head0(24, data_service, elsewhere, from != 0)};
        detail::put_sid(data, o.sid);
        detail::put_byte(data, static_cast<unsigned>(count));  // no conditional access
        for (std::size_t i = 0; i < count; ++i) {
            detail::put16(data, o.eids[from + i]);
        }
        out.push_back(detail::fig(0, data));
    }
    return out;
}

}  // namespace synwave::mux::fic
