#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/interop_odr.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""EDI, PFT and ETI between synwave-muxd and the programs of Opendigitalradio, on one Linux computer (the workflow
`Interop` installs them on the runner; none of them is part of this repository). No radio.

1. ODR-DabMux sends EDI in PFT fragments with Reed-Solomon; a relay here drops one fragment of every packet; synwave-muxd
   takes a sub-channel from it, and the bytes in its ETI are those of the file ODR-DabMux read.
2. synwave-muxd sends the same way to ODR-DabMod, which has to make I/Q from it. The relay drops one fragment of one
   packet in fifty here: ODR-DabMod 2.6.0 falls behind when every packet has to be repaired, also with ODR-DabMux.
3. The I/Q of synwave-muxd in the four modes is compared, symbol by symbol, with what ODR-DabMod makes from the
   ETI of the same run. The time synwave-muxd and ODR-DabMux put in MNSC is read back with the same reader.
4. etisnoop reads the ETI of synwave-muxd in the four transmission modes and ODR-DabMod modulates I, II and IV. Its
   release 2.6.0 expects the wrong length of FIC in mode III (four FIBs a frame there) and ODR-DabMux 4.4.1 cannot
   produce that mode at all, so mode III has no modulator check here.

    python3 tests/interop_odr.py --muxd M [--odr-dabmux P] [--odr-dabmod P] [--etisnoop P]
