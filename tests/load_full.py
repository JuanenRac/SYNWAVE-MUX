#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/load_full.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Full simulated load: several DAB chains in real time and several FM signal engines at once, with their CPU and memory.

    python3 tests/load_full.py --muxd synwave-muxd --encoderd synwave-encoderd --signal-fm synwave-signal-fm

Each multiplex is filled with DAB+ services of real audio (aac: from a WAV file) and each FM station codes the same
audio into its composite with RDS. Nothing is transmitted. The figures are those of the computer that runs it: they say
nothing of another board. Linux only.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import random
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FM_PIECE_S = 5


def audio(path: Path, seconds: int) -> None:
    """Tones with some noise, so that an encoder has work to do."""
    generator = random.Random(1)
    with wave.open(str(path), "wb") as target:
        target.setnchannels(2)
        target.setsampwidth(2)
        target.setframerate(48000)
        for second in range(seconds):
            frames = bytearray()
            for n in range(48000):
                t = second + n / 48000
                left = 6000 * math.sin(2 * math.pi * 440 * t) + 2000 * math.sin(2 * math.pi * 3150 * t) + generator.uniform(-1500, 1500)
                right = 6000 * math.sin(2 * math.pi * 660 * t) + 2000 * math.sin(2 * math.pi * 5000 * t) + generator.uniform(-1500, 1500)
                frames += struct.pack("<hh", int(left), int(right))
            target.writeframes(bytes(frames))


def multiplex(channel: int, services: int, bitrate: int) -> str:
    lines = ["[ensemble]", f"id = 4FF{16 - channel:X}", f"label = Load {channel}", f"short_label = Load{channel}"]
    for number in range(1, services + 1):
        lines += [f"[subchannel {number}]", f"bitrate_kbps = {bitrate}", "level = 3"]
    for number in range(1, services + 1):
        lines += [f"[service 4{channel}{number:02X}]", f"label = Service {number}", f"component = {number} dab+"]
    return "\n".join(lines) + "\n"


def processes(root: int) -> list:
    """The process and all that descend from it."""
    children: dict = {}
    for entry in os.listdir("/proc"):
        if entry.isdigit():
            try:
                parent = int(Path(f"/proc/{entry}/stat").read_text().rpartition(")")[2].split()[1])
            except (OSError, IndexError, ValueError):
                continue
            children.setdefault(parent, []).append(int(entry))
    found, waiting = [], [root]
    while waiting:
        pid = waiting.pop()
        found.append(pid)
        waiting += children.get(pid, [])
    return found


def usage(pid: int) -> tuple:
    """(CPU seconds used so far, proportional resident kilobytes) of one process; (0, 0) when it is gone."""
    try:
        fields = Path(f"/proc/{pid}/stat").read_text().rpartition(")")[2].split()
        status = Path(f"/proc/{pid}/status").read_text()
    except OSError:
        return 0.0, 0
    resident = next((int(line.split()[1]) for line in status.splitlines() if line.startswith("VmRSS:")), 0)
    return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK"), resident


class Station(threading.Thread):
    """One FM signal engine, a few seconds of audio at a time, at the pace of the clock."""

    def __init__(self, program: str, settings: Path, source: Path, stop: threading.Event):
        super().__init__(daemon=True)
        self.program, self.settings, self.source, self.stop_event = program, settings, source, stop
        self.cpu = self.audio = 0.0
        self.peak_kb = self.late = self.failed = 0

    def run(self) -> None:
        due = time.monotonic()
        while not self.stop_event.is_set():
            child = subprocess.Popen([self.program, "--config", str(self.settings), "--input", str(self.source), "--output",
                                      "/dev/null", "--seconds", str(FM_PIECE_S)], stdout=subprocess.DEVNULL)
            _, status, used = os.wait4(child.pid, 0)
            child.returncode = os.waitstatus_to_exitcode(status)
            self.failed += child.returncode != 0
            self.cpu += used.ru_utime + used.ru_stime
            self.peak_kb = max(self.peak_kb, used.ru_maxrss)
            self.audio += FM_PIECE_S
            due += FM_PIECE_S
            late = time.monotonic() - due
            if late > 0:
                self.late += 1
            else:
                self.stop_event.wait(-late)


