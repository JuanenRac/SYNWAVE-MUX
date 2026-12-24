# =============================================================================
# SYNWAVE - tools/station_model.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The streaming stations of one DAB+ multiplex: what a station is, what is refused, how it is stored and the multiplex
configuration of synwave-muxd that follows from the list. No input or output besides the store file."""
from __future__ import annotations

import json
import os
import re
import unicodedata
from pathlib import Path
from urllib.parse import urlsplit

MAX_STATIONS = 16
CAPACITY_UNITS = 864
BITRATES = (32, 40, 48, 56, 64, 72, 80, 88, 96, 112, 128, 144, 160, 176, 192)
DEFAULT_BITRATE = 96
TEXT_MAX = 128  # bytes of the dynamic label
FIELDS = ("name", "label", "short_label", "url", "backup_url", "fallback_file", "text", "genre", "language", "sid",
          "bitrate_kbps", "loudness", "enabled", "logo_from_stream", "sbr")


class StationError(ValueError):
    """Refused; `field` names what is wrong."""

    def __init__(self, field: str, message: str):
        super().__init__(f"{field}: {message}")
        self.field = field


def plain(text: str) -> str:
    """The characters that have the same code in ASCII and in the EBU Latin repertoire; accents are dropped."""
    decomposed = unicodedata.normalize("NFKD", text)
    kept = "".join(c for c in decomposed if not unicodedata.combining(c) and " " <= c <= "~" and c not in "$^`~")
    return " ".join(kept.split())


def subsequence(short: str, label: str) -> bool:
    at = 0
    for letter in short:
        at = label.find(letter, at)
        if at < 0:
            return False
        at += 1
    return True


def short_of(label: str) -> str:
    """Up to eight characters of the label, in order: the label itself when it fits, else whole words, else its start."""
    if len(label) <= 8:
        return label
    words = label.split(" ")
    while len(words) > 1 and len(" ".join(words)) > 8:
        words.pop()
    return " ".join(words)[:8].rstrip()


def _text(data: dict, field: str, limit: int) -> str:
    value = data.get(field, "")
    if value is None:
        return ""
    if not isinstance(value, str) or len(value.encode("utf-8", "replace")) > limit or any(ord(c) < 32 for c in value):
        raise StationError(field, f"text of at most {limit} bytes without control characters")
    return value.strip()


def _url(data: dict, field: str) -> str:
    value = _text(data, field, 2048)
    if not value:
        return ""
    parts = urlsplit(value)
    if parts.scheme not in ("http", "https") or not parts.hostname or any(c.isspace() for c in value):
        raise StationError(field, "an http or https address")
    return value


def _number(data: dict, field: str, low: int, high: int, default: int) -> int:
    value = data.get(field, default)
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise StationError(field, f"a whole number from {low} to {high}")
    return value


def _flag(data: dict, field: str, default: bool) -> bool:
    value = data.get(field, default)
    if not isinstance(value, bool):
        raise StationError(field, "true or false")
    return value


def station(data: dict, ident: int) -> dict:
    """A whole station from what a person wrote; `ident` is its sub-channel number."""
    if not isinstance(data, dict):
        raise StationError("station", "an object")
    unknown = sorted(set(data) - set(FIELDS) - {"id"})
    if unknown:
        raise StationError(unknown[0], "unknown field")
    name = _text(data, "name", 64)
    if not name:
        raise StationError("name", "is required")
    label = _text(data, "label", 64) or plain(name)[:16].rstrip()
    if not label or len(label) > 16 or plain(label) != label:
        raise StationError("label", "1 to 16 characters without accents")
    short = _text(data, "short_label", 32) or short_of(label)
    if len(short) > 8 or not subsequence(short, label):
        raise StationError("short_label", "at most 8 characters of the label, in order")
    url = _url(data, "url")
    fallback = _text(data, "fallback_file", 128)
    if fallback and (fallback.startswith(".") or not re.fullmatch(r"[A-Za-z0-9 _.()-]+", fallback)):
        raise StationError("fallback_file", "the name of a file of the media folder, without a path")
    if not url and not fallback:
        raise StationError("url", "an address or a fallback file is required")
    sid = _text(data, "sid", 8).upper() or f"E{0x501 + ident:03X}"
    if not re.fullmatch(r"[0-9A-F]{4}", sid) or sid == "0000":
        raise StationError("sid", "four hexadecimal digits")
    bitrate = _number(data, "bitrate_kbps", 32, 192, DEFAULT_BITRATE)
    if bitrate not in BITRATES:
        raise StationError("bitrate_kbps", "a multiple of 8 from 32 to 192")
    return {"id": ident, "name": name, "label": label, "short_label": short, "url": url, "backup_url": _url(data, "backup_url"),
            "fallback_file": fallback, "text": _text(data, "text", TEXT_MAX), "genre": _number(data, "genre", 0, 31, 0),
            "language": _number(data, "language", 0, 127, 0x0A), "sid": sid, "bitrate_kbps": bitrate,
            "loudness": _flag(data, "loudness", True), "enabled": _flag(data, "enabled", True),
            "logo_from_stream": _flag(data, "logo_from_stream", True), "sbr": _flag(data, "sbr", False)}


def capacity(stations: list) -> int:
    """Capacity units with equal error protection 3-A: six for every 8 kbit/s."""
    return sum(item["bitrate_kbps"] // 8 * 6 for item in stations if item["enabled"])


def check_list(stations: list) -> None:
    if len(stations) > MAX_STATIONS:
        raise StationError("station", f"at most {MAX_STATIONS} stations")
    seen: set = set()
    for item in stations:
        if item["sid"] in seen:
            raise StationError("sid", f"{item['sid']} is used twice")
        seen.add(item["sid"])
    used = capacity(stations)
    if used > CAPACITY_UNITS:
        raise StationError("bitrate_kbps", f"the multiplex is full: {used} of {CAPACITY_UNITS} capacity units")


class Store:
    """The stations on disk, written whole or not at all."""

    def __init__(self, path: Path):
        self.path = path
        self.stations: list = []
        if path.is_file():
            self.stations = self.read(path)

    @staticmethod
    def read(path: Path) -> list:
        document = json.loads(path.read_text(encoding="utf-8"))
        entries = document.get("stations") if isinstance(document, dict) else None
        if not isinstance(entries, list):
            raise StationError("stations", "a list")
        found: list = []
        for position, entry in enumerate(entries):
            ident = entry.get("id", position + 1) if isinstance(entry, dict) else position + 1
            if isinstance(ident, bool) or not isinstance(ident, int) or not 1 <= ident <= 63:
                raise StationError("id", "a whole number from 1 to 63")
            if any(item["id"] == ident for item in found):
                raise StationError("id", f"{ident} is used twice")
            found.append(station(entry, ident))
        check_list(found)
        return sorted(found, key=lambda item: item["id"])

    def save(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        temporary = self.path.with_name(self.path.name + ".tmp")
        temporary.write_text(json.dumps({"stations": self.stations}, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        os.replace(temporary, self.path)

    def find(self, ident: int):
        return next((item for item in self.stations if item["id"] == ident), None)

    def add(self, data: dict) -> dict:
        taken = {item["id"] for item in self.stations}
        ident = next(number for number in range(1, 64) if number not in taken)
        entry = station({key: value for key, value in data.items() if key != "id"}, ident)
        updated = sorted([*self.stations, entry], key=lambda item: item["id"])
        check_list(updated)
        self.stations = updated
        self.save()
        return entry

    def change(self, ident: int, data: dict) -> dict:
        before = self.find(ident)
        if before is None:
            raise KeyError(ident)
        merged = {**before, **data}
        # A new name gives new labels unless they were written too.
        if "name" in data and data["name"] != before["name"]:
            for key in ("label", "short_label"):
                if key not in data:
                    merged.pop(key)
        elif "label" in data and "short_label" not in data:
            merged.pop("short_label")
        entry = station({key: value for key, value in merged.items() if key != "id"}, ident)
        updated = [entry if item["id"] == ident else item for item in self.stations]
        check_list(updated)
        self.stations = updated
        self.save()
        return entry

    def remove(self, ident: int) -> None:
        if self.find(ident) is None:
            raise KeyError(ident)
        self.stations = [item for item in self.stations if item["id"] != ident]
        self.save()


def multiplex_text(ensemble: dict, stations: list) -> str:
    """multiplex.conf of synwave-muxd for the enabled stations, one DAB+ sub-channel and one service each."""
    active = [item for item in stations if item["enabled"]]
    lines = ["[ensemble]", f"id = {ensemble['id']}", f"label = {ensemble['label']}", f"short_label = {ensemble['short_label']}",
             f"ecc = {ensemble['ecc']}", f"lto_half_hours = {ensemble['lto_half_hours']}", "international_table = 1",
             "date_time = on"]
    for item in active:
        lines += [f"[subchannel {item['id']}]", f"bitrate_kbps = {item['bitrate_kbps']}", "level = 3"]
    for item in active:
        lines += [f"[service {item['sid']}]", f"label = {item['label']}", f"short_label = {item['short_label']}",
                  f"component = {item['id']} dab+", "slideshow = on", f"programme_type = {item['genre']}"]
        if item["language"]:
            lines.append(f"language = {item['language']:02X}")
    return "\n".join(lines) + "\n"
