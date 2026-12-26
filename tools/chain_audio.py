# =============================================================================
# SYNWAVE - tools/chain_audio.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The `aac:` and `mp2:` sources of the chain service: real audio that synwave-encoderd codes.

This module says which input of the encoder a source becomes (with ffmpeg for what the encoder cannot read by itself) and
watches what the encoder reports about the audio. No audio passes through here.
"""
from __future__ import annotations

import os
import re
import shlex
import sys
import shutil
import wave
from pathlib import Path

CODECS = ("aac", "mp2")
RATE = 48000
FILE_MAX = 256 * 1024 * 1024  # what synwave-encoderd reads into memory
URL_MAX = 800  # the command line of the encoder settings takes 1024 characters
# What ffmpeg may open for an address: never a file of this computer named by a playlist.
REMOTE_PROTOCOLS = "http,https,httpproxy,tcp,tls,crypto,hls,data"
FFMPEG = "exec ffmpeg -nostdin -hide_banner -loglevel error"
PCM = "-vn -f s16le -ar 48000 -ac 2 pipe:1"
# A source chosen from outside the settings file (the apply file): what its object may hold, and what each codec takes.
CHOSEN_FIELDS = ("subchannel", "codec", "input", "channel_mode", "sbr", "silence_after_s", "tls_verify", "psy_model",
                 "resample", "input_rate", "input_backup", "backup_after_s", "backup_return_s", "stereo_alarm_after_s")
# Told in "source_fields", for a client that may not know them; "test_input" stands for the test: inputs.
OPTIONAL_FIELDS = ("psy_model", "resample", "input_rate", "test_input", "input_backup", "stereo_alarm_after_s", "packets")
PACKET_FIELDS = ("subchannel", "codec", "packets")  # of a source with codec "packets"
PACKET_ADDRESSES = 16
# Whole numbers of a source that goes with a backup input or the stereo alarm: (lowest, highest).
BACKUP_TIMES = {"backup_after_s": (1, 3600), "backup_return_s": (0, 3600), "stereo_alarm_after_s": (0, 3600)}
TEST_SIGNAL = re.compile(r"tone(:[0-9]{1,5})?|sweep|noise|channels")
PSY_MODELS = ("improved", "classic", "tuned")
INPUT_RATES = (8000, 192000)  # the lowest and the highest rate synwave-encoderd converts from
CHOSEN_MAX = 64
CHOSEN_MODES = {"aac": ("auto", "mono", "stereo", "joint_stereo", "parametric_stereo"),
                "mp2": ("auto", "mono", "stereo", "joint_stereo", "dual_mono")}
FILE_NAME_MAX = 200
NOT_IN_ADDRESS = '"\\<>`{}|'  # written as %XX in an address
NO_AUDIO_AFTER_S = 3.0  # without a whole read for this long, the source gives no audio
START_GRACE_S = 10.0  # a stream may take this long to deliver its first audio


class AudioError(Exception):
    pass


def which(program: str):
    return shutil.which(program)


def printable(value: str) -> bool:
    return all(" " <= letter <= "~" for letter in value)


def plain_name(value: str) -> bool:
    """A file named inside a folder: no way up, no folder of its own choosing, nothing that could read as an option."""
    return (0 < len(value) <= FILE_NAME_MAX and printable(value) and value == value.strip() and value[0] not in "/-"
            and "\\" not in value and ":" not in value and ".." not in value.split("/"))


def test_signal(name: str) -> bool:
    """A signal of synwave-encoderd: tone, tone:HZ (20 to 20000), sweep, noise or channels."""
    found = TEST_SIGNAL.fullmatch(name)
    return bool(found) and (found.group(1) is None or 20 <= int(found.group(1)[1:]) <= 20000)


def packet_input_problem(value) -> str:
    """Why a packet input of the apply file is not taken; an empty string when it is."""
    if not isinstance(value, str) or not value or len(value) > URL_MAX or not printable(value):
        return f"input is text of up to {URL_MAX} plain characters"
    scheme, _, rest = value.partition(":")
    if scheme == "dir":
        return "" if plain_name(rest) else "dir: is followed by the name of a folder inside the audio folder"
    if scheme == "udp":
        found = re.fullmatch(r"(\[[0-9A-Fa-f:.%]+\]|[0-9]{1,3}(\.[0-9]{1,3}){3}):([0-9]{1,5})", rest)
        return "" if found and 0 < int(found.group(3)) <= 65535 else "udp: is followed by IP:PORT"
    return "a packet input is dir: or udp:"


def chosen_input_problem(value) -> str:
    """Why an input is not taken from the apply file; an empty string when it is. Stricter than the settings file, which
    only the operator writes."""
    if not isinstance(value, str) or not value or len(value) > URL_MAX or not printable(value):
        return f"input is text of up to {URL_MAX} plain characters"
    scheme, _, rest = value.partition(":")
    if scheme in ("file", "sdp"):
        return "" if plain_name(rest) else f"{scheme}: is followed by the name of a file inside the audio folder"
    if scheme in ("http", "https"):
        if not rest.startswith("//") or " " in value or any(letter in NOT_IN_ADDRESS for letter in value):
            return "an address is an http:// or https:// URL; write spaces and other characters as %XX"
        host = re.split(r"[/?#]", rest[2:], maxsplit=1)[0]
        if "@" in host:
            return "an address with a user name or password is not taken"
        return "" if re.fullmatch(r"(\[[0-9A-Fa-f:.]+\]|[A-Za-z0-9._-]+)(:[0-9]{1,5})?", host) else "the address names no host"
    if scheme == "test":
        return "" if test_signal(rest) else "test: is followed by tone, tone:HZ, sweep, noise or channels"
    if scheme == "alsa":
        good = re.fullmatch(r"(default|sysdefault|hw|plughw|dsnoop)(:[A-Za-z0-9_=,]{1,48})?", rest)
        return "" if good else "alsa: is followed by default, hw:CARD,DEVICE, plughw:CARD,DEVICE or the like"
    if scheme == "rtp":
        found = re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9.-]{0,63}:([0-9]{1,5})", rest)
        return "" if found and 0 < int(found.group(1)) <= 65535 else "rtp: is followed by ADDRESS:PORT"
    return "an input is file:, http://, https://, alsa:, sdp:, rtp: or test:"


def parse_packets(item: dict, where: str) -> dict:
    """A source with codec "packets" of the apply file."""
    if not set(item) <= set(PACKET_FIELDS):
        raise AudioError(where + "a packet source holds " + ", ".join(PACKET_FIELDS))
    lines = item.get("packets")
    if not isinstance(lines, list) or not 1 <= len(lines) <= PACKET_ADDRESSES:
        raise AudioError(where + f"packets is a list of 1 to {PACKET_ADDRESSES} addresses")
    found: dict = {}
    for line in lines:
        if not isinstance(line, dict) or set(line) != {"address", "input"}:
            raise AudioError(where + "each packet address holds address and input")
        address = line["address"]
        if type(address) is not int or not 1 <= address <= 1021 or address in found:
            raise AudioError(where + "address is a number from 1 to 1021, used once")
        problem = packet_input_problem(line["input"])
        if problem:
            raise AudioError(where + problem)
        found[address] = line["input"]
    return {"subchannel": item["subchannel"], "codec": "packets",
            "packets": [{"address": address, "input": found[address]} for address in sorted(found)]}


def parse_chosen(value) -> list:
    """The "sources" of an apply request, checked and in one shape; AudioError when anything in it is not understood."""
    if not isinstance(value, list) or len(value) > CHOSEN_MAX:
        raise AudioError(f"a list of at most {CHOSEN_MAX} sources")
    found: dict = {}
    for item in value:
        if not isinstance(item, dict) or not (item.get("codec") == "packets" or set(item) <= set(CHOSEN_FIELDS)):
            raise AudioError("a source holds " + ", ".join(CHOSEN_FIELDS))
        ident, codec = item.get("subchannel"), item.get("codec")
        if type(ident) is not int or not 0 <= ident <= 63 or ident in found:
            raise AudioError("subchannel is a number from 0 to 63, used once")
        where = f"sub-channel {ident}: "
        if codec == "packets":
            found[ident] = parse_packets(item, where)
            continue
        if codec not in CODECS:
            raise AudioError(where + "codec is aac, mp2 or packets")
        problem = chosen_input_problem(item.get("input"))
        if problem:
            raise AudioError(where + problem)
        entry = {"subchannel": ident, "codec": codec, "input": item["input"]}
        mode = item.get("channel_mode")
        if mode is not None:
            if mode not in CHOSEN_MODES[codec]:
                raise AudioError(where + f"channel_mode of {codec} is one of " + ", ".join(CHOSEN_MODES[codec]))
            entry["channel_mode"] = mode
        for name in ("sbr", "tls_verify"):
            if item.get(name) is not None:
                if type(item[name]) is not bool:
                    raise AudioError(where + f"{name} is true or false")
                entry[name] = item[name]
        if "sbr" in entry and codec != "aac":
            raise AudioError(where + "sbr goes with aac")
        backup = item.get("input_backup")
        if backup is not None:
            problem = chosen_input_problem(backup)
            if problem:
                raise AudioError(where + "input_backup: " + problem)
            entry["input_backup"] = backup
        for name, (low, high) in BACKUP_TIMES.items():
            number = item.get(name)
            if number is None:
                continue
            if type(number) is not int or not low <= number <= high:
                raise AudioError(where + f"{name} is a number from {low} to {high}")
            if name.startswith("backup_") and backup is None:
                raise AudioError(where + f"{name} goes with input_backup")
            entry[name] = number
        addresses = [item["input"]] + ([backup] if backup is not None else [])
        if "tls_verify" in entry and not any(value.startswith(("http://", "https://")) for value in addresses):
            raise AudioError(where + "tls_verify goes with an http:// or https:// address")
        model = item.get("psy_model")
        if model is not None:
            if model not in PSY_MODELS:
                raise AudioError(where + "psy_model is one of " + ", ".join(PSY_MODELS))
            entry["psy_model"] = model
        resample, rate = item.get("resample"), item.get("input_rate")
        if resample is not None:
            if type(resample) is not bool or not item["input"].startswith("file:"):
                raise AudioError(where + "resample is true or false and goes with a file: input")
            entry["resample"] = resample
        if rate is not None:
            if type(rate) is not int or not INPUT_RATES[0] <= rate <= INPUT_RATES[1] or resample is not True \
                    or item["input"].lower().endswith(".wav"):
                raise AudioError(where + f"input_rate is from {INPUT_RATES[0]} to {INPUT_RATES[1]}, for a raw file with resample on")
            entry["input_rate"] = rate
        silence = item.get("silence_after_s")
        if silence is not None:
            if type(silence) is not int or not 0 <= silence <= 3600:
                raise AudioError(where + "silence_after_s is a number from 0 to 3600")
            entry["silence_after_s"] = silence
        found[ident] = entry
    return [found[ident] for ident in sorted(found)]


def native_wav(path: Path, any_rate: bool = False) -> bool:
    """Whether synwave-encoderd reads the file by itself: PCM WAV of 16 or 24 bits, mono or stereo, at 48 kHz, or at a
    rate it converts from when `any_rate` (resample on)."""
    if path.suffix not in (".wav", ".WAV"):
        return False
    try:
        if path.stat().st_size > FILE_MAX:
            return False
        with wave.open(str(path), "rb") as sound:
            rate = sound.getframerate()
            return ((INPUT_RATES[0] <= rate <= INPUT_RATES[1] if any_rate else rate == RATE) and sound.getnchannels() in (1, 2) and sound.getsampwidth() in (2, 3)
                    and sound.getnframes() > 0)
    except (OSError, EOFError, wave.Error):
        return False


class AudioSource:
    """One `aac:INPUT` or `mp2:INPUT` of a sub-channel. `kind` is the sort of input, for the statistics: the address or
    path itself is never written there."""

    def __init__(self, codec: str, spec: str, folder: Path, tls_verify: bool = True):
        self.codec = codec
        self.path = None
        self.tls_verify = tls_verify  # of an https:// address: the certificate of its server has to be good
        self.resample = False  # a file at another rate is converted by the encoder itself
        self.input_rate = None  # the rate of a raw file, with resample
        scheme, colon, rest = spec.partition(":")
        if not colon or not rest:
            raise AudioError(f"{codec}: is followed by file:PATH, an http:// or https:// address, alsa:DEVICE, "
                             "sdp:FILE, rtp:ADDRESS:PORT or test:SIGNAL")
        if scheme in ("file", "sdp"):
            self.kind = scheme
            self.path = (folder / rest).resolve()
            if not self.path.is_file():
                raise AudioError(f"cannot read {self.path}")
            if scheme == "file" and not native_wav(self.path):
                self.need("ffmpeg", "this file")
        elif scheme in ("http", "https"):
            if not rest.startswith("//") or len(spec) > URL_MAX or not printable(spec) or " " in spec:
                raise AudioError("the address of a stream is an http:// or https:// URL without spaces; write other "
                                 "characters as %XX")
            if "@" in rest.split("/")[2]:
                raise AudioError("an address with a user name or password is not taken")
            self.kind = scheme
            self.need("ffmpeg", "a stream")
        elif scheme == "alsa":
            if not re.fullmatch(r"[A-Za-z0-9_:,.=][A-Za-z0-9_:,.=-]{0,63}", rest):
                raise AudioError("alsa: is followed by a device name, such as plughw:1,0 (arecord -L lists them)")
            self.kind = scheme
            self.need("arecord", "a sound card")
        elif scheme == "rtp":
            self.kind = scheme
        elif scheme == "test":
            if not test_signal(rest):
                raise AudioError("test: is followed by tone, tone:HZ, sweep, noise or channels")
            self.kind = scheme
        else:
            raise AudioError(f"{codec}:{scheme}: is not an input; use file:, http://, https://, alsa:, sdp:, rtp: or test:")
        self.value = spec

    @staticmethod
    def need(program: str, what: str) -> None:
        if which(program) is None:
            package = "alsa-utils" if program == "arecord" else program
            raise AudioError(f"{what} needs the program {program} (package {package}), which is not installed")

    def live(self) -> bool:
        return self.kind != "file"

    def backup_lines(self, ident: int, run: Path, taken: list) -> list:
        """The settings that make this the backup of the source whose lines are `taken`: its input, and the raw format and
        decoder it needs, which synwave-encoderd shares between the two."""
        set_already = {line.partition(" = ")[0] for line in taken}
        lines = []
        for line in self.encoder_lines(ident, run, f"audio_{ident}_backup"):
            key, _, value = line.partition(" = ")
            if key == "dab_input":
                lines.append(f"dab_input_backup = {value}")
            elif key in ("dab_input_format", "dab_input_channels", "dab_input_decoder") and key not in set_already:
                lines.append(line)
        return lines

    def encoder_lines(self, ident: int, run: Path, link_name: str = None) -> list:
        """The dab_input settings of synwave-encoderd. Paths handed to a command go through a link of a plain name in
        `run`, since its command line takes ASCII only."""
        if self.kind == "file" and self.input_rate is not None:  # raw 16 bit stereo at that rate
            return [f"dab_input = file:{self.path}", "dab_input_format = s16", "dab_input_channels = 2",
                    "dab_input_resample = on", f"dab_input_rate = {self.input_rate}"]
        if self.kind == "file" and native_wav(self.path, self.resample):
            return [f"dab_input = file:{self.path}"] + (["dab_input_resample = on"] if self.resample else [])
        if self.kind == "sdp":
            return [f"dab_input = sdp:{self.path}"]
        if self.kind == "alsa":
            return [f"dab_input = {self.value}", "dab_input_format = s16", "dab_input_channels = 2"]
        if self.kind in ("rtp", "test"):
            return [f"dab_input = {self.value}"]
        pcm = ["dab_input_format = s16", "dab_input_channels = 2"]
        if self.kind == "file":
            suffix = self.path.suffix if re.fullmatch(r"\.[A-Za-z0-9]{1,8}", self.path.suffix) else ""
            link = run / f"{link_name or f'audio_{ident}'}{suffix}"
            run.mkdir(parents=True, exist_ok=True)
            if link.is_symlink() or link.exists():
                link.unlink()
            try:
                os.symlink(self.path, link)
                name = link.name
            except OSError:
                name = str(self.path)
                if not printable(name):
                    raise AudioError(f"cannot make a link to {name}") from None
            return [f"dab_input = command:{FFMPEG} -stream_loop -1 -i {shlex.quote('file:' + name)} {PCM}"] + pcm
        playlist = self.value.split("?", 1)[0].lower().endswith(".m3u8")
        if self.kind == "http" and not playlist:
            # The encoder fetches it, which gives it the titles of the stream for the dynamic label.
            return [f"dab_input = {self.value}",
                    f"dab_input_decoder = {FFMPEG} -probesize 65536 -analyzeduration 1000000 -i pipe:0 {PCM}"] + pcm
        options = (f"-protocol_whitelist {REMOTE_PROTOCOLS} -rw_timeout 15000000 -reconnect 1 -reconnect_streamed 1 "
                   "-reconnect_delay_max 30")
        if self.kind == "https" and self.tls_verify:
            options += " -tls_verify 1"
            if playlist:  # ffmpeg does not check the further addresses that a playlist names
                print("synwave-chain: HLS over https: only the certificate of the written address is checked",
                      file=sys.stderr)
        lines = [f"dab_input = command:{FFMPEG} {options} -i {shlex.quote(self.value)} {PCM}"] + pcm
        if not playlist:  # a continuous stream runs on the clock of its server; a playlist comes in pieces
            lines += ["dab_input_drift = on", "dab_input_buffer_ms = 500"]
        return lines


class Watch:
    """What the encoder of one audio source says about it, over time. `now` is a steady clock in seconds."""

    def __init__(self, ident: int, source: AudioSource, now: float):
        self.ident, self.source = ident, source
        self.began = now
        self.good = None  # when audio last arrived whole
        self.seen = None  # (frames, starved frames) of the status before
        self.state = "starting"

    def lost(self, now: float) -> None:
        """The encoder is not running."""
        self.seen = None
        self.good = None
        self.began = now

    def update(self, status, now: float) -> bool:
        """True when the state changed."""
        before = self.state
        dab = status.get("dab") if isinstance(status, dict) else None
        given = dab.get("input") if isinstance(dab, dict) else None
        if not isinstance(given, dict):
            self.state = "starting"
            return self.state != before
        frames, starved = status.get("frames"), given.get("starved_frames")
        if not isinstance(frames, int) or not isinstance(starved, int):
            return False
        if self.seen is not None and frames > self.seen[0] and starved - self.seen[1] < (frames - self.seen[0]) / 2:
            self.good = now
        if self.seen is None or frames != self.seen[0]:
            self.seen = (frames, starved)
        level = dab.get("level")
        if self.good is not None and now - self.good <= NO_AUDIO_AFTER_S:
            self.state = "silent" if isinstance(level, dict) and level.get("silent") is True else "ok"
        elif now - (self.good if self.good is not None else self.began) > (
                NO_AUDIO_AFTER_S if self.good is not None else START_GRACE_S):
            self.state = "no_audio"
        return self.state != before

    def report(self, status) -> dict:
        dab = status.get("dab") if isinstance(status, dict) else None
        dab = dab if isinstance(dab, dict) else {}
        given = dab.get("input") if isinstance(dab.get("input"), dict) else {}
        level = dab.get("level") if isinstance(dab.get("level"), dict) else None
        report = {"state": self.state if status is not None else "waiting", "restarts": given.get("restarts"),
                  "starved_frames": given.get("starved_frames"), "level": level if status is not None else None}
        backup = given.get("backup")
        if status is not None and isinstance(backup, dict):  # only while a backup input is named
            report["backup"] = {"active": backup.get("active") is True, "switches": backup.get("switches")}
        return report

    def message(self, status) -> str:
        if self.state == "ok":
            return f"sub-channel {self.ident}: audio from the {self.source.kind} input"
        if self.state == "silent":
            return f"sub-channel {self.ident}: the {self.source.kind} input is silent"
        hint = {"file": "check the file", "alsa": "check the device (arecord -L)",
                "http": "check the address; a server that moves to https needs the https:// address",
                "https": "check the address and the certificate of the server"}.get(self.source.kind, "check that the stream is being sent")
        return (f"sub-channel {self.ident}: no audio from the {self.source.kind} input, silence is coded in its place; "
                f"{hint}. It is tried again by itself")
