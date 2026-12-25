#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/test_station_leveller.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The leveller library through tools/station_leveller.py, and the decoder of a station with it.

    python3 test_station_leveller.py LIBRARY
"""
from __future__ import annotations

import array
import math
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import station_audio as audio  # noqa: E402
import station_leveller as levelling  # noqa: E402

LIBRARY = sys.argv.pop(1) if len(sys.argv) > 1 else ""


def tone(seconds: float, dbfs: float) -> bytes:
    peak = 32767 * 10 ** (dbfs / 20)
    samples = array.array("h")
    for n in range(int(seconds * audio.RATE)):
        value = int(peak * math.sin(2 * math.pi * 1000 * n / audio.RATE))
        samples.extend((value, value))
    return samples.tobytes()


class Wrapper(unittest.TestCase):
    def setUp(self):
        self.library = levelling.Library.open(LIBRARY)
        self.assertIsNotNone(self.library, f"the library cannot be loaded: {LIBRARY}")

    def test_what_goes_in_comes_out_whatever_the_pieces(self):
        source = tone(3.0, -35.0)
        leveller = levelling.Leveller(self.library)
        out = b"".join(leveller.process(source[at:at + 4093]) for at in range(0, len(source), 4093))  # not whole frames
        self.assertEqual(len(source) - len(out), self.library.delay * 4)
        out += leveller.flush()
        leveller.close()
        leveller.close()
        self.assertEqual(len(out), len(source))
        second = array.array("h", out[2 * audio.SECOND:])
        self.assertAlmostEqual(20 * math.log10(max(second) / 32768), -23.0, delta=0.6)

    def test_a_library_that_is_not_there(self):
        self.assertIsNone(levelling.Library.open(LIBRARY + ".missing"))
        self.assertIsNone(levelling.Library.open(__file__))

    def test_which_leveller_is_used(self):
        self.assertEqual(levelling.leveller_of("synwave", True, True), ("synwave", ""))
        self.assertEqual(levelling.leveller_of("loudnorm", False, False), ("loudnorm", ""))
        self.assertEqual(levelling.leveller_of("synwave", False, True), ("loudnorm", "not_installed"))
        self.assertEqual(levelling.leveller_of("synwave", False, False), ("", "not_installed"))

    def test_the_decoder_asks_ffmpeg_for_no_filter_with_our_leveller(self):
        own = audio.Decoder("x", True, False, leveller=levelling.Leveller(self.library))
        self.assertNotIn("-af", own._command("x", False))
        self.assertIn("loudnorm=I=-23:TP=-2:LRA=11", audio.Decoder("x", True, True)._command("x", False))

    @unittest.skipIf(sys.platform == "win32", "the stand-in for ffmpeg is a script")
    def test_the_decoder_levels_what_ffmpeg_writes_and_keeps_the_end(self):
        with tempfile.TemporaryDirectory() as folder:
            pcm = Path(folder) / "audio.pcm"
            pcm.write_bytes(tone(2.0, -35.0))
            program = Path(folder) / "ffmpeg"
            program.write_text(f"#!/bin/sh\nexec cat '{pcm}'\n", encoding="utf-8")
            program.chmod(0o755)
            decoder = audio.Decoder(str(pcm), True, False, ffmpeg=str(program),
                                    leveller=levelling.Leveller(self.library)).start()
            end = time.monotonic() + 30
            while not decoder.ended and time.monotonic() < end:
                time.sleep(0.02)
            self.assertEqual(decoder.buffered(), 2 * audio.SECOND)
            self.assertTrue(decoder.heard())
            piece = array.array("h", decoder.take(audio.SECOND)[audio.SECOND // 2:])
            self.assertAlmostEqual(20 * math.log10(max(piece) / 32768), -23.0, delta=0.6)


if __name__ == "__main__":
    unittest.main()
