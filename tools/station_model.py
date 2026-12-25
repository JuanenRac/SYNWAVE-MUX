# =============================================================================
# SYNWAVE - tools/station_model.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The streaming stations of one DAB/DAB+ multiplex: what the ensemble and a station are, what is refused (with a code a
client can put into words), how the list and the saved setups are stored and the multiplex configuration of synwave-muxd
that follows from it. No input or output besides the files of the data folder."""
from __future__ import annotations

import json
import os
import re
import shutil
import unicodedata
from pathlib import Path
from urllib.parse import urlsplit

import chain_network
from station_leveller import LEVELLERS

MAX_STATIONS = 32  # the design load; what fits also depends on the capacity units
CAPACITY_UNITS = 864
CODECS = ("dab+", "dab")
# AAC has parametric stereo and no joint or dual mono; MPEG Layer II the other way round.
CHANNEL_MODES = {"dab+": ("stereo", "mono", "parametric_stereo"), "dab": ("stereo", "joint_stereo", "dual_mono", "mono")}
EXTERNAL_KINDS = ("zmq", "tcp", "udp")  # how an encoder that this service does not start reaches the multiplexer
BITRATES = tuple(range(32, 193, 8))  # DAB+ (HE-AAC and AAC LC)
MP2_BITRATES = (64, 96, 112, 128, 160, 192)  # DAB: MPEG-1 Layer II stereo at 48 kHz
CU_PER_8K = {1: 12, 2: 8, 3: 6, 4: 4}  # DAB+: equal error protection 1-A to 4-A
# DAB (Layer II) takes unequal error protection: capacity units of each bit rate at levels 1 to 4 (EN 300 401,
# table 8). The standard has no level 1 at 112 kbit/s.
MP2_CU = {64: (70, 58, 48, 42), 80: (84, 70, 58, 52), 96: (104, 84, 70, 58), 112: (None, 104, 84, 70),
          128: (140, 116, 96, 84), 160: (168, 140, 116, 104), 192: (208, 168, 140, 116)}
SETUPS_MAX = 50
DEFAULT_BITRATE = 96
TEXT_MAX = 128  # bytes of the dynamic label
FIELDS = ("name", "label", "short_label", "url", "backup_url", "fallback_file", "text", "genre", "language", "sid",
          "bitrate_kbps", "loudness", "enabled", "logo_from_stream", "sbr", "codec", "protection", "channel_mode",
          "external_encoder", "tls_verify", "encoder", "psy_model", "leveller")
ENCODERS = ("synwave", "odr")  # what a station may ask for; "" is the general choice of the service
PSY_MODELS = ("improved", "classic", "tuned")  # of synwave-encoder; "" is its own choice, ODR-AudioEnc takes none
ODR_MONO_MAX = 144  # DAB+ in mono above this bit rate ends ODR-AudioEnc with an assertion of its library
ENSEMBLE_FIELDS = ("label", "short_label", "id", "ecc")


class StationError(ValueError):
    """Refused; `field` names what is wrong, `code` why, `params` the numbers or names of the reason."""

    def __init__(self, field: str, message: str, code: str = "invalid", **params):
        super().__init__(f"{field}: {message}")
        self.field, self.code, self.params = field, code, params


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
        raise StationError(field, f"text of at most {limit} bytes without control characters", "text", limit=limit)
    return value.strip()


def _url(data: dict, field: str) -> str:
    value = _text(data, field, 2048)
    if not value:
        return ""
    parts = urlsplit(value)
    if parts.scheme not in ("http", "https") or not parts.hostname or any(c.isspace() for c in value):
        raise StationError(field, "an http or https address", "url")
    return value


def _number(data: dict, field: str, low: int, high: int, default: int) -> int:
    value = data.get(field, default)
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise StationError(field, f"a whole number from {low} to {high}", "range", low=low, high=high)
    return value


def _flag(data: dict, field: str, default: bool) -> bool:
    value = data.get(field, default)
    if not isinstance(value, bool):
        raise StationError(field, "true or false", "boolean")
    return value


def _external(data: dict) -> str:
    """"" (off) or "zmq|tcp|udp:ADDRESS:PORT", where the multiplexer listens for an encoder of the user."""
    value = _text(data, "external_encoder", 64)
    if not value:
        return ""
    parts = value.split(":")
    if (len(parts) != 3 or parts[0] not in EXTERNAL_KINDS or not chain_network.address(parts[1])
            or not parts[2].isdigit() or not 1 <= int(parts[2]) <= 65535):
        raise StationError("external_encoder", "zmq, tcp or udp with an IPv4 address and a port, as zmq:127.0.0.1:9201",
                           "external_encoder")
    return value


def station(data: dict, ident: int) -> dict:
    """A whole station from what a person wrote; `ident` is its sub-channel number."""
    if not isinstance(data, dict):
        raise StationError("station", "an object", "object")
    unknown = sorted(set(data) - set(FIELDS) - {"id"})
    if unknown:
        raise StationError(unknown[0], "unknown field", "unknown")
    name = _text(data, "name", 64)
    if not name:
        raise StationError("name", "is required", "required")
    label = _text(data, "label", 64) or plain(name)[:16].rstrip()
    if not label or len(label) > 16 or plain(label) != label:
        raise StationError("label", "1 to 16 characters without accents", "label")
    short = _text(data, "short_label", 32) or short_of(label)
    if len(short) > 8 or not subsequence(short, label):
        raise StationError("short_label", "at most 8 characters of the label, in order", "short_label")
    url = _url(data, "url")
    fallback = _text(data, "fallback_file", 128)
    if fallback and (fallback.startswith(".") or not re.fullmatch(r"[A-Za-z0-9 _.()-]+", fallback)):
        raise StationError("fallback_file", "the name of a file of the media folder, without a path", "file_name")
    external = _external(data)
    encoder = data.get("encoder", "")
    if encoder != "" and encoder not in ENCODERS:
        raise StationError("encoder", "empty (the general one), synwave or odr", "encoder")
    psy = data.get("psy_model", "")
    if psy != "" and psy not in PSY_MODELS:
        raise StationError("psy_model", "empty, improved, classic or tuned", "psy_model")
    leveller = data.get("leveller", "")
    if leveller != "" and leveller not in LEVELLERS:
        raise StationError("leveller", "empty (the general one), synwave or loudnorm", "leveller")
    if not url and not fallback and not external:
        raise StationError("url", "an address or a fallback file is required", "no_source")
    sid = _text(data, "sid", 8).upper() or f"E{0x501 + ident:03X}"
    if not re.fullmatch(r"[0-9A-F]{4}", sid) or sid == "0000":
        raise StationError("sid", "four hexadecimal digits", "hex4")
    codec = data.get("codec", "dab+")
    if codec not in CODECS:
        raise StationError("codec", "dab+ or dab", "codec")
    bitrate = _number(data, "bitrate_kbps", 32, 192, DEFAULT_BITRATE)
    if codec == "dab+" and bitrate not in BITRATES:
        raise StationError("bitrate_kbps", "a multiple of 8 from 32 to 192", "bitrate")
    if codec == "dab" and bitrate not in MP2_BITRATES:
        raise StationError("bitrate_kbps", "DAB (MPEG Layer II, stereo) takes 64, 96, 112, 128, 160 or 192", "bitrate_dab")
    if codec == "dab" and data.get("sbr") is True:
        raise StationError("sbr", "SBR is part of DAB+ only", "sbr_dab")
    mode = data.get("channel_mode", "stereo")
    if mode not in CHANNEL_MODES[codec]:
        raise StationError("channel_mode", f"{codec} takes " + ", ".join(CHANNEL_MODES[codec]), "channel_mode")
    protection = _number(data, "protection", 1, 4, 3)
    if codec == "dab" and MP2_CU[bitrate][protection - 1] is None:
        raise StationError("protection", "DAB at this bit rate has no protection level 1", "protection_dab")
    return {"id": ident, "name": name, "label": label, "short_label": short, "url": url, "backup_url": _url(data, "backup_url"),
            "fallback_file": fallback, "text": _text(data, "text", TEXT_MAX), "genre": _number(data, "genre", 0, 31, 0),
            "language": _number(data, "language", 0, 127, 0x0A), "sid": sid, "bitrate_kbps": bitrate,
            "loudness": _flag(data, "loudness", True), "enabled": _flag(data, "enabled", True),
            "logo_from_stream": _flag(data, "logo_from_stream", True), "sbr": _flag(data, "sbr", False),
            "codec": codec, "protection": protection, "channel_mode": mode, "external_encoder": external,
            "tls_verify": _flag(data, "tls_verify", True), "encoder": encoder, "psy_model": psy,
            "leveller": leveller}


def tls_state(item: dict, hls: bool = False) -> str:
    """What the certificate check of a station covers: "none" (no https address), "verified", "address_only" (HLS: the
    written address is checked, the addresses the playlist names are not) or "off" (any certificate is accepted)."""
    secure = [url for url in (item.get("url", ""), item.get("backup_url", "")) if url.lower().startswith("https://")]
    if item.get("external_encoder") or not secure:
        return "none"
    if not item.get("tls_verify", True):
        return "off"
    if hls or any(urlsplit(url).path.lower().endswith(".m3u8") for url in secure):
        return "address_only"
    return "verified"


def ensemble(data: dict) -> dict:
    """The name and the identifiers of the multiplex from what a person wrote."""
    if not isinstance(data, dict):
        raise StationError("ensemble", "an object", "object")
    unknown = sorted(set(data) - set(ENSEMBLE_FIELDS))
    if unknown:
        raise StationError(unknown[0], "unknown field", "unknown")
    label = _text(data, "label", 64)
    if not label or len(label) > 16 or plain(label) != label:
        raise StationError("ensemble_label", "1 to 16 characters without accents", "label")
    short = _text(data, "short_label", 32) or short_of(label)
    if len(short) > 8 or not subsequence(short, label):
        raise StationError("ensemble_short_label", "at most 8 characters of the label, in order", "short_label")
    eid = _text(data, "id", 8).upper()
    if not re.fullmatch(r"[0-9A-F]{4}", eid) or eid == "0000":
        raise StationError("ensemble_id", "four hexadecimal digits", "hex4")
    ecc = _text(data, "ecc", 4).upper()
    if not re.fullmatch(r"[0-9A-F]{2}", ecc) or ecc == "00":
        raise StationError("ecc", "two hexadecimal digits", "hex2")
    return {"label": label, "short_label": short, "id": eid, "ecc": ecc}


def units(item: dict) -> int:
    """Capacity units of one station with its error protection."""
    if item.get("codec") == "dab":
        return MP2_CU[item["bitrate_kbps"]][item.get("protection", 3) - 1]
    return item["bitrate_kbps"] // 8 * CU_PER_8K[item.get("protection", 3)]


def capacity(stations: list) -> int:
    return sum(units(item) for item in stations if item["enabled"])


def check_list(stations: list) -> None:
    if len(stations) > MAX_STATIONS:
        raise StationError("station", f"at most {MAX_STATIONS} stations", "too_many", limit=MAX_STATIONS)
    seen: set = set()
    for item in stations:
        if item["sid"] in seen:
            raise StationError("sid", f"{item['sid']} is used twice", "duplicate_sid", sid=item["sid"])
        seen.add(item["sid"])
    listening: set = set()
    for item in stations:
        if item["external_encoder"]:
            kind, _, port = item["external_encoder"].split(":")
            key = ("udp" if kind == "udp" else "tcp", int(port))
            if key in listening:
                raise StationError("external_encoder", f"port {port} is used twice", "port_taken", port=int(port))
            listening.add(key)
    used = capacity(stations)
    if used > CAPACITY_UNITS:
        raise StationError("bitrate_kbps", f"the multiplex is full: {used} of {CAPACITY_UNITS} capacity units", "capacity",
                           used=used, total=CAPACITY_UNITS)


def _stations_of(document) -> list:
    """The checked stations of a stored document, in the order they are written."""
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
    return found


def write_text(path: Path, text: str) -> None:
    """A file that is read either whole, old or new."""
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(text, encoding="utf-8")
    os.replace(temporary, path)


def _write(path: Path, document: dict) -> None:
    write_text(path, json.dumps(document, indent=2, ensure_ascii=False) + "\n")


OUTPUT_FILES = ("eti", "edi")  # the outputs on disk that can be switched off


class Store:
    """The multiplex on disk, written whole or not at all: the stations in the order of the multiplex, the ensemble when a
    person has named it, the name of the saved setup it comes from, whether the output is asked to run and whether ETI and
    EDI are written to files (only what was chosen; else the settings file says)."""

    def __init__(self, path: Path):
        self.path = path
        self.stations: list = []
        self.ensemble = None
        self.setup = None
        self.output = True
        self.network = chain_network.empty()
        self.files: dict = {}
        self.encoder = ""  # the general encoder a person chose; "": the one of the settings file
        self.leveller = ""  # the same for the loudness leveller
        if path.is_file():
            document = json.loads(path.read_text(encoding="utf-8"))
            self.stations = _stations_of(document)
            if isinstance(document.get("ensemble"), dict):
                self.ensemble = ensemble(document["ensemble"])
            if isinstance(document.get("setup"), str):
                self.setup = document["setup"]
            self.output = document.get("output") is not False
            if "network" in document:
                self.network = chain_network.parse(document["network"])
            if document.get("encoder") in ENCODERS:
                self.encoder = document["encoder"]
            if document.get("leveller") in LEVELLERS:
                self.leveller = document["leveller"]
            if isinstance(document.get("files"), dict):
                self.files = {key: value for key, value in document["files"].items()
                              if key in OUTPUT_FILES and isinstance(value, bool)}

    @staticmethod
    def read(path: Path) -> list:
        return _stations_of(json.loads(path.read_text(encoding="utf-8")))

    def save(self) -> None:
        document: dict = {"stations": self.stations, "output": self.output}
        if self.ensemble is not None:
            document["ensemble"] = self.ensemble
        if self.setup is not None:
            document["setup"] = self.setup
        if self.network != chain_network.empty():
            document["network"] = self.network
        if self.files:
            document["files"] = self.files
        if self.encoder:
            document["encoder"] = self.encoder
        if self.leveller:
            document["leveller"] = self.leveller
        _write(self.path, document)

    def find(self, ident: int):
        return next((item for item in self.stations if item["id"] == ident), None)

    def add(self, data: dict) -> dict:
        taken = {item["id"] for item in self.stations}
        ident = next(number for number in range(1, 64) if number not in taken)
        entry = station({key: value for key, value in data.items() if key != "id"}, ident)
        if "sid" not in data or not data["sid"]:
            entry["sid"] = self.free_sid(entry["sid"])
        updated = [*self.stations, entry]
        check_list(updated)
        self.stations = updated
        self.save()
        return entry

    def free_sid(self, wanted: str) -> str:
        used = {item["sid"] for item in self.stations}
        number = int(wanted, 16)
        while f"{number:04X}" in used:
            number = number % 0xFFFE + 1
        return f"{number:04X}"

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
        # A new coding keeps the channel mode only when it has it too.
        if "channel_mode" not in data and merged.get("channel_mode") not in CHANNEL_MODES.get(merged.get("codec"), ()):
            merged.pop("channel_mode", None)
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

    def order(self, idents) -> None:
        """The order of the services in the multiplex: every station once."""
        if (not isinstance(idents, list) or any(isinstance(n, bool) or not isinstance(n, int) for n in idents)
                or sorted(idents) != sorted(item["id"] for item in self.stations)):
            raise StationError("ids", "every station once", "order")
        self.stations = [self.find(number) for number in idents]
        self.save()


def setup_name(value) -> str:
    """1 to 32 letters, digits, spaces and - _ . ; it does not start with a point."""
    if not isinstance(value, str) or not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9 _.-]{0,31}", value.strip()):
        raise StationError("setup", "1 to 32 letters without accents, digits, spaces and - _ .", "setup_name")
    return value.strip()


class Setups:
    """Whole multiplexes kept by name: the ensemble, the stations in their order and their logos."""

    def __init__(self, folder: Path):
        self.folder = folder

    def _path(self, name: str) -> Path:
        return self.folder / ("s-" + name.lower())

    def read(self, name: str) -> dict:
        path = self._path(setup_name(name)) / "setup.json"
        if not path.is_file():
            raise StationError("setup", f"there is no saved multiplex called {name}", "setup_missing", name=name)
        document = json.loads(path.read_text(encoding="utf-8"))
        found = document.get("ensemble")
        return {"name": str(document.get("name", name)), "stations": _stations_of(document),
                "ensemble": ensemble(found) if isinstance(found, dict) else None, "logos": path.parent / "logos"}

    def exists(self, name: str) -> bool:
        return (self._path(name) / "setup.json").is_file()

    def write(self, name: str, ensemble_of, stations: list, logos, overwrite: bool = False) -> None:
        name = setup_name(name)
        if self.exists(name):
            if not overwrite:
                raise StationError("setup", f"a multiplex called {name} is saved already", "setup_exists", name=name)
        elif len(self.list()) >= SETUPS_MAX:
            raise StationError("setup", f"at most {SETUPS_MAX} saved multiplexes", "setup_full", limit=SETUPS_MAX)
        target = self._path(name)
        kept = target / "logos"
        shutil.rmtree(kept, ignore_errors=True)
        kept.mkdir(parents=True, exist_ok=True)
        for item in stations:
            for source in ("upload", "stream"):
                picture = None if logos is None else logos / f"{item['id']}.{source}"
                if picture is not None and picture.is_file():
                    shutil.copyfile(picture, kept / picture.name)
        document: dict = {"name": name, "stations": stations}
        if ensemble_of is not None:
            document["ensemble"] = ensemble_of
        _write(target / "setup.json", document)

    def delete(self, name: str) -> None:
        self.read(name)
        shutil.rmtree(self._path(setup_name(name)))

    def list(self) -> list:
        found = []
        for path in sorted(self.folder.glob("s-*/setup.json")):
            try:
                document = json.loads(path.read_text(encoding="utf-8"))
                stations = _stations_of(document)
                found.append({"name": str(document["name"]), "stations": len(stations), "used_cu": capacity(stations)})
            except (OSError, ValueError, KeyError, TypeError):
                continue  # a damaged setup is not offered
        return found


def multiplex_text(naming: dict, stations: list) -> str:
    """multiplex.conf of synwave-muxd for the enabled stations, one sub-channel and one service each, in their order."""
    active = [item for item in stations if item["enabled"]]
    lines = ["[ensemble]", f"id = {naming['id']}", f"label = {naming['label']}", f"short_label = {naming['short_label']}",
             f"ecc = {naming['ecc']}", f"lto_half_hours = {naming['lto_half_hours']}", "international_table = 1",
             "date_time = on"]
    for item in active:
        lines += [f"[subchannel {item['id']}]", f"bitrate_kbps = {item['bitrate_kbps']}", f"level = {item.get('protection', 3)}"]
        if item.get("codec") == "dab":
            lines.append("protection = uep")
    for item in active:
        lines += [f"[service {item['sid']}]", f"label = {item['label']}", f"short_label = {item['short_label']}",
                  f"component = {item['id']} {item.get('codec', 'dab+')}", "slideshow = on", f"programme_type = {item['genre']}"]
        if item["language"]:
            lines.append(f"language = {item['language']:02X}")
    return "\n".join(lines) + "\n"
