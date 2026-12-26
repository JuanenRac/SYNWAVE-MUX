// =============================================================================
// SYNWAVE - tests/test_mux_features.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Transmission modes II to IV, the announced reconfiguration, packet mode data with its FEC and the remote control.
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "synwave/packet.hpp"
#include "synwave/service.hpp"

#include "check.hpp"

using namespace synwave::mux;
using dab::Bytes;

namespace {

fic::Ensemble example() {
    fic::Ensemble e;
    e.eid = 0x4FFF;
    e.label = "SYNWAVE Lab";
    e.sub_channels = {{1, 64, 3}, {5, 48, 1}};
    e.services = {{0x4001, "Radio One", "", {{1, fic::kAsctyDabPlus}}}, {0x4002, "Radio Two", "", {{5, fic::kAsctyDabPlus}}}};
    return e;
}

int transmission_modes() {
    for (unsigned mode = 1; mode <= 4; ++mode) {
        fic::Ensemble e = example();
        e.mode = mode;
        dab::Multiplexer mux;
        CHECK(mux.configure(e).empty());
        dab::LogicalFrame frame;
        CHECK(mux.next(frame));
        CHECK(frame.fic.size() == (mode == 3 ? 128U : 96U) && frame.mode_id == mode % 4);
        for (std::size_t at = 0; at < frame.fic.size(); at += 32) {
            std::vector<fic::Fig> figs;
            CHECK(fic::read_fib(frame.fic.data() + at, figs));
        }
        const Bytes eti = dab::write_eti_ni(frame);
        dab::LogicalFrame read;
        CHECK(eti.size() == dab::kEtiBytes && dab::read_eti_ni(eti, read));
        CHECK(read.mode_id == frame.mode_id && read.fic == frame.fic);
        edi::EdiConfig reader;
        reader.fic_bytes = static_cast<std::uint32_t>(frame.fic.size());
        const edi::ReadResult back = edi::read_frame(reader, edi::write_af(frame, 0));
        CHECK(back.ok() && back.frame.fic == frame.fic && back.frame.mode_id == frame.mode_id);
    }
    fic::Ensemble wrong = example();
    wrong.mode = 5;
    CHECK(!fic::validate(wrong).empty());
    return 0;
}

// The FIGs of type 0 of one CIF: extension, C/N and data.
struct Seen {
    unsigned change = 0;
    unsigned occurrence = 0;
    bool has_00 = false;
    std::map<unsigned, bool> next;  // extensions sent for the next configuration
};

int look(const Bytes& data, Seen& seen) {
    for (std::size_t at = 0; at < data.size(); at += 32) {
        std::vector<fic::Fig> figs;
        CHECK(fic::read_fib(data.data() + at, figs));
        for (const fic::Fig& f : figs) {
            if (f.type != 0) {
                continue;
            }
            const unsigned extension = f.data[0] & 0x1FU;
            if ((f.data[0] & 0x80U) != 0) {
                seen.next[extension] = true;
            } else if (extension == 0) {
                seen.has_00 = true;
                seen.change = f.data[3] >> 6;
                seen.occurrence = seen.change != 0 ? f.data[5] : 0;
            }
        }
    }
    return 0;
}

int reconfiguration() {
    dab::Multiplexer mux;
    CHECK(!mux.reconfigure(example()).empty());
    CHECK(mux.configure(example()).empty());
    CHECK(!mux.reconfigure(example()).empty());  // nothing changes
    fic::Ensemble other = example();
    other.eid = 0x4FFE;
    CHECK(!mux.reconfigure(other).empty());

    fic::Ensemble wanted = example();
    wanted.sub_channels = {{1, 64, 3}, {5, 64, 3}, {9, 32, 3}};
    wanted.services.push_back({0x4003, "Radio Three", "", {{9, fic::kAsctyDabPlus}}});
    CHECK(mux.reconfigure(wanted, 48).empty());
    CHECK(mux.reconfiguring() && !mux.reconfigure(wanted).empty() && !mux.update(example()).empty());
    const unsigned at = mux.switch_at();
    CHECK(at % 4 == 0 && at >= 44 && at <= 48);
    Seen before;
    dab::LogicalFrame frame;
    for (unsigned n = 0; n < at; ++n) {
        if (n == at - 2) {
            CHECK(mux.push(1, Bytes(192 * 2, 7)));  // of a sub-channel that does not change: kept across
        }
        CHECK(mux.next(frame));
        CHECK(frame.count == n && frame.streams.size() == 2);
        Seen one;
        CHECK(look(frame.fic, one) == 0);
        if (one.has_00) {
            CHECK(one.change == 3 && one.occurrence == at % 250);
        }
        before.next.insert(one.next.begin(), one.next.end());
    }
    CHECK(before.next.count(1) == 1 && before.next.count(2) == 1);
    CHECK(mux.generation() == 0);
    mux.begin_frame();
    CHECK(mux.generation() == 1 && !mux.reconfiguring());
    CHECK(mux.next(frame));
    CHECK(frame.count == at && frame.streams.size() == 3 && frame.streams[1].data.size() == 192 && frame.streams[2].sad == 96);
    Seen after;
    CHECK(look(frame.fic, after) == 0);
    CHECK(after.has_00 && after.change == 0 && after.next.empty());
    return 0;
}

// Reads the packets of a stream: every CRC, and the data groups of each address.
int unpack(const Bytes& stream, std::map<unsigned, std::vector<Bytes>>& groups, Bytes& table, unsigned& tables) {
    std::map<unsigned, Bytes> open;
    std::map<unsigned, unsigned> continuity;
    Bytes parity;
    std::size_t at = 0;
    while (at + packet::kUnit <= stream.size()) {
        const unsigned address = ((stream[at] & 3U) << 8) | stream[at + 1];
        if (address == packet::kFecAddress) {
            CHECK((stream[at] >> 2) == parity.size() / packet::kFecData);
            parity.insert(parity.end(), stream.begin() + static_cast<std::ptrdiff_t>(at + 2),
                          stream.begin() + static_cast<std::ptrdiff_t>(at + packet::kUnit));
            at += packet::kUnit;
            if (parity.size() == packet::kFecPackets * packet::kFecData) {
                CHECK(table.size() == packet::kTableBytes);
                // Each row of data followed by its parity is a word of the code: zero at alpha^0 to alpha^15.
                for (std::size_t r = 0; r < packet::kRows; ++r) {
                    for (unsigned root = 0; root < packet::kParityColumns; ++root) {
                        std::uint8_t sum = 0;
                        const std::uint8_t alpha = rs::detail::field().exp[root];
                        for (std::size_t c = 0; c < packet::kColumns + packet::kParityColumns; ++c) {
                            const std::uint8_t byte = c < packet::kColumns ? table[c * packet::kRows + r]
                                                                           : parity[(c - packet::kColumns) * packet::kRows + r];
                            sum = static_cast<std::uint8_t>(rs::detail::field().mul(sum, alpha) ^ byte);
                        }
                        CHECK(sum == 0);
                    }
                }
                table.clear();
                parity.clear();
                ++tables;
            }
            continue;
        }
        const std::size_t size = ((stream[at] >> 6) + 1U) * packet::kUnit;
        CHECK(at + size <= stream.size());
        const std::uint16_t crc = edi::crc16(stream.data() + at, size - 2);
        CHECK(stream[at + size - 2] == (crc >> 8) && stream[at + size - 1] == (crc & 0xFF));
        table.insert(table.end(), stream.begin() + static_cast<std::ptrdiff_t>(at),
                     stream.begin() + static_cast<std::ptrdiff_t>(at + size));
        if (address != 0) {
            const unsigned index = (stream[at] >> 4) & 3U;
            CHECK(continuity.count(address) == 0 || index == ((continuity[address] + 1U) & 3U));
            continuity[address] = index;
            const std::size_t useful = stream[at + 2] & 0x7FU;
            CHECK(useful <= size - packet::kOverhead);
            if ((stream[at] & 8U) != 0) {
                CHECK(open[address].empty());
            }
            open[address].insert(open[address].end(), stream.begin() + static_cast<std::ptrdiff_t>(at + 3),
                                 stream.begin() + static_cast<std::ptrdiff_t>(at + 3 + useful));
            if ((stream[at] & 4U) != 0) {
                groups[address].push_back(open[address]);
                open[address].clear();
            }
        }
        at += size;
    }
    CHECK(at == stream.size());
    return 0;
}

int packet_mode() {
    for (const bool fec : {false, true}) {
        packet::Packetiser packets(fec);
        CHECK(!packets.push(0, Bytes(1, 1)) && !packets.push(1022, Bytes(1, 1)) && !packets.push(5, Bytes()));
        std::map<unsigned, std::vector<Bytes>> sent;
        for (unsigned n = 0; n < 20; ++n) {
            const unsigned address = n % 2 == 0 ? 3U : 700U;
            Bytes group(1 + n * 61);
            for (std::size_t i = 0; i < group.size(); ++i) {
                group[i] = static_cast<std::uint8_t>(n + i);
            }
            sent[address].push_back(group);
            CHECK(packets.push(address, group));
        }
        Bytes stream;
        for (unsigned n = 0; n < 200; ++n) {
            const Bytes frame = packets.frame(96);
            CHECK(frame.size() == 96);
            stream.insert(stream.end(), frame.begin(), frame.end());
        }
        std::map<unsigned, std::vector<Bytes>> got;
        Bytes table;
        unsigned tables = 0;
        CHECK(unpack(stream, got, table, tables) == 0);
        CHECK(got == sent);
        CHECK(fec ? tables >= 4 : tables == 0);
    }
    return 0;
}

void write_text(const std::filesystem::path& file, const std::string& text) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << text;
}

