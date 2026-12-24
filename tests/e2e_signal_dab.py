#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/e2e_signal_dab.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""synwave-muxd -> a relay that loses datagrams -> synwave-signal-dab, over the loopback address only.

    python3 e2e_signal_dab.py --muxd PATH --engine PATH

Every frame of the source carries its number, so the frames the SIMULATED FPGA took say which were lost and whether each
one kept its place. Two sites in a single frequency network lose different datagrams of the same stream.

The programs run in real time, so a stalled or stepped clock of the computer can make a frame late or make the engine
correct a drift. The engine counts every such event; a run with one of them says nothing about the losses and is made
again, at most ATTEMPTS times. Only a run without any is judged.
"""
from __future__ import annotations

import argparse
import json
import random
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

NUMBERS = 200  # frames of the looped source file; each is filled with its number
SENT = 250  # frames the multiplexer makes (6 s)
BURST = range(100, 108)  # datagrams lost in a row
ATTEMPTS = 4
DISTURBANCES = ("rejected", "late", "dropped", "repeated", "restarts", "to_file")  # counters that a calm run leaves at 0
MULTIPLEX = """[ensemble]
id = 4FFF
label = Loss Test
short_label = Loss
[subchannel 1]
bitrate_kbps = 64
level = 3
[service 4001]
label = Radio One
short_label = One
component = 1 dab+
"""


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


class Relay(threading.Thread):
    """Sends each datagram of the multiplexer on to every target, unless that target's rule says it is lost."""

    def __init__(self, targets):
        super().__init__(daemon=True)
        self.targets = targets  # (port, lost(number) -> bool)
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.bind(("127.0.0.1", 0))
        self.socket.settimeout(0.2)
        self.port = self.socket.getsockname()[1]
        self.seen = 0
        self.lost = [set() for _ in targets]
        self.stop = threading.Event()

    def run(self) -> None:
        while not self.stop.is_set():
            try:
                datagram = self.socket.recv(65536)
            except socket.timeout:
                continue
            number = self.seen
            self.seen += 1
            for index, (port, lost) in enumerate(self.targets):
                if lost(number):
                    self.lost[index].add(number)
                else:
                    self.socket.sendto(datagram, ("127.0.0.1", port))


def crc32c(data: bytes) -> int:
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82F63B78 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


def read_frames(path: Path):
    """(cif count, substitute, emission time, payload, all bytes) of every frame the simulated FPGA took."""
    data = path.read_bytes()
    assert data[:4] == b"SWDB" and struct.unpack_from("<HH", data, 4) == (1, 1), "not a simulated frames file"
    at, frames = 32, []
    while at + 32 <= len(data):
        length = struct.unpack_from("<I", data, at + 4)[0]
        frame = data[at + 32 : at + 32 + length]
        if len(frame) < length:
            break
        at += 32 + length
        version, _, count, cif, flags, _, total, payload_length = struct.unpack_from("<HBBHHIII", frame, 0)
        assert version == 1 and total == len(frame)
        assert struct.unpack_from("<I", frame, len(frame) - 4)[0] == crc32c(frame[:-4]), "CRC of a logical frame"
        payload = frame[32 + 8 * count + 96 : -4]
        assert len(payload) == payload_length
        frames.append((cif, bool(flags & 1), struct.unpack_from("<Q", frame, 24)[0], payload, frame))
    return frames


def run(arguments, folder: Path, sites, sfn: bool):
    """Runs the multiplexer against the sites; returns the relay and each site's (frames, status)."""
    ports = [free_port() for _ in sites]
    relay = Relay([(port, lost) for port, lost in zip(ports, sites)])
    engines = []
    for index, port in enumerate(ports):
        config = folder / f"site{index}.conf"
        config.write_text(
            f"input = udp:127.0.0.1:{port}\n"
            f"output_file = site{index}.swdb\nstatus_file = site{index}.json\nstatus_interval_ms = 100\n"
            + ("sfn_enabled = on\ntime_reference = simulated\n" if sfn else ""),
            encoding="utf-8",
        )
        engines.append(subprocess.Popen([arguments.engine, "--config", str(config)], stdout=subprocess.PIPE, text=True))
    (folder / "mux.conf").write_text(
        "multiplex_file = multiplex.conf\ninput.1 = file:source.bin\n"
        f"udp_enabled = true\nudp_address = 127.0.0.1\nudp_port = {relay.port}\n"
        f"max_frames = {SENT}\ntist_offset_ms = 600\nstatus_file = mux.json\n",
        encoding="utf-8",
    )
    relay.start()
    for index in range(len(sites)):  # an engine that is not listening yet would miss datagrams the relay did not drop
        for _ in range(600):
            if (folder / f"site{index}.json").exists():
                break
            threading.Event().wait(0.05)
        assert (folder / f"site{index}.json").exists(), f"engine {index} did not start"
    try:
        subprocess.run([arguments.muxd, "--config", str(folder / "mux.conf")], check=True, timeout=60)
        threading.Event().wait(2.0)  # what is buffered, or waits for its time, is delivered
    finally:
        for engine in engines:
            engine.send_signal(signal.SIGTERM)
        summaries = [engine.communicate(timeout=20)[0] for engine in engines]
        relay.stop.set()
        relay.join()
    results = []
    for index, engine in enumerate(engines):
        assert engine.returncode == 0, f"engine {index} ended with {engine.returncode}"
        status = json.loads((folder / f"site{index}.json").read_text(encoding="utf-8"))
        assert status["origin"] == "SIMULATED"
        assert "fpga_bad=0 " in summaries[index], summaries[index]
        status["fpga_jumps"] = int(summaries[index].split("fpga_jumps=")[1].split()[0])
        results.append((read_frames(folder / f"site{index}.swdb"), status))
    assert relay.seen == SENT, f"the relay saw {relay.seen} datagrams"
    return relay, results


