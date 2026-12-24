#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/external_encoder_stand_in.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Takes the place of an external DAB+ encoder in the tests. It codes no audio: it repeats a file of DAB+ super frames.

    external_encoder_stand_in.py --stdout FILE                       the super frames, on the standard output
    external_encoder_stand_in.py --edi FILE --bitrate 64 --port P    EDI (DSTI) over TCP to 127.0.0.1:P, one logical
                                                                     frame every 24 ms

The packets are written from ETSI TS 102 821 (AF layer) and TS 102 693 (clauses 5.1.1, 5.1.2 and 5.1.4).
"""
from __future__ import annotations

import argparse
import binascii
import os
import socket
import struct
import time
from pathlib import Path


def tag(name: bytes, value: bytes) -> bytes:
    return name + struct.pack(">I", 8 * len(value)) + value


def dsti_packet(count: int, data: bytes) -> bytes:
    frame = count % 5000
    payload = tag(b"*ptr", b"DSTI" + bytes(4))
    payload += tag(b"dsti", struct.pack(">H", ((frame // 250) << 8) | (frame % 250)))
    payload += tag(b"ss" + struct.pack(">H", 1), bytes([0, 0, 1]) + data)  # one stream, STID 1
    packet = b"AF" + struct.pack(">IHBB", len(payload), count & 0xFFFF, 0x90, ord("T")) + payload
    return packet + struct.pack(">H", binascii.crc_hqx(packet, 0xFFFF) ^ 0xFFFF)


def to_stdout(data: bytes) -> None:
    if os.name == "nt":
        import msvcrt
        msvcrt.setmode(1, os.O_BINARY)
    # os.write, so that nothing stays in a buffer to be flushed into a closed pipe on the way out.
    left = memoryview(data)
    try:
        while True:
            left = left[os.write(1, left):] or memoryview(data)
    except (OSError, KeyboardInterrupt):  # the reader went away
        pass


def over_edi(data: bytes, bitrate: int, port: int) -> None:
    size = bitrate * 3  # one logical frame of 24 ms
    frames = [data[at:at + size] for at in range(0, len(data) - size + 1, size)]
    count = 0
    while True:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=5) as link:
                due = time.monotonic()
                while True:
                    link.sendall(dsti_packet(count, frames[count % len(frames)]))
                    count += 1
                    due += 0.024
                    time.sleep(max(0.0, due - time.monotonic()))
        except OSError:
            time.sleep(0.2)


def main() -> None:
    parser = argparse.ArgumentParser()
    way = parser.add_mutually_exclusive_group(required=True)
    way.add_argument("--stdout", type=Path)
    way.add_argument("--edi", type=Path)
    parser.add_argument("--bitrate", type=int, default=64)
    parser.add_argument("--port", type=int)
    options = parser.parse_args()
    if options.stdout:
        to_stdout(options.stdout.read_bytes())
    else:
        over_edi(options.edi.read_bytes(), options.bitrate, options.port)


if __name__ == "__main__":
    main()
