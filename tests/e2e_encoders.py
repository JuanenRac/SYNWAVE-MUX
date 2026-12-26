#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/e2e_encoders.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""An encoder of others against synwave-muxd, on one Linux computer: ODR-AudioEnc over ZeroMQ (DAB+ and DAB) and over
EDI (TCP, and UDP with FEC and time stamps), and the EDI of the multiplexer to a second multiplexer (UDP with PFT and FEC) and to a TCP server. The ETI of both
is read back with SYNWAVE-TOOLS. A tone made here is the audio. No radio. The workflow `Interop` runs it; by hand:

    python3 tests/e2e_encoders.py --muxd M --tools SYNWAVE-TOOLS/src
"""
from __future__ import annotations

import argparse
import io
import json
import math
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ETI_BYTES = 6144
SECONDS = 15
MULTIPLEX = """[ensemble]
id = 4FFF
label = Encoders
[subchannel 1]
bitrate_kbps = 96
[subchannel 2]
bitrate_kbps = 128
protection = uep
[subchannel 3]
bitrate_kbps = 64
[service 4001]
label = ZeroMQ DAB plus
component = 1 dab+
[service 4002]
label = ZeroMQ DAB
component = 2 dab
[service 4003]
label = EDI DAB plus
component = 3 dab+
[subchannel 4]
bitrate_kbps = 48
[service 4004]
label = EDI UDP FEC
component = 4 dab+
"""


def fail(message: str) -> None:
    print(f"ENCODERS=FAIL {message}")
    sys.exit(1)


def feed(pipe, stop: threading.Event) -> None:
    """A 1 kHz tone, 48 kHz stereo 16 bit, at its own pace."""
    block = b"".join(struct.pack("<hh", *[int(8000 * math.sin(2 * math.pi * n / 48))] * 2) for n in range(960))
    started, sent = time.monotonic(), 0
    try:
        while not stop.is_set():
            pipe.write(block)
            pipe.flush()
            sent += 1
            time.sleep(max(0.0, sent * 0.02 - (time.monotonic() - started)))
    except OSError:
        pass


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--muxd", required=True)
    parser.add_argument("--tools", required=True)
    parser.add_argument("--encoder", default="odr-audioenc")
    options = parser.parse_args()
    sys.path.insert(0, str(Path(options.tools).resolve()))
    from synwave_tools import decoder

    folder = Path(tempfile.mkdtemp(prefix="synwave_encoders_"))
    (folder / "multiplex.conf").write_text(MULTIPLEX, encoding="utf-8")
    server = socket.socket()
    server.bind(("127.0.0.1", 0))
    server.listen(1)
    pushed = bytearray()

    def take() -> None:
        connection, _ = server.accept()
        while True:
            piece = connection.recv(65536)
            if not piece:
                return
            pushed.extend(piece)

    threading.Thread(target=take, daemon=True).start()
    (folder / "first.conf").write_text(
        "multiplex_file = multiplex.conf\neti_file = first.eti\nstatus_file = first.json\n"
        "input.1 = zmq:127.0.0.1:9311\ninput.2 = zmq:127.0.0.1:9312\ninput.3 = tcp:127.0.0.1:9313\ninput.4 = udp:127.0.0.1:9314\n"
        "zmq_enabled = on\nreorder_window = 4\ndestination.1.enabled = on\ndestination.2.enabled = on\n"
        "destination.1 = udp:127.0.0.1:9320 pft fec=2\n"
        f"destination.2 = tcp:127.0.0.1:{server.getsockname()[1]}\nprebuffer_frames = 10\n", encoding="utf-8")
    (folder / "second.conf").write_text(
        "multiplex_file = multiplex.conf\neti_file = second.eti\nstatus_file = second.json\n"
        "input.1 = udp:127.0.0.1:9320\nprebuffer_frames = 10\n", encoding="utf-8")
    programs = [subprocess.Popen([options.muxd, "--config", str(folder / name)]) for name in ("second.conf", "first.conf")]
    stop = threading.Event()
    encoders = []
    time.sleep(1)
    for bitrate, extra in (("96", ["-o", "tcp://127.0.0.1:9311"]), ("128", ["--dab", "-o", "tcp://127.0.0.1:9312"]),
                           ("64", ["-e", "tcp://127.0.0.1:9313"]),
                           ("48", ["-e", "udp://127.0.0.1:9314", "--fec=2", "-T", "2000", "--identifier=e2e"])):
        encoder = subprocess.Popen([options.encoder, "-i", "-", "-f", "raw", "-b", bitrate, "-r", "48000", "-c", "2", *extra],
                                   stdin=subprocess.PIPE)
        encoders.append(encoder)
        threading.Thread(target=feed, args=(encoder.stdin, stop), daemon=True).start()
    try:
        time.sleep(SECONDS)
        first = json.loads((folder / "first.json").read_text(encoding="utf-8"))
        second = json.loads((folder / "second.json").read_text(encoding="utf-8"))
    finally:
        stop.set()
        for program in programs:
            program.send_signal(signal.SIGTERM)
        for program in programs + encoders:
            try:
                program.wait(10)
            except subprocess.TimeoutExpired:
                program.kill()

    print(json.dumps(first))
    print(json.dumps(second))
    for item in first["inputs"]:
        if item["state"] != "ok" or item["rejected"] or item["packets"] < 50:
            fail(f"input of sub-channel {item['subchannel']}: {item}")
    if first["inputs"][0].get("level_left", 0) < 1000:
        fail(f"no audio level from the ZeroMQ encoder: {first['inputs'][0]}")
    udp = first["inputs"][3]
    if udp.get("level_left", 0) < 1000 or "ODR-AudioEnc" not in udp.get("encoder", ""):
        fail(f"no audio level or name in the EDI of the encoder: {udp}")
    if not -5000 < udp.get("timestamp_ahead_ms", 10 ** 9) < 5000 or udp.get("pft_lost_packets", 1) > 2:
        fail(f"time stamp or fragments of the EDI over UDP: {udp}")
    print(f"EDI over UDP with FEC: {udp['packets']} packets, {udp['encoder']}, time stamp {udp['timestamp_ahead_ms']} ms "
          f"ahead, {udp.get('pft_recovered_fragments')} fragments recovered")
    if second["inputs"][0]["state"] != "ok" or second["inputs"][0]["rejected"]:
        fail(f"the second multiplexer: {second['inputs'][0]}")

    for name, idents in (("first.eti", (1, 3, 4)), ("second.eti", (1,))):
        data = (folder / name).read_bytes()
        eti = data[-int(5 / 0.024) * ETI_BYTES:]
        for ident in idents:
            coded, bitrate, transport = decoder.subchannel_of_eti(io.BytesIO(eti), ident)
            found, _, _ = decoder.decode(coded, bitrate)
            counts = found["counts"]
            if transport["errors"] or counts["superframes"] < 30 or counts["access_unit_crc_errors"]:
                fail(f"{name}, sub-channel {ident}: {transport} {counts} {found['issues']}")
            print(f"{name} sub-channel {ident}: {bitrate} kbit/s, {counts['superframes']} super frames")
    coded, bitrate, _ = decoder.subchannel_of_eti(io.BytesIO((folder / "first.eti").read_bytes()[-200 * ETI_BYTES:]), 2)
    size = bitrate * 3
    frames = [coded[at:at + size] for at in range(0, len(coded), size)]
    good = sum(1 for f in frames if f[0] == 0xFF and f[1] & 0xF0 == 0xF0)
    if bitrate != 128 or good < len(frames) - 2:
        fail(f"DAB audio of sub-channel 2: {good} of {len(frames)} frames at {bitrate} kbit/s")
    print(f"first.eti sub-channel 2: {good} of {len(frames)} Layer II frames")
    if pushed.count(b"*ptr") < 300:
        fail(f"the TCP destination got {pushed.count(b'*ptr')} packets")
    print("ENCODERS=PASS")


if __name__ == "__main__":
    main()
