// =============================================================================
// SYNWAVE - include/synwave/fic_model.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace synwave::mux::fic {

// What the Fast Information Channel of an ensemble can describe (ETSI EN 300 401; service following and announcements as
// ETSI TS 103 176 asks).

// Error protection of a sub-channel (clause 11.3): equal, set A or set B, or unequal.
enum class Protection { EepA, EepB, Uep };

struct SubChannel {
    unsigned id = 0;            // 0 to 63
    unsigned bitrate_kbps = 0;  // multiple of 8; of 32 with set B; one of table 8 with unequal protection
    unsigned level = 3;         // protection level 1 to 4, or 1 to 5 with unequal protection
    Protection protection = Protection::EepA;
    unsigned fec_scheme = 0;    // FIG 0/14 of a packet mode sub-channel: 0 none, 1 the scheme of clause 5.3.5
};

// A service component. The first one of a service is the primary; its position is its SCIdS (0 to 15).
struct Component {
    unsigned subchannel_id = 0;
    unsigned ascty = 63;              // audio service component type (63 DAB+, 0 DAB); not used in packet mode
    bool packet = false;              // packet mode data (FIG 0/3); the sub-channel carries packets made elsewhere
    int scid = -1;                    // packet mode: service component identifier, 0 to 4095; -1 is given one
    unsigned packet_address = 1;      // packet mode: 1 to 1023
    unsigned dscty = 60;              // packet mode: data service component type (60 is MOT)
    bool data_groups = true;          // packet mode: transported in MSC data groups
    int user_application = -1;        // packet mode: user application type of FIG 0/13; -1 not sent
    std::string label = {};           // FIG 1/4 of a secondary component
    std::string short_label = {};
    std::string extended_label = {};  // FIG 2/4, UTF-8
    std::string extended_short = {};
    int language = -1;                // FIG 0/5 of a secondary or packet component; -1 not sent
};

struct Service {
    std::uint32_t sid = 0;              // 16 bits for programme services, 32 bits (above FFFF) for data services
    std::string label;                  // UTF-8, characters of the EBU Latin repertoire
    std::string short_label;
    std::vector<Component> components;  // the first one is the primary
    int language = -1;                  // FIG 0/5 code of ETSI TS 101 756 for the primary component; -1 not sent
    int programme_type = -1;            // FIG 0/17 international code 0 to 31; -1 not sent
    unsigned announcement_support = 0;  // FIG 0/18 flags; 0 not sent
    std::vector<unsigned> clusters = {};  // announcement clusters 1 to 254
    bool slideshow = false;             // FIG 0/13: MOT slideshow in the X-PAD of the primary component
    std::string extended_label = {};    // FIG 2/1 or 2/5, UTF-8
    std::string extended_short = {};
    unsigned ecc = 0;                   // extended country code when it is not that of the ensemble; 0 the same
};

// An identifier of a linkage set: a DAB SId, an RDS PI code or a DRM service identifier (24 bits).
struct LinkId {
    std::uint32_t id = 0;
    unsigned ecc = 0;  // 0 is that of the ensemble
};

// A linkage set of FIG 0/6 (ETSI TS 103 176, clause 5.2): services that carry the same (hard) or related (soft) content.
struct Linkage {
    unsigned lsn = 0;  // linkage set number, 1 to 4095
    bool active = true;
    bool hard = true;
    std::uint32_t key = 0;  // the SId of the service of this ensemble
    std::vector<LinkId> dab = {};  // other DAB services, in the order: this ensemble, adjacent ones, the rest
    std::vector<LinkId> fm = {};   // RDS PI codes
    std::vector<LinkId> drm = {};
};

enum class Bearer { Dab, Fm, Drm, Amss };

// The frequencies of one ensemble or service (FIG 0/21).
struct FrequencyList {
    Bearer bearer = Bearer::Dab;
    std::uint32_t id = 0;  // EId, RDS PI code, DRM or AMSS service identifier (24 bits)
    std::vector<std::uint32_t> khz = {};
    bool continuity = false;
    bool adjacent = true;   // DAB: a geographically adjacent area
    int other = -1;         // the OE flag; -1 is worked out from the ensemble
};

// The other ensembles that carry a service (FIG 0/24).
struct OtherService {
    std::uint32_t sid = 0;
    std::vector<std::uint16_t> eids = {};
};

// Change of a service component announced ahead (FIG 0/20).
enum class ChangeKind { Moved = 0, Added = 1, Removed = 2, RemovedEverywhere = 3 };

struct ServiceChange {
    std::uint32_t sid = 0;
    unsigned scids = 0;
    ChangeKind kind = ChangeKind::Added;
    bool part_time = false;
    int mjd = -1;  // modified Julian date of the change; -1: date and time not given
    unsigned hours = 0;
    unsigned minutes = 0;
    unsigned seconds = 0;
    std::uint32_t transfer_sid = 0;  // 0 not given
    unsigned transfer_eid = 0;       // 0 not given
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
    int reconfiguration_count = -1;    // FIG 0/7, 0 to 1023; -1 not sent unless alarm announcements are enabled
    std::string extended_label = {};   // FIG 2/0, UTF-8
    std::string extended_short = {};
    bool extended_character_flags = false;  // the older FIG 2 form, with a character flag field for the short label
    std::vector<Linkage> linkages = {};
    std::vector<FrequencyList> frequencies = {};
    std::vector<OtherService> other_services = {};
    std::vector<ServiceChange> changes = {};
    unsigned mode = 1;  // transmission mode, 1 to 4; only mode III has a larger FIC (128 bytes each CIF)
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
constexpr unsigned kUserAppTpeg = 0x004;
constexpr unsigned kUserAppSpi = 0x007;
constexpr unsigned kUserAppJournaline = 0x44A;
constexpr unsigned kAlarmCluster = 255;  // exclusive to alarm announcements
constexpr unsigned kAlarmFlag = 0x0001;

}  // namespace synwave::mux::fic
