// =============================================================================
// SYNWAVE - include/synwave/multiplex_config.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "synwave/fic.hpp"
#include "synwave/mpx_config.hpp"

namespace synwave::mux::dab {

// The configuration of a DAB multiplex as a sectioned text: one [ensemble] section, one [subchannel N] section for each
// sub-channel, in the order in which they are placed in the main service channel, and one [service XXXX] section (the SId
// in hexadecimal) for each service. Optional keys add the country, date and time, language, programme type, announcements
// and slideshow signalling. Lines are "key = value"; '#' starts a comment line. See docs/examples/multiplex.conf.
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

// On success `ensemble` holds the result, the FIC can carry it and the returned string is empty; otherwise `ensemble` is left
// unchanged and the string names the line (when the problem is in one) and the problem. A repeated key is refused.
inline std::string parse_multiplex_config(std::string_view text, fic::Ensemble& ensemble) {
    enum class Section { None, Ensemble, SubChannel, Service };
    fic::Ensemble e;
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
                if (!mux::detail::to_unsigned(argument, 16, whole) || whole == 0 || whole > 0xFFFF || e.services.size() >= 64) {
                    return where + "a service needs a hexadecimal id from 1 to FFFF";
                }
                fic::Service service;
                service.sid = static_cast<std::uint16_t>(whole);
                e.services.push_back(std::move(service));
                section = Section::Service;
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
        if (key != "component" && !keys.insert(key).second) {
            return where + "repeated key";
        }
        bool ok = true;
        if (section == Section::Ensemble && key == "id") {
            ok = mux::detail::to_unsigned(value, 16, whole) && whole <= 0xFFFF;
            e.eid = static_cast<std::uint16_t>(whole);
        } else if (section == Section::Ensemble && key == "label") {
            e.label = std::string(value);
        } else if (section == Section::Ensemble && key == "short_label") {
            e.short_label = std::string(value);
        } else if (section == Section::Ensemble && key == "alarm") {
            ok = mux::detail::to_bool(value, e.alarm);
        } else if (section == Section::Ensemble && key == "ecc") {
            ok = mux::detail::to_unsigned(value, 16, whole) && whole >= 1 && whole <= 0xFF;
            e.ecc = static_cast<unsigned>(whole);
        } else if (section == Section::Ensemble && key == "lto_half_hours") {
            const bool minus = !value.empty() && value.front() == '-';
            ok = mux::detail::to_unsigned(minus ? value.substr(1) : value, 10, whole) && whole <= 24;
            e.lto_half_hours = minus ? -static_cast<int>(whole) : static_cast<int>(whole);
        } else if (section == Section::Ensemble && key == "international_table") {
            ok = mux::detail::to_unsigned(value, 10, whole) && whole <= 255;
            e.international_table = static_cast<unsigned>(whole);
        } else if (section == Section::Ensemble && key == "date_time") {
            ok = mux::detail::to_bool(value, e.date_time);
        } else if (section == Section::Ensemble && key == "reconfiguration_count") {
            ok = mux::detail::to_unsigned(value, 10, whole) && whole <= 1023;
            e.reconfiguration_count = static_cast<int>(whole);
        } else if (section == Section::Service && key == "language") {
            ok = mux::detail::to_unsigned(value, 16, whole) && whole <= 0xFF;
            e.services.back().language = static_cast<int>(whole);
        } else if (section == Section::Service && key == "programme_type") {
            ok = mux::detail::to_unsigned(value, 10, whole) && whole <= 31;
            e.services.back().programme_type = static_cast<int>(whole);
        } else if (section == Section::Service && key == "announcements") {
            ok = parse_announcement_types(value, e.services.back().announcement_support);
        } else if (section == Section::Service && key == "clusters") {
            std::string_view rest = value;
            while (ok && !rest.empty()) {
                const std::size_t comma = rest.find(',');
                ok = mux::detail::to_unsigned(mux::detail::trim(rest.substr(0, comma)), 10, whole) && whole >= 1 && whole <= 254 &&
                     e.services.back().clusters.size() < 23;
                e.services.back().clusters.push_back(static_cast<unsigned>(whole));
                rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
            }
        } else if (section == Section::Service && key == "slideshow") {
            ok = mux::detail::to_bool(value, e.services.back().slideshow);
        } else if (section == Section::SubChannel && key == "bitrate_kbps") {
            ok = mux::detail::to_unsigned(value, 10, whole) && whole <= 1728;
            e.sub_channels.back().bitrate_kbps = static_cast<unsigned>(whole);
        } else if (section == Section::SubChannel && key == "protection") {
            ok = value == "eep-a" || value == "eep-b" || value == "uep";
            e.sub_channels.back().protection = value == "eep-b" ? fic::Protection::EepB
                                               : value == "uep" ? fic::Protection::Uep
                                                                : fic::Protection::EepA;
        } else if (section == Section::SubChannel && key == "level") {
            ok = mux::detail::to_unsigned(value, 10, whole) && whole >= 1 && whole <= 5;
            e.sub_channels.back().level = static_cast<unsigned>(whole);
        } else if (section == Section::Service && key == "label") {
            e.services.back().label = std::string(value);
        } else if (section == Section::Service && key == "short_label") {
            e.services.back().short_label = std::string(value);
        } else if (section == Section::Service && key == "component") {
            // "component = <sub-channel id> dab+" or "... dab"; the first one of a service is the primary.
            const std::size_t space = value.find(' ');
            const std::string_view type =
                space == std::string_view::npos ? std::string_view() : mux::detail::trim(value.substr(space + 1));
            ok = mux::detail::to_unsigned(value.substr(0, space), 10, whole) && whole <= 63 &&
                 (type == "dab+" || type == "dab") && e.services.back().components.size() < 12;
            if (ok) {
                e.services.back().components.push_back(
                    fic::Component{static_cast<unsigned>(whole), type == "dab" ? fic::kAsctyDab : fic::kAsctyDabPlus});
            }
        } else {
            return where + "unknown key " + key;
        }
        if (!ok) {
            return where + "bad value for " + key;
        }
    }
    if (!has_ensemble) {
        return "there is no [ensemble] section";
    }
    fic::Carousel carousel;
    const std::string problem = carousel.configure(e);  // the same checks, and the room in the FIC
    if (!problem.empty()) {
        return problem;
    }
    ensemble = std::move(e);
    return std::string();
}

}  // namespace synwave::mux::dab
