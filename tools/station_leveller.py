# =============================================================================
# SYNWAVE - tools/station_leveller.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The loudness leveller of the stations: "synwave" is our own, a library that runs inside this service (see
include/synwave/leveller.hpp); "loudnorm" is the filter of ffmpeg, in the ffmpeg that decodes the station."""
from __future__ import annotations

import ctypes
from pathlib import Path

LEVELLERS = ("synwave", "loudnorm")
TARGET_LUFS = -23.0
CEILING_DBTP = -2.0
NAMES = ("libsynwave-leveller.so", "synwave-leveller.dll")


class Library:
    """The loaded library; `open` gives None when it is not on this computer."""

    def __init__(self, handle: ctypes.CDLL):
        size, pointer = ctypes.c_size_t, ctypes.c_void_p
        for name, result, arguments in (
                ("delay", size, []), ("new", pointer, []), ("free", None, [pointer]),
                ("process", size, [pointer, ctypes.c_char_p, size, pointer, size]),
                ("flush", size, [pointer, pointer, size])):
            function = getattr(handle, "synwave_leveller_" + name)
            function.restype, function.argtypes = result, arguments
        self.handle = handle
        self.delay = handle.synwave_leveller_delay()

    @staticmethod
    def open(path: str = ""):
        """`path`: the file of the library; empty: beside this file."""
        folder = Path(__file__).resolve().parent
        for candidate in [Path(path)] if path else [folder / name for name in NAMES]:
            if candidate.is_file():
                try:
                    return Library(ctypes.CDLL(str(candidate.resolve())))
                except (OSError, AttributeError):
                    pass
        return None


class Leveller:
    """The leveller of one programme. It takes and gives 16 bit stereo at 48 kHz in any piece sizes; what comes out is
    what went in, `Library.delay` frames later."""

    def __init__(self, library: Library):
        self.library = library.handle
        self.delay = library.delay
        self.state = self.library.synwave_leveller_new()
        if not self.state:
            raise MemoryError("synwave leveller")
        self.rest = b""

    def process(self, piece: bytes) -> bytes:
        data = self.rest + piece if self.rest else piece
        frames = len(data) // 4
        self.rest = data[frames * 4:]
        if not frames:
            return b""
        out = ctypes.create_string_buffer(frames * 4)
        # The call releases the lock of the interpreter: the stations are levelled on several cores at once.
        written = self.library.synwave_leveller_process(self.state, data, frames, out, frames)
        return ctypes.string_at(out, written * 4)

    def flush(self) -> bytes:
        out = ctypes.create_string_buffer(self.delay * 4)
        written = self.library.synwave_leveller_flush(self.state, out, self.delay)
        self.rest = b""
        return ctypes.string_at(out, written * 4)

    def close(self) -> None:
        state, self.state = self.state, None
        if state:
            self.library.synwave_leveller_free(state)

    def __del__(self):
        self.close()


def leveller_of(wanted: str, available: bool, fallback: bool) -> tuple:
    """(leveller in use or "", why it is not the one asked for: "" or "not_installed")."""
    if wanted == "synwave" and not available:
        return ("loudnorm" if fallback else ""), "not_installed"
    return wanted, ""