"""
from __future__ import annotations

import argparse
import calendar
import json
import os
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ETI_BYTES = 6144
OPTIONS: argparse.Namespace
BITRATE = 64


def fail(message: str) -> None:
    print(f"INTEROP=FAIL {message}")
    sys.exit(1)


class Relay(threading.Thread):
    """Passes UDP datagrams on and drops the second PFT fragment of one packet in `every`."""

    def __init__(self, listen: int, target: int, every: int = 1) -> None:
        super().__init__(daemon=True)
        self.every = every
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 22)
        self.socket.bind(("127.0.0.1", listen))
        self.target = ("127.0.0.1", target)
        self.passed = self.dropped = 0
        self.start()

    def run(self) -> None:
        out = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        while True:
            try:
                data = self.socket.recv(65536)
                # Sync "PF", then the sequence number of the packet (2 bytes) and the index of the fragment (3 bytes).
                if (data[:2] == b"PF" and int.from_bytes(data[4:7], "big") == 1
                        and int.from_bytes(data[2:4], "big") % self.every == 0):
                    self.dropped += 1
                    continue
                out.sendto(data, self.target)
                self.passed += 1
            except OSError:
                return

    def close(self) -> None:
        self.socket.close()


def stop(process: subprocess.Popen) -> None:
    if process.poll() is None:
        process.send_signal(signal.SIGINT)
    try:
        process.wait(10)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(10)


def eti_subchannel(path: Path, wanted: int) -> list[bytes]:
    """The bytes of one sub-channel in each frame of an ETI(NI) file."""
    data = path.read_bytes()
    out = []
    for start in range(0, len(data) - ETI_BYTES + 1, ETI_BYTES):
        frame = data[start:start + ETI_BYTES]
        streams = frame[5] & 0x7F
        mode = (frame[6] >> 3) & 3
        at = 8 + 4 * streams + 4 + (128 if mode == 3 else 96)
        for i in range(streams):
            entry = frame[8 + 4 * i:12 + 4 * i]
            size = (((entry[2] & 3) << 8) | entry[3]) * 8
            if entry[0] >> 2 == wanted:
                out.append(frame[at:at + size])
            at += size
    return out


def multiplex(mode: int = 1) -> str:
    return (f"[ensemble]\nid = 4FFF\nlabel = Interop\necc = E1\nmode = {mode}\n[subchannel 1]\nbitrate_kbps = {BITRATE}\n"
            "[service 4001]\nlabel = Radio One\ncomponent = 1 dab+\n")


def odr_config(frames: int, port: int) -> str:
    return (f"general {{\n dabmode 1\n nbframes {frames}\n syslog false\n tist false\n managementport 0\n}}\n"
            'remotecontrol {\n telnetport 0\n zmqendpoint ""\n}\n'
            'ensemble {\n id 0x4fff\n ecc 0xe1\n local-time-offset 0\n international-table 1\n label "Interop"\n}\n'
            'services {\n s {\n id 0x4001\n label "Radio One"\n }\n}\n'
            f'subchannels {{\n u {{\n type dabplus\n inputproto file\n inputuri "audio.raw"\n nonblock false\n'
            f' bitrate {BITRATE}\n id 1\n protection 3\n }}\n}}\n'
            'components {\n c {\n service s\n subchannel u\n }\n}\n'
            'outputs {\n throttle "simul://"\n edi {\n enable_pft true\n fec 2\n chunk_len 207\n'
            f' destinations {{\n d {{\n protocol udp\n destination 127.0.0.1\n port {port}\n sourceport 13000\n }}\n }}\n }}\n}}\n')


def from_odr(options, folder: Path) -> None:
    audio = os.urandom(BITRATE * 3 * 500)
    (folder / "audio.raw").write_bytes(audio)
    (folder / "odr.mux").write_text(odr_config(250, 12001), encoding="utf-8")
    (folder / "take.conf").write_text("multiplex_file = multiplex.conf\neti_file = take.eti\nstatus_file = take.json\n"
                                      "input.1 = udp:127.0.0.1:12002\nprebuffer_frames = 10\n", encoding="utf-8")
    relay = Relay(12001, 12002)
    ours = subprocess.Popen([options.muxd, "--config", str(folder / "take.conf")])
    time.sleep(0.5)
    theirs = subprocess.run([options.odr_dabmux, "odr.mux"], cwd=folder, capture_output=True, text=True, timeout=60)
    time.sleep(0.5)
    stop(ours)
    relay.close()
    if theirs.returncode:
        fail(f"ODR-DabMux ended with {theirs.returncode}: {theirs.stderr[-800:]}")
    state = json.loads((folder / "take.json").read_text(encoding="utf-8"))["inputs"][0]
    if relay.dropped < 200 or state["rejected"] or state["seq_lost"] > 2 or state["packets"] < 240:
        fail(f"ODR-DabMux to synwave-muxd: {relay.dropped} fragments dropped, input {state}")
    size = BITRATE * 3
    sent = [audio[i:i + size] for i in range(0, len(audio), size)]
    got = [f for f in eti_subchannel(folder / "take.eti", 1) if any(f)]
    if len(got) < 220 or got[0] not in sent:
        fail(f"only {len(got)} frames of ODR-DabMux arrived in the ETI")
    first = sent.index(got[0])
    if got != [sent[(first + i) % len(sent)] for i in range(len(got))]:
        fail("the data of ODR-DabMux changed on the way")
    print(f"ODR-DabMux to synwave-muxd: {state['packets']} packets rebuilt with {relay.dropped} fragments dropped, "
          f"{len(got)} frames identical")


def to_odr(options, folder: Path) -> None:
    (folder / "dabmod.ini").write_text("[remotecontrol]\ntelnet=0\nzmqctrl=0\n[input]\ntransport=edi\n"
                                       "source=udp://@:12102\n[modulator]\ngainmode=var\nrate=2048000\n[output]\noutput=file\n"
                                       "[fileoutput]\nfilename=odr.iq\n", encoding="utf-8")
    (folder / "give.conf").write_text("multiplex_file = multiplex.conf\ndestination.1 = udp:127.0.0.1:12101 pft fec=2\n"
                                      "destination.1.enabled = on\n", encoding="utf-8")
    relay = Relay(12101, 12102, 50)
    with open(folder / "dabmod.log", "w", encoding="utf-8") as log:
        mod = subprocess.Popen([options.odr_dabmod, "dabmod.ini"], cwd=folder, stdout=log, stderr=log)
        time.sleep(1)
        ours = subprocess.Popen([options.muxd, "--config", str(folder / "give.conf")])
        time.sleep(8)
        stop(ours)
        time.sleep(1)
        stop(mod)
    relay.close()
    size = (folder / "odr.iq").stat().st_size if (folder / "odr.iq").exists() else 0
    log_text = (folder / "dabmod.log").read_text(encoding="utf-8", errors="replace")
    print(log_text[-1200:])
    # A transmission frame of 96 ms is 196608 samples of 8 bytes; four seconds of them are a good run of eight.
    if relay.dropped < 5 or size < 40 * 196608 * 8:
        fail(f"ODR-DabMod made {size} bytes of I/Q with {relay.dropped} fragments dropped")
    print(f"synwave-muxd to ODR-DabMod: {size} bytes of I/Q with {relay.dropped} fragments dropped")


def modes(options, folder: Path) -> None:
    for mode in (1, 2, 3, 4):
        (folder / f"m{mode}.mux.conf").write_text(multiplex(mode), encoding="utf-8")
        (folder / f"m{mode}.conf").write_text(f"multiplex_file = m{mode}.mux.conf\neti_file = m{mode}.eti\npace = fast\n"
                                              "max_frames = 250\n", encoding="utf-8")
        subprocess.run([options.muxd, "--config", str(folder / f"m{mode}.conf")], check=True, timeout=60)
        if options.etisnoop != "-":
            read = subprocess.run([options.etisnoop, "-i", f"m{mode}.eti"], cwd=folder, capture_output=True, text=True,
                                  errors="replace", timeout=60)
            text = read.stdout + read.stderr
            # etisnoop writes "Mismatch: ..." beside a CRC that is wrong (header, FIB or end of frame).
            wrong = [line.strip() for line in text.splitlines() if "mismatch" in line.lower()]
            if read.returncode or 'Label: "Radio One' not in text or wrong:
                labels = sorted({line.strip() for line in text.splitlines() if "label" in line.lower()})
                fail(f"etisnoop, mode {mode}: {read.returncode} {wrong[:5]} {labels[:8]}")
            print(f"etisnoop reads mode {mode}")
        if mode == 3:
            continue
        mod = subprocess.run([options.odr_dabmod, f"m{mode}.eti", "-m", str(mode), "-f", f"m{mode}.iq", "-r", "2048000"], cwd=folder,
                             capture_output=True, text=True, errors="replace", timeout=120)
        size = (folder / f"m{mode}.iq").stat().st_size if (folder / f"m{mode}.iq").exists() else 0
        if mod.returncode or size < 2048000 * 8 * 4:
            fail(f"ODR-DabMod, mode {mode}: {mod.returncode}, {size} bytes, {mod.stderr[-800:]}")
        print(f"ODR-DabMod modulates mode {mode}: {size} bytes of I/Q")


def iq_match(folder: Path, mode: int) -> bool:
    """Our own modulator against ODR-DabMod on the ETI of the same frames: the correlation of each symbol (without its
    guard interval) after the first transmission frames, where both time interleavers are full."""
    import numpy  # installed on the runner only

    fft, guard, null, symbols = {1: (2048, 504, 2656, 76), 2: (512, 126, 664, 76), 3: (256, 63, 345, 153),
                                4: (1024, 252, 1328, 76)}[mode]
    frame = null + symbols * (fft + guard)
    (folder / f"iq{mode}.mux.conf").write_text(multiplex(mode), encoding="utf-8")
    (folder / f"iq{mode}.conf").write_text(
        f"multiplex_file = iq{mode}.mux.conf\neti_file = iq{mode}.eti\niq_file = ours{mode}.iq\npace = fast\n"
        "max_frames = 120\ninput.1 = file:audio.raw\n", encoding="utf-8")
    subprocess.run([OPTIONS.muxd, "--config", str(folder / f"iq{mode}.conf")], check=True, timeout=60)
    mod = subprocess.run([OPTIONS.odr_dabmod, f"iq{mode}.eti", "-m", str(mode), "-f", f"odr{mode}.iq", "-r", "2048000"], cwd=folder,
                         capture_output=True, text=True, errors="replace", timeout=120)
    if mod.returncode:
        fail(f"ODR-DabMod, mode {mode}: {mod.stderr[-800:]}")
    ours = numpy.fromfile(folder / f"ours{mode}.iq", dtype=numpy.complex64)
    theirs = numpy.fromfile(folder / f"odr{mode}.iq", dtype=numpy.complex64)
    count = min(len(ours), len(theirs)) // frame
    # Both start at a frame; either may leave out a few at the start, so ours is looked for among its frames.
    start = (24 // {1: 4, 2: 1, 3: 1, 4: 2}[mode] + 2) * frame

    def symbol(signal, at: int, number: int):
        first = at + null + number * (fft + guard) + guard
        return signal[first:first + fft]

    def alike(a, b) -> float:
        norm = numpy.linalg.norm(a) * numpy.linalg.norm(b)
        return float(abs(numpy.vdot(a, b)) / norm) if norm else 0.0

    print(f"mode {mode}: {len(ours) // frame} transmission frames of ours, {len(theirs) // frame} of ODR-DabMod")
    offsets = [k * frame for k in range(-16, 17) if 0 <= start + k * frame and start + (k + 1) * frame <= len(theirs)]
    probes = (1, symbols // 2, symbols - 1)
    found = {o: min(alike(symbol(ours, start, n), symbol(theirs, start + o, n)) for n in probes) for o in offsets}
    offset = max(offsets, key=found.get)
    worst = 1.0
    compared = 0
    bad = []
    for at in range(start, count * frame - frame + 1, frame):
        if at + offset + frame > len(theirs):
            break
        for number in range(symbols):
            a, b = symbol(ours, at, number), symbol(theirs, at + offset, number)
            value = alike(a, b)
            worst = min(worst, value)
            compared += 1
            if value < 0.99:
                bad.append((at // frame, number, round(value, 3), round(float(numpy.linalg.norm(a)), 3),
                            round(float(numpy.linalg.norm(b)), 3)))
    print(f"I/Q of mode {mode}: {compared} symbols against ODR-DabMod, lowest correlation {worst:.5f}, "
          f"ODR-DabMod {offset // frame} frames apart")
    if bad:
        print(f"  {len(bad)} symbols differ (frame, symbol, correlation, norms): {bad[:12]} ... {bad[-4:]}")
        print(f"  offsets: {sorted(((o // frame, round(v, 3)) for o, v in found.items()), key=lambda x: -x[1])[:4]}")
    return compared >= 4 * symbols and worst >= 0.99


def mnsc_seconds(path: Path) -> list[int]:
    """The UTC times MNSC carries in an ETI(NI) file: one group of four frames each, second of its first frame."""
    data = path.read_bytes()
    words = {}
    out = []
    for start in range(0, len(data) - ETI_BYTES + 1, ETI_BYTES):
        frame = data[start:start + ETI_BYTES]
        streams = frame[5] & 0x7F
        phase = frame[6] >> 5
        first, second = frame[8 + 4 * streams], frame[9 + 4 * streams]
        words[phase & 3] = (first, second)
        if phase & 3 == 3 and len(words) == 4:
            def bcd(value: int) -> int:
                return 10 * ((value >> 4) & 7) + (value & 15)

            (sec, minute), (hour, day), (month, year) = words[1], words[2], words[3]
            try:
                out.append(calendar.timegm((2000 + bcd(year), bcd(month), bcd(day), bcd(hour), bcd(minute), bcd(sec))))
            except ValueError as error:
                fail(f"{path.name}: MNSC is not a time: {error}")
            words = {}
    return out


def clock(folder: Path) -> None:
    (folder / "audio.raw").write_bytes(os.urandom(BITRATE * 3 * 200))
    text = odr_config(125, 12301).replace("tist false", "tist true").replace(
        "outputs {\n throttle", 'outputs {\n eti "file://clock_odr.eti?type=raw"\n throttle')
    (folder / "clock.mux").write_text(text, encoding="utf-8")
    (folder / "clock.conf").write_text("multiplex_file = multiplex.conf\neti_file = clock_ours.eti\nmnsc_time = on\n"
                                       "tai_utc = 37\nmax_frames = 125\n", encoding="utf-8")
    for name, command in (("clock_odr.eti", [OPTIONS.odr_dabmux, "clock.mux"]),
                          ("clock_ours.eti", [OPTIONS.muxd, "--config", str(folder / "clock.conf")])):
        before = time.time()
        subprocess.run(command, cwd=folder, check=True, timeout=60, capture_output=True)
        # The first group of a run may be one the program had not filled yet.
        times = mnsc_seconds(folder / name)[1:]
        steps = sorted({b - a for a, b in zip(times, times[1:])})
        if len(times) < 20 or abs(times[0] - before) > 20 or not set(steps) <= {0, 1}:
            fail(f"MNSC of {name}: {len(times)} times, first {times[:1]} at {before:.0f}, steps {steps}")
        print(f"MNSC of {name}: {len(times)} times, {times[0] - before:+.1f} s from the clock at the start")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--muxd", required=True)
    parser.add_argument("--odr-dabmux", default="odr-dabmux")
    parser.add_argument("--odr-dabmod", default="odr-dabmod")
    parser.add_argument("--etisnoop", default="etisnoop")
    options = parser.parse_args()
    options.muxd = str(Path(options.muxd).resolve())
    folder = Path(tempfile.mkdtemp(prefix="synwave_interop_"))
    (folder / "multiplex.conf").write_text(multiplex(), encoding="utf-8")
    from_odr(options, folder)
    to_odr(options, folder)
    modes(options, folder)
    global OPTIONS
    OPTIONS = options
    (folder / "audio.raw").write_bytes(os.urandom(BITRATE * 3 * 500))
    clock(folder)
    (folder / "audio.raw").write_bytes(os.urandom(BITRATE * 3 * 500))
    wrong = [mode for mode in (1, 2, 3, 4) if not iq_match(folder, mode)]
    if wrong:
        fail(f"the signal of modes {wrong} is not that of ODR-DabMod")
    print("INTEROP=PASS")


if __name__ == "__main__":
    main()
