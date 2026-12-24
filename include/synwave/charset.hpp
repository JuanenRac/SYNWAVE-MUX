// =============================================================================
// SYNWAVE - include/synwave/charset.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace synwave::mux::charset {

// The text of the labels of a DAB ensemble. A label of FIG type 1 uses the Complete EBU Latin based repertoire
// (ETSI TS 101 756, annex C); an extended label of FIG type 2 is UTF-8 or UTF-16 (ETSI EN 300 401, clause 5.2.2.3, and
// ETSI TS 103 176, clause 8.3 for the text control field). Configuration files are UTF-8.

// Unicode code point of each code of the repertoire; 0 for the codes that are reserved (0x00 pads a label).
inline constexpr std::uint16_t kEbuLatin[256] = {
    0x0000, 0x0118, 0x012E, 0x0172, 0x0102, 0x0116, 0x010E, 0x0218,
    0x021A, 0x010A, 0x0000, 0x0000, 0x0120, 0x0139, 0x017B, 0x0143,
    0x0105, 0x0119, 0x012F, 0x0173, 0x0103, 0x0117, 0x010F, 0x0219,
    0x021B, 0x010B, 0x0147, 0x011A, 0x0121, 0x013A, 0x017C, 0x0000,
    0x0020, 0x0021, 0x0022, 0x0023, 0x0142, 0x0025, 0x0026, 0x0027,
    0x0028, 0x0029, 0x002A, 0x002B, 0x002C, 0x002D, 0x002E, 0x002F,
    0x0030, 0x0031, 0x0032, 0x0033, 0x0034, 0x0035, 0x0036, 0x0037,
    0x0038, 0x0039, 0x003A, 0x003B, 0x003C, 0x003D, 0x003E, 0x003F,
    0x0040, 0x0041, 0x0042, 0x0043, 0x0044, 0x0045, 0x0046, 0x0047,
    0x0048, 0x0049, 0x004A, 0x004B, 0x004C, 0x004D, 0x004E, 0x004F,
    0x0050, 0x0051, 0x0052, 0x0053, 0x0054, 0x0055, 0x0056, 0x0057,
    0x0058, 0x0059, 0x005A, 0x005B, 0x016E, 0x005D, 0x0141, 0x005F,
    0x0104, 0x0061, 0x0062, 0x0063, 0x0064, 0x0065, 0x0066, 0x0067,
    0x0068, 0x0069, 0x006A, 0x006B, 0x006C, 0x006D, 0x006E, 0x006F,
    0x0070, 0x0071, 0x0072, 0x0073, 0x0074, 0x0075, 0x0076, 0x0077,
    0x0078, 0x0079, 0x007A, 0x00AB, 0x016F, 0x00BB, 0x013D, 0x0126,
    0x00E1, 0x00E0, 0x00E9, 0x00E8, 0x00ED, 0x00EC, 0x00F3, 0x00F2,
    0x00FA, 0x00F9, 0x00D1, 0x00C7, 0x015E, 0x00DF, 0x00A1, 0x0178,
    0x00E2, 0x00E4, 0x00EA, 0x00EB, 0x00EE, 0x00EF, 0x00F4, 0x00F6,
    0x00FB, 0x00FC, 0x00F1, 0x00E7, 0x015F, 0x011F, 0x0131, 0x00FF,
    0x0136, 0x0145, 0x00A9, 0x0122, 0x011E, 0x011B, 0x0148, 0x0151,
    0x0150, 0x20AC, 0x00A3, 0x0024, 0x0100, 0x0112, 0x012A, 0x016A,
    0x0137, 0x0146, 0x013B, 0x0123, 0x013C, 0x0130, 0x0144, 0x0171,
    0x0170, 0x00BF, 0x013E, 0x00B0, 0x0101, 0x0113, 0x012B, 0x016B,
    0x00C1, 0x00C0, 0x00C9, 0x00C8, 0x00CD, 0x00CC, 0x00D3, 0x00D2,
    0x00DA, 0x00D9, 0x0158, 0x010C, 0x0160, 0x017D, 0x00D0, 0x013F,
    0x00C2, 0x00C4, 0x00CA, 0x00CB, 0x00CE, 0x00CF, 0x00D4, 0x00D6,
    0x00DB, 0x00DC, 0x0159, 0x010D, 0x0161, 0x017E, 0x0111, 0x0140,
    0x00C3, 0x00C5, 0x00C6, 0x0152, 0x0177, 0x00DD, 0x00D5, 0x00D8,
    0x00DE, 0x014A, 0x0154, 0x0106, 0x015A, 0x0179, 0x0164, 0x00F0,
    0x00E3, 0x00E5, 0x00E6, 0x0153, 0x0175, 0x00FD, 0x00F5, 0x00F8,
    0x00FE, 0x014B, 0x0155, 0x0107, 0x015B, 0x017A, 0x0165, 0x0127};

