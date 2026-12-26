// =============================================================================
// SYNWAVE - include/synwave/multiplex_config.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "synwave/fic.hpp"
#include "synwave/mpx_config.hpp"

namespace synwave::mux::dab {

// The configuration of a DAB multiplex as a sectioned text in UTF-8: one [ensemble] section, one [subchannel N] section for
// each sub-channel, in the order in which they are placed in the main service channel, and one [service XXXX] section (the
// SId in hexadecimal, 8 digits for a data service) for each service. Optional sections: [component XXXX N] (component N of
// that service), [linkage LSN], [frequency dab|fm|drm|amss ID], [other_service XXXX] and [change XXXX N]. Lines are
// "key = value"; '#' starts a comment line. See docs/examples/multiplex.conf and docs/SIGNALLING.md.
//
// The announcement types of FIG 0/18 by name, separated by commas, as their flags. False for an unknown name or an empty list.
inline bool parse_announcement_types(std::string_view value, unsigned& flags) {
    constexpr std::string_view names[11] = {"alarm",   "traffic", "transport", "warning", "news", "weather",
                                            "event",   "special", "programme", "sport",   "finance"};
    unsigned out = 0;
    while (!value.empty()) {
        const std::size_t comma = value.find(',');
        const std::string_view name = mux::detail::trim(value.substr(0, comma));
        unsigned bit = 0;
        while (bit < 11 && names[bit] != name) {
            ++bit;
        }
        if (bit == 11) {
            return false;
        }
        out |= 1U << bit;
        value = comma == std::string_view::npos ? std::string_view() : value.substr(comma + 1);
    }
    flags = out;
    return out != 0;
}

namespace detail {

// "a, b, c" as its trimmed parts; an empty part is kept, so that it is refused later.
inline std::vector<std::string_view> list_of(std::string_view value) {
    std::vector<std::string_view> out;
    while (!value.empty()) {
        const std::size_t comma = value.find(',');
        out.push_back(mux::detail::trim(value.substr(0, comma)));
        value = comma == std::string_view::npos ? std::string_view() : value.substr(comma + 1);
    }
    return out;
}

inline bool hexadecimal(std::string_view value, unsigned long most, unsigned long& out) {
    return value.size() <= 8 && mux::detail::to_unsigned(value, 16, out) && out <= most;
}

// "C221, E0:C222": identifiers in hexadecimal, each with its own country code when written before a colon.
inline bool link_ids(std::string_view value, unsigned long most, std::vector<fic::LinkId>& out) {
    for (std::string_view part : list_of(value)) {
        fic::LinkId id;
        const std::size_t colon = part.find(':');
        unsigned long whole = 0;
        if (colon != std::string_view::npos) {
            if (!hexadecimal(part.substr(0, colon), 0xFF, whole) || whole == 0) {
                return false;
            }
            id.ecc = static_cast<unsigned>(whole);
            part = part.substr(colon + 1);
        }
        if (!hexadecimal(part, most, whole) || out.size() >= 128) {
            return false;
        }
        id.id = static_cast<std::uint32_t>(whole);
        out.push_back(id);
    }
    return !out.empty();
}

// The modified Julian date of "YYYY-MM-DD".
inline bool to_mjd(std::string_view value, int& out) {
    unsigned long year = 0;
    unsigned long month = 0;
    unsigned long day = 0;
    if (value.size() != 10 || value[4] != '-' || value[7] != '-' || !mux::detail::to_unsigned(value.substr(0, 4), 10, year) ||
        !mux::detail::to_unsigned(value.substr(5, 2), 10, month) || !mux::detail::to_unsigned(value.substr(8, 2), 10, day) ||
        year < 1970 || year > 2100 || month < 1 || month > 12) {
        return false;
    }
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    constexpr unsigned long days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (day < 1 || day > days[month - 1] + (month == 2 && leap ? 1U : 0U)) {
        return false;
    }
    const long a = (14 - static_cast<long>(month)) / 12;
    const long y = static_cast<long>(year) + 4800 - a;
    const long m = static_cast<long>(month) + 12 * a - 3;
    const long julian = static_cast<long>(day) + (153 * m + 2) / 5 + 365 * y + y / 4 - y / 100 + y / 400 - 32045;
    out = static_cast<int>(julian - 2400001);
    return true;
}

inline bool to_time(std::string_view value, fic::ServiceChange& change) {
    unsigned long hours = 0;
    unsigned long minutes = 0;
    unsigned long seconds = 0;
    if (value.size() != 8 || value[2] != ':' || value[5] != ':' || !mux::detail::to_unsigned(value.substr(0, 2), 10, hours) ||
        !mux::detail::to_unsigned(value.substr(3, 2), 10, minutes) ||
        !mux::detail::to_unsigned(value.substr(6, 2), 10, seconds) || hours > 23 || minutes > 59 || seconds > 59) {
        return false;
    }
    change.hours = static_cast<unsigned>(hours);
    change.minutes = static_cast<unsigned>(minutes);
    change.seconds = static_cast<unsigned>(seconds);
    return true;
}

inline bool user_application(std::string_view value, int& out) {
    unsigned long whole = 0;
    if (value == "slideshow") {
        out = static_cast<int>(fic::kUserAppSlideshow);
    } else if (value == "tpeg") {
        out = static_cast<int>(fic::kUserAppTpeg);
    } else if (value == "spi") {
        out = static_cast<int>(fic::kUserAppSpi);
    } else if (value == "journaline") {
        out = static_cast<int>(fic::kUserAppJournaline);
    } else if (hexadecimal(value, 0x7FF, whole)) {
        out = static_cast<int>(whole);
    } else {
        return false;
    }
    return true;
}

// The keys of a [component XXXX N] section, kept until every service has its components.
struct ComponentKeys {
    std::uint32_t sid = 0;
    unsigned scids = 0;
    fic::Component values;
    std::set<std::string> keys;
    std::size_t line = 0;
};

}  // namespace detail

// On success `ensemble` holds the result, the FIC can carry it and the returned string is empty; otherwise `ensemble` is left
// unchanged and the string names the line (when the problem is in one) and the problem. A repeated key is refused.
inline std::string parse_multiplex_config(std::string_view text, fic::Ensemble& ensemble) {
    enum class Section { None, Ensemble, SubChannel, Service, Component, Linkage, Frequency, OtherService, Change };
    fic::Ensemble e;
    std::vector<detail::ComponentKeys> components;
    Section section = Section::None;
    bool has_ensemble = false;
    std::set<std::string> keys;  // of the section being read
    std::size_t line_number = 0;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string_view line = mux::detail::trim(text.substr(start, end - start));
        start = end + 1;
        ++line_number;
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string where = "line " + std::to_string(line_number) + ": ";
        unsigned long whole = 0;
        if (line.front() == '[') {
            if (line.size() < 2 || line.back() != ']') {
                return where + "a section ends with ]";
            }
            const std::string_view name = line.substr(1, line.size() - 2);
            const std::size_t space = name.find(' ');
            const std::string_view kind = name.substr(0, space);
            const std::string_view argument =
                space == std::string_view::npos ? std::string_view() : mux::detail::trim(name.substr(space + 1));
            const std::size_t middle = argument.find(' ');
            const std::string_view first = argument.substr(0, middle);
            const std::string_view second =
                middle == std::string_view::npos ? std::string_view() : mux::detail::trim(argument.substr(middle + 1));
            keys.clear();
            if (kind == "ensemble" && argument.empty()) {
                if (has_ensemble) {
                    return where + "there is only one ensemble";
                }
                has_ensemble = true;
                section = Section::Ensemble;
            } else if (kind == "subchannel") {
                if (!mux::detail::to_unsigned(argument, 10, whole) || whole > 63 || e.sub_channels.size() >= 64) {
                    return where + "a sub-channel needs an id from 0 to 63";
                }
                e.sub_channels.push_back(fic::SubChannel{static_cast<unsigned>(whole), 0, 3});
                section = Section::SubChannel;
            } else if (kind == "service") {
                if (!detail::hexadecimal(argument, 0xFFFFFFFFUL, whole) || whole == 0 || e.services.size() >= 63) {
                    return where + "a service needs a hexadecimal id from 1 to FFFFFFFF";
                }
                fic::Service service;
                service.sid = static_cast<std::uint32_t>(whole);
                e.services.push_back(std::move(service));
                section = Section::Service;
            } else if (kind == "component") {
                unsigned long scids = 0;
                if (!detail::hexadecimal(first, 0xFFFFFFFFUL, whole) || !mux::detail::to_unsigned(second, 10, scids) ||
                    scids > 15 || components.size() >= 256) {
                    return where + "expected [component SID NUMBER]";
                }
                detail::ComponentKeys entry;
                entry.sid = static_cast<std::uint32_t>(whole);
                entry.scids = static_cast<unsigned>(scids);
                entry.line = line_number;
                components.push_back(std::move(entry));
                section = Section::Component;
            } else if (kind == "linkage") {
                if (!detail::hexadecimal(argument, 0xFFF, whole) || whole == 0 || e.linkages.size() >= 64) {
                    return where + "a linkage set needs a number from 1 to FFF";
                }
                fic::Linkage linkage;
                linkage.lsn = static_cast<unsigned>(whole);
                e.linkages.push_back(std::move(linkage));
                section = Section::Linkage;
            } else if (kind == "frequency") {
                fic::FrequencyList list;
                list.bearer = first == "fm" ? fic::Bearer::Fm : first == "drm" ? fic::Bearer::Drm
                              : first == "amss" ? fic::Bearer::Amss : fic::Bearer::Dab;
                if ((first != "dab" && first != "fm" && first != "drm" && first != "amss") ||
                    !detail::hexadecimal(second, 0xFFFFFF, whole) || whole == 0 || e.frequencies.size() >= 128) {
                    return where + "expected [frequency dab|fm|drm|amss ID]";
                }
                list.id = static_cast<std::uint32_t>(whole);
                e.frequencies.push_back(std::move(list));
                section = Section::Frequency;
            } else if (kind == "other_service") {
                if (!detail::hexadecimal(argument, 0xFFFFFFFFUL, whole) || whole == 0 || e.other_services.size() >= 128) {
                    return where + "expected [other_service SID]";
                }
                e.other_services.push_back({static_cast<std::uint32_t>(whole), {}});
                section = Section::OtherService;
            } else if (kind == "change") {
                unsigned long scids = 0;
                if (!detail::hexadecimal(first, 0xFFFFFFFFUL, whole) || !mux::detail::to_unsigned(second, 10, scids) ||
                    scids > 15 || e.changes.size() >= 64) {
                    return where + "expected [change SID NUMBER]";
                }
                fic::ServiceChange change;
                change.sid = static_cast<std::uint32_t>(whole);
                change.scids = static_cast<unsigned>(scids);
                e.changes.push_back(change);
                section = Section::Change;
            } else {
                return where + "unknown section";
            }
            continue;
        }
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            return where + "expected key = value";
        }
        const std::string key(mux::detail::trim(line.substr(0, equals)));
        const std::string_view value = mux::detail::trim(line.substr(equals + 1));
        if (section == Section::None) {
            return where + "a key before the first section";
        }
        std::set<std::string>& seen = section == Section::Component ? components.back().keys : keys;
        if (!(section == Section::Service && key == "component") && !seen.insert(key).second) {
            return where + "repeated key";
        }
        bool ok = true;
        bool known = true;
        const auto boolean = [&ok, value](bool& target) { ok = mux::detail::to_bool(value, target); };
        const auto number = [&ok, value, &whole](unsigned base, unsigned long most, auto& target) {
            ok = mux::detail::to_unsigned(value, base, whole) && whole <= most;
            if (ok) {
                target = static_cast<std::remove_reference_t<decltype(target)>>(whole);
            }
        };
        if (section == Section::Ensemble) {
            if (key == "id") {
                number(16, 0xFFFF, e.eid);
            } else if (key == "mode") {
                number(10, 4, e.mode);
                ok = ok && e.mode >= 1;
            } else if (key == "label") {
                e.label = std::string(value);
            } else if (key == "short_label") {
                e.short_label = std::string(value);
            } else if (key == "extended_label") {
                e.extended_label = std::string(value);
            } else if (key == "extended_short_label") {
                e.extended_short = std::string(value);
            } else if (key == "extended_label_form") {
                ok = value == "text-control" || value == "character-flags";
                e.extended_character_flags = value == "character-flags";
            } else if (key == "alarm") {
                boolean(e.alarm);
            } else if (key == "ecc") {
                number(16, 0xFF, e.ecc);
                ok = ok && e.ecc != 0;
            } else if (key == "lto_half_hours") {
                const bool minus = !value.empty() && value.front() == '-';
                ok = mux::detail::to_unsigned(minus ? value.substr(1) : value, 10, whole) && whole <= 24;
                e.lto_half_hours = minus ? -static_cast<int>(whole) : static_cast<int>(whole);
            } else if (key == "international_table") {
                number(10, 255, e.international_table);
            } else if (key == "date_time") {
                boolean(e.date_time);
            } else if (key == "reconfiguration_count") {
                number(10, 1023, e.reconfiguration_count);
            } else {
                known = false;
            }
        } else if (section == Section::SubChannel) {
            fic::SubChannel& s = e.sub_channels.back();
            if (key == "bitrate_kbps") {
                number(10, 1728, s.bitrate_kbps);
            } else if (key == "protection") {
                ok = value == "eep-a" || value == "eep-b" || value == "uep";
                s.protection = value == "eep-b" ? fic::Protection::EepB
                               : value == "uep" ? fic::Protection::Uep
                                                : fic::Protection::EepA;
            } else if (key == "level") {
                number(10, 5, s.level);
                ok = ok && s.level >= 1;
            } else if (key == "fec_scheme") {
                number(10, 1, s.fec_scheme);
            } else {
                known = false;
            }
        } else if (section == Section::Service) {
            fic::Service& s = e.services.back();
            if (key == "label") {
                s.label = std::string(value);
            } else if (key == "short_label") {
                s.short_label = std::string(value);
            } else if (key == "extended_label") {
                s.extended_label = std::string(value);
            } else if (key == "extended_short_label") {
                s.extended_short = std::string(value);
            } else if (key == "language") {
                number(16, 0xFF, s.language);
            } else if (key == "programme_type") {
                number(10, 31, s.programme_type);
            } else if (key == "announcements") {
                ok = parse_announcement_types(value, s.announcement_support);
            } else if (key == "clusters") {
                for (const std::string_view part : detail::list_of(value)) {
                    ok = ok && mux::detail::to_unsigned(part, 10, whole) && whole >= 1 && whole <= 254 && s.clusters.size() < 7;
                    if (ok) {
                        s.clusters.push_back(static_cast<unsigned>(whole));
                    }
                }
            } else if (key == "slideshow") {
                boolean(s.slideshow);
            } else if (key == "ecc") {
                number(16, 0xFF, s.ecc);
                ok = ok && s.ecc != 0;
            } else if (key == "component") {
                // "component = <sub-channel id> dab+", "... dab" or "... packet"; the first one of a service is the primary.
                const std::size_t space = value.find(' ');
                const std::string_view type =
                    space == std::string_view::npos ? std::string_view() : mux::detail::trim(value.substr(space + 1));
                ok = mux::detail::to_unsigned(value.substr(0, space), 10, whole) && whole <= 63 &&
                     (type == "dab+" || type == "dab" || type == "packet") && s.components.size() < 12;
                if (ok) {
                    fic::Component component{static_cast<unsigned>(whole), type == "dab" ? fic::kAsctyDab : fic::kAsctyDabPlus};
                    component.packet = type == "packet";
                    s.components.push_back(std::move(component));
                }
            } else {
                known = false;
            }
        } else if (section == Section::Component) {
            fic::Component& c = components.back().values;
            if (key == "label") {
                c.label = std::string(value);
            } else if (key == "short_label") {
                c.short_label = std::string(value);
            } else if (key == "extended_label") {
                c.extended_label = std::string(value);
            } else if (key == "extended_short_label") {
                c.extended_short = std::string(value);
            } else if (key == "language") {
                number(16, 0xFF, c.language);
            } else if (key == "scid") {
                number(10, 4095, c.scid);
            } else if (key == "packet_address") {
                number(10, 1023, c.packet_address);
            } else if (key == "data_type") {
                number(10, 63, c.dscty);
            } else if (key == "data_groups") {
                boolean(c.data_groups);
            } else if (key == "user_application") {
                ok = detail::user_application(value, c.user_application);
            } else {
                known = false;
            }
        } else if (section == Section::Linkage) {
            fic::Linkage& l = e.linkages.back();
            if (key == "service") {
                ok = detail::hexadecimal(value, 0xFFFFFFFFUL, whole) && whole != 0;
                l.key = static_cast<std::uint32_t>(whole);
            } else if (key == "kind") {
                ok = value == "hard" || value == "soft";
                l.hard = value == "hard";
            } else if (key == "active") {
                boolean(l.active);
            } else if (key == "dab") {
                ok = detail::link_ids(value, 0xFFFFFFFFUL, l.dab);
            } else if (key == "fm") {
                ok = detail::link_ids(value, 0xFFFF, l.fm);
            } else if (key == "drm") {
                ok = detail::link_ids(value, 0xFFFFFF, l.drm);
            } else {
                known = false;
            }
        } else if (section == Section::Frequency) {
            fic::FrequencyList& f = e.frequencies.back();
            if (key == "khz") {
                for (const std::string_view part : detail::list_of(value)) {
                    ok = ok && mux::detail::to_unsigned(part, 10, whole) && whole <= 8388592 && f.khz.size() < 32;
                    if (ok) {
                        f.khz.push_back(static_cast<std::uint32_t>(whole));
                    }
                }
            } else if (key == "continuity") {
                boolean(f.continuity);
            } else if (key == "adjacent" && f.bearer == fic::Bearer::Dab) {
                boolean(f.adjacent);
            } else if (key == "other_ensemble") {
                bool other = false;
                boolean(other);
                f.other = other ? 1 : 0;
            } else {
                known = false;
            }
        } else if (section == Section::OtherService) {
            if (key == "ensembles") {
                for (const std::string_view part : detail::list_of(value)) {
                    ok = ok && detail::hexadecimal(part, 0xFFFF, whole) && e.other_services.back().eids.size() < 32;
                    if (ok) {
                        e.other_services.back().eids.push_back(static_cast<std::uint16_t>(whole));
                    }
                }
            } else {
                known = false;
            }
        } else {
            fic::ServiceChange& c = e.changes.back();
            if (key == "change") {
                ok = value == "added" || value == "removed" || value == "removed-everywhere" || value == "moved";
                c.kind = value == "added"     ? fic::ChangeKind::Added
                         : value == "removed" ? fic::ChangeKind::Removed
                         : value == "moved"   ? fic::ChangeKind::Moved
                                              : fic::ChangeKind::RemovedEverywhere;
            } else if (key == "part_time") {
                boolean(c.part_time);
            } else if (key == "date") {
                ok = detail::to_mjd(value, c.mjd);
            } else if (key == "time") {
                ok = detail::to_time(value, c);
            } else if (key == "new_service") {
                ok = detail::hexadecimal(value, 0xFFFFFFFFUL, whole) && whole != 0;
                c.transfer_sid = static_cast<std::uint32_t>(whole);
            } else if (key == "new_ensemble") {
                ok = detail::hexadecimal(value, 0xFFFF, whole) && whole != 0;
                c.transfer_eid = static_cast<unsigned>(whole);
            } else {
                known = false;
            }
        }
        if (!known) {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    if (!has_ensemble) {
        return "there is no [ensemble] section";
    }
    std::set<std::pair<std::uint32_t, unsigned>> described;
    for (const detail::ComponentKeys& entry : components) {
        const std::string where = "line " + std::to_string(entry.line) + ": ";
        fic::Component* target = nullptr;
        for (fic::Service& s : e.services) {
            if (s.sid == entry.sid && entry.scids < s.components.size()) {
                target = &s.components[entry.scids];
            }
        }
        if (target == nullptr || !described.insert({entry.sid, entry.scids}).second) {
            return where + "no such component, or described twice";
        }
        const fic::Component& v = entry.values;
        const bool packet_keys = entry.keys.count("scid") + entry.keys.count("packet_address") + entry.keys.count("data_type") +
                                     entry.keys.count("data_groups") + entry.keys.count("user_application") !=
                                 0;
        if (packet_keys && !target->packet) {
            return where + "these keys are for a packet component";
        }
        fic::Component merged = v;
        merged.subchannel_id = target->subchannel_id;
        merged.ascty = target->ascty;
        merged.packet = target->packet;
        *target = std::move(merged);
    }
    fic::Carousel carousel;
    const std::string problem = carousel.configure(e);  // the same checks, and the room in the FIC
    if (!problem.empty()) {
        return problem;
    }
    ensemble = carousel.ensemble();
    return std::string();
}

}  // namespace synwave::mux::dab
