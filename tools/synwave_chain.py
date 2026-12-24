#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tools/synwave_chain.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The DAB chain as one service: synwave-muxd and one synwave-encoderd for each sub-channel that needs one.

    python3 synwave_chain.py --config chain.conf [--check]

It writes the settings of both programs from one file and the multiplex configuration, starts them, starts again any that
ends or stops counting frames, and writes what they report to one statistics file. It needs Python 3.9 or later and nothing
else. No audio is coded here, nothing is transmitted and no device is driven. See docs/RUNNING.md.
"""
from __future__ import annotations

import datetime
import json
import os
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

SCHEMA_VERSION = "1.0"
STATUS_MS = 500  # how often the programs write their state
STABLE_S = 60.0  # running this long, the next restart waits the first delay again
STOP_WAIT_S = 5.0

# Keys of synwave-muxd that this service writes itself, or that would end a service that has to keep running.
MANAGED_MUX_KEYS = ("multiplex_file", "status_file", "status_interval_ms", "pace", "max_frames", "start_time")
OUTPUT_FILE_KEYS = ("eti_file", "edi_file", "iq_file")
# Sources that are an EDI input of synwave-muxd, fed by an encoder that this service does not start.
NETWORK_SOURCES = ("tcp", "udp")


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
    def __init__(self, path: Path):
        self.folder = path.resolve().parent
        self.multiplex_file = None
        self.encoder_program = "synwave-encoderd"
        self.mux_program = "synwave-muxd"
        data_dir = "."
        statistics = "statistics.json"
        self.numbers = {"statistics_interval_ms": 1000, "restart_delay_ms": 1000, "restart_max_delay_ms": 60000,
                        "stall_timeout_ms": 10000, "encoder_port_base": 9001}
        limits = {"statistics_interval_ms": (100, 60000), "restart_delay_ms": (100, 600000),
                  "restart_max_delay_ms": (100, 600000), "stall_timeout_ms": (1000, 600000), "encoder_port_base": (1024, 65472)}
        self.sources: dict = {}  # sub-channel: (kind, path or None)
        self.pad_files: dict = {}
        self.slides_dirs: dict = {}
        self.mux_settings: dict = {}
        try:
            text = path.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as error:
            raise ConfigError(f"cannot read {path}: {error}") from error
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
            elif key in self.numbers:
                low, high = limits[key]
                if not value.isdigit() or not low <= int(value) <= high:
                    raise ConfigError(where + f"{key} must be from {low} to {high}")
                self.numbers[key] = int(value)
            elif dot and name in ("source", "pad_file", "slides_dir") and rest.isdigit() and int(rest) <= 63 and value:
                ident = int(rest)
                if name == "pad_file":
                    self.pad_files[ident] = self.input_path(value)
                elif name == "slides_dir":
                    self.slides_dirs[ident] = self.input_path(value)
                else:
                    self.sources[ident] = self.source(where, value)
            elif name == "mux" and dot and rest:
                if rest in MANAGED_MUX_KEYS or rest.startswith(("input.", "input2.")):
                    raise ConfigError(where + key + " is set by this service")
                self.mux_settings[rest] = value
            else:
                raise ConfigError(where + "unknown key or empty value: " + key)
        if self.multiplex_file is None:
            raise ConfigError("multiplex_file is missing")
        self.data_dir = (self.folder / data_dir).resolve()
        self.statistics_file = (self.data_dir / statistics).resolve()
        for key, value in self.mux_settings.items():
            if key in OUTPUT_FILE_KEYS and value:
                self.mux_settings[key] = str((self.data_dir / value).resolve())
            elif key == "control_file" and value:
                self.mux_settings[key] = str(self.input_path(value))
        self.check_sources()

    def input_path(self, value: str) -> Path:
        return (self.folder / value).resolve()

    def source(self, where: str, value: str):
        if value in ("silence", "none"):
            return value, None
        kind, colon, name = value.partition(":")
        if colon and name and kind in ("file", "external"):
            return kind, self.input_path(name)
        if colon and name and kind in NETWORK_SOURCES:
            return kind, name  # synwave-muxd checks the address and the port
        if kind == "tone":
            raise ConfigError(where + "a tone cannot be a source: there is no audio codec here. Use file:PATH with coded "
                              "audio, or external:FILE with an encoder of your own")
        raise ConfigError(where + "a source is silence, external:FILE, tcp:ADDRESS:PORT, udp:ADDRESS:PORT, file:PATH or none")

    def check_sources(self) -> None:
        try:
            text = self.multiplex_file.read_text(encoding="utf-8")
        except (OSError, UnicodeDecodeError) as error:
            raise ConfigError(f"cannot read {self.multiplex_file}: {error}") from error
        self.sub_channels = multiplex_sub_channels(text)
        self.ensemble = multiplex_ensemble(text)
        for ident in sorted(set(self.sources) | set(self.pad_files) | set(self.slides_dirs)):
            if ident not in self.sub_channels:
                raise ConfigError(f"sub-channel {ident} is not in the multiplex configuration")
            kind = self.sources.get(ident, ("none", None))[0]
            if kind in ("silence", "external") and "dab" in self.sub_channels[ident]["types"]:
                raise ConfigError(f"source.{ident}: synwave-encoderd makes DAB+ only, and this sub-channel carries DAB audio")
            if (ident in self.pad_files or ident in self.slides_dirs) and kind != "silence":
                raise ConfigError(f"pad_file.{ident} and slides_dir.{ident} go with source.{ident} = silence")
        taken = {str(self.numbers["encoder_port_base"] + ident): ident for ident in self.encoder_ids()}
        for ident, (kind, name) in sorted(self.sources.items()):
            if kind == "tcp" and name.rpartition(":")[2] in taken:
                raise ConfigError(f"source.{ident}: this port is the one of the encoder of sub-channel "
                                  f"{taken[name.rpartition(':')[2]]}")

    def encoder_ids(self) -> list:
        return sorted(ident for ident, (kind, _) in self.sources.items() if kind in ("silence", "external"))

    def mux_text(self, run: Path) -> str:
        lines = [f"multiplex_file = {self.multiplex_file}", f"status_file = {run / 'mux_status.json'}",
                 f"status_interval_ms = {STATUS_MS}", "pace = realtime"]
        for ident, (kind, name) in sorted(self.sources.items()):
            if kind == "file":
                lines.append(f"input.{ident} = file:{name}")
            elif kind in ("silence", "external"):
                lines.append(f"input.{ident} = tcp:127.0.0.1:{self.numbers['encoder_port_base'] + ident}")
            elif kind in NETWORK_SOURCES:
                lines.append(f"input.{ident} = {kind}:{name}")
        lines += [f"{key} = {value}" for key, value in sorted(self.mux_settings.items())]
        return "\n".join(lines) + "\n"

    def encoder_text(self, ident: int, run: Path) -> str:
        kind, name = self.sources[ident]
        lines = [f"source = {kind}", f"subchannel_id = {ident}", f"bitrate_kbps = {self.sub_channels[ident]['bitrate']}",
                 f"edi_connect = 127.0.0.1:{self.numbers['encoder_port_base'] + ident}", "pace = realtime",
                 f"status_file = {run / f'encoder_{ident}_status.json'}", f"status_interval_ms = {STATUS_MS}"]
        if kind == "external":
            lines.append(f"external_file = {name}")
        if ident in self.pad_files:
            lines.append(f"pad_file = {self.pad_files[ident]}")
        if ident in self.slides_dirs:
            lines += [f"slides_dir = {self.slides_dirs[ident]}", f"state_file = {self.data_dir / f'encoder_{ident}.state'}"]
        return "\n".join(lines) + "\n"


def command(program: str) -> list:
    return [sys.executable, program] if program.endswith(".py") else [program]


def write_settings(config: Config, run: Path) -> list:
    """[(name, program, settings file, status file)], the multiplexer first."""
    run.mkdir(parents=True, exist_ok=True)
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
        for name, program, settings, _ in write_settings(config, Path(folder)):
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

    def __init__(self, name, program, settings, status, first_delay, longest_delay, stall_after):
        self.name, self.program, self.settings, self.status_file = name, program, settings, status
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
                                            start_new_session=True)
        except OSError as error:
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
                "last_exit": self.last_exit, "uptime_s": round(now - self.started, 1) if running else None}


class Chain:
    def __init__(self, config: Config):
        self.config = config
        numbers = config.numbers
        self.children = [Child(name, program, settings, status, numbers["restart_delay_ms"] / 1000.0,
                               max(numbers["restart_max_delay_ms"], numbers["restart_delay_ms"]) / 1000.0,
                               numbers["stall_timeout_ms"] / 1000.0)
                         for name, program, settings, status in write_settings(config, config.data_dir / "run")]
        self.began = time.monotonic()

    def supervise(self) -> None:
        for child in self.children:  # the multiplexer first, so that it listens when the encoders connect
            child.supervise(time.monotonic())

    def statistics(self, state=None) -> dict:
        now = time.monotonic()
        mux = self.children[0].status
        if state is None:
            healthy = all(child.process is not None and child.status is not None for child in self.children)
            state = "running" if healthy and mux.get("alarms") == 0 else "degraded"
            if not healthy and now - self.began < 3:
                state = "starting"
        encoders = [{"subchannel": int(child.name.split("-")[1]), "status": child.status} for child in self.children[1:]]
        return {"schema_version": SCHEMA_VERSION, "service": "synwave-chain",
                # Software on a computer: nothing is on air and no figure here comes from radio hardware.
                "origin": "SIMULATED",
                "timestamp": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="milliseconds"),
                "state": state, "uptime_s": round(now - self.began, 1),
                # As configured when the service started.
                "ensemble": self.config.ensemble,
                # An encoder that sends EDI over the network is an external one too.
                "sources": [{"subchannel": ident, "source": "external" if kind in NETWORK_SOURCES else kind,
                             "bitrate_kbps": self.config.sub_channels[ident]["bitrate"] or None}
                            for ident, (kind, _) in sorted(self.config.sources.items())],
                "processes": [child.report(now) for child in self.children], "mux": mux, "encoders": encoders}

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
    chain = Chain(config)
    chain.supervise()
    notify("READY=1")
    next_report = 0.0
    try:
        while not stop:
            chain.supervise()
            if time.monotonic() >= next_report:
                next_report = time.monotonic() + config.numbers["statistics_interval_ms"] / 1000.0
                if not chain.publish():
                    print("synwave-chain: cannot write the statistics file", file=sys.stderr)
            notify("WATCHDOG=1")
            time.sleep(0.1)
    finally:
        notify("STOPPING=1")
        chain.stop()
        chain.publish("stopped")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
