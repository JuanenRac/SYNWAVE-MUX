#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/capture_inputs.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Records what the programs of others really send to a multiplexer, byte for byte, for tests/test_captures.cpp. No
audio of anybody: the sound is made here. Run by the workflow `Interop`; the files it writes are kept in
tests/data/captures.

    python3 tests/capture_inputs.py --out DIR --encoder odr-audioenc     ODR-AudioEnc: ZeroMQ, EDI (TCP and UDP+FEC),
                                                                         and the same audio coded to a file
    python3 tests/capture_inputs.py --out DIR --odr-dabmux odr-dabmux    ODR-DabMux: EDI in PFT fragments with FEC

Records of UDP files: two bytes of length (most significant first) and the datagram.
"""
from __future__ import annotations

import argparse
import math
import socket
import struct
import subprocess
import tempfile
import threading
import time
from pathlib import Path

SECONDS = 3
BITRATE = 48


def tone() -> bytes:
    """48 kHz stereo 16 bit, a tone that rises, so that no two frames are alike."""
    out = bytearray()
    phase = 0.0
    for n in range(48000 * SECONDS):
        phase += 2 * math.pi * (300 + n / 100) / 48000
        value = int(8000 * math.sin(phase))
        out += struct.pack("<hh", value, value // 2)
    return bytes(out)


def mux_audio(size: int) -> bytes:
    """The bytes ODR-DabMux reads; tests/test_captures.cpp makes the same ones."""
    return bytes((i * 131 + (i >> 8) * 17) & 0xFF for i in range(size))


def encode(encoder: str, audio: bytes, extra: list[str], paced: bool) -> None:
    command = [encoder, "-i", "-", "-f", "raw", "-b", str(BITRATE), "-r", "48000", "-c", "2", *extra]
    process = subprocess.Popen(command, stdin=subprocess.PIPE)
    block = 960 * 4
    started = time.monotonic()
    try:
        for count, at in enumerate(range(0, len(audio), block), 1):
            process.stdin.write(audio[at:at + block])
            process.stdin.flush()
            if paced:
                time.sleep(max(0.0, count * 0.02 - (time.monotonic() - started)))
        process.stdin.close()
    except OSError:
        pass
    try:
        process.wait(20)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait(10)


def record_tcp(server: socket.socket, sink: bytearray, zeromq: bool) -> None:
    connection, _ = server.accept()
    connection.settimeout(10)
    subscribed = False
    if zeromq:  # ZMTP 3.0, the side that subscribes (rfc.zeromq.org/spec/23)
        connection.sendall(b"\xff" + bytes(8) + b"\x7f\x03\x00" + b"NULL".ljust(20, b"\0") + bytes(32))
    try:
        while True:
            piece = connection.recv(65536)
            if not piece:
                break
            sink += piece
            if zeromq and not subscribed and len(sink) >= 64:
                ready = b"\x05READY\x0bSocket-Type\x00\x00\x00\x03SUB"
                connection.sendall(bytes((4, len(ready))) + ready + b"\x00\x01\x01")
                subscribed = True
    except OSError:
        pass
    connection.close()


def over_tcp(encoder: str, audio: bytes, option: str, extra: list[str], zeromq: bool) -> bytes:
    server = socket.socket()
    server.bind(("127.0.0.1", 0))
    server.listen(1)
    server.settimeout(10)
    sink = bytearray()
    thread = threading.Thread(target=record_tcp, args=(server, sink, zeromq), daemon=True)
    thread.start()
    encode(encoder, audio, [option, f"tcp://127.0.0.1:{server.getsockname()[1]}", *extra], True)
    thread.join(15)
    server.close()
    return bytes(sink)


class Datagrams(threading.Thread):
    def __init__(self) -> None:
        super().__init__(daemon=True)
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 22)
        self.socket.bind(("127.0.0.1", 0))
        self.socket.settimeout(0.2)
        self.port = self.socket.getsockname()[1]
        self.records = bytearray()
        self.count = 0
        self.running = True
        self.start()

    def run(self) -> None:
        while self.running:
            try:
                data = self.socket.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                return
            self.records += struct.pack(">H", len(data)) + data
            self.count += 1

    def finish(self) -> bytes:
        time.sleep(0.5)
        self.running = False
        self.join(5)
        self.socket.close()
        return bytes(self.records)


def save(folder: Path, name: str, data: bytes) -> None:
    if len(data) < 2000 or len(data) > 200000:
        raise SystemExit(f"CAPTURE=FAIL {name}: {len(data)} bytes")
    (folder / name).write_bytes(data)
    print(f"{name}: {len(data)} bytes")


def from_encoder(options, folder: Path) -> None:
    audio = tone()
    with tempfile.TemporaryDirectory() as work:
        reference = Path(work) / "reference.dabp"
        encode(options.encoder, audio, ["-o", str(reference)], False)
        save(folder, "encoder_reference.dabp", reference.read_bytes())
    extra = ["--identifier=capture", "-T", "2000"]
    save(folder, "encoder_zmq.bin", over_tcp(options.encoder, audio, "-o", [], True))
    save(folder, "encoder_edi_tcp.bin", over_tcp(options.encoder, audio, "-e", extra, False))
    receiver = Datagrams()
    encode(options.encoder, audio, ["-e", f"udp://127.0.0.1:{receiver.port}", "--fec=2", *extra], True)
    save(folder, "encoder_edi_udp.bin", receiver.finish())


def from_mux(options, folder: Path) -> None:
    frames = 63
    receiver = Datagrams()
    with tempfile.TemporaryDirectory() as work:
        (Path(work) / "audio.raw").write_bytes(mux_audio(64 * 3 * frames))
        (Path(work) / "odr.mux").write_text(
            f"general {{\n dabmode 1\n nbframes {frames}\n syslog false\n tist false\n managementport 0\n}}\n"
            'remotecontrol {\n telnetport 0\n zmqendpoint ""\n}\n'
            'ensemble {\n id 0x4fff\n ecc 0xe1\n local-time-offset 0\n international-table 1\n label "Capture"\n}\n'
            'services {\n s {\n id 0x4001\n label "Radio One"\n }\n}\n'
            'subchannels {\n u {\n type dabplus\n inputproto file\n inputuri "audio.raw"\n nonblock false\n'
            ' bitrate 64\n id 1\n protection 3\n }\n}\n'
            'components {\n c {\n service s\n subchannel u\n }\n}\n'
            'outputs {\n throttle "simul://"\n edi {\n enable_pft true\n fec 2\n chunk_len 207\n'
            f' destinations {{\n d {{\n protocol udp\n destination 127.0.0.1\n port {receiver.port}\n'
            ' sourceport 13010\n }\n }\n }\n}\n', encoding="utf-8")
        subprocess.run([options.odr_dabmux, "odr.mux"], cwd=work, check=True, timeout=60)
    save(folder, "mux_edi_udp.bin", receiver.finish())


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    parser.add_argument("--encoder")
    parser.add_argument("--odr-dabmux")
    options = parser.parse_args()
    folder = Path(options.out).resolve()
    folder.mkdir(parents=True, exist_ok=True)
    if options.encoder:
        from_encoder(options, folder)
    if options.odr_dabmux:
        from_mux(options, folder)
    print("CAPTURE=PASS")


if __name__ == "__main__":
    main()