def report_of(folder: Path, channel: int) -> dict:
    return json.loads((folder / f"out-{channel}" / "statistics.json").read_text())


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--muxd", required=True)
    parser.add_argument("--encoderd", required=True)
    parser.add_argument("--signal-fm", required=True)
    parser.add_argument("--multiplexes", type=int, default=4)
    parser.add_argument("--services", type=int, default=24, help="DAB+ services of each multiplex")
    parser.add_argument("--bitrate", type=int, default=48)
    parser.add_argument("--stations", type=int, default=8)
    parser.add_argument("--seconds", type=int, default=60)
    parser.add_argument("--warmup", type=int, default=10)
    parser.add_argument("--modulate", action="store_true", help="also make the I/Q of every multiplex (thrown away)")
    options = parser.parse_args()

    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        audio(folder / "programme.wav", FM_PIECE_S)
        chains, stations, stop = [], [], threading.Event()
        channels = range(1, options.multiplexes + 1)
        try:
            for channel in channels:
                (folder / f"multiplex-{channel}.conf").write_text(multiplex(channel, options.services, options.bitrate))
                lines = [f"multiplex_file = multiplex-{channel}.conf", f"encoder_program = {Path(options.encoderd).resolve()}",
                         f"mux_program = {Path(options.muxd).resolve()}", f"data_dir = out-{channel}",
                         "statistics_file = statistics.json", f"encoder_port_base = {9500 + (channel - 1) * 100}"]
                lines += [f"source.{number} = aac:file:programme.wav" for number in range(1, options.services + 1)]
                if options.modulate:
                    lines += ["mux.iq_file = /dev/null", "mux.iq_format = cs16", "mux.file_max_mb = 100000"]
                settings = folder / f"chain-{channel}.conf"
                settings.write_text("\n".join(lines) + "\n")
                chains.append(subprocess.Popen([sys.executable, str(ROOT / "tools" / "synwave_chain.py"), "--config", str(settings)]))
            for number in range(1, options.stations + 1):
                settings = folder / f"fm-{number}.conf"
                settings.write_text(f"mpx_config = {ROOT / 'docs' / 'examples' / 'mux.conf'}\npreemphasis_us = 50\n")
                stations.append(Station(str(Path(options.signal_fm).resolve()), settings, folder / "programme.wav", stop))
                stations[-1].start()
            time.sleep(options.warmup)
            first = {pid: usage(pid)[0] for chain in chains for pid in processes(chain.pid)}
            frames_first = [report_of(folder, n)["mux"]["frames"] for n in channels]
            began = time.monotonic()
            resident = 0
            while time.monotonic() - began < options.seconds:
                time.sleep(1)
                resident = max(resident, sum(usage(pid)[1] for chain in chains for pid in processes(chain.pid)))
            elapsed = time.monotonic() - began
            names = [pid for chain in chains for pid in processes(chain.pid)]
            dab_cpu = sum(usage(pid)[0] - first.get(pid, 0.0) for pid in names) / elapsed
            reports = [report_of(folder, n) for n in channels]
        finally:
            stop.set()
            for chain in chains:
                chain.terminate()
            for chain in chains:
                chain.wait(timeout=60)
            for station in stations:
                station.join(timeout=120)

    fm_cpu = sum(s.cpu / s.audio for s in stations if s.audio)  # cores needed to keep every station in real time
    result = {
        "origin": "SIMULATED", "cpus": os.cpu_count(), "seconds": round(elapsed, 1),
        "dab": {"multiplexes": len(chains), "services_each": options.services, "bitrate_kbps": options.bitrate,
                "modulated": options.modulate, "cores": round(dab_cpu, 2), "resident_mb": round(resident / 1024, 1),
                "state": [r["state"] for r in reports],
                # 1.0: the frames of 24 ms were made at the pace of the clock.
                "pace": [round((r["mux"]["frames"] - before) * 0.024 / elapsed, 3) for r, before in zip(reports, frames_first)],
                "alarms": [r["mux"].get("alarms") for r in reports],
                "restarts": [sum(p["restarts"] for p in r["processes"]) for r in reports]},
        "fm": {"stations": len(stations), "cores": round(fm_cpu, 2),
               "resident_mb_each": round(max((s.peak_kb for s in stations), default=0) / 1024, 1),
               "late_pieces": sum(s.late for s in stations), "failed": sum(s.failed for s in stations)},
    }
    result["total_cores"] = round(result["dab"]["cores"] + result["fm"]["cores"], 2)
    print(json.dumps(result, indent=2))
    return 0 if all(state == "running" for state in result["dab"]["state"]) and not result["fm"]["failed"] else 1


if __name__ == "__main__":
    sys.exit(main())
