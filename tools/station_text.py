# =============================================================================
# SYNWAVE - tools/station_text.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The text a stream sends (ICY titles, Ogg comments): read whatever its character set, and made into a dynamic label that
a DAB receiver can show. The text is untrusted."""
from __future__ import annotations

import html
import unicodedata

LABEL_MAX = 128  # characters; in the EBU Latin set each takes one byte

# The Complete EBU Latin based repertoire (ETSI TS 101 756, annex C), without its control codes.
EBU_LATIN = frozenset(
    " !\"#ł%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[Ů]Ł_Ąabcdefghijklmnopqrstuvwxyz«ů»ĽĦ"
    "ĘĮŲĂĖĎȘȚĊĠĹŻŃąęįųăėďșțċŇĚġĺż"
    "áàéèíìóòúùÑÇŞß¡ŸâäêëîïôöûüñçşğıÿĶŅ©ĢĞěňőŐ€£$ĀĒĪŪķņĻģļİńűŰ¿ľ°āēīū"
    "ÁÀÉÈÍÌÓÒÚÙŘČŠŽÐĿÂÄÊËÎÏÔÖÛÜřčšžđŀÃÅÆŒŷÝÕØÞŊŔĆŚŹŤðãåæœŵýõøþŋŕćśźťħ")

# Punctuation that has no code of its own and a plain form that has.
PLAIN = {"‘": "'", "’": "'", "‚": "'", "‛": "'", "′": "'", "´": "'", "`": "'", "“": '"', "”": '"', "„": '"', "″": '"',
         "‐": "-", "‑": "-", "‒": "-", "–": "-", "—": "-", "―": "-", "−": "-", "…": "...", "•": "-", "·": "-", "×": "x",
         "⁄": "/", "～": "-", "〜": "-", "{": "(", "}": ")", "|": "/", "\\": "/", "^": "'", "~": "-", "Đ": "Ð"}


def decode(raw: bytes) -> str:
    """UTF-8, else the Windows form of ISO Latin 1; UTF-8 that was encoded twice is put back."""
    if raw.startswith(b"\xef\xbb\xbf"):
        raw = raw[3:]
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        text = "".join(bytes([byte]).decode("cp1252", "replace") for byte in raw).replace("\ufffd", " ")
    if any(mark in text for mark in ("Ã", "Â", "â€")):
        try:
            text = text.encode("cp1252").decode("utf-8")
        except UnicodeError:
            pass
    return text


def clean(text: str) -> str:
    """One line: character references read, control and format characters become spaces."""
    text = html.unescape(text[:1024])
    text = "".join(c if c.isprintable() else " " for c in unicodedata.normalize("NFC", text))
    return " ".join(text.split())[:256]


def stream_text(raw: bytes) -> str:
    return clean(decode(raw))


def dab_label(text: str) -> str:
    """The text in the EBU Latin repertoire, at most 128 characters, cut between words. A character without a code loses its
    accent or takes a plain form, else it is left out. Empty when no letter or digit of the text is left (a title in another
    script), so that the caller shows something else. It never starts with '#', which the PAD encoder reads as its own."""
    kept = []
    lost = 0
    for character in unicodedata.normalize("NFC", text):
        if character in EBU_LATIN:
            kept.append(character)
        elif character in PLAIN:
            kept.append(PLAIN[character])
        elif character.isspace():
            kept.append(" ")
        else:
            plain = "".join(c for c in unicodedata.normalize("NFKD", character) if c in EBU_LATIN)
            kept.append(plain)
            lost += not plain and character.isalnum()
    label = " ".join("".join(kept).split()).lstrip("# ")
    readable = sum(c.isalnum() for c in label)
    if not readable or lost > readable:
        return ""
    if len(label) > LABEL_MAX:
        cut = label[: LABEL_MAX + 1].rfind(" ")
        label = label[: cut if cut > LABEL_MAX // 2 else LABEL_MAX].rstrip()
    return label


class OggTitles:
    """Takes the title out of an Ogg stream (Vorbis or Opus comments), which carries no ICY metadata. A chained stream
    sends new comments for each programme item. `found` gets the title."""

    PACKET_MAX = 65536

    def __init__(self, found):
        self.found = found
        self.data = bytearray()
        self.packet = bytearray()
        self.broken = False  # the packet in hand is too long to be a comment

    def feed(self, piece: bytes) -> None:
        self.data += piece
        while True:
            at = self.data.find(b"OggS")
            if at < 0:
                del self.data[:-3]
                return
            del self.data[:at]
            if len(self.data) < 27 or len(self.data) < 27 + self.data[26]:
                return
            table = self.data[27: 27 + self.data[26]]
            position = 27 + len(table)
            end = position + sum(table)
            if len(self.data) < end:
                return
            if not self.data[5] & 1:  # not the rest of an earlier packet
                self.packet.clear()
                self.broken = False
            for length in table:
                if not self.broken:
                    self.packet += self.data[position: position + length]
                    self.broken = len(self.packet) > self.PACKET_MAX
                position += length
                if length < 255:
                    if not self.broken:
                        self._packet(bytes(self.packet))
                    self.packet.clear()
                    self.broken = False
            del self.data[:end]

    def _packet(self, packet: bytes) -> None:
        if packet.startswith(b"OpusTags"):
            at = 8
        elif packet.startswith(b"\x03vorbis"):
            at = 7
        else:
            return

        def number() -> int:
            nonlocal at
            value = int.from_bytes(packet[at: at + 4], "little")
            at += 4
            return value

        length = number()  # the name of the encoder
        at += length
        tags: dict = {}
        for _ in range(min(number(), 256)):
            length = number()
            if at + length > len(packet):
                break
            key, _, value = packet[at: at + length].partition(b"=")
            tags[key.upper()] = stream_text(bytes(value))
            at += length
        self.found(" - ".join(part for part in (tags.get(b"ARTIST", ""), tags.get(b"TITLE", "")) if part))
