#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/test_chain.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The chain service against a stand-in for both programs: settings, refusals, restarts, stalls and statistics."""
from __future__ import annotations

import json
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import synwave_chain as chain  # noqa: E402

# Reads its settings file, counts frames into the status file. "refuse", "hang" and "end" change what it does.
STAND_IN = """
import pathlib, sys, time
settings = pathlib.Path(sys.argv[2]).read_text()
keys = dict(line.split(" = ", 1) for line in settings.splitlines() if " = " in line)
folder = pathlib.Path(__file__).parent
if "--check" in sys.argv:
    sys.exit("bad value" if (folder / "refuse").exists() else 0)
status = pathlib.Path(keys["status_file"])
for frame in range(1, 100000):
    if (folder / "end").exists() and "subchannel_id" in keys:
        sys.exit(3)
    if not ((folder / "hang").exists() and "subchannel_id" in keys):
        status.write_text('{"frames":%d,"alarms":0}' % frame)
    time.sleep(0.02)
"""

MULTIPLEX = """[ensemble]
id = 4FFF
label = Test Mux
[subchannel 1]
bitrate_kbps = 64
[subchannel 5]
bitrate_kbps = 48
[service 4001]
component = 1 dab+
[service 4002]
component = 5 dab
"""


class ChainTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.folder = Path(self.temporary.name).resolve()
        (self.folder / "stand_in.py").write_text(STAND_IN)
        (self.folder / "multiplex.conf").write_text(MULTIPLEX)
        self.running = None

    def tearDown(self):
        if self.running:
            self.running.stop()
        self.temporary.cleanup()

    def config(self, *lines):
        program = self.folder / "stand_in.py"
        text = ["multiplex_file = multiplex.conf", f"encoder_program = {program}", f"mux_program = {program}",
                "data_dir = out", "restart_delay_ms = 100", "stall_timeout_ms = 1000", *lines]
        (self.folder / "chain.conf").write_text("\n".join(text) + "\n")
        return chain.Config(self.folder / "chain.conf")

    def wait_for(self, condition, what, seconds=20):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.running.supervise()
            if condition():
                return
            time.sleep(0.02)
        self.fail(what)

    def test_generated_settings(self):
        config = self.config("source.1 = silence", "source.5 = file:audio.mp2", "mux.eti_file = out.eti",
                             "mux.udp_enabled = false")
        mux = config.mux_text(self.folder)
        self.assertIn("input.1 = tcp:127.0.0.1:9002", mux)
        self.assertIn(f"input.5 = file:{self.folder / 'audio.mp2'}", mux)
        self.assertIn(f"eti_file = {self.folder / 'out' / 'out.eti'}", mux)
        self.assertIn("udp_enabled = false", mux)
        encoder = config.encoder_text(1, self.folder)
        self.assertIn("edi_connect = 127.0.0.1:9002", encoder)
        self.assertIn("bitrate_kbps = 64", encoder)
        self.assertEqual(config.encoder_ids(), [1])

    def test_refused_settings(self):
        for line, words in (("source.1 = tone", "no audio codec"), ("source.1 = radio", "a source is"),
                            ("source.5 = silence", "DAB+ only"), ("source.9 = none", "not in the multiplex"),
                            ("pad_file.1 = pad.conf", "go with source"), ("mux.input.1 = silence", "set by this service"),
                            ("mux.pace = fast", "set by this service"), ("stall_timeout_ms = 1", "must be from"),
                            ("colour = blue", "unknown key")):
            with self.subTest(line=line), self.assertRaisesRegex(chain.ConfigError, words.replace("+", "[+]")):
                (self.folder / "chain.conf").write_text(f"multiplex_file = multiplex.conf\n{line}\n")
                chain.Config(self.folder / "chain.conf")

    def test_an_encoder_that_sends_edi(self):
        config = self.config("source.1 = tcp:127.0.0.1:9300")
        self.assertIn("input.1 = tcp:127.0.0.1:9300", config.mux_text(self.folder))
        self.assertEqual(config.encoder_ids(), [])  # this service starts no encoder for it
        self.running = chain.Chain(config)
        self.assertEqual(self.running.statistics()["sources"],
                         [{"subchannel": 1, "source": "external", "bitrate_kbps": 64}])
        self.assertIn("input.1 = udp:127.0.0.1:9300",
                      self.config("source.1 = udp:127.0.0.1:9300").mux_text(self.folder))
        with self.assertRaisesRegex(chain.ConfigError, "a source is"):
            self.config("source.1 = tcp:")
        (self.folder / "multiplex.conf").write_text(MULTIPLEX.replace("bitrate_kbps = 48", "bitrate_kbps = 48\n"
                                                    "[subchannel 2]\nbitrate_kbps = 32"))
        with self.assertRaisesRegex(chain.ConfigError, "this port is the one"):
            self.config("source.1 = silence", "source.2 = tcp:127.0.0.1:9002")

    def test_check_passes_on_the_refusal_of_a_program(self):
        config = self.config("source.1 = silence")
        self.assertEqual(chain.check(config), "")
        (self.folder / "refuse").write_text("")
        self.assertEqual(chain.check(config), "mux: bad value")

    def test_statistics_restart_and_stall(self):
        config = self.config("source.1 = silence")
        self.running = chain.Chain(config)
        mux, encoder = self.running.children
        self.wait_for(lambda: mux.status and encoder.status, "no status")
        self.assertTrue(self.running.publish())
        report = json.loads((self.folder / "out" / "statistics.json").read_text())
        self.assertEqual((report["origin"], report["state"]), ("SIMULATED", "running"))
        self.assertEqual([item["name"] for item in report["processes"]], ["mux", "encoder-1"])
        self.assertEqual(report["encoders"][0]["subchannel"], 1)
        self.assertEqual(report["ensemble"], {"eid": "4FFF", "label": "Test Mux", "short_label": None})
        self.assertEqual(report["sources"], [{"subchannel": 1, "source": "silence", "bitrate_kbps": 64}])

        (self.folder / "end").write_text("")
        self.wait_for(lambda: encoder.restarts >= 2, "the ended encoder was not started again")
        self.assertEqual(encoder.last_exit, 3)
        self.assertEqual(mux.restarts, 0)
        self.assertGreater(encoder.delay, encoder.first_delay)
        (self.folder / "end").unlink()

        (self.folder / "hang").write_text("")
        self.wait_for(lambda: encoder.stalls >= 1, "the silent encoder was not stopped")
        self.assertNotEqual(self.running.statistics()["state"], "running")
        (self.folder / "hang").unlink()
        self.wait_for(lambda: encoder.status is not None, "no status after the stall")

        self.running.stop()
        self.assertIsNone(mux.process)
        self.assertTrue(self.running.publish("stopped"))
        self.assertEqual(json.loads((self.folder / "out" / "statistics.json").read_text())["state"], "stopped")


if __name__ == "__main__":
    unittest.main()
