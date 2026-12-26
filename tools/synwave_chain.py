#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tools/synwave_chain.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The DAB chain as one service: synwave-muxd and one synwave-encoderd for each sub-channel that needs one.

    python3 synwave_chain.py --config chain.conf [--check]

It writes the settings of both programs from one file and the multiplex configuration, starts them, starts again any that
ends or stops counting frames, and writes what they report to one statistics file. With apply_file set (off by default) it
also takes a new multiplex configuration from that file: it is checked first, the programs are started again with it, and
the one before comes back when they do not run. A source `aac:` or `mp2:` is real audio (a file, a stream, a sound card)
that synwave-encoderd codes, with ffmpeg where needed (tools/chain_audio.py). It needs Python 3.9 or later. Nothing is
coded here, nothing is transmitted and no radio is driven. See docs/RUNNING.md.
"""
from __future__ import annotations

import datetime
import hashlib
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import chain_audio
import chain_cpu  # noqa: E402
import chain_network  # noqa: E402

SCHEMA_VERSION = "1.3"
STATUS_MS = 500  # how often the programs write their state
LEVELS_STALE_S = 1.0  # a level meter file older than this is not believed
STABLE_S = 60.0  # running this long, the next restart waits the first delay again
STOP_WAIT_S = 5.0

# Keys of synwave-muxd that this service writes itself, or that would end a service that has to keep running.
MANAGED_MUX_KEYS = ("multiplex_file", "status_file", "status_interval_ms", "pace", "max_frames", "start_time")
OUTPUT_FILE_KEYS = ("eti_file", "edi_file", "iq_file")
APPLY_REQUEST_MAX = 192 * 1024  # bytes of the request file
MULTIPLEX_MAX = 64 * 1024  # bytes of a multiplex configuration sent to be applied
REQUEST_MAX_AGE_S = 60.0  # an older request is not acted on: whoever sent it stopped waiting
TRIAL_FRAMES = 50  # logical frames the multiplexer has to make with a new configuration (1.2 s of signal)
DETAIL_MAX = 200
# Sources that are an EDI input of synwave-muxd, fed by an encoder that this service does not start.
NETWORK_SOURCES = ("tcp", "udp", "zmq")
# channel_mode of synwave-encoderd; which of them a source and a bit rate can take is for that program to say (--check).
CHANNEL_MODES = ("auto", "mono", "stereo", "joint_stereo", "dual_mono", "parametric_stereo")
# Sources that a synwave-encoderd of this service feeds.
CODED_SOURCES = ("silence", "external") + chain_audio.CODECS


class ConfigError(Exception):
    pass


def settings_lines(text: str):
    """(line number, key, value) of every "key = value" line; '#' starts a comment line."""
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        key, equals, value = line.partition("=")
        if not equals:
            raise ConfigError(f"line {number}: expected key = value")
        yield number, key.strip(), value.strip()


def multiplex_ensemble(text: str) -> dict:
    """{"eid", "label", "short_label"} of the [ensemble] section; None for what it does not set."""
    found: dict = {"eid": None, "label": None, "short_label": None}
    inside = False
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("["):
            inside = line.strip("[]").split() == ["ensemble"]
            continue
        key, _, value = (part.strip() for part in line.partition("="))
        if inside and key in ("id", "label", "short_label") and value:
            found["eid" if key == "id" else key] = value
    return found


def multiplex_sub_channels(text: str) -> dict:
    """{id: {"bitrate": kbit/s or 0, "types": set of component types}}. synwave-muxd checks everything else."""
    found: dict = {}
    current = None
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("["):
            words = line.strip("[]").split()
            current = None
            if len(words) == 2 and words[0] == "subchannel" and words[1].isdigit():
                current = found.setdefault(int(words[1]), {"bitrate": 0, "types": set()})
            continue
        key, _, value = (part.strip() for part in line.partition("="))
        if key == "bitrate_kbps" and current is not None and value.isdigit():
            current["bitrate"] = int(value)
        elif key == "component":
            words = value.split()
            if len(words) == 2 and words[0].isdigit():
                found.setdefault(int(words[0]), {"bitrate": 0, "types": set()})["types"].add(words[1])
    return found


class Config:
    def __init__(self, path: Path, multiplex_override: Path = None, network_override: dict = None,
                 sources_override: list = None):
        self.folder = path.resolve().parent
        self.path = path
        self.multiplex_file = None
        self.apply_file = None  # off: nothing but the multiplex file of the operator is used
        self.encoder_program = "synwave-encoderd"
        self.mux_program = "synwave-muxd"
        data_dir = "."
        statistics = "statistics.json"
        self.numbers = {"statistics_interval_ms": 1000, "restart_delay_ms": 1000, "restart_max_delay_ms": 60000,
                        "stall_timeout_ms": 10000, "encoder_port_base": 9001, "apply_trial_ms": 10000,
                        "levels_interval_ms": 100}
        limits = {"statistics_interval_ms": (100, 60000), "restart_delay_ms": (100, 600000),
                  "restart_max_delay_ms": (100, 600000), "stall_timeout_ms": (1000, 600000), "encoder_port_base": (1024, 65472),
                  "apply_trial_ms": (1000, 60000), "levels_interval_ms": (0, 5000)}
        self.sources: dict = {}  # sub-channel: (kind, path or None)
        self.pad_files: dict = {}
        self.slides_dirs: dict = {}
        self.channel_modes: dict = {}
        self.sbr: dict = {}
        self.silence_after: dict = {}
        self.tls_verify: dict = {}
        self.psy_models: dict = {}
        self.resample: dict = {}
        self.input_rates: dict = {}
        self.backups: dict = {}  # sub-channel: the AudioSource that takes over from its source
        self.backup_specs: dict = {}  # as written, until the codec of the sub-channel is known
        self.backup_times: dict = {name: {} for name in chain_audio.BACKUP_TIMES}
        self.packet_lines: dict = {}  # (sub-channel, address): "dir:FOLDER" or "udp:ADDRESS:PORT", for source = packets
        self.audio_dir = None  # the only folder a file: or sdp: source of the apply file is read from
        self.chosen = sources_override  # the sources of the apply file, which take the place of those of this file
        self.mux_settings: dict = {}
        self.affinity: dict = {}  # "" (every program), "mux" or a sub-channel: auto, off or a list
        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as error:
            raise ConfigError(f"cannot read {path}: {error}") from error
        self.packets_written: dict = {}  # as written: what audio_settings tells
        seen = set()
        for number, key, value in settings_lines(text):
            where = f"line {number}: "
            if key in seen:
                raise ConfigError(where + "repeated key " + key)
            seen.add(key)
            name, dot, rest = key.partition(".")
            if key == "multiplex_file" and value:
                self.multiplex_file = self.input_path(value)
            elif key in ("encoder_program", "mux_program") and value:
                setattr(self, key, value)
            elif key == "data_dir" and value:
                data_dir = value
            elif key == "statistics_file" and value:
                statistics = value
            elif key == "audio_dir":
                self.audio_dir = self.input_path(value) if value else None
            elif key == "apply_file":
                self.apply_file = self.input_path(value) if value else None
            elif key in self.numbers:
                low, high = limits[key]
                if not value.isdigit() or not low <= int(value) <= high:
                    raise ConfigError(where + f"{key} must be from {low} to {high}")
                self.numbers[key] = int(value)
                if key == "levels_interval_ms" and 0 < int(value) < 50:
                    raise ConfigError(where + f"{key} is 0 (off) or at least 50")
            elif name == "packet" and dot and value:
                ident_text, _, address = rest.partition(".")
                if not (ident_text.isdigit() and int(ident_text) <= 63 and address.isdigit() and 1 <= int(address) <= 1021):
                    raise ConfigError(where + "packet.<sub-channel>.<address>: the address is 1 to 1021")
                kind, _, place = value.partition(":")
                if kind not in ("dir", "udp") or not place:
                    raise ConfigError(where + f"{key} is dir:FOLDER or udp:ADDRESS:PORT")
                self.packets_written[int(ident_text), int(address)] = value
                if kind == "dir":
                    value = f"dir:{self.input_path(place)}"
                if (int(ident_text), int(address)) in self.packet_lines:
                    raise ConfigError(where + "repeated key " + key)
                self.packet_lines[int(ident_text), int(address)] = value
            elif (dot and name in ("source", "pad_file", "slides_dir", "channel_mode", "sbr", "silence_after_s",
                              "tls_verify", "psy_model", "resample", "input_rate", "input_backup") + tuple(chain_audio.BACKUP_TIMES)
                  and rest.isdigit() and int(rest) <= 63 and value):
                ident = int(rest)
                if name == "tls_verify":
                    if value not in ("on", "off"):
                        raise ConfigError(where + f"{key} is on or off")
                    self.tls_verify[ident] = value == "on"
                elif name == "input_backup":
                    self.backup_specs[ident] = (where, value)
                elif name in chain_audio.BACKUP_TIMES:
                    low, high = chain_audio.BACKUP_TIMES[name]
                    if not value.isdigit() or not low <= int(value) <= high:
                        raise ConfigError(where + f"{key} must be from {low} to {high}")
                    self.backup_times[name][ident] = int(value)
                elif name == "psy_model":
                    if value not in chain_audio.PSY_MODELS:
                        raise ConfigError(where + f"{key} is one of " + ", ".join(chain_audio.PSY_MODELS))
                    self.psy_models[ident] = value
                elif name == "resample":
                    if value not in ("on", "off"):
                        raise ConfigError(where + f"{key} is on or off")
                    self.resample[ident] = value == "on"
                elif name == "input_rate":
                    low, high = chain_audio.INPUT_RATES
                    if not value.isdigit() or not low <= int(value) <= high:
                        raise ConfigError(where + f"{key} must be from {low} to {high}")
                    self.input_rates[ident] = int(value)
                elif name == "sbr":
                    if value not in ("on", "off"):
                        raise ConfigError(where + f"{key} is on or off")
                    self.sbr[ident] = value
                elif name == "silence_after_s":
                    if not value.isdigit() or int(value) > 3600:
                        raise ConfigError(where + f"{key} must be from 0 to 3600")
                    self.silence_after[ident] = int(value)
                elif name == "channel_mode":
                    if value not in CHANNEL_MODES:
                        raise ConfigError(where + f"{key} is one of " + ", ".join(CHANNEL_MODES))
                    self.channel_modes[ident] = value
                elif name == "pad_file":
                    self.pad_files[ident] = self.input_path(value)
                elif name == "slides_dir":
                    self.slides_dirs[ident] = self.input_path(value)
                else:
                    self.sources[ident] = self.source(where, value)
            elif name == "cpu_affinity" and value and (not dot or rest == "mux" or (rest.isdigit() and int(rest) <= 63)):
                try:
                    chain_cpu.affinity_cpus(value, {})
                except ValueError as error:
                    raise ConfigError(where + str(error)) from error
                self.affinity[int(rest) if rest.isdigit() else rest] = value
            elif name == "mux" and dot and rest:
                if rest in MANAGED_MUX_KEYS or rest.startswith(("input.", "input2.")):
                    raise ConfigError(where + key + " is set by this service")
                self.mux_settings[rest] = value
            else:
                raise ConfigError(where + "unknown key or empty value: " + key)
        if self.multiplex_file is None:
            raise ConfigError("multiplex_file is missing")
        for ident, (where, value) in self.backup_specs.items():
            kind = self.sources.get(ident, ("none", None))[0]
            if kind not in chain_audio.CODECS:
                raise ConfigError(where + f"input_backup.{ident} goes with source.{ident} = aac: or mp2:")
            try:
                self.backups[ident] = chain_audio.AudioSource(kind, value, self.folder)
            except chain_audio.AudioError as error:
                raise ConfigError(where + str(error)) from error
        for ident, on in self.tls_verify.items():
            source = self.sources.get(ident, ("none", None))[1]
            if ident in self.backups:
                self.backups[ident].tls_verify = on
            if not isinstance(source, chain_audio.AudioSource):
                if ident not in {item["subchannel"] for item in self.chosen or []}:
                    raise ConfigError(f"tls_verify.{ident} goes with source.{ident} = aac: or mp2:")
            else:
                source.tls_verify = on
        self.file_audio = self.audio_settings()  # as the operator wrote it
        self.operator_file = self.multiplex_file
        if multiplex_override is not None:
            self.multiplex_file = multiplex_override.resolve()
        self.data_dir = (self.folder / data_dir).resolve()
        self.statistics_file = (self.data_dir / statistics).resolve()
        if network_override is not None:  # takes the place of the network part of the file, whole
            self.mux_settings = {key: value for key, value in self.mux_settings.items() if not chain_network.is_network_key(key)}
            self.mux_settings.update(chain_network.mux_settings(network_override))
            self.sources = {ident: source for ident, source in self.sources.items() if source[0] != "zmq"}
            for item in network_override["inputs"]:
                self.sources[item["subchannel"]] = ("zmq", f"{item['address']}:{item['port']}")
        for item in self.chosen or []:
            self.choose(item, network_override)
        for key, value in self.mux_settings.items():
            if key in OUTPUT_FILE_KEYS and value:
                self.mux_settings[key] = str((self.data_dir / value).resolve())
            elif key == "control_file" and value:
                self.mux_settings[key] = str(self.input_path(value))
        self.check_sources()
        self.network = chain_network.from_settings(self.mux_settings, self.sources)

    def input_path(self, value: str) -> Path:
        return (self.folder / value).resolve()

    def choose(self, item: dict, network_override) -> None:
        """One source of the apply file in the place of what the settings file says for its sub-channel."""
        ident, codec = item["subchannel"], item["codec"]
        per_channel = [self.channel_modes, self.sbr, self.silence_after, self.psy_models, self.resample, self.input_rates,
                       self.backups, self.tls_verify, *self.backup_times.values()]
        for lines in (self.packet_lines, self.packets_written):
            for key in [key for key in lines if key[0] == ident]:
                del lines[key]
        if codec == "packets":
            for values in per_channel:
                values.pop(ident, None)
            self.sources[ident] = ("packets", None)
            for line in item["packets"]:
                key, value = (ident, line["address"]), line["input"]
                self.packets_written[key] = value
                if value.startswith("dir:"):
                    value = f"dir:{self.audio_path(ident, value, Path.is_dir, 'folder')}"
                self.packet_lines[key] = value
            return
        spec = item["input"]
        if network_override is not None and any(entry["subchannel"] == ident for entry in network_override["inputs"]):
            raise ConfigError(f"sub-channel {ident} has a ZeroMQ input in the network settings and a source")
        self.sources[ident] = (codec, self.chosen_source(item, spec))
        backup = item.get("input_backup")
        self.backups.pop(ident, None)
        if backup is not None:
            self.backups[ident] = self.chosen_source(item, backup)
        for name, values in (("channel_mode", self.channel_modes), ("sbr", self.sbr), ("silence_after_s", self.silence_after),
                             ("psy_model", self.psy_models), ("resample", self.resample), ("input_rate", self.input_rates),
                             *self.backup_times.items()):
            if name not in item:
                values.pop(ident, None)
            elif name == "sbr":
                values[ident] = "on" if item[name] else "off"
            else:
                values[ident] = item[name]

    def audio_path(self, ident: int, spec: str, wanted, what: str) -> Path:
        """What a file:, sdp: or dir: of the apply file names inside the audio folder."""
        if self.audio_dir is None:
            raise ConfigError(f"sub-channel {ident}: files are not taken: set audio_dir in the settings of the chain")
        path = (self.audio_dir / spec.partition(":")[2]).resolve()
        if self.audio_dir not in path.parents or not wanted(path):  # a link that leads out of the folder is refused too
            raise ConfigError(f"sub-channel {ident}: there is no such {what} in the audio folder")
        return path

    def chosen_source(self, item: dict, spec: str):
        ident = item["subchannel"]
        folder = self.folder
        if spec.startswith(("file:", "sdp:")):
            self.audio_path(ident, spec, Path.is_file, "file")
            folder = self.audio_dir
        try:
            return chain_audio.AudioSource(item["codec"], spec, folder, item.get("tls_verify", True))
        except chain_audio.AudioError as error:
            raise ConfigError(f"sub-channel {ident}: {error}") from error

    def audio_settings(self) -> list:
        """The aac:, mp2: and packets sources as they are set, addresses included: SYNWAVE-SERVER shows those to who may
        configure."""
        chosen = {item["subchannel"] for item in self.chosen or []}
        packets = [{"subchannel": ident, "codec": "packets", "chosen": ident in chosen,
                    "packets": [{"address": address, "input": value} for (of, address), value
                                in sorted(self.packets_written.items()) if of == ident]}
                   for ident, (kind, _) in self.sources.items() if kind == "packets"]
        audio = [{"subchannel": ident, "codec": source.codec, "input": source.value,
                 "channel_mode": self.channel_modes.get(ident), "sbr": self.sbr.get(ident) == "on",
                 "silence_after_s": self.silence_after.get(ident), "tls_verify": source.tls_verify,
                 "chosen": ident in chosen,
                 **({"psy_model": self.psy_models[ident]} if ident in self.psy_models else {}),
                 **({"resample": self.resample[ident]} if ident in self.resample else {}),
                 **({"input_rate": self.input_rates[ident]} if ident in self.input_rates else {}),
                 **({"input_backup": self.backups[ident].value} if ident in self.backups else {}),
                 **{name: values[ident] for name, values in self.backup_times.items() if ident in values}}
                for ident, source in sorted((ident, source) for ident, (kind, source) in self.sources.items()
                                            if kind in chain_audio.CODECS)]
        return sorted(audio + packets, key=lambda item: item["subchannel"])

    def source(self, where: str, value: str):
        if value in ("silence", "none", "packets"):
            return value, None
        kind, colon, name = value.partition(":")
        if colon and name and kind in chain_audio.CODECS:
            try:
                return kind, chain_audio.AudioSource(kind, name, self.folder)
            except chain_audio.AudioError as error:
                raise ConfigError(where + str(error)) from error
        if colon and name and kind in ("file", "external"):
            return kind, self.input_path(name)
        if colon and name and kind in NETWORK_SOURCES:
            return kind, name  # synwave-muxd checks the address and the port
        if kind == "tone":
            raise ConfigError(where + "a tone cannot be a source: use aac:file:PATH or mp2:file:PATH with a recording of "
                              "one, or external:FILE with an encoder of your own")
        raise ConfigError(where + "a source is silence, aac:INPUT, mp2:INPUT, external:FILE, tcp:ADDRESS:PORT, "
                          "udp:ADDRESS:PORT, zmq:ADDRESS:PORT, file:PATH, packets or none")

    def check_sources(self) -> None:
        try:
            text = self.multiplex_file.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as error:
            raise ConfigError(f"cannot read {self.multiplex_file}: {error}") from error
        self.multiplex_text = text
        self.sub_channels = multiplex_sub_channels(text)
        self.ensemble = multiplex_ensemble(text)
        named = (set(self.sources) | {ident for ident, _ in self.packet_lines} | set(self.pad_files) | set(self.slides_dirs) | set(self.channel_modes) | set(self.sbr)
                 | set(self.silence_after) | set(self.psy_models) | set(self.resample) | set(self.input_rates)
                 | set(self.backups) | {ident for values in self.backup_times.values() for ident in values})
        for ident in sorted(named):
            if ident not in self.sub_channels:
                raise ConfigError(f"sub-channel {ident} is not in the multiplex configuration")
            kind = self.sources.get(ident, ("none", None))[0]
            if kind in ("silence", "external", "aac") and "dab" in self.sub_channels[ident]["types"]:
                raise ConfigError(f"source.{ident}: {kind} makes DAB+, and this sub-channel carries DAB audio (use mp2:)")
            if kind == "mp2" and "dab+" in self.sub_channels[ident]["types"]:
                raise ConfigError(f"source.{ident}: mp2 makes DAB audio, and this sub-channel carries DAB+ (use aac:)")
            types = self.sub_channels[ident]["types"]
            if kind == "packets" and "packet" not in types:
                raise ConfigError(f"source.{ident}: packets needs a sub-channel with a packet component")
            if kind in CODED_SOURCES and types == {"packet"}:
                raise ConfigError(f"source.{ident}: {kind} makes audio, and this sub-channel carries packet data (use packets)")
            if ident in self.channel_modes and kind not in CODED_SOURCES:
                raise ConfigError(f"channel_mode.{ident} goes with a source that synwave-encoderd codes: silence, aac:, mp2: "
                                  "or external:FILE")
            if (ident in self.pad_files or ident in self.slides_dirs) and kind not in ("silence",) + chain_audio.CODECS:
                raise ConfigError(f"pad_file.{ident} and slides_dir.{ident} go with source.{ident} = silence, aac: or mp2:")
            if ident in self.sbr and kind != "aac":
                raise ConfigError(f"sbr.{ident} goes with source.{ident} = aac:")
            if ident in self.silence_after and kind not in chain_audio.CODECS:
                raise ConfigError(f"silence_after_s.{ident} goes with source.{ident} = aac: or mp2:")
            if ident in self.psy_models and kind not in chain_audio.CODECS:
                raise ConfigError(f"psy_model.{ident} goes with source.{ident} = aac: or mp2:")
            for name, values in self.backup_times.items():
                if ident in values and kind not in chain_audio.CODECS:
                    raise ConfigError(f"{name}.{ident} goes with source.{ident} = aac: or mp2:")
                if ident in values and name.startswith("backup_") and ident not in self.backups:
                    raise ConfigError(f"{name}.{ident} goes with input_backup.{ident}")
            source = self.sources.get(ident, ("none", None))[1]
            from_file = kind in chain_audio.CODECS and source.kind == "file"
            if ident in self.resample and not from_file:
                raise ConfigError(f"resample.{ident} goes with source.{ident} = aac:file: or mp2:file:")
            if ident in self.input_rates and not (from_file and self.resample.get(ident)
                                                  and source.path.suffix.lower() != ".wav"):
                raise ConfigError(f"input_rate.{ident} goes with a raw file: source and resample.{ident} = on")
            if from_file:
                source.resample = self.resample.get(ident, False)
                source.input_rate = self.input_rates.get(ident)
        given = {ident for ident, _ in self.packet_lines}
        wanted = {ident for ident, (kind, _) in self.sources.items() if kind == "packets"}
        for ident in sorted(given - wanted):
            raise ConfigError(f"packet.{ident}.* goes with source.{ident} = packets")
        for ident in sorted(wanted - given):
            raise ConfigError(f"source.{ident} = packets needs at least one packet.{ident}.ADDRESS line")

        taken = {str(self.numbers["encoder_port_base"] + ident): ident for ident in self.encoder_ids()}
        for ident, (kind, name) in sorted(self.sources.items()):
            if kind in ("tcp", "zmq") and name.rpartition(":")[2] in taken:
                raise ConfigError(f"source.{ident}: this port is the one of the encoder of sub-channel "
                                  f"{taken[name.rpartition(':')[2]]}")

        zmq_on = self.mux_settings.get("zmq_enabled", "off").lower() in ("on", "true", "yes", "1")
        for ident, (kind, _) in sorted(self.sources.items()):
            if kind == "zmq" and not zmq_on:
                raise ConfigError(f"source.{ident}: ZeroMQ is off; set mux.zmq_enabled = on")

    def cpus(self, child: str) -> list:
        """The cores of the program `child` ("mux" or "encoder-N"); empty: not restricted."""
        ident = "mux" if child == "mux" else int(child.split("-")[1])
        setting = self.affinity.get(ident, self.affinity.get("", "auto"))
        return chain_cpu.usable(chain_cpu.affinity_cpus(setting, chain_cpu.topology() if setting == "auto" else {}))

    def encoder_ids(self) -> list:
        return sorted(ident for ident, (kind, _) in self.sources.items() if kind in CODED_SOURCES)

    def audio_sources(self) -> dict:
        return {ident: source for ident, (kind, source) in sorted(self.sources.items()) if kind in chain_audio.CODECS}

    def mux_text(self, run: Path) -> str:
        lines = [f"multiplex_file = {self.multiplex_file}", f"status_file = {run / 'mux_status.json'}",
                 f"status_interval_ms = {STATUS_MS}", "pace = realtime"]
        for ident, (kind, name) in sorted(self.sources.items()):
            if kind == "file":
                lines.append(f"input.{ident} = file:{name}")
            elif kind in CODED_SOURCES:
                lines.append(f"input.{ident} = tcp:127.0.0.1:{self.numbers['encoder_port_base'] + ident}")
            elif kind == "packets":
                lines.append(f"input.{ident} = packets")
                lines += [f"packet.{ident}.{address} = {value}" for (sub_channel, address), value
                          in sorted(self.packet_lines.items()) if sub_channel == ident]
            elif kind in NETWORK_SOURCES:
                lines.append(f"input.{ident} = {kind}:{name}")
        lines += [f"{key} = {value}" for key, value in sorted(self.mux_settings.items())]
        return "\n".join(lines) + "\n"

    def levels_file(self, ident: int):
        """Where the encoder writes its meters alone, more often than its status: beside the statistics, which an installed
        service keeps in memory (/run), so that the card is not written. None: off, or a source without audio of its own."""
        if not self.numbers["levels_interval_ms"] or self.sources[ident][0] not in chain_audio.CODECS:
            return None
        return self.statistics_file.parent / f"{self.statistics_file.stem}_levels_{ident}.json"

    def encoder_text(self, ident: int, run: Path) -> str:
        kind, name = self.sources[ident]
        lines = [f"source = {kind}", f"subchannel_id = {ident}", f"bitrate_kbps = {self.sub_channels[ident]['bitrate']}",
                 f"edi_connect = 127.0.0.1:{self.numbers['encoder_port_base'] + ident}", "pace = realtime",
                 f"status_file = {run / f'encoder_{ident}_status.json'}", f"status_interval_ms = {STATUS_MS}"]
        if kind == "external":
            lines.append(f"external_file = {name}")
        if kind in chain_audio.CODECS:
            try:
                lines += name.encoder_lines(ident, run)
                if ident in self.backups:
                    lines += self.backups[ident].backup_lines(ident, run, lines)
            except (chain_audio.AudioError, OSError) as error:
                raise ConfigError(f"source.{ident}: {error}") from error
        levels = self.levels_file(ident)
        if levels is not None:
            lines += [f"levels_file = {levels}", f"levels_interval_ms = {self.numbers['levels_interval_ms']}"]
        for name, values in self.backup_times.items():
            if ident in values:
                lines.append(f"{name if name == 'stereo_alarm_after_s' else 'dab_input_' + name} = {values[ident]}")
        if ident in self.psy_models:
            lines.append(f"psy_model = {self.psy_models[ident]}")
        if ident in self.sbr:
            lines.append(f"sbr = {self.sbr[ident]}")
        if ident in self.silence_after:
            lines.append(f"silence_after_s = {self.silence_after[ident]}")
        if ident in self.channel_modes:
            lines.append(f"channel_mode = {self.channel_modes[ident]}")
        if ident in self.pad_files:
            lines.append(f"pad_file = {self.pad_files[ident]}")
        if ident in self.slides_dirs:
            lines += [f"slides_dir = {self.slides_dirs[ident]}", f"state_file = {self.data_dir / f'encoder_{ident}.state'}"]
        return "\n".join(lines) + "\n"


def find_program(program: str) -> str:
    """A program named without a folder that is not in the PATH is looked for where the installers put it: beside this
    script (/opt/synwave/dab) and in the folder of the encoder next to it (/opt/synwave/encoder)."""
    if os.sep in program or "/" in program or shutil.which(program):
        return program
    here = Path(__file__).resolve().parent
    for folder in (here, here.parent / "encoder"):
        found = folder / program
        if found.is_file() and os.access(found, os.X_OK):
            return str(found)
    return program


def command(program: str) -> list:
    return [sys.executable, program] if program.endswith(".py") else [find_program(program)]


def write_settings(config: Config, run: Path) -> list:
    """[(name, program, settings file, status file)], the multiplexer first."""
    run.mkdir(parents=True, exist_ok=True)
    if config.numbers["levels_interval_ms"] and config.audio_sources():
        config.statistics_file.parent.mkdir(parents=True, exist_ok=True)
    children = [("mux", config.mux_program, run / "muxd.conf", run / "mux_status.json")]
    (run / "muxd.conf").write_text(config.mux_text(run), encoding="utf-8")
    for ident in config.encoder_ids():
        settings = run / f"encoder_{ident}.conf"
        settings.write_text(config.encoder_text(ident, run), encoding="utf-8")
        children.append((f"encoder-{ident}", config.encoder_program, settings, run / f"encoder_{ident}_status.json"))
    return children


def check(config: Config) -> str:
    """Asks each program to check its settings, without sockets or outputs. An empty string when all accept them."""
    with tempfile.TemporaryDirectory() as folder:
        try:
            children = write_settings(config, Path(folder))
        except ConfigError as error:
            return str(error)
        for name, program, settings, _ in children:
            try:
                done = subprocess.run(command(program) + ["--config", str(settings), "--check"], capture_output=True,
                                      text=True, errors="replace", timeout=30)
            except (OSError, subprocess.SubprocessError) as error:
                return f"{name}: cannot run {program}: {error}"
            if done.returncode != 0:
                return f"{name}: {(done.stderr or done.stdout).strip()}"
    return ""


def read_status(path: Path):
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None
    return value if isinstance(value, dict) else None


class Child:
    """One program under supervision. `now` is a steady clock in seconds."""

    def __init__(self, name, program, settings, status, first_delay, longest_delay, stall_after, cpus=()):
        self.name, self.program, self.settings, self.status_file = name, program, settings, status
        self.cpus = list(cpus)  # kept on these cores; empty: not restricted
        self.first_delay, self.longest_delay, self.stall_after = first_delay, longest_delay, stall_after
        self.process = None
        self.delay = first_delay
        self.due = 0.0
        self.started = 0.0
        self.restarts = 0
        self.stalls = 0
        self.starts = 0
        self.last_exit = None
        self.frames = None
        self.moved = 0.0
        self.status = None

    def start(self, now: float) -> None:
        self.status = None
        self.frames = None
        try:
            self.status_file.unlink()
        except FileNotFoundError:
            pass
        try:
            self.process = subprocess.Popen(command(self.program) + ["--config", str(self.settings)],
                                            start_new_session=True, preexec_fn=chain_cpu.pin(self.cpus))
        except (OSError, subprocess.SubprocessError) as error:
            print(f"synwave-chain: cannot start {self.name}: {error}", file=sys.stderr)
            self.ended(now, None)
            return
        self.restarts += 1 if self.starts else 0
        self.starts += 1
        self.started = self.moved = now

    def ended(self, now: float, code) -> None:
        self.process = None
        self.status = None
        self.last_exit = code
        if now - self.started >= STABLE_S and self.started > 0:
            self.delay = self.first_delay
        self.due = now + self.delay
        self.delay = min(self.delay * 2, self.longest_delay)

    def signal(self, number) -> None:
        # The whole group: an external encoder that synwave-encoderd started goes with it.
        try:
            if hasattr(os, "killpg"):
                os.killpg(self.process.pid, number)
            elif number == signal.SIGTERM:
                self.process.terminate()
            else:
                self.process.kill()
        except (OSError, ProcessLookupError):
            pass

    def kill(self) -> None:
        self.signal(getattr(signal, "SIGKILL", signal.SIGTERM))
        self.process.wait()

    def supervise(self, now: float) -> None:
        if self.process is None:
            if now >= self.due:
                self.start(now)
            return
        code = self.process.poll()
        if code is not None:
            print(f"synwave-chain: {self.name} ended with {code}", file=sys.stderr)
            self.signal(getattr(signal, "SIGKILL", signal.SIGTERM))  # anything it left behind
            self.ended(now, code)
            return
        status = read_status(self.status_file)
        if status is not None:
            self.status = status
            if status.get("frames") != self.frames:
                self.frames = status.get("frames")
                self.moved = now
        if now - self.moved > self.stall_after:
            print(f"synwave-chain: {self.name} stopped counting frames; starting it again", file=sys.stderr)
            self.stalls += 1
            self.kill()
            self.ended(now, self.process.returncode if self.process else None)

    def report(self, now: float) -> dict:
        running = self.process is not None
        return {"name": self.name, "state": "running" if running else "waiting",
                "pid": self.process.pid if running else None, "restarts": self.restarts, "stalls": self.stalls,
                "last_exit": self.last_exit, "uptime_s": round(now - self.started, 1) if running else None,
                **({"cpus": self.cpus} if self.cpus else {})}


class Chain:
    def __init__(self, config: Config):
        self.config = config
        numbers = config.numbers
        self.children = [Child(name, program, settings, status, numbers["restart_delay_ms"] / 1000.0,
                               max(numbers["restart_max_delay_ms"], numbers["restart_delay_ms"]) / 1000.0,
                               numbers["stall_timeout_ms"] / 1000.0, config.cpus(name))
                         for name, program, settings, status in write_settings(config, config.data_dir / "run")]
        self.began = time.monotonic()
        self.watches = {ident: chain_audio.Watch(ident, source, self.began)
                        for ident, source in config.audio_sources().items()}
        self.apply = None  # the Applier of apply_file, when there is one

    def supervise(self) -> None:
        for child in self.children:  # the multiplexer first, so that it listens when the encoders connect
            child.supervise(time.monotonic())
        now = time.monotonic()
        for child in self.children[1:]:
            watch = self.watches.get(int(child.name.split("-")[1]))
            if watch is None:
                continue
            if child.process is None:
                watch.lost(now)
            elif child.status is not None and watch.update(child.status, now) and watch.state != "starting":
                print(f"synwave-chain: {watch.message(child.status)}", file=sys.stderr)

    def ensemble(self) -> dict:
        if self.config.network["watch_multiplex"] and not (self.children[0].status or {}).get("multiplex_refused"):
            text = read_text(self.config.multiplex_file)
            if text is not None:
                return multiplex_ensemble(text)
        return self.config.ensemble

    def statistics(self, state=None) -> dict:
        now = time.monotonic()
        mux = self.children[0].status
        if state is None:
            healthy = all(child.process is not None and child.status is not None for child in self.children)
            no_audio = any(watch.state == "no_audio" for watch in self.watches.values())
            state = "running" if healthy and mux.get("alarms") == 0 and not no_audio else "degraded"
            if not healthy and now - self.began < 3:
                state = "starting"
        encoders = [{"subchannel": int(child.name.split("-")[1]), "status": child.status} for child in self.children[1:]]
        meters = {"levels_interval_ms": self.publish_ms()} if self.watches else {}
        return {**({} if self.apply is None else {"apply": self.apply.report()}), **meters,
                "schema_version": SCHEMA_VERSION, "service": "synwave-chain",
                # Software on a computer: nothing is on air and no figure here comes from radio hardware.
                "origin": "SIMULATED",
                "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="milliseconds"),
                "state": state, "uptime_s": round(now - self.began, 1),
                # As configured when the service started; read again when the multiplexer takes changes while it runs.
                "ensemble": self.ensemble(), "network": self.config.network,
                "audio_settings": self.config.audio_settings(),
                # An encoder that sends EDI over the network is an external one too.
                # Audio coded by this service says "external" too (coded outside the multiplexer), with "codec" and "input".
                "sources": [self.source_report(ident, kind) for ident, (kind, _) in sorted(self.config.sources.items())],
                "processes": [child.report(now) for child in self.children], "mux": mux, "encoders": encoders}

    def source_report(self, ident: int, kind: str) -> dict:
        report = {"subchannel": ident, "source": "external" if kind in NETWORK_SOURCES + chain_audio.CODECS + ("packets",) else kind,
                  "bitrate_kbps": self.config.sub_channels[ident]["bitrate"] or None}
        if ident in self.config.channel_modes:
            report["channel_mode"] = self.config.channel_modes[ident]
        watch = self.watches.get(ident)
        if watch is not None:
            child = next(child for child in self.children[1:] if child.name == f"encoder-{ident}")
            audio = watch.report(child.status)
            level = self.fresh_level(ident) if child.process is not None else None
            if level is not None:
                audio["level"] = level
            report.update({"codec": kind, "input": watch.source.kind, "audio": audio})
        return report

    def fresh_level(self, ident: int):
        """The meter of a source as its encoder wrote it just now, or None."""
        path = self.config.levels_file(ident)
        if path is None:
            return None
        try:
            if time.time() - path.stat().st_mtime > LEVELS_STALE_S:
                return None
            level = json.loads(path.read_text(encoding="utf-8")).get("dab")
        except (OSError, ValueError, AttributeError):
            return None
        return level if isinstance(level, dict) else None

    def publish_ms(self) -> int:
        """How often the statistics are written: as often as the meters while there are any."""
        every, meters = self.config.numbers["statistics_interval_ms"], self.config.numbers["levels_interval_ms"]
        return min(every, meters) if self.watches and meters else every

    def publish(self, state=None) -> bool:
        target = self.config.statistics_file
        try:
            target.parent.mkdir(parents=True, exist_ok=True)
            temporary = target.with_name(target.name + ".tmp")
            temporary.write_text(json.dumps(self.statistics(state)) + "\n", encoding="utf-8")
            os.replace(temporary, target)
        except OSError:
            return False
        return True

    def stop(self) -> None:
        # The encoders first, then the multiplexer, which completes its files after the frame in hand.
        for child in reversed(self.children):
            if child.process is None:
                continue
            child.signal(signal.SIGTERM)
            try:
                child.last_exit = child.process.wait(STOP_WAIT_S)
            except subprocess.TimeoutExpired:
                child.kill()
                child.last_exit = child.process.returncode
            child.process = None


def digest(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def replace_file(target: Path, text: str) -> None:
    """Writes a file that is read either whole, old or new."""
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary = target.with_name(target.name + ".tmp")
    temporary.write_bytes(text.encode("utf-8"))
    os.replace(temporary, target)


def read_text(path: Path):
    try:
        return path.read_bytes().decode("utf-8")
    except (OSError, UnicodeDecodeError):
        return None


def read_request(path: Path):
    """The request in apply_file, or None when there is none that can be understood."""
    try:
        with open(path, "rb") as source:
            raw = source.read(APPLY_REQUEST_MAX + 1)
        value = json.loads(raw.decode("utf-8")) if len(raw) <= APPLY_REQUEST_MAX else None
        if not isinstance(value, dict) or value.get("service") != "synwave-apply" or value.get("action") not in ("apply", "revert"):
            return None
        if not re.fullmatch(r"[A-Za-z0-9._-]{1,64}", str(value.get("request_id", ""))):
            return None
        written = datetime.datetime.fromisoformat(str(value.get("created", "")).replace("Z", "+00:00"))
        value["age_s"] = (datetime.datetime.now(datetime.timezone.utc) - written).total_seconds()
        return value
    except (OSError, ValueError, TypeError, RecursionError):
        return None


def read_network(path: Path):
    """A kept network object, or None: that of the file of the operator."""
    value = read_status(path)
    try:
        return None if value is None else chain_network.parse(value)
    except chain_network.NetworkError:
        return None


def keep_network(path: Path, network) -> None:
    if network is None:
        Applier.discard(path)
    else:
        replace_file(path, json.dumps(network) + "\n")


def read_sources(path: Path):
    """The kept sources of the apply file, or None: those of the file of the operator."""
    value = read_status(path)
    try:
        return None if value is None else chain_audio.parse_chosen(value.get("sources")) or None
    except chain_audio.AudioError:
        return None


def keep_sources(path: Path, sources) -> None:
    if not sources:
        Applier.discard(path)
    else:
        replace_file(path, json.dumps({"sources": sources}) + "\n")


def operator_digest(config) -> str:
    """Changes when a person changes the multiplex, the network settings or the audio sources by hand."""
    network = "" if config.network == chain_network.empty() else json.dumps(config.network, sort_keys=True)
    audio = json.dumps(config.file_audio, sort_keys=True) if config.file_audio else ""
    return digest(config.multiplex_text + network + audio)


class Applier:
    """A new multiplex configuration, network settings, audio sources or all of them, taken from apply_file and tried before they are kept.

    The file of the operator is never written. What is applied lives in data_dir/applied and is used while the file of the
    operator stays as it was; a change of that file by hand takes its place.
    """

    def __init__(self, config: Config):
        self.base = config  # the settings with the multiplex of the operator
        self.folder = config.data_dir / "applied"
        self.active = self.folder / "active.conf"
        self.previous = self.folder / "previous.conf"
        self.before = self.folder / "before.conf"  # what runs again when a trial fails
        # The network settings that go with each of the three; no file: those of the operator.
        self.active_network = self.folder / "active.network.json"
        self.previous_network = self.folder / "previous.network.json"
        self.before_network = self.folder / "before.network.json"
        self.active_sources = self.folder / "active.sources.json"
        self.previous_sources = self.folder / "previous.sources.json"
        self.before_sources = self.folder / "before.sources.json"
        self.state_file = self.folder / "state.json"
        saved = read_status(self.state_file) or {}
        self.request_id = saved.get("request_id")
        self.action = saved.get("action")
        self.state = saved.get("state", "idle")
        self.detail = saved.get("detail", "")
        self.in_use = saved.get("in_use") is True and saved.get("operator_sha256") == operator_digest(config)
        if saved.get("operator_sha256") not in (None, operator_digest(config)):
            # The operator changed the file by hand: there is nothing to go back to.
            self.in_use = False
            self.discard(self.previous)
            self.discard(self.previous_network)
            self.discard(self.active_network)
            self.discard(self.previous_sources)
            self.discard(self.active_sources)
        self.config = config
        self.deadline = None

    @staticmethod
    def discard(path: Path) -> None:
        try:
            path.unlink()
        except FileNotFoundError:
            pass

    def clean(self, message: str) -> str:
        message = message.replace(str(self.folder) + os.sep, "").replace(str(self.base.data_dir) + os.sep, "")
        return "".join(letter if letter.isprintable() else " " for letter in message)[:DETAIL_MAX]

    def save(self) -> None:
        document = {"request_id": self.request_id, "action": self.action, "state": self.state, "detail": self.detail,
                    "in_use": self.in_use, "operator_sha256": operator_digest(self.base)}
        try:
            replace_file(self.state_file, json.dumps(document) + "\n")
        except OSError as error:
            print(f"synwave-chain: cannot write {self.state_file}: {error}", file=sys.stderr)

    def report(self) -> dict:
        current = self.config.multiplex_text
        previous = read_text(self.previous)
        network = read_network(self.previous_network) or self.base.network
        sources = read_sources(self.previous_sources)
        return {"request_id": self.request_id, "action": self.action, "state": self.state, "detail": self.detail,
                "revision": digest(current), "takes_network": True, "takes_sources": True,
                "source_fields": list(chain_audio.OPTIONAL_FIELDS),
                "can_revert": self.state != "applying" and previous is not None
                and (previous != current or network != self.config.network or sources != (self.config.chosen or None))}

    def try_configuration(self, path: Path, network: dict = None, sources: list = None):
        """(configuration, "") when both programs accept the multiplex in `path` with these network settings and audio
        sources, else (None, why not)."""
        try:
            config = Config(self.base.path, multiplex_override=path, network_override=network, sources_override=sources)
            problem = check(config)
        except ConfigError as error:
            config, problem = None, str(error)
        for item in sources or []:  # what is told is seen by every reader, the addresses are not
            named = [item.get("input"), item.get("input_backup")] + [line["input"] for line in item.get("packets", [])]
            for value in named:
                if value:
                    problem = problem.replace(value, "the input")
        return (None, self.clean(problem)) if problem else (config, "")

    def startup(self) -> Config:
        """The configuration to start with."""
        if self.state == "applying":  # the service stopped during a trial: what ran before comes back
            before = read_text(self.before)
            if before is not None:
                replace_file(self.active, before)
                keep_network(self.active_network, read_network(self.before_network))
                keep_sources(self.active_sources, read_sources(self.before_sources))
                self.in_use = True
            self.state, self.detail = "rolled_back", "the service stopped during the trial"
        if self.in_use:
            config, problem = self.try_configuration(self.active, read_network(self.active_network),
                                                     read_sources(self.active_sources))
            if config is None:
                self.in_use = False
                self.state, self.detail = "rolled_back", self.clean("the applied configuration is refused: " + problem)
            else:
                self.config = config
        self.save()
        return self.config

    def answer(self, state: str, detail: str = "") -> None:
        self.state, self.detail = state, detail
        self.save()

    def restart(self, running: Chain, config: Config) -> Chain:
        running.stop()
        self.config = config
        chain = Chain(config)
        chain.apply = self
        chain.supervise()
        return chain

    def take(self, running: Chain) -> Chain:
        """Acts on a new request; the chain to supervise from now on."""
        request = read_request(self.base.apply_file)
        if request is None or request["request_id"] == self.request_id or abs(request["age_s"]) > REQUEST_MAX_AGE_S:
            return running
        self.request_id, self.action = request["request_id"], request["action"]
        current = self.config.multiplex_text
        current_network = read_network(self.active_network) if self.in_use else None
        current_sources = read_sources(self.active_sources) if self.in_use else None
        if self.action == "revert":
            text = read_text(self.previous)
            network = read_network(self.previous_network)
            sources = read_sources(self.previous_sources)
            if text is None or (text == current and (network or self.base.network) == self.config.network
                                and sources == current_sources):
                self.answer("rejected", "there is no earlier configuration")
                return running
        else:
            network = current_network
            if request.get("network") is not None:
                try:
                    network = chain_network.parse(request["network"])
                except chain_network.NetworkError as error:
                    self.answer("rejected", self.clean(f"network: {error}"))
                    return running
            sources = current_sources
            if request.get("sources") is not None:
                try:
                    sources = chain_audio.parse_chosen(request["sources"]) or None  # none: back to those of the file
                except chain_audio.AudioError as error:
                    self.answer("rejected", self.clean(f"sources: {error}"))
                    return running
            # Only network settings or sources: the multiplex in use stays.
            only_settings = request.get("network") is not None or request.get("sources") is not None
            text = request.get("multiplex", current if only_settings else None)
            if not isinstance(text, str) or not text or len(text.encode("utf-8", "replace")) > MULTIPLEX_MAX:
                self.answer("rejected", "no multiplex configuration, or one that is too large")
                return running
        candidate = self.folder / "candidate.conf"
        try:
            replace_file(candidate, text)
            config, problem = self.try_configuration(candidate, network, sources)
            if config is None:
                self.discard(candidate)
                self.answer("rejected", problem)
                return running
            replace_file(self.before, current)
            keep_network(self.before_network, current_network)
            keep_sources(self.before_sources, current_sources)
            self.state, self.detail = "applying", ""
            self.save()  # before the file in use changes, so that a stop from here on goes back
            keep_network(self.active_network, network)
            keep_sources(self.active_sources, sources)
            os.replace(candidate, self.active)
        except (OSError, UnicodeError) as error:
            self.answer("rejected", self.clean(f"cannot write the configuration: {error}"))
            return running
        config.multiplex_file = self.active.resolve()
        self.deadline = time.monotonic() + self.base.numbers["apply_trial_ms"] / 1000.0
        return self.restart(running, config)

    def judge(self, running: Chain) -> Chain:
        """Keeps the configuration under trial once the programs run with it, or brings back the one before."""
        failed = any(child.starts > 1 or (child.starts == 1 and child.process is None) for child in running.children)
        counting = all(child.status is not None and isinstance(child.status.get("frames"), int) and child.status["frames"] > 0
                       for child in running.children)
        if not failed and counting and running.children[0].status["frames"] >= TRIAL_FRAMES:
            self.in_use = True
            keep_network(self.previous_network, read_network(self.before_network))
            keep_sources(self.previous_sources, read_sources(self.before_sources))
            os.replace(self.before, self.previous)
            self.answer("applied")
            return running
        if not failed and time.monotonic() < self.deadline:
            return running
        why = "a program ended" if failed else "the programs did not count frames in time"
        before = read_text(self.before)
        config = self.base
        network = read_network(self.before_network)
        sources = read_sources(self.before_sources)
        keep_network(self.active_network, network)
        keep_sources(self.active_sources, sources)
        if before is not None and (before != self.base.multiplex_text or network is not None or sources is not None):
            replace_file(self.active, before)
            config, problem = self.try_configuration(self.active, network, sources)
            config = config or self.base
        self.in_use = config is not self.base
        self.answer("rolled_back", why)
        return self.restart(running, config)

    def step(self, running: Chain) -> Chain:
        try:
            return self.judge(running) if self.state == "applying" else self.take(running)
        except OSError as error:
            print(f"synwave-chain: apply: {error}", file=sys.stderr)
            return running


def notify(state: str) -> None:
    """Tells systemd that the service is ready, alive or stopping, when it runs under it (NOTIFY_SOCKET)."""
    name = os.environ.get("NOTIFY_SOCKET", "")
    if not name or not hasattr(socket, "AF_UNIX"):
        return
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as handle:
            handle.sendto(state.encode(), "\0" + name[1:] if name.startswith("@") else name)
    except OSError:
        pass


def main(arguments: list) -> int:
    check_only = "--check" in arguments
    rest = [item for item in arguments if item != "--check"]
    if len(rest) != 2 or rest[0] != "--config":
        print("usage: synwave_chain.py --config FILE [--check]", file=sys.stderr)
        return 2
    try:
        config = Config(Path(rest[1]))
        problem = check(config)
    except ConfigError as error:
        problem = str(error)
    if problem:
        print(f"synwave-chain: {problem}", file=sys.stderr)
        return 1
    if check_only:
        print("configuration ok")
        return 0
    stop = []
    for number in (signal.SIGINT, signal.SIGTERM):
        signal.signal(number, lambda *_: stop.append(True))
    applier = None
    if config.apply_file is not None:
        applier = Applier(config)
        config = applier.startup()
    chain = Chain(config)
    chain.apply = applier
    chain.supervise()
    notify("READY=1")
    next_report = 0.0
    try:
        while not stop:
            chain.supervise()
            if applier is not None:
                changed = applier.step(chain)
                if changed is not chain:
                    chain, next_report = changed, 0.0
            if time.monotonic() >= next_report:
                next_report = time.monotonic() + chain.publish_ms() / 1000.0
                if not chain.publish():
                    print("synwave-chain: cannot write the statistics file", file=sys.stderr)
            notify("WATCHDOG=1")
            time.sleep(min(0.1, max(0.02, next_report - time.monotonic())))
    finally:
        notify("STOPPING=1")
        chain.stop()
        chain.publish("stopped")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
