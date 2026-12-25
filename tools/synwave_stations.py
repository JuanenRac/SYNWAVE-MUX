#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tools/synwave_stations.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Streaming stations into one DAB+ multiplex.

    python3 synwave_stations.py --config stations.conf

For each station it takes a stream (with a backup address and a fallback file), evens its loudness (with our own leveller,
inside this process, or with the loudnorm filter of ffmpeg), meters it, hands it to a
DAB+ encoder with the title of the stream as dynamic label and the logo as slide, and runs synwave_chain.py with the
multiplex that follows from the list, which writes ETI and EDI. A small API on the loopback address adds, changes and
removes stations, gives the levels and the audio of each one, and plays one on the audio output of this computer.
The encoder is synwave-encoderd of SYNWAVE-ENCODER; ODR-AudioEnc with ODR-PadEnc (programs of Opendigitalradio that the
user installs) can be chosen for the service or for a station and take over when ours is missing or keeps failing; or a
command of the user. Nothing is transmitted: there is no radio output here. See docs/STATIONS.md."""
from __future__ import annotations

import array
import base64
import datetime
import hmac
import json
import os
import queue
import re
import shlex
import shutil
import socket
import signal
import subprocess
import sys
import threading
import time
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent))

import chain_network  # noqa: E402
import station_audio as audio  # noqa: E402
import station_leveller as levelling  # noqa: E402
import station_model as model  # noqa: E402
import station_net as net  # noqa: E402
from station_languages import LANGUAGES  # noqa: E402
from station_text import dab_label  # noqa: E402
from synwave_chain import find_program  # noqa: E402

LOGO_MAX = 2 * 1024 * 1024  # bytes of a picture given as logo
SLIDE_MAX = 50 * 1024  # bytes of a slide of the simple profile
BODY_MAX = 16 * 1024
LISTENERS_MAX = 8
EVENTS_KEPT = 100
PREVIEW_S = 60.0  # how long a stream is listened to before it is added
PAD_BYTES = 58
SBR_ALWAYS_MAX = 48  # DAB+ up to this bit rate is always coded with SBR; parametric stereo only when chosen
STUCK_S = 10.0  # a program that takes no audio for this long is started again
FAILURES_MAX = 3  # our encoder ending or standing still this many times in a row: ODR-AudioEnc takes the station
STEADY_ENCODER_S = 60.0  # running this long, the failures before are forgotten
ENCODER_BUFFER_MS = 500  # audio our encoder keeps waiting, so that a busy computer does not leave gaps
SBR_AUTO_MAX = 80  # our encoder is told to use SBR up to this bit rate, as ODR-AudioEnc chooses by itself
LOGO_RETRY_S = 300.0


class ConfigError(Exception):
    pass


DEFAULTS = {
    "data_dir": "stations-out", "seed_file": "", "listen": "127.0.0.1:8480", "token_file": "", "statistics_file": "",
    "encoder": "synwave", "encoder_fallback": "on", "encoderd_program": "synwave-encoderd",
    "encoder_input_port_base": "9301", "encoder_command": "", "audioenc_program": "odr-audioenc", "padenc_program": "odr-padenc",
    "ffmpeg_program": "ffmpeg", "monitor_program": "aplay", "monitor_device": "default", "mux_program": "synwave-muxd",
    "chain_program": "", "encoder_port_base": "9001", "ensemble_id": "E5F0", "ensemble_label": "SYNWAVE TEST",
    "ensemble_short_label": "SYNWAVE", "ecc": "E2", "lto_half_hours": "auto", "eti_tcp_listen": "127.0.0.1:9101",
    "edi_tcp_listen": "127.0.0.1:9100", "edi_udp": "", "channel": "12B", "retry_s": "2", "retry_max_s": "120",
    "probe_s": "30", "probe_max_s": "300", "stall_s": "8", "dead_air_s": "30", "private_networks": "",
    "write_eti_file": "off", "write_edi_file": "off",
    "leveller": "synwave", "leveller_fallback": "on", "leveller_library": "",
}
SWITCH = {"on": True, "true": True, "yes": True, "1": True, "off": False, "false": False, "no": False, "0": False}


def load_config(path: Path) -> dict:
    values = dict(DEFAULTS)
    try:
        text = path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as error:
        raise ConfigError(f"cannot read {path}: {error}") from error
    for number, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        key, equals, value = (part.strip() for part in line.partition("="))
        if not equals or key not in DEFAULTS:
            raise ConfigError(f"line {number}: unknown key or no value: {key}")
        values[key] = value
    folder = path.resolve().parent
    for key in ("data_dir", "seed_file", "token_file", "statistics_file", "chain_program", "leveller_library"):
        if values[key]:
            values[key] = str((folder / values[key]).resolve())
    values["chain_program"] = values["chain_program"] or str(Path(__file__).resolve().parent / "synwave_chain.py")
    values["token_file"] = values["token_file"] or str(Path(values["data_dir"]) / "api-token")
    values["statistics_file"] = values["statistics_file"] or str(Path(values["data_dir"]) / "statistics.json")
    if values["encoder"] not in model.ENCODERS + ("custom", "none"):
        raise ConfigError("encoder is synwave, odr, custom or none")
    if values["encoder"] == "custom" and not values["encoder_command"]:
        raise ConfigError("encoder = custom needs encoder_command")
    if values["leveller"] not in levelling.LEVELLERS:
        raise ConfigError("leveller is synwave or loudnorm")
    for key in ("write_eti_file", "write_edi_file", "encoder_fallback", "leveller_fallback"):
        if values[key].lower() not in SWITCH:
            raise ConfigError(f"{key} is on or off")
    host, _, port = values["listen"].rpartition(":")
    if host not in ("127.0.0.1", "::1", "localhost") or not port.isdigit():
        raise ConfigError("listen is a loopback address and a port: the API is for the server of this computer")
    try:
        net.Policy.parse(values["private_networks"])
    except ValueError as error:
        raise ConfigError(f"private_networks: addresses or networks such as 192.168.1.0/24 ({error})") from error
    for key in ("encoder_port_base", "encoder_input_port_base", "retry_s", "retry_max_s", "probe_s", "probe_max_s", "stall_s", "dead_air_s"):
        if not values[key].isdigit() or int(values[key]) < 1:
            raise ConfigError(f"{key} is a whole number above 0")
    return values


def now_text() -> str:
    return datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")


def organisation(multiplex: str) -> list:
    """What of a multiplex cannot change without starting the multiplexer again."""
    return [line for line in multiplex.splitlines()
            if line.startswith("[") or line.partition(" =")[0] in ("id", "bitrate_kbps", "level", "protection", "component")]


class Sink:
    """A program that takes PCM on its standard input, fed without ever holding up the clock."""

    def __init__(self, command: list, cwd=None):
        self.command, self.cwd = command, cwd
        self.queue: queue.Queue = queue.Queue(maxsize=80)  # two seconds
        self.process = None
        self.full_since = None  # since when the program has taken nothing
        self.dropped = 0
        self.starts = 0
        self.due = 0.0
        self.closed = False
        self.error = ""

    def running(self) -> bool:
        return self.process is not None and self.process.poll() is None

    def supervise(self) -> None:
        if self.full_since is not None and self.running() and time.monotonic() - self.full_since > STUCK_S:
            self.process.kill()  # it takes nothing: started again
            self.full_since = None
        if self.closed or self.running() or time.monotonic() < self.due:
            return
        self.due = time.monotonic() + 3.0
        try:
            self.process = subprocess.Popen(self.command, stdin=subprocess.PIPE, cwd=self.cwd, stdout=subprocess.DEVNULL)
        except OSError as error:
            self.error = str(error)
            return
        self.error = ""
        self.full_since = None
        self.starts += 1
        while not self.queue.empty():
            self.queue.get_nowait()
        threading.Thread(target=self._write, args=(self.process,), daemon=True).start()

    def _write(self, process) -> None:
        try:
            while not self.closed and process.poll() is None:
                try:
                    chunk = self.queue.get(timeout=0.5)
                except queue.Empty:
                    continue
                process.stdin.write(chunk)
                process.stdin.flush()
        except (OSError, ValueError):
            pass

    def put(self, chunk: bytes) -> None:
        if not self.running():
            return
        try:
            self.queue.put_nowait(chunk)
            self.full_since = None
        except queue.Full:
            self.dropped += 1
            if self.full_since is None:
                self.full_since = time.monotonic()

    def close(self) -> None:
        self.closed = True
        if self.process is not None:
            try:
                self.process.kill()
                self.process.wait(5)
            except (OSError, subprocess.SubprocessError):
                pass


class NativeSink(Sink):
    """synwave-encoderd: it takes the PCM on a TCP port of the loopback instead of its standard input, says in its status
    file how many frames it has made, and is counted as failing when it ends or stands still soon after it was started."""

    def __init__(self, command: list, cwd: str, port: int, status_file: Path):
        super().__init__(command, cwd)
        self.port, self.status_file = port, status_file
        self.failures = 0
        self.replaceable = True  # whether another encoder can take over; if not, ours is started again and again
        self.began = 0.0
        self.frames = None
        self.moved = 0.0

    @property
    def broken(self) -> bool:
        return self.failures >= FAILURES_MAX

    def supervise(self) -> None:
        now = time.monotonic()
        if self.running():
            self._watch(now)
        elif self.process is not None and self.began:
            self.failures = 1 if now - self.began >= STEADY_ENCODER_S else self.failures + 1
            self.began = 0.0
        elif self.process is None and now >= self.due and self.error:
            self.failures += 1  # it could not be started at all
        if self.closed or self.running() or now < self.due or (self.broken and self.replaceable):
            return
        self.due = now + 3.0
        self.status_file.unlink(missing_ok=True)
        try:
            self.process = subprocess.Popen(self.command, stdin=subprocess.DEVNULL, cwd=self.cwd, stdout=subprocess.DEVNULL)
        except OSError as error:
            self.error = str(error)
            return
        self.error = ""
        self.full_since = None
        self.starts += 1
        self.began = self.moved = now
        self.frames = None
        while not self.queue.empty():
            self.queue.get_nowait()
        threading.Thread(target=self._write, args=(self.process,), daemon=True).start()

    def _watch(self, now: float) -> None:
        try:
            frames = json.loads(self.status_file.read_text(encoding="utf-8")).get("frames")
        except (OSError, ValueError, AttributeError):
            frames = self.frames
        if frames != self.frames:
            self.frames, self.moved = frames, now
        stuck = self.full_since is not None and now - self.full_since > STUCK_S
        if stuck or now - self.moved > STUCK_S:
            self.process.kill()
            self.full_since = None

    def stopped_on_purpose(self) -> None:
        self.began = 0.0

    def _write(self, process) -> None:
        link = None
        while not self.closed and process.poll() is None:
            try:
                if link is None:
                    try:
                        link = socket.create_connection(("127.0.0.1", self.port), timeout=5)
                    except OSError:
                        time.sleep(0.1)  # it is still starting
                        continue
                link.sendall(self.queue.get(timeout=0.5))
            except queue.Empty:
                continue
            except OSError:
                if link is not None:
                    link.close()
                link = None
        if link is not None:
            link.close()


class Companion:
    """A program beside the encoder (the PAD encoder): started again when it ends."""

    def __init__(self, command: list, cwd):
        self.command, self.cwd = command, cwd
        self.process = None
        self.due = 0.0

    def supervise(self) -> None:
        if (self.process is not None and self.process.poll() is None) or time.monotonic() < self.due:
            return
        self.due = time.monotonic() + 3.0
        try:
            self.process = subprocess.Popen(self.command, cwd=self.cwd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        except OSError:
            self.process = None

    def close(self) -> None:
        if self.process is not None:
            try:
                self.process.kill()
                self.process.wait(5)
            except (OSError, subprocess.SubprocessError):
                pass
        self.process = None


def installed(config: dict) -> dict:
    """Which of the encoders this service can start are on this computer."""
    def there(name: str) -> bool:
        return shutil.which(find_program(config[name])) is not None

    return {"synwave": there("encoderd_program"), "odr": there("audioenc_program") and there("padenc_program")}


def encoder_of(config: dict, item: dict, general: str, available: dict) -> tuple:
    """(encoder that a station uses, why it is not the one asked for: "" or "not_installed")."""
    wanted = item.get("encoder") or general or config["encoder"]
    if wanted == "synwave" and not available["synwave"] and available["odr"] and SWITCH[config["encoder_fallback"].lower()]:
        return "odr", "not_installed"
    return wanted, ""


def native_settings(config: dict, item: dict) -> str:
    """The settings file of synwave-encoderd of one station; its paths are in the folder of the station."""
    mode = item["channel_mode"]
    lines = [f"source = {'mp2' if item['codec'] == 'dab' else 'aac'}", f"bitrate_kbps = {item['bitrate_kbps']}",
             f"subchannel_id = {item['id']}", f"channel_mode = {mode}"]
    if item["codec"] == "dab+" and (asks_sbr(item) or item["bitrate_kbps"] <= SBR_AUTO_MAX):
        lines.append("sbr = on")
    port = int(config["encoder_port_base"]) + item["id"]
    listen = int(config["encoder_input_port_base"]) + item["id"]
    lines += [f"dab_input = tcp:127.0.0.1:{listen}", "dab_input_format = s16",
              f"dab_input_channels = {channels_of(item)}", "dab_input_drift = on", f"dab_input_buffer_ms = {ENCODER_BUFFER_MS}",
              f"edi_connect = 127.0.0.1:{port}", "pad_file = pad.conf", "dls_file = dls.txt", "slides_dir = slides",
              "slide_seconds = 10", "state_file = mot.state", "status_file = encoder.json", "status_interval_ms = 1000",
              "pace = realtime"]
    if item.get("psy_model"):
        lines.append(f"psy_model = {item['psy_model']}")
    return "\n".join(lines) + "\n"


def native_pad(item: dict) -> str:
    """The label is the line of dls.txt; this text is only there until it is read."""
    return f"xpad = variable\nsubfield_bytes = 16\ncharset = ebu\ndl_plus = true\ntext = {item['label']}\n"


def sbr_available(config: dict) -> bool:
    """Whether the configured encoder can be told to use SBR: ours, ODR-AudioEnc, or a command that takes {sbr}."""
    return config["encoder"] in model.ENCODERS or (config["encoder"] == "custom" and "{sbr}" in config["encoder_command"])


def asks_sbr(item: dict) -> bool:
    """Whether DAB+ is coded with SBR whatever the encoder would choose. At 48 kbit/s or less it always is: left to
    itself the encoder would add parametric stereo, which is only ever used when a person chose it."""
    return item["codec"] == "dab+" and (bool(item["sbr"]) or item["channel_mode"] == "parametric_stereo"
                                        or item["bitrate_kbps"] <= SBR_ALWAYS_MAX)


def capabilities(installed_now: dict, general: str) -> list:
    """What each of the two encoders can be told by this service: the codings, their channel modes with the bit rates of
    each, and its own options. A client offers what is listed for the encoder of the station."""
    found = []
    for ident, name in (("synwave", "SYNWAVE-ENCODER"), ("odr", "ODR-AudioEnc")):
        codecs = {}
        for codec, modes in model.CHANNEL_MODES.items():
            rates = model.BITRATES if codec == "dab+" else model.MP2_BITRATES
            most = {"mono": model.ODR_MONO_MAX} if ident == "odr" and codec == "dab+" else {}
            codecs[codec] = {"sample_rates_hz": [48000],
                             "channel_modes": {mode: [r for r in rates if r <= most.get(mode, r)] for mode in modes}}
        codecs["dab+"]["sbr"] = {"selectable": True, "always_up_to_kbps": SBR_ALWAYS_MAX,
                                 **({"automatic_up_to_kbps": SBR_AUTO_MAX} if ident == "synwave" else {})}
        options = [{"field": "psy_model", "values": list(model.PSY_MODELS), "default": "",
                    "codecs": list(model.CHANNEL_MODES)}] if ident == "synwave" else []
        found.append({"id": ident, "name": name, "installed": bool(installed_now.get(ident)), "default": ident == general,
                      "codecs": codecs, "options": options})
    return found


def channel_modes(config: dict) -> dict:
    """What the configured encoder can be told, per coding: ODR-AudioEnc all of them; a command of the user what its
    placeholders allow; nothing without an encoder."""
    command = config["encoder_command"]
    if config["encoder"] in model.ENCODERS or (config["encoder"] == "custom" and "{channel_mode}" in command):
        return {codec: list(modes) for codec, modes in model.CHANNEL_MODES.items()}
    if config["encoder"] == "custom" and "{channels}" in command:
        return {codec: ["stereo", "mono"] for codec in model.CODECS}
    return {}


def channels_of(item: dict) -> int:
    return 1 if item["channel_mode"] == "mono" else 2


def downmix(chunk: bytes) -> bytes:
    """16 bit stereo to mono, the mean of both channels."""
    samples = array.array("h", chunk)
    return array.array("h", [(left + right) >> 1 for left, right in zip(samples[0::2], samples[1::2])]).tobytes()


DAB_MODE = {"stereo": "s", "joint_stereo": "j", "dual_mono": "d", "mono": "m"}


def encoder_commands(config: dict, item: dict, run: Path, kind: str = "") -> tuple:
    """(command of the encoder or None, command of the PAD encoder or None) for one station with the encoder `kind`."""
    kind = kind or item.get("encoder") or config["encoder"]
    port = int(config["encoder_port_base"]) + item["id"]
    pad = f"synwave{os.getpid()}s{item['id']}"
    values = {"bitrate": item["bitrate_kbps"], "port": port, "pad_id": pad, "id": item["id"],
              "dls": str(run / "dls.txt"), "slides": str(run / "slides"), "sbr": int(asks_sbr(item)), "codec": item["codec"],
              "ps": int(item["channel_mode"] == "parametric_stereo"), "channels": channels_of(item),
              "channel_mode": item["channel_mode"]}
    if kind == "none" or item["external_encoder"]:
        return None, None
    if kind == "synwave":
        return [find_program(config["encoderd_program"]), "--config", str(run / "encoder.conf")], None
    if kind == "custom":
        return [part.format(**values) for part in shlex.split(config["encoder_command"])], None
    encoder = [config["audioenc_program"], "-i", "-", "-f", "raw", "-b", str(item["bitrate_kbps"]), "-r", "48000",
               "-c", str(channels_of(item)), "-e", f"tcp://127.0.0.1:{port}", "-p", str(PAD_BYTES), "-P", pad]
    if item["codec"] == "dab":
        encoder += ["--dab", f"--dabmode={DAB_MODE[item['channel_mode']]}"]  # MPEG-1 Layer II
    elif item["channel_mode"] == "parametric_stereo":
        encoder.append("--ps")  # HE-AAC v2
    elif asks_sbr(item):
        encoder.append("--sbr")  # HE-AAC without parametric stereo; without it ODR-AudioEnc chooses from the bit rate
    padder = [config["padenc_program"], "-o", pad, "-t", str(run / "dls.txt"), "-d", str(run / "slides"), "-s", "10"]
    return encoder, padder


def picture_kind(data: bytes) -> str:
    if data.startswith(b"\x89PNG\r\n\x1a\n"):
        return "png"
    if data.startswith(b"\xff\xd8\xff"):
        return "jpg"
    if data.startswith((b"GIF87a", b"GIF89a")):
        return "gif"
    return "webp" if data[:4] == b"RIFF" and data[8:12] == b"WEBP" else ""


def public_address(url: str, policy: net.Policy = None) -> bool:
    """Whether an address may be followed: http or https, to the internet or to a network the operator named."""
    try:
        parts = net.split(url)
        (policy or net.Policy()).resolve(parts.hostname, parts.port or 80)
    except OSError:
        return False
    return True


def fetch_picture(url: str, policy: net.Policy = None, verify: bool = True) -> bytes:
    try:
        with net.open_url(url, policy or net.Policy(), {"User-Agent": audio.USER_AGENT}, timeout=10,
                          verify=verify) as response:
            data = response.read(LOGO_MAX + 1)
    except Exception:
        return b""
    return data if len(data) <= LOGO_MAX and picture_kind(data) else b""


def render_slide(ffmpeg: str, source: Path, target: Path) -> bool:
    """A 320x240 JPEG under 50 kB, the slide every receiver with a screen can show."""
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary = target.parent.parent / "slide.jpg"
    # Laid on white: the transparent parts of a logo would else come out black, and a dark logo would be lost.
    frame = ("color=white:s=320x240,format=rgb24[ground];[0:v]scale=320:240:force_original_aspect_ratio=decrease,format=rgba[logo];"
             "[ground][logo]overlay=(W-w)/2:(H-h)/2:format=rgb,format=yuvj420p")
    for quality in (4, 8, 15, 25):
        try:
            done = subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-protocol_whitelist", "file,pipe",
                                   "-max_pixels", "16000000", "-i", str(source), "-filter_complex", frame, "-frames:v", "1",
                                   "-q:v", str(quality), str(temporary)], timeout=20, capture_output=True)
        except (OSError, subprocess.SubprocessError):
            return False
        if done.returncode == 0 and temporary.is_file() and temporary.stat().st_size <= SLIDE_MAX:
            os.replace(temporary, target)
            return True
    return False


class ExternalInput:
    """Stands where the sources of a station would be when an encoder of the user feeds the multiplexer: the audio never
    passes through this service, so there is nothing to measure or to hear."""

    on_air = "external"
    decoder = None
    sources: list = []
    switches = 0
    blocked = certificate = dead_air = failed_round = hls = False

    def frame(self) -> bytes:
        return bytes(audio.CHUNK)

    def stop(self) -> None:
        pass


class Channel:
    """One enabled station while it runs."""

    def __init__(self, service: "Service", item: dict):
        self.service, self.item = service, item
        config = service.config
        self.run = service.data / "run" / f"station_{item['id']}"
        (self.run / "slides").mkdir(parents=True, exist_ok=True)
        sources = [(kind, value) for kind, value in (("main", item["url"]), ("backup", item["backup_url"])) if value]
        if item["fallback_file"]:
            sources.append(("file", str(service.data / "media" / item["fallback_file"])))
        self.external = bool(item["external_encoder"])
        self.sources = sources
        self.leveller_kind, self.leveller_missing = ("", "") if self.external else service.leveller_of(item)
        self.selector = ExternalInput() if self.external else service.selector(sources, self.leveller_kind, item["tls_verify"])
        self.meter = audio.Meter()
        self.encoder = self.padder = None
        self.encoder_kind, self.fallback = "", ""
        self.make_encoder()
        self.listeners: list = []
        self.label = None
        self.logo_url = ""
        self.logo_retry = None  # when to ask again for a logo that did not arrive
        self.on_air = ""
        if not self.external:  # the label and the picture are then those of the external encoder
            self.write_label()
            threading.Thread(target=service.slides, args=(item["id"],), daemon=True).start()

    def make_encoder(self, failed: bool = False) -> None:
        """The encoder of this station and its PAD encoder; `failed`: ours keeps failing and ODR-AudioEnc takes over."""
        config, item = self.service.config, self.item
        for program in (self.encoder, self.padder):
            if program is not None:
                program.close()
        kind, why = encoder_of(config, item, self.service.store.encoder, self.service.available)
        if failed:
            kind, why = "odr", "failed"
        self.encoder_kind, self.fallback = ("", "") if self.external or kind == "none" else (kind, why)
        command, padder = encoder_commands(config, item, self.run, kind)
        if command is None:
            self.encoder = None
        elif kind == "synwave":
            model.write_text(self.run / "encoder.conf", native_settings(config, item))
            model.write_text(self.run / "pad.conf", native_pad(item))
            self.encoder = NativeSink(command, str(self.run), int(config["encoder_input_port_base"]) + item["id"],
                                      self.run / "encoder.json")
        else:
            self.encoder = Sink(command, cwd=str(self.run))
        self.padder = None if padder is None else Companion(padder, str(self.run))
        if self.fallback:
            print(f"synwave-stations: station {item['id']}: our encoder "
                  f"{'keeps failing' if why == 'failed' else 'is not installed'}: ODR-AudioEnc is used", file=sys.stderr)

    def make_leveller(self) -> None:
        """Takes the leveller in force; the sources are opened again when it is another one."""
        if self.external:
            return
        kind, self.leveller_missing = self.service.leveller_of(self.item)
        if kind != self.leveller_kind:
            self.leveller_kind = kind
            self.selector.stop()
            self.selector = self.service.selector(self.sources, kind, self.item["tls_verify"])

    @property
    def title(self) -> str:
        decoder = self.selector.decoder
        return decoder.title if decoder is not None and self.selector.on_air in ("main", "backup") else ""

    def write_label(self) -> None:
        """The dynamic label: the title of the stream, else the text of the station, else its name."""
        # A title in a script that the label cannot hold gives way to the text of the station.
        label = dab_label(self.title) or dab_label(self.item["text"]) or dab_label(self.item["name"]) or self.item["label"]
        if label != self.label:
            temporary = self.run / "dls.tmp"
            temporary.write_text(label + "\n", encoding="utf-8")
            try:
                os.replace(temporary, self.run / "dls.txt")
            except OSError:
                return  # being read: written again in a moment
            self.label = label

    def tick(self) -> bytes:
        chunk = self.selector.frame()
        self.meter.add(chunk)
        if self.encoder is not None and self.service.store.output:
            self.encoder.put(downmix(chunk) if channels_of(self.item) == 1 else chunk)
        for listener in list(self.listeners):
            try:
                listener.put_nowait(chunk)
            except queue.Full:
                pass
        return chunk

    def housekeeping(self) -> None:
        if self.service.store.output:
            if isinstance(self.encoder, NativeSink):
                self.encoder.replaceable = (self.service.available["odr"]
                                            and SWITCH[self.service.config["encoder_fallback"].lower()])
                if self.encoder.broken and self.encoder.replaceable:
                    self.make_encoder(failed=True)
            for program in (self.encoder, self.padder):
                if program is not None:
                    program.supervise()
        if not self.external:
            self.write_label()
        if self.selector.on_air != self.on_air:
            self.on_air = self.selector.on_air
            self.service.event(self.item, self.on_air)
        decoder = self.selector.decoder
        url = decoder.logo_url if decoder is not None else ""
        again = self.logo_retry is not None and time.monotonic() >= self.logo_retry
        if url and (url != self.logo_url or again) and self.item["logo_from_stream"]:
            self.logo_url, self.logo_retry = url, None
            threading.Thread(target=self.fetch_logo, args=(url,), daemon=True).start()

    def fetch_logo(self, url: str) -> None:
        if not self.service.stream_logo(self.item["id"], url):
            self.logo_retry = time.monotonic() + LOGO_RETRY_S

    def alarms(self, mux_state) -> list:
        found = []
        # The source of this moment, as the status reports it; self.on_air is only what was last written in the events.
        on_air = self.selector.on_air
        if self.selector.blocked and on_air == "silence":
            found.append({"code": "BLOCKED", "severity": "critical"})
        if self.selector.certificate and on_air == "silence":
            found.append({"code": "CERTIFICATE", "severity": "critical"})
        if on_air == "silence" and (self.selector.failed_round or not self.selector.sources):
            found.append({"code": "SILENCE", "severity": "critical"})
        elif on_air in ("backup", "file"):
            found.append({"code": on_air.upper(), "severity": "warning"})
        if self.selector.dead_air:
            found.append({"code": "DEAD_AIR", "severity": "warning"})
        if self.fallback:
            found.append({"code": "ENCODER_FALLBACK", "severity": "warning", "reason": self.fallback})
        if self.leveller_missing:
            found.append({"code": "LEVELLER_FALLBACK", "severity": "warning", "reason": self.leveller_missing})
        if not self.service.store.output:
            return found  # no encoder runs while the output is stopped
        if self.external:
            blocked = self.service.external_blocked(self.item)
            if blocked:
                found.append({"code": blocked, "severity": "critical"})
            elif mux_state not in (None, "ok"):
                found.append({"code": "MUX_INPUT", "severity": "warning"})
            return found
        if self.encoder is not None and not self.encoder.running():
            found.append({"code": "ENCODER", "severity": "critical"})
        elif mux_state in ("stale", "silent") and self.encoder is not None:
            found.append({"code": "MUX_INPUT", "severity": "warning"})
        return found

    def levels(self):
        """The levels of what was decoded, or None while there is no audio of any source: nothing is made up."""
        return None if self.selector.on_air in ("silence", "external") else self.meter.levels()

    def stop_programs(self) -> None:
        for program in (self.encoder, self.padder):
            if isinstance(program, Sink):
                if program.process is not None:
                    try:
                        program.process.kill()
                        program.process.wait(5)
                    except (OSError, subprocess.SubprocessError):
                        pass
                    program.process, program.due = None, 0.0
                    if isinstance(program, NativeSink):
                        program.stopped_on_purpose()
                        program.failures = 0
            elif program is not None:
                program.close()

    def close(self) -> None:
        self.selector.stop()
        for program in (self.encoder, self.padder):
            if program is not None:
                program.close()


class Preview:
    """A stream listened to and measured without being part of the multiplex, for a short while."""

    def __init__(self, service: "Service", item: dict, sources: list):
        self.name, self.station, self.url = item["name"], item["id"], item["url"]
        self.selector = service.selector(sources, service.leveller_of(item)[0], item["tls_verify"])
        self.tls_item = item
        self.meter = audio.Meter()
        self.listeners: list = []
        self.ends = time.monotonic() + PREVIEW_S

    def tick(self) -> None:
        chunk = self.selector.frame()
        self.meter.add(chunk)
        for listener in list(self.listeners):
            try:
                listener.put_nowait(chunk)
            except queue.Full:
                pass

    def report(self) -> dict:
        decoder = self.selector.decoder
        heard = self.selector.on_air != "silence"
        return {"station": self.station, "name": self.name, "url": self.url, "on_air": self.selector.on_air,
                "title": decoder.title if decoder is not None else "", "failed": self.selector.failed_round,
                "tls": model.tls_state(self.tls_item, getattr(decoder, "hls", False)),
                "certificate_refused": self.selector.certificate,
                "levels": self.meter.levels() if heard else None,
                "seconds_left": max(0, int(self.ends - time.monotonic()))}

    def close(self) -> None:
        self.selector.stop()


class Service:
    def __init__(self, config: dict):
        self.config = config
        self.data = Path(config["data_dir"])
        for name in ("logos", "media", "run", "chain"):
            (self.data / name).mkdir(parents=True, exist_ok=True)
        path = self.data / "stations.json"
        if not path.is_file() and config["seed_file"]:
            path.write_bytes(Path(config["seed_file"]).read_bytes())
        self.store = model.Store(path)
        self.setups = model.Setups(self.data / "setups")
        self.saved = self.setups.list()
        self.preview = None
        self.lock = threading.RLock()
        self.render_lock = threading.Lock()  # rendering a slide must not hold up the clock
        self.channels: dict = {}
        self.available = installed(config)
        self.leveller_library = levelling.Library.open(config["leveller_library"])
        self.events: deque = deque(maxlen=EVENTS_KEPT)
        self.stopping = threading.Event()
        self.chain = None
        self.chain_text = ""
        self.chain_parts = ("", "")  # the settings and the organisation of the multiplex the chain was started with
        self.chain_due = 0.0
        self.monitor_id = None
        self.monitor = None
        self.late = 0
        self.policy = net.Policy.parse(config["private_networks"])
        self.proxy = net.Proxy(self.policy, lambda message: print(f"synwave-stations: refused: {message}", file=sys.stderr))

    def general_leveller(self) -> str:
        return self.store.leveller or self.config["leveller"]

    def leveller_of(self, item: dict) -> tuple:
        """(leveller of a station or "" when its loudness is left as it is, why it is not the one asked for)."""
        if not item["loudness"]:
            return "", ""
        return levelling.leveller_of(item.get("leveller") or self.general_leveller(), self.leveller_library is not None,
                                     SWITCH[self.config["leveller_fallback"].lower()])

    def selector(self, sources: list, leveller: str, verify: bool = True) -> audio.Selector:
        """The sources of one programme, levelled with `leveller` ("synwave", "loudnorm" or "" for none)."""
        config, opens = self.config, {}

        def decoder(kind: str, spec: str):
            opens[spec] = opens.get(spec, -1) + 1  # the next address of a playlist at each new try
            own = levelling.Leveller(self.leveller_library) if leveller == "synwave" else None
            return audio.Decoder(spec, kind == "file", leveller == "loudnorm", config["ffmpeg_program"], policy=self.policy,
                                 proxy=self.proxy.url, entry=opens[spec], verify=verify, leveller=own).start()

        return audio.Selector(sources, decoder, **{key: float(config[key]) for key in
                                                   ("stall_s", "dead_air_s", "retry_s", "retry_max_s", "probe_s", "probe_max_s")})

    # ------------------------------------------------------------- stations

    def event(self, item: dict, state: str) -> None:
        self.events.append({"time": now_text(), "station": item["id"], "name": item["name"], "on_air": state})
        print(f"synwave-stations: station {item['id']} ({item['name']}) now: {state}", file=sys.stderr)

    def apply(self) -> None:
        """Makes the running channels and the chain follow the stored list."""
        with self.lock:
            wanted = {item["id"]: item for item in self.store.stations if item["enabled"]}
            for ident in list(self.channels):
                if self.channels[ident].item != wanted.get(ident):
                    self.channels.pop(ident).close()
            for ident, item in wanted.items():
                if ident not in self.channels:
                    self.channels[ident] = Channel(self, item)
            if self.monitor_id is not None and self.monitor_id not in self.channels:
                self.set_monitor(None)
            self.chain_due = time.monotonic() + 1.0  # one restart for a burst of changes

    def check_encoder(self, data: dict, ident) -> None:
        """Refuses what the configured encoder cannot be told and a port that this computer already uses here."""
        before = (self.store.find(ident) if ident is not None else None) or {}
        mode = data.get("channel_mode")
        codec = data.get("codec", before.get("codec", "dab+"))
        if mode not in (None, "stereo") and mode != before.get("channel_mode"):
            if mode not in channel_modes(self.general()).get(codec, []):
                raise model.StationError("channel_mode", "the encoder of this service does not take it", "channel_mode")
        entry = {**before, **data}
        if (set(data) & {"encoder", "codec", "channel_mode", "bitrate_kbps"} and entry.get("codec", "dab+") == "dab+"
                and entry.get("channel_mode") == "mono" and str(entry.get("bitrate_kbps", "")).isdigit()
                and int(entry["bitrate_kbps"]) > model.ODR_MONO_MAX
                and (entry.get("encoder") or self.general()["encoder"]) == "odr"):
            raise model.StationError("bitrate_kbps", "ODR-AudioEnc takes DAB+ in mono up to 144 kbit/s", "bitrate")
        external = data.get("external_encoder")
        if isinstance(external, str) and external.strip():
            kind, _, port = external.strip().rpartition(":")
            if not kind.startswith("udp:") and port.isdigit() and int(port) in self.reserved_ports(ident):
                raise model.StationError("external_encoder", f"port {port} is used by this service", "port_taken", port=int(port))

    def reserved_ports(self, ident=None) -> set:
        """The TCP ports of this service: its API, the live outputs and the inputs of its own encoders."""
        config = self.config
        ports = {config["listen"], config["eti_tcp_listen"], config["edi_tcp_listen"]}
        inputs = {int(config["encoder_input_port_base"]) + item["id"] for item in self.store.stations
                  if not item["external_encoder"] and item["id"] != ident}
        found = {int(text.rpartition(":")[2]) for text in ports if text.rpartition(":")[2].isdigit()}
        base = int(config["encoder_port_base"])
        found |= {base + item["id"] for item in self.store.stations if not item["external_encoder"] and item["id"] != ident}
        return found | inputs

    def external_blocked(self, item: dict) -> str:
        """Why the multiplexer is not listening for the external encoder of a station; empty when it is."""
        kind, _, port = item["external_encoder"].split(":")
        if kind == "zmq" and not self.store.network["zmq_enabled"]:
            return "ZMQ_OFF"
        return "PORT_TAKEN" if kind != "udp" and int(port) in self.reserved_ports(item["id"]) else ""

    def set_network(self, data: dict) -> dict:
        """ZeroMQ, live changes and further EDI destinations; what is not named stays as it was."""
        with self.lock:
            network = chain_network.parse({**self.store.network, **data})
            if network["inputs"]:
                raise chain_network.NetworkError("inputs", "an external encoder is set on its station (external_encoder)",
                                                 "use_station")
            self.store.network = network
            self.store.save()
            self.chain_due = 0.0
            return {"network": network}

    def set_encoder(self, data: dict) -> dict:
        """{"encoder": "synwave" | "odr" | ""}: the general encoder of the stations that do not name one; "": the one of
        the settings file."""
        choice = data.get("encoder")
        if set(data) != {"encoder"} or choice not in model.ENCODERS + ("",):
            raise model.StationError("encoder", "synwave, odr or empty", "encoder")
        with self.lock:
            self.store.encoder = choice
            self.store.save()
            self.available = installed(self.config)
            for channel in self.channels.values():
                channel.make_encoder()
            return {"encoder": choice or self.config["encoder"]}

    def set_leveller(self, data: dict) -> dict:
        """{"leveller": "synwave" | "loudnorm" | ""}: the general leveller of the stations that do not name one; "": the
        one of the settings file."""
        choice = data.get("leveller")
        if set(data) != {"leveller"} or choice not in levelling.LEVELLERS + ("",):
            raise model.StationError("leveller", "synwave, loudnorm or empty", "leveller")
        with self.lock:
            self.store.leveller = choice
            self.store.save()
            for channel in self.channels.values():
                channel.make_leveller()
            return {"leveller": self.general_leveller()}

    def files(self) -> dict:
        """Whether ETI and EDI are written to files: what a person chose, else the settings file."""
        return {name: self.store.files.get(name, SWITCH[self.config[f"write_{name}_file"].lower()])
                for name in model.OUTPUT_FILES}

    def set_files(self, data: dict) -> dict:
        """{"eti": false, "edi": true}; what is not named stays as it was."""
        with self.lock:
            unknown = sorted(set(data) - set(model.OUTPUT_FILES))
            if unknown:
                raise model.StationError(unknown[0], "eti or edi", "files")
            for name, value in data.items():
                if not isinstance(value, bool):
                    raise model.StationError(name, "true or false", "boolean")
            self.store.files.update(data)
            self.store.save()
            self.chain_due = 0.0
            return {"files": self.files()}

    def general(self) -> dict:
        """The settings with the general encoder in force: what a person chose, else the settings file."""
        return {**self.config, "encoder": self.store.encoder or self.config["encoder"]}

    def outputs(self) -> dict:
        """Where ETI and EDI go; an empty text for an output that is not set or switched off."""
        config, chain = self.config, self.data / "chain"
        udp = [config["edi_udp"]] if config["edi_udp"] else []
        udp += [f"{item['address']}:{item['port']}" for item in self.store.network["destinations"]
                if item["enabled"] and item["kind"] == "udp"]
        files = self.files()
        return {"eti_file": str(chain / "out.eti") if files["eti"] else "",
                "edi_file": str(chain / "out.edi") if files["edi"] else "",
                "eti_tcp_listen": config["eti_tcp_listen"], "edi_tcp_listen": config["edi_tcp_listen"], "edi_udp": ", ".join(udp)}

    def add(self, data: dict) -> dict:
        with self.lock:
            self.check_encoder(data, None)
            entry = self.store.add(data)
            self.apply()
            return entry

    def change(self, ident: int, data: dict) -> dict:
        with self.lock:
            self.check_encoder(data, ident)
            entry = self.store.change(ident, data)
            self.apply()
            return entry

    # ------------------------------------------------- ensemble, order, output

    def naming(self) -> dict:
        """The ensemble a person named, else the one of the settings file."""
        config = self.config
        return dict(self.store.ensemble or {"label": config["ensemble_label"], "short_label": config["ensemble_short_label"],
                                            "id": config["ensemble_id"], "ecc": config["ecc"]})

    def set_ensemble(self, data: dict) -> dict:
        with self.lock:
            merged = {**self.naming(), **data}
            if "label" in data and "short_label" not in data:
                merged.pop("short_label")
            self.store.ensemble = model.ensemble(merged)
            self.store.save()
            self.apply()
            return dict(self.store.ensemble)

    def order(self, idents) -> None:
        with self.lock:
            self.store.order(idents)
            self.apply()

    def set_output(self, running) -> None:
        """Starts or stops the multiplexer and the encoders; the streams keep being decoded and measured."""
        if not isinstance(running, bool):
            raise model.StationError("running", "true or false", "boolean")
        with self.lock:
            self.store.output = running
            self.store.save()
            if not running:
                for channel in self.channels.values():
                    channel.stop_programs()
            self.chain_due = 0.0

    # ---------------------------------------------------------------- setups

    def modified(self) -> bool:
        """Whether the multiplex differs from the saved one it comes from."""
        if self.store.setup is None:
            return True
        try:
            kept = self.setups.read(self.store.setup)
        except (model.StationError, OSError, ValueError):
            return True
        return kept["stations"] != self.store.stations or (kept["ensemble"] or self.naming()) != self.naming()

    def _replace(self, stations: list, naming, logos, name) -> None:
        for channel in self.channels.values():
            channel.close()
        self.channels.clear()
        for picture in (self.data / "logos").iterdir():
            picture.unlink(missing_ok=True)
        for picture in (logos.iterdir() if logos is not None and logos.is_dir() else []):
            (self.data / "logos" / picture.name).write_bytes(picture.read_bytes())
        self.store.stations, self.store.ensemble, self.store.setup = stations, naming, name
        self.store.save()
        self.apply()

    def setup(self, data: dict) -> dict:
        """save, load, delete, duplicate and new (empty) whole multiplexes."""
        action = data.get("action")
        overwrite = data.get("overwrite") is True
        with self.lock:
            if action == "new":
                self._replace([], self.naming(), None, None)
            elif action == "save":
                name = model.setup_name(data.get("name"))
                self.setups.write(name, self.naming(), self.store.stations, self.data / "logos", overwrite)
                self.store.setup = name
                self.store.save()
            elif action == "load":
                kept = self.setups.read(data.get("name"))
                self._replace(kept["stations"], kept["ensemble"], kept["logos"], kept["name"])
            elif action == "duplicate":
                kept = self.setups.read(data.get("name"))
                self.setups.write(data.get("to"), kept["ensemble"], kept["stations"], kept["logos"], overwrite)
            elif action == "delete":
                self.setups.delete(data.get("name"))
                if self.store.setup is not None and self.store.setup.lower() == str(data.get("name")).strip().lower():
                    self.store.setup = None
                    self.store.save()
            else:
                raise model.StationError("action", "save, load, duplicate, delete or new", "action")
            self.saved = self.setups.list()
            return {"setup": {"name": self.store.setup, "modified": self.modified()}, "setups": self.saved}

    # --------------------------------------------------------------- preview

    def set_preview(self, data: dict) -> dict:
        """{"station": N} or {"url": "http://..."} starts it, {} stops it."""
        item = None
        if data.get("station") is not None:
            found = self.store.find(data["station"]) if type(data["station"]) is int else None
            if found is None:
                raise KeyError(data["station"])
            item = found
        elif data.get("url"):
            asked = {key: data[key] for key in ("url", "tls_verify") if key in data}
            item = {**model.station({"name": "preview", **asked}, 1), "id": None}
        if item is not None and item["external_encoder"]:
            raise model.StationError("station", "the audio of an external encoder does not pass through this service", "external_audio")
        with self.lock:
            if self.preview is not None:
                self.preview.close()
                self.preview = None
            if item is None:
                return {"preview": None}
            sources = [(kind, value) for kind, value in (("main", item["url"]), ("backup", item["backup_url"])) if value]
            if item["fallback_file"]:
                sources.append(("file", str(self.data / "media" / item["fallback_file"])))
            self.preview = Preview(self, item, sources)
            return {"preview": self.preview.report()}

    def levels(self) -> dict:
        """Only what a meter needs, small enough to be asked many times each second."""
        with self.lock:
            return {"timestamp": now_text(), "measured": True,
                    "stations": [{"id": ident, "on_air": channel.selector.on_air, "levels": channel.levels()}
                                 for ident, channel in self.channels.items()],
                    "preview": None if self.preview is None else self.preview.report()}

    def remove(self, ident: int) -> None:
        with self.lock:
            self.store.remove(ident)
            for name in (f"{ident}.upload", f"{ident}.stream"):
                (self.data / "logos" / name).unlink(missing_ok=True)
            (self.data / "run" / f"station_{ident}" / "slides" / "logo.jpg").unlink(missing_ok=True)
            self.apply()

    # ---------------------------------------------------------------- logos

    def logo(self, ident: int):
        """(source "upload" | "stream", file) of the logo of a station; a picture given by hand comes first."""
        for source in ("upload", "stream"):
            path = self.data / "logos" / f"{ident}.{source}"
            if path.is_file():
                return source, path
        return "none", None

    def slides(self, ident: int) -> None:
        with self.render_lock:
            self._slides(ident)

    def _slides(self, ident: int) -> None:
        target = self.data / "run" / f"station_{ident}" / "slides" / "logo.jpg"
        _, path = self.logo(ident)
        if path is None:
            target.unlink(missing_ok=True)
        elif not render_slide(self.config["ffmpeg_program"], path, target):
            print(f"synwave-stations: the logo of station {ident} cannot be made into a slide", file=sys.stderr)

    def keep_logo(self, ident: int, source: str, data: bytes) -> None:
        if self.store.find(ident) is None:
            return  # removed while the picture was on its way
        (self.data / "logos" / f"{ident}.{source}").write_bytes(data)
        self.slides(ident)

    def stream_logo(self, ident: int, url: str) -> bool:
        item = self.store.find(ident)
        data = fetch_picture(url, self.policy, item is None or item["tls_verify"])
        if data:
            self.keep_logo(ident, "stream", data)
        return bool(data)

    def upload_logo(self, ident: int, data: bytes) -> None:
        if self.store.find(ident) is None:
            raise KeyError(ident)
        if not picture_kind(data):
            raise model.StationError("logo", "a PNG, JPEG, GIF or WebP picture")
        self.keep_logo(ident, "upload", data)

    def remove_logo(self, ident: int) -> None:
        if self.store.find(ident) is None:
            raise KeyError(ident)
        (self.data / "logos" / f"{ident}.upload").unlink(missing_ok=True)
        self.slides(ident)

    # ------------------------------------------------------- listen, monitor

    def set_monitor(self, ident) -> None:
        with self.lock:
            if ident is not None and ident not in self.channels:
                raise KeyError(ident)
            if ident is not None and self.channels[ident].external:
                raise model.StationError("station", "the audio of an external encoder does not pass through this service", "external_audio")
            if self.monitor is not None:
                self.monitor.close()
                self.monitor = None
            self.monitor_id = ident
            if ident is not None:
                self.monitor = Sink([self.config["monitor_program"], "-q", "-t", "raw", "-f", "S16_LE", "-r", "48000",
                                     "-c", "2", "-D", self.config["monitor_device"]])
                self.monitor.supervise()

    def listen(self, ident: int) -> queue.Queue:
        with self.lock:
            channel = self.preview if ident == 0 else self.channels.get(ident)
            if channel is None:
                raise KeyError(ident)
            if isinstance(channel.selector, ExternalInput):
                raise model.StationError("listen", "the audio of an external encoder does not pass through this service", "external_audio")
            if sum(len(c.listeners) for c in self.channels.values()) >= LISTENERS_MAX:
                raise model.StationError("listen", "too many listeners")
            found: queue.Queue = queue.Queue(maxsize=120)
            channel.listeners.append(found)
            return found

    def unlisten(self, ident: int, found) -> None:
        with self.lock:
            channel = self.preview if ident == 0 else self.channels.get(ident)
            if channel is not None and found in channel.listeners:
                channel.listeners.remove(found)

    # ---------------------------------------------------------------- chain

    def chain_settings(self) -> tuple:
        config = self.config
        lto = config["lto_half_hours"]
        if lto == "auto":
            lto = str(int(time.localtime().tm_gmtoff // 1800))
        naming = {**self.naming(), "lto_half_hours": lto}
        active = [item for item in self.store.stations if item["enabled"]]
        multiplex = model.multiplex_text(naming, active)
        lines = ["multiplex_file = multiplex.conf", f"mux_program = {config['mux_program']}", "data_dir = .",
                 f"statistics_file = {config['statistics_file']}"]
        lines += [f"mux.{name}_file = out.{name}" for name, on in self.files().items() if on]
        for item in active:
            if not item["external_encoder"]:
                lines.append(f"source.{item['id']} = tcp:127.0.0.1:{int(config['encoder_port_base']) + item['id']}")
            elif not self.external_blocked(item):  # else left without input: it must not stop the whole multiplex
                lines.append(f"source.{item['id']} = {item['external_encoder']}")
        lines += [f"mux.{key} = {value}" for key, value in chain_network.mux_settings(self.store.network).items()]
        for key in ("eti_tcp_listen", "edi_tcp_listen"):
            if config[key]:
                lines.append(f"mux.{key} = {config[key]}")
        if config["edi_udp"]:
            address, _, port = config["edi_udp"].rpartition(":")
            lines += ["mux.udp_enabled = true", f"mux.udp_address = {address}", f"mux.udp_port = {port}"]
        return multiplex, "\n".join(lines) + "\n", bool(active) and self.store.output

    def supervise_chain(self) -> None:
        if time.monotonic() < self.chain_due:
            return
        with self.lock:
            multiplex, settings, active = self.chain_settings()
        wanted = multiplex + settings if active else ""
        running = self.chain is not None and self.chain.poll() is None
        if wanted == self.chain_text and (running or not wanted):
            return
        parts = (settings, organisation(multiplex))
        if wanted and running and self.store.network["watch_multiplex"] and parts == self.chain_parts:
            # Only names and other service information changed: synwave-muxd takes the new file without stopping.
            model.write_text(self.data / "chain" / "multiplex.conf", multiplex)
            self.chain_text = wanted
            return
        self.chain_parts = parts
        self.stop_chain()
        self.chain_text = wanted
        self.chain_due = time.monotonic() + 3.0
        if not wanted:
            return
        folder = self.data / "chain"
        (folder / "multiplex.conf").write_text(multiplex, encoding="utf-8")
        (folder / "chain.conf").write_text(settings, encoding="utf-8")
        program = self.config["chain_program"]
        command = [sys.executable, program] if program.endswith(".py") else [program]
        try:
            self.chain = subprocess.Popen(command + ["--config", str(folder / "chain.conf")])
        except OSError as error:
            print(f"synwave-stations: cannot start the chain: {error}", file=sys.stderr)

    def stop_chain(self) -> None:
        if self.chain is not None and self.chain.poll() is None:
            self.chain.terminate()
            try:
                self.chain.wait(15)
            except subprocess.TimeoutExpired:
                self.chain.kill()
        self.chain = None

    def mux_report(self) -> dict:
        try:
            value = json.loads(Path(self.config["statistics_file"]).read_text(encoding="utf-8"))
            written = datetime.datetime.fromisoformat(value["timestamp"])
            if (datetime.datetime.now(datetime.timezone.utc) - written).total_seconds() > 10:
                return {}
            return value
        except (OSError, ValueError, KeyError, TypeError):
            return {}

    # --------------------------------------------------------------- status

    def status(self) -> dict:
        report = self.mux_report()
        mux = report.get("mux") or {}
        inputs = {entry.get("subchannel"): entry.get("state") for entry in mux.get("inputs", [])}
        with self.lock:
            stations = []
            alarms = []
            modified = self.modified()
            for item in self.store.stations:
                channel = self.channels.get(item["id"])
                entry = {**item, "capacity_units": model.units(item), "logo": self.logo(item["id"])[0], "on_air": "off", "title": "", "label_on_air": "",
                         "levels": None, "mux_input": None, "switches": 0, "stream_name": "", "stream_genre": "",
                         "tls": model.tls_state(item), "encoder_in_use": "", "leveller_in_use": "",
                         "alarms": []}
                if channel is not None:
                    decoder = channel.selector.decoder
                    headers = decoder.headers if decoder is not None else {}
                    entry["tls"] = model.tls_state(item, getattr(decoder, "hls", False))
                    entry.update(encoder_in_use=channel.encoder_kind, leveller_in_use=channel.leveller_kind,
                                 on_air=channel.selector.on_air, title=channel.title, label_on_air=channel.label or "",
                                 levels=channel.levels(), mux_input=inputs.get(item["id"]),
                                 switches=channel.selector.switches, stream_name=headers.get("icy-name", ""),
                                 stream_genre=headers.get("icy-genre", ""), alarms=channel.alarms(inputs.get(item["id"])))
                    alarms += [{**alarm, "station": item["id"]} for alarm in entry["alarms"]]
                stations.append(entry)
            if self.channels and self.store.output and report.get("state") not in ("running", "starting"):
                alarms.append({"code": "CHAIN", "severity": "critical", "station": None})
            return {"service": "synwave-stations", "timestamp": now_text(),
                    # Software on this computer with real audio; there is no radio output.
                    "on_air_rf": False, "channel": self.config["channel"],
                    "encoder": self.store.encoder or self.config["encoder"], "encoders": self.available,
                    "encoder_capabilities": capabilities(self.available, self.store.encoder or self.config["encoder"]),
                    "sbr_available": sbr_available(self.general()),
                    "leveller": self.general_leveller(),
                    "levellers": {"synwave": self.leveller_library is not None, "loudnorm": True},
                    "loudness_target": {"lufs": levelling.TARGET_LUFS, "true_peak_dbtp": levelling.CEILING_DBTP},
                    "languages": LANGUAGES,
                    "tls_switch": True,  # each station takes tls_verify
                    **({"channel_modes": channel_modes(self.general())} if channel_modes(self.general()) else {}),
                    "external_inputs": list(model.EXTERNAL_KINDS), "network": self.store.network, "outputs": self.outputs(),
                    "files": self.files(),
                    "ensemble": self.naming(), "mode": "I", "output": self.store.output,
                    "setup": {"name": self.store.setup, "modified": modified}, "setups": self.saved,
                    "preview": None if self.preview is None else self.preview.report(),
                    "capacity": {"used": model.capacity(self.store.stations), "total": model.CAPACITY_UNITS},
                    "monitor": self.monitor_id,
                    "chain": {"state": report.get("state"), "frames": mux.get("frames"), "alarms": mux.get("alarms")},
                    "alarms": alarms, "events": list(self.events)[-20:], "stations": stations}

    # ------------------------------------------------------------------ run

    def clock(self) -> None:
        """One 24 ms frame of every station at its time."""
        due = time.monotonic()
        while not self.stopping.is_set():
            wait = due - time.monotonic()
            if wait > 0:
                time.sleep(wait)
            elif wait < -0.5:  # the computer stood still: not made up in a burst
                due = time.monotonic()
                self.late += 1
            due += audio.FRAME_S
            with self.lock:
                for ident, channel in self.channels.items():
                    try:
                        chunk = channel.tick()
                    except Exception as error:  # one station must not stop the clock of all
                        print(f"synwave-stations: station {ident}: {error!r}", file=sys.stderr)
                        continue
                    if ident == self.monitor_id and self.monitor is not None:
                        self.monitor.put(chunk)
                if self.preview is not None:
                    self.preview.tick()

    def housekeeping(self) -> None:
        with self.lock:
            for channel in self.channels.values():
                channel.housekeeping()
            if self.monitor is not None:
                self.monitor.supervise()
            if self.preview is not None and time.monotonic() > self.preview.ends:
                self.preview.close()
                self.preview = None
        self.supervise_chain()

    def stop(self) -> None:
        self.stopping.set()
        with self.lock:
            self.set_monitor(None)
            if self.preview is not None:
                self.preview.close()
                self.preview = None
            for channel in self.channels.values():
                channel.close()
            self.channels.clear()
        self.stop_chain()
        self.proxy.close()


def api_token(path: Path) -> str:
    """Made once; readable by its owner and its group, so that the server of this computer can be let in."""
    if not path.is_file():
        path.parent.mkdir(parents=True, exist_ok=True)
        # The key of the loopback API has to be in a file for the server to read it; made with its mode, not changed after.
        key = base64.urlsafe_b64encode(os.urandom(32)).rstrip(b"=")
        handle = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o640)
        try:
            os.write(handle, key + b"\n")
        finally:
            os.close(handle)
    token = path.read_text(encoding="ascii").strip()
    if len(token) < 16:
        raise ConfigError(f"{path}: the token is too short")
    return token


def handler_of(service: Service, token: str):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        server_version = "synwave-stations"
        timeout = 30

        def log_message(self, *args) -> None:
            pass

        def answer(self, status: int, value=None, data: bytes = None, kind: str = "application/json") -> None:
            body = data if data is not None else json.dumps(value).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            if status >= 400:
                self.send_header("Connection", "close")
                self.close_connection = True
            self.end_headers()
            self.wfile.write(body)

        def body(self, limit: int) -> bytes:
            length = self.headers.get("Content-Length", "0")
            if not length.isdigit() or int(length) > limit:
                raise model.StationError("body", f"at most {limit} bytes")
            return self.rfile.read(int(length))

        def json_body(self) -> dict:
            try:
                value = json.loads(self.body(BODY_MAX) or b"{}")
            except (ValueError, RecursionError) as error:
                raise model.StationError("body", "not JSON") from error
            if not isinstance(value, dict):
                raise model.StationError("body", "an object")
            return value

        def listen(self, ident: int) -> None:
            found = service.listen(ident)
            try:
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("X-Audio-Format", "s16le; rate=48000; channels=2")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Connection", "close")
                self.close_connection = True
                self.end_headers()
                while not service.stopping.is_set():
                    piece = [found.get(timeout=10)]
                    while len(piece) < 8:
                        piece.append(found.get(timeout=10))
                    self.wfile.write(b"".join(piece))
                    self.wfile.flush()
            except (OSError, queue.Empty):
                pass
            finally:
                service.unlisten(ident, found)

        def route(self, method: str) -> None:
            given = self.headers.get("Authorization", "")
            if not hmac.compare_digest(given.encode("latin-1", "replace"), f"Bearer {token}".encode()):
                return self.answer(401, {"error": "UNAUTHENTICATED"})
            path = urlsplit(self.path).path
            match = re.fullmatch(r"/stations/([0-9]{1,2})(/logo)?", path)
            try:
                if method == "GET" and path == "/status":
                    return self.answer(200, service.status())
                if method == "GET" and path == "/levels":
                    return self.answer(200, service.levels())
                if method == "PUT" and path == "/ensemble":
                    return self.answer(200, service.set_ensemble(self.json_body()))
                if method == "PUT" and path == "/network":
                    return self.answer(200, service.set_network(self.json_body()))
                if method == "PUT" and path == "/encoder":
                    return self.answer(200, service.set_encoder(self.json_body()))
                if method == "PUT" and path == "/leveller":
                    return self.answer(200, service.set_leveller(self.json_body()))
                if method == "PUT" and path == "/files":
                    return self.answer(200, service.set_files(self.json_body()))
                if method == "POST" and path == "/output":
                    service.set_output(self.json_body().get("running"))
                    return self.answer(200, {"output": service.store.output})
                if method == "POST" and path == "/order":
                    service.order(self.json_body().get("ids"))
                    return self.answer(200, {"ids": [item["id"] for item in service.store.stations]})
                if method == "POST" and path == "/setups":
                    return self.answer(200, service.setup(self.json_body()))
                if method == "POST" and path == "/preview":
                    return self.answer(200, service.set_preview(self.json_body()))
                if method == "POST" and path == "/stations":
                    return self.answer(201, service.add(self.json_body()))
                if method == "POST" and path == "/monitor":
                    ident = self.json_body().get("station")
                    if ident is not None and (isinstance(ident, bool) or not isinstance(ident, int)):
                        raise model.StationError("station", "a number or null")
                    service.set_monitor(ident)
                    return self.answer(200, {"monitor": ident})
                listen = re.fullmatch(r"/listen/([0-9]{1,2})", path)
                if method == "GET" and listen:
                    return self.listen(int(listen.group(1)))
                if match and match.group(2):
                    ident = int(match.group(1))
                    if method == "PUT":
                        service.upload_logo(ident, self.body(LOGO_MAX))
                        return self.answer(200, {"logo": "upload"})
                    if method == "DELETE":
                        service.remove_logo(ident)
                        return self.answer(200, {"logo": service.logo(ident)[0]})
                    source, file = service.logo(ident)
                    if method == "GET" and file is not None:
                        data = file.read_bytes()
                        kind = picture_kind(data).replace("jpg", "jpeg")
                        return self.answer(200, data=data, kind=f"image/{kind}")
                elif match:
                    ident = int(match.group(1))
                    if method == "PUT":
                        return self.answer(200, service.change(ident, self.json_body()))
                    if method == "DELETE":
                        service.remove(ident)
                        return self.answer(200, {"removed": ident})
                return self.answer(404, {"error": "NOT_FOUND"})
            except (model.StationError, chain_network.NetworkError) as error:
                return self.answer(400, {"error": "INVALID", "field": error.field, "code": error.code, "params": error.params,
                                         "message": str(error)})
            except KeyError:
                return self.answer(404, {"error": "NOT_FOUND"})
            except OSError as error:
                print(f"synwave-stations: {method} {path}: {error}", file=sys.stderr)
                return None

        def do_GET(self) -> None:
            self.route("GET")

        def do_POST(self) -> None:
            self.route("POST")

        def do_PUT(self) -> None:
            self.route("PUT")

        def do_DELETE(self) -> None:
            self.route("DELETE")

    return Handler


def main(arguments: list) -> int:
    if len(arguments) != 2 or arguments[0] != "--config":
        print("usage: synwave_stations.py --config FILE", file=sys.stderr)
        return 2
    try:
        config = load_config(Path(arguments[1]))
        service = Service(config)
        token = api_token(Path(config["token_file"]))
        host, _, port = config["listen"].rpartition(":")
        server = ThreadingHTTPServer((host, int(port)), handler_of(service, token))
    except (ConfigError, model.StationError, OSError, ValueError) as error:
        print(f"synwave-stations: {error}", file=sys.stderr)
        return 1
    server.daemon_threads = True
    for number in (signal.SIGINT, signal.SIGTERM):
        signal.signal(number, lambda *_: service.stopping.set())
    threading.Thread(target=server.serve_forever, daemon=True).start()
    service.apply()
    clock = threading.Thread(target=service.clock, daemon=True)
    clock.start()
    try:
        while not service.stopping.wait(0.25):
            try:
                service.housekeeping()
            except OSError as error:  # a full disk or the like: tried again in a moment
                print(f"synwave-stations: {error}", file=sys.stderr)
    finally:
        service.stop()
        server.shutdown()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
