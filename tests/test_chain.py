#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/test_chain.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The chain service against a stand-in for both programs: settings, refusals, restarts, stalls and statistics."""
from __future__ import annotations

import datetime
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
    if "multiplex_file" in keys and "BROKEN" in pathlib.Path(keys["multiplex_file"]).read_text():
        sys.exit("line 1: bad value")
    sys.exit("bad value" if (folder / "refuse").exists() else 0)
if "multiplex_file" in keys and "CRASH" in pathlib.Path(keys["multiplex_file"]).read_text():
    sys.exit(4)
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


class Bench(unittest.TestCase):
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

    def config(self, *lines, stall_ms=1000):
        program = self.folder / "stand_in.py"
        text = ["multiplex_file = multiplex.conf", f"encoder_program = {program}", f"mux_program = {program}",
                "data_dir = out", "restart_delay_ms = 100", f"stall_timeout_ms = {stall_ms}", *lines]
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



class ChainTest(Bench):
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
        self.assertIn("input.1 = zmq:127.0.0.1:9300",
                      self.config("source.1 = zmq:127.0.0.1:9300", "mux.zmq_enabled = on").mux_text(self.folder))
        with self.assertRaisesRegex(chain.ConfigError, "ZeroMQ is off"):
            self.config("source.1 = zmq:127.0.0.1:9300")
        self.assertIn("input.1 = udp:127.0.0.1:9300",
                      self.config("source.1 = udp:127.0.0.1:9300").mux_text(self.folder))
        with self.assertRaisesRegex(chain.ConfigError, "a source is"):
            self.config("source.1 = tcp:")
        (self.folder / "multiplex.conf").write_text(MULTIPLEX.replace("bitrate_kbps = 48", "bitrate_kbps = 48\n"
                                                    "[subchannel 2]\nbitrate_kbps = 32"))
        with self.assertRaisesRegex(chain.ConfigError, "this port is the one"):
            self.config("source.1 = silence", "source.2 = tcp:127.0.0.1:9002")

    def test_the_channel_mode_of_a_sub_channel_reaches_its_encoder(self):
        config = self.config("source.1 = silence", "channel_mode.1 = parametric_stereo")
        self.assertIn("channel_mode = parametric_stereo\n", config.encoder_text(1, self.folder))
        self.running = chain.Chain(config)
        self.assertEqual(self.running.statistics()["sources"][0]["channel_mode"], "parametric_stereo")
        self.assertNotIn("channel_mode", self.config("source.1 = silence").encoder_text(1, self.folder))
        for lines, words in ((("source.1 = silence", "channel_mode.1 = surround"), "is one of"),
                             (("source.1 = tcp:127.0.0.1:9300", "channel_mode.1 = mono"), "synwave-encoderd codes"),
                             (("channel_mode.9 = mono",), "not in the multiplex")):
            with self.assertRaisesRegex(chain.ConfigError, words):
                self.config(*lines)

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