// Code points of UTF-8 text. False for anything that is not well formed UTF-8 (overlong forms and surrogates included).
inline bool decode_utf8(std::string_view text, std::u32string& out) {
    std::u32string points;
    std::size_t at = 0;
    while (at < text.size()) {
        const auto first = static_cast<std::uint8_t>(text[at]);
        std::size_t length = 1;
        std::uint32_t point = first;
        std::uint32_t lowest = 0;
        if ((first & 0xE0U) == 0xC0U) {
            length = 2;
            point = first & 0x1FU;
            lowest = 0x80;
        } else if ((first & 0xF0U) == 0xE0U) {
            length = 3;
            point = first & 0x0FU;
            lowest = 0x800;
        } else if ((first & 0xF8U) == 0xF0U) {
            length = 4;
            point = first & 0x07U;
            lowest = 0x10000;
        } else if (first >= 0x80U) {
            return false;
        }
        if (length > text.size() - at) {
            return false;
        }
        for (std::size_t i = 1; i < length; ++i) {
            const auto next = static_cast<std::uint8_t>(text[at + i]);
            if ((next & 0xC0U) != 0x80U) {
                return false;
            }
            point = (point << 6) | (next & 0x3FU);
        }
        if (point < lowest || point > 0x10FFFF || (point >= 0xD800 && point <= 0xDFFF)) {
            return false;
        }
        points.push_back(static_cast<char32_t>(point));
        at += length;
    }
    out = std::move(points);
    return true;
}

// The code of a character in the EBU Latin repertoire, or -1.
constexpr int ebu_code(char32_t point) {
    if (point == 0) {
        return -1;
    }
    for (int code = 0; code < 256; ++code) {
        if (kEbuLatin[code] == point) {
            return code;
        }
    }
    return -1;
}

// The bytes of a UTF-8 text in EBU Latin. False when a character is not in the repertoire.
inline bool to_ebu(std::string_view text, std::vector<std::uint8_t>& out) {
    std::u32string points;
    if (!decode_utf8(text, points)) {
        return false;
    }
    std::vector<std::uint8_t> bytes;
    for (const char32_t point : points) {
        const int code = ebu_code(point);
        if (code < 0) {
            return false;
        }
        bytes.push_back(static_cast<std::uint8_t>(code));
    }
    out = std::move(bytes);
    return true;
}

// The text control field of an extended label (ETSI TS 103 176, figure 5): bit 3 both writing directions, bit 2 base
// direction right to left, bit 1 characters whose shape depends on their neighbours, bit 0 combining characters. Found
// from the blocks the characters are in, which covers Latin, Greek, Cyrillic, Hebrew, Arabic, Indic and Thai text.
inline unsigned text_control(const std::u32string& points) {
    const auto in = [](char32_t c, char32_t from, char32_t to) { return c >= from && c <= to; };
    bool left = false;
    bool right = false;
    bool first_right = false;
    bool contextual = false;
    bool combining = false;
    for (const char32_t c : points) {
        const bool rtl = in(c, 0x0590, 0x08FF) || in(c, 0xFB1D, 0xFDFF) || in(c, 0xFE70, 0xFEFF);
        const bool ltr = !rtl && (in(c, 'A', 'Z') || in(c, 'a', 'z') || in(c, 0x00C0, 0x058F) || in(c, 0x0900, 0x1FFF) ||
                                  in(c, 0x3040, 0x9FFF) || in(c, 0xAC00, 0xD7AF));
        if ((rtl || ltr) && !left && !right) {
            first_right = rtl;
        }
        left = left || ltr;
        right = right || rtl;
        contextual = contextual || in(c, 0x0600, 0x06FF) || in(c, 0x0750, 0x077F) || in(c, 0x08A0, 0x08FF) ||
                     in(c, 0x0900, 0x0DFF);
        combining = combining || in(c, 0x0300, 0x036F) || in(c, 0x1AB0, 0x1AFF) || in(c, 0x1DC0, 0x1DFF) ||
                    in(c, 0x20D0, 0x20FF) || in(c, 0xFE20, 0xFE2F) || in(c, 0x0591, 0x05C7) || in(c, 0x064B, 0x065F) ||
                    in(c, 0x0900, 0x0903) || in(c, 0x093A, 0x094F) || c == 0x0E31 || in(c, 0x0E34, 0x0E3A) ||
                    in(c, 0x0E47, 0x0E4E);
    }
    return (left && right ? 0x8U : 0U) | (first_right ? 0x4U : 0U) | (contextual ? 0x2U : 0U) | (combining ? 0x1U : 0U);
}

// An extended label as it is transmitted: UTF-8 or UTF-16, whichever is shorter.
struct Extended {
    std::vector<std::uint8_t> bytes;
    bool utf16 = false;
    unsigned characters = 0;
    unsigned control = 0;
};

constexpr std::size_t kExtendedCharacters = 16;
constexpr std::size_t kExtendedBytes = 32;

// False when the text is not UTF-8, is empty, has control characters, more than 16 characters or more than 32 bytes in
// both encodings. UTF-16 is only used when every character is in the Basic Multilingual Plane.
inline bool encode_extended(std::string_view text, Extended& out) {
    std::u32string points;
    if (!decode_utf8(text, points) || points.empty() || points.size() > kExtendedCharacters) {
        return false;
    }
    bool basic = true;
    for (const char32_t c : points) {
        if (c < 0x20 || (c >= 0x7F && c <= 0x9F)) {
            return false;
        }
        basic = basic && c <= 0xFFFF;
    }
    Extended result;
    result.characters = static_cast<unsigned>(points.size());
    result.control = text_control(points);
    result.utf16 = basic && points.size() * 2 < text.size();
    if (result.utf16) {
        for (const char32_t c : points) {
            result.bytes.push_back(static_cast<std::uint8_t>(c >> 8));
            result.bytes.push_back(static_cast<std::uint8_t>(c & 0xFF));
        }
    } else {
        result.bytes.assign(text.begin(), text.end());
    }
    if (result.bytes.size() > kExtendedBytes) {
        return false;
    }
    out = std::move(result);
    return true;
}

}  // namespace synwave::mux::charset