int service_control() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "synwave_mux_features";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "groups");
    const std::string first = "[ensemble]\nid = 4FFF\nlabel = Control\n[subchannel 1]\nbitrate_kbps = 64\n"
                              "[subchannel 2]\nbitrate_kbps = 32\n[service 4001]\nlabel = One\ncomponent = 1 dab+\n"
                              "[service E1000001]\nlabel = Data\ncomponent = 2 packet\n"
                              "[component E1000001 0]\npacket_address = 7\ndata_type = 60\n";
    write_text(dir / "multiplex.conf", first);
    write_text(dir / "groups" / "a.bin", "a data group");
    service::ServiceConfig c;
    CHECK(!service::parse_service_config("multiplex_file = m\ncontrol_listen = 192.0.2.1:9000\n", c).empty());
    CHECK(!service::parse_service_config("multiplex_file = m\npacket.2.7 = dir:groups\n", c).empty());
    CHECK(service::parse_service_config("multiplex_file = multiplex.conf\ninput.2 = packets\npacket.2.7 = dir:groups\n"
                                        "reconfiguration = on\nreconfiguration_lead_cifs = 24\neti_file = out.eti\n", c)
              .empty());
    service::Service s;
    CHECK(s.open(c, dir.string(), 0).empty());
    CHECK(s.tick(s.next_frame_ms()));
    CHECK(s.command("show", 0).find("\"label\":\"Control\"") != std::string::npos);
    CHECK(s.command("label 4001 \"New name\"", 0) == "{\"ok\":true}\n");
    CHECK(s.command("show", 0).find("New name") != std::string::npos);
    CHECK(s.command("label 4009 x", 0).find("\"ok\":false") != std::string::npos);
    CHECK(s.command("input 1 off", 0) == "{\"ok\":true}\n");
    CHECK(s.status(0).find("\"muted\":true") != std::string::npos);
    CHECK(s.command("input 9 off", 0).find("\"ok\":false") != std::string::npos);
    CHECK(s.command("announce 1 traffic 1", 0) == "{\"ok\":true}\n");
    CHECK(s.command("announce 255 alarm 1", 0).find("\"ok\":false") != std::string::npos);  // alarm = on is not set
    CHECK(s.command("announce 1 off", 0) == "{\"ok\":true}\n");
    CHECK(s.command("nonsense", 0).find("\"ok\":false") != std::string::npos);
    CHECK(s.command("label 4001 \"open", 0).find("\"ok\":false") != std::string::npos);

    // A new sub-channel and another bit rate, announced and made while running.
    write_text(dir / "multiplex.conf", first + "[subchannel 3]\nbitrate_kbps = 48\n[service 4002]\nlabel = Two\ncomponent = 3 dab+\n");
    CHECK(s.command("reload", 0).find("\"reconfiguring\":true") != std::string::npos);
    for (unsigned n = 0; n < 40; ++n) {
        CHECK(s.tick(s.next_frame_ms()));
    }
    CHECK(s.status(0).find("\"reconfigurations\":1") != std::string::npos);
    CHECK(s.inputs().size() == 3);

    // The packets of the folder went out.
    std::ifstream eti(dir / "out.eti", std::ios::binary);
    Bytes frame(dab::kEtiBytes);
    Bytes stream;
    while (eti.read(reinterpret_cast<char*>(frame.data()), static_cast<std::streamsize>(frame.size()))) {
        dab::LogicalFrame read;
        CHECK(dab::read_eti_ni(frame, read));
        stream.insert(stream.end(), read.streams[1].data.begin(), read.streams[1].data.end());
    }
    std::map<unsigned, std::vector<Bytes>> groups;
    Bytes table;
    unsigned tables = 0;
    CHECK(unpack(stream, groups, table, tables) == 0);
    const std::string expected = "a data group";
    CHECK(!groups[7].empty() && groups[7].front() == Bytes(expected.begin(), expected.end()));
    std::filesystem::remove_all(dir);
    return 0;
}

}  // namespace

int main() {
    return transmission_modes() != 0 || reconfiguration() != 0 || packet_mode() != 0 || service_control() != 0 ? 1 : 0;
}