class ApplyTest(Bench):
    """apply_file: check first, try, keep or bring back the one before; the file of the operator is never written."""

    def start(self):
        config = self.config("source.1 = silence", "apply_file = request.json", "apply_trial_ms = 15000", stall_ms=20000)
        self.applier = chain.Applier(config)
        self.running = chain.Chain(self.applier.startup())
        self.running.apply = self.applier
        self.wait_for(lambda: all(child.status for child in self.running.children), "no status")

    def ask(self, request_id, text=None, action="apply", age=0, network=None):
        created = datetime.datetime.now(datetime.timezone.utc) - datetime.timedelta(seconds=age)
        request = {"service": "synwave-apply", "request_id": request_id, "action": action, "created": created.isoformat()}
        if text is not None:
            request["multiplex"] = text
        if network is not None:
            request["network"] = network
        (self.folder / "request.json").write_text(json.dumps(request))
        self.running = self.applier.step(self.running)

    def settle(self):
        end = time.monotonic() + 20
        while time.monotonic() < end:
            self.running.supervise()
            self.running = self.applier.step(self.running)
            if self.applier.state != "applying":
                return self.applier.report()
            time.sleep(0.02)
        self.fail("the trial did not end")

    def label(self):
        return self.running.statistics()["ensemble"]["label"]

    def test_apply_and_revert(self):
        self.start()
        first = self.running
        self.ask("one", MULTIPLEX.replace("Test Mux", "Second"))
        self.assertEqual(self.applier.state, "applying")
        self.assertIsNot(self.running, first)
        report = self.settle()
        self.assertEqual((report["state"], report["can_revert"], self.label()), ("applied", True, "Second"))
        self.assertEqual(report["revision"], chain.digest(MULTIPLEX.replace("Test Mux", "Second")))
        self.assertEqual((self.folder / "multiplex.conf").read_text(), MULTIPLEX)
        # A restart of the service keeps what was applied.
        again = chain.Applier(self.applier.base)
        self.assertEqual(again.startup().ensemble["label"], "Second")
        self.ask("two", action="revert")
        report = self.settle()
        self.assertEqual((report["state"], self.label()), ("applied", "Test Mux"))

    def test_an_invalid_one_changes_nothing(self):
        self.start()
        first = self.running
        for ident, text, words in (("a", MULTIPLEX + "# BROKEN", "bad value"), ("b", "", "too large"),
                                   ("c", MULTIPLEX.replace("[subchannel 1]", "[subchannel 7]").replace("component = 1", "component = 7"),
                                    "not in the multiplex")):
            self.ask(ident, text)
            report = self.applier.report()
            self.assertEqual((report["request_id"], report["state"], report["can_revert"]), (ident, "rejected", False))
            self.assertIn(words, report["detail"])
            self.assertNotIn(str(self.folder), report["detail"])
        self.ask("d", action="revert")
        self.assertEqual(self.applier.report()["detail"], "there is no earlier configuration")
        self.assertIs(self.running, first)
        self.assertTrue(all(child.process is not None and child.restarts == 0 for child in first.children))

    def test_one_that_does_not_run_goes_back(self):
        self.start()
        self.ask("one", MULTIPLEX.replace("Test Mux", "CRASH"))
        report = self.settle()
        self.assertEqual((report["state"], report["can_revert"], self.label()), ("rolled_back", False, "Test Mux"))
        self.wait_for(lambda: all(child.status for child in self.running.children), "the earlier one did not come back")

    def test_network_settings_are_applied_and_reverted(self):
        self.start()
        network = {"zmq_enabled": True, "watch_multiplex": True, "inputs": [{"subchannel": 5, "address": "127.0.0.1", "port": 9205}],
                   "destinations": [{"id": 1, "kind": "udp", "address": "192.0.2.1", "port": 12000, "enabled": True}]}
        self.ask("one", network=network)
        report = self.settle()
        self.assertEqual((report["state"], report["can_revert"], report["takes_network"]), ("applied", True, True))
        muxd = (self.folder / "out" / "run" / "muxd.conf").read_text()
        for line in ("zmq_enabled = on", "watch_multiplex = on", "input.5 = zmq:127.0.0.1:9205",
                     "destination.1 = udp:192.0.2.1:12000", "destination.1.enabled = on"):
            self.assertIn(line, muxd)
        self.assertEqual(self.running.statistics()["network"]["inputs"], network["inputs"])
        # A multiplex alone keeps the network settings.
        self.ask("two", MULTIPLEX.replace("Test Mux", "Second"))
        self.settle()
        self.assertTrue(self.running.config.network["zmq_enabled"])
        again = chain.Applier(chain.Config(self.folder / "chain.conf"))
        self.assertTrue(again.startup().network["zmq_enabled"])
        self.ask("three", network={})
        self.settle()
        self.assertEqual(self.running.config.network["destinations"], [])
        self.ask("four", action="revert")
        self.assertEqual((self.settle()["state"], self.running.config.network["zmq_enabled"]), ("applied", True))

    def test_refused_network_settings_change_nothing(self):
        self.start()
        first = self.running
        for ident, network, words in (("a", {"zmq_enabled": "yes"}, "true or false"),
                                      ("b", {"inputs": [{"subchannel": 5, "address": "127.0.0.1", "port": 9205}]}, "ZeroMQ is off"),
                                      ("c", {"zmq_enabled": True, "inputs": [{"subchannel": 9, "address": "127.0.0.1", "port": 9205}]},
                                       "not in the multiplex")):
            self.ask(ident, network=network)
            report = self.applier.report()
            self.assertEqual(report["state"], "rejected", ident)
            self.assertIn(words, report["detail"])
        self.assertIs(self.running, first)

    def test_old_and_unknown_requests_are_ignored(self):
        self.start()
        first = self.running
        self.ask("old", MULTIPLEX, age=300)
        self.ask("x" * 65, MULTIPLEX)
        (self.folder / "request.json").write_text("{")
        self.running = self.applier.step(self.running)
        self.assertEqual((self.applier.report()["state"], self.applier.request_id), ("idle", None))
        self.assertIs(self.running, first)

    def test_a_change_by_hand_wins_over_what_was_applied(self):
        self.start()
        self.ask("one", MULTIPLEX.replace("Test Mux", "Second"))
        self.settle()
        (self.folder / "multiplex.conf").write_text(MULTIPLEX.replace("Test Mux", "By Hand"))
        config = chain.Config(self.folder / "chain.conf")
        again = chain.Applier(config)
        self.assertEqual(again.startup().ensemble["label"], "By Hand")
        self.assertFalse(again.report()["can_revert"])


if __name__ == "__main__":
    unittest.main()