def calm_run(arguments, folder: Path, sites, sfn: bool):
    """A run in which no engine and not the multiplexer had a timing event."""
    for attempt in range(1, ATTEMPTS + 1):
        for old in [*folder.glob("site*.json"), *folder.glob("site*.swdb"), *folder.glob("mux.json")]:
            old.unlink()
        relay, results = run(arguments, folder, sites, sfn)
        events = [{key: status[key] for key in DISTURBANCES if status[key]} for _, status in results]
        resyncs = json.loads((folder / "mux.json").read_text(encoding="utf-8"))["resyncs"]
        if not resyncs and not any(events):
            assert all(status["fpga_jumps"] == 0 for _, status in results), "the CIF count jumped in a calm run"
            return relay, results
        print(f"attempt {attempt} disturbed: engines={events} multiplexer resyncs={resyncs}", flush=True)
    raise AssertionError(f"no run without timing events in {ATTEMPTS} attempts")


def check_places(frames, lost) -> tuple[int, int]:
    """Every frame stands in the place of its source frame; returns (good, substituted) before the input ended."""
    counts = [cif for cif, *_ in frames]
    assert all(b == (a + 1) % 5000 for a, b in zip(counts, counts[1:])), "the CIF count jumped"
    offset = None
    good = stood_in = 0
    for position, (_, substitute, _, payload, _) in enumerate(frames):
        if not substitute:
            assert len(set(payload)) == 1, "data of two source frames in one"
            number = payload[0] - 1
            if offset is None:
                offset = number - position
            assert (position + offset) % NUMBERS == number, f"frame {position} is out of its place"
        if offset is None or position + offset >= SENT:
            continue
        n = position + offset
        if substitute:
            assert set(payload) == {0x55}, "a substitute is 0x55"
            assert n in lost, f"source frame {n} was substituted though it arrived"
            stood_in += 1
        else:
            assert n not in lost, f"source frame {n} was lost and yet delivered"
            good += 1
    return good, stood_in


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--muxd", required=True)
    parser.add_argument("--engine", required=True)
    arguments = parser.parse_args()

    def losses(seed: int, share: float, burst: bool):
        generator = random.Random(seed)
        chosen = {n for n in range(40, SENT - 30) if generator.random() < share}
        if burst:
            chosen.update(BURST)
        return lambda number: number in chosen

    with tempfile.TemporaryDirectory() as name:
        folder = Path(name)
        (folder / "multiplex.conf").write_text(MULTIPLEX, encoding="utf-8")
        (folder / "source.bin").write_bytes(b"".join(bytes([1 + n]) * 192 for n in range(NUMBERS)))

        relay, [(frames, status)] = calm_run(arguments, folder, [losses(7, 0.06, True)], sfn=False)
        print(f"free: status={status}", flush=True)
        good, stood_in = check_places(frames, relay.lost[0])
        print(f"free: good={good} substituted={stood_in} lost={len(relay.lost[0])}")
        assert good > 170 and stood_in == len(relay.lost[0]), "every lost frame has its substitute"

        relay, sites = calm_run(arguments, folder, [losses(11, 0.05, True), losses(23, 0.05, False)], sfn=True)
        by_time = []
        for index, (frames, status) in enumerate(sites):
            print(f"sfn site {index}: status={status}", flush=True)
            good, stood_in = check_places(frames, relay.lost[index])
            print(f"sfn site {index}: good={good} substituted={stood_in} lost={len(relay.lost[index])}")
            assert good > 170 and stood_in > 0
            by_time.append({emit: (substitute, whole) for _, substitute, emit, _, whole in frames})
        common = [t for t in by_time[0] if t in by_time[1] and not by_time[0][t][0] and not by_time[1][t][0]]
        assert len(common) > 150, f"only {len(common)} instants in common"
        assert all(by_time[0][t][1] == by_time[1][t][1] for t in common), "the two sites differ at the same instant"
        print(f"sfn: {len(common)} instants with the same bytes at both sites")
    print("E2E_SIGNAL_DAB=PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
