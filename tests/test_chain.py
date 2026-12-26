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
import os
import sys
import tempfile
import time
import unittest
import wave
from unittest import mock
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import chain_cpu  # noqa: E402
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
        (self.folder / "chain.conf").write_text("\n".join(text) + "\n", encoding="utf-8")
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
        for line, words in (("source.1 = tone", "a tone cannot be"), ("source.1 = radio", "a source is"),
                            ("source.5 = silence", "carries DAB audio"), ("source.9 = none", "not in the multiplex"),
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
        config = self.config("source.1 = silence", "channel_mode.1 = mono")
        self.assertIn("channel_mode = mono\n", config.encoder_text(1, self.folder))
        self.running = chain.Chain(config)
        self.assertEqual(self.running.statistics()["sources"][0]["channel_mode"], "mono")
        self.assertNotIn("channel_mode", self.config("source.1 = silence").encoder_text(1, self.folder))
        for lines, words in ((("source.1 = silence", "channel_mode.1 = surround"), "is one of"),
                             (("source.1 = tcp:127.0.0.1:9300", "channel_mode.1 = mono"), "synwave-encoderd codes"),
                             (("channel_mode.9 = mono",), "not in the multiplex")):
            with self.assertRaisesRegex(chain.ConfigError, words):
                self.config(*lines)

    def test_a_packet_mode_sub_channel(self):
        (self.folder / "multiplex.conf").write_text(MULTIPLEX + "[subchannel 7]\nbitrate_kbps = 16\n[service E1C00099]\n"
                                                    "component = 7 packet\n", encoding="utf-8")
        config = self.config("source.7 = packets", "packet.7.5 = dir:groups", "packet.7.6 = udp:127.0.0.1:9310")
        text = config.mux_text(self.folder)
        self.assertIn(f"input.7 = packets\npacket.7.5 = dir:{self.folder / 'groups'}\npacket.7.6 = udp:127.0.0.1:9310\n", text)
        self.assertEqual(config.encoder_ids(), [])
        self.running = chain.Chain(config)
        self.assertEqual(self.running.statistics()["sources"],
                         [{"subchannel": 7, "source": "external", "bitrate_kbps": 16}])
        for lines, words in ((("source.7 = packets",), "at least one packet"),
                             (("packet.7.5 = dir:groups",), "goes with source.7 = packets"),
                             (("source.7 = silence", "packet.7.5 = dir:groups"), "carries packet data"),
                             (("source.1 = packets", "packet.1.5 = dir:groups"), "needs a sub-channel with a packet"),
                             (("source.7 = packets", "packet.7.0 = dir:groups"), "address is 1 to 1021"),
                             (("source.7 = packets", "packet.7.5 = file:x"), "is dir:FOLDER or udp"),
                             (("source.9 = packets", "packet.9.5 = dir:groups"), "not in the multiplex")):
            with self.subTest(lines=lines), self.assertRaisesRegex(chain.ConfigError, words):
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


class CpuTest(Bench):
    CASES = json.loads((ROOT / "tests" / "data" / "affinity_cases.json").read_text(encoding="utf-8"))

    def test_the_shared_cases(self):
        for case in self.CASES["affinity"]:
            capacities = {int(cpu): value for cpu, value in case["capacities"].items()}
            self.assertEqual(chain_cpu.affinity_cpus(case["setting"], capacities), case["cpus"], case["name"])
        for setting in self.CASES["refused_settings"]:
            with self.assertRaises(ValueError, msg=repr(setting)):
                chain_cpu.affinity_cpus(setting, {})

    def test_the_topology_is_read_from_sysfs(self):
        for cpu, capacity in enumerate((414, 414, 1024, 1024)):
            (self.folder / f"cpu{cpu}").mkdir()
            (self.folder / f"cpu{cpu}" / "cpu_capacity").write_text(f"{capacity}\n")
        (self.folder / "cpufreq").mkdir()
        self.assertEqual(chain_cpu.topology(self.folder), {0: 414, 1: 414, 2: 1024, 3: 1024})
        (self.folder / "cpu3" / "cpu_capacity").unlink()
        self.assertEqual(chain_cpu.topology(self.folder), {})

    def test_the_keys_of_the_settings(self):
        config = self.config("source.1 = silence", "cpu_affinity = off", "cpu_affinity.1 = 0")
        self.assertEqual(config.cpus("mux"), [])
        if hasattr(os, "sched_getaffinity"):
            self.assertEqual(config.cpus("encoder-1"), [0] if 0 in os.sched_getaffinity(0) else [])
        with self.assertRaises(chain.ConfigError):
            self.config("cpu_affinity = fast")
        with self.assertRaises(chain.ConfigError):
            self.config("cpu_affinity.99 = auto")


def wav(path: Path, rate: int = 48000, channels: int = 2) -> None:
    with wave.open(str(path), "wb") as sound:
        sound.setnchannels(channels)
        sound.setsampwidth(2)
        sound.setframerate(rate)
        sound.writeframes(bytes(2 * channels * 480))


class AudioSourceTest(Bench):
    """The aac: and mp2: sources. The programs they need are taken as installed."""

    def setUp(self):
        super().setUp()
        patcher = mock.patch.object(chain.chain_audio, "which", lambda program: f"/usr/bin/{program}")
        patcher.start()
        self.addCleanup(patcher.stop)
        wav(self.folder / "native.wav")
        wav(self.folder / "other.wav", rate=44100)
        (self.folder / "m\u00fasica.mp3").write_bytes(b"ID3")

    def encoder(self, *lines) -> str:
        return self.config(*lines).encoder_text(1, self.folder / "run")

    def test_a_wav_file_the_encoder_reads(self):
        text = self.encoder("source.1 = aac:file:native.wav", "channel_mode.1 = parametric_stereo", "sbr.1 = on",
                            "silence_after_s.1 = 0", "pad_file.1 = pad.conf")
        for line in ("source = aac\n", f"dab_input = file:{self.folder / 'native.wav'}\n", "sbr = on\n",
                     "channel_mode = parametric_stereo\n", "silence_after_s = 0\n", "pad_file = "):
            self.assertIn(line, text)
        self.assertNotIn("command:", text)

    def test_any_other_file_goes_through_ffmpeg_by_a_plain_name(self):
        text = self.encoder("source.1 = aac:file:other.wav")
        self.assertIn("dab_input = command:exec ffmpeg ", text)
        self.assertIn("-stream_loop -1 -i file:audio_1.wav ", text)
        text = self.encoder("source.1 = aac:file:m\u00fasica.mp3")
        command = next(line for line in text.splitlines() if line.startswith("dab_input = "))
        if os.name == "posix":
            self.assertTrue(command.isascii(), command)
            self.assertEqual((self.folder / "run" / "audio_1.mp3").resolve(), (self.folder / "m\u00fasica.mp3").resolve())

    def test_streams_sound_card_and_rtp(self):
        text = self.encoder("source.1 = aac:http://radio.example:8000/live?a=1&b=2")
        self.assertIn("dab_input = http://radio.example:8000/live?a=1&b=2\n", text)
        self.assertIn("dab_input_decoder = exec ffmpeg ", text)
        text = self.encoder("source.1 = aac:https://radio.example/live?a=1&b=2")
        self.assertIn("-i 'https://radio.example/live?a=1&b=2' ", text)
        self.assertIn("-reconnect 1", text)
        self.assertIn("dab_input_drift = on\n", text)
        text = self.encoder("source.1 = aac:http://radio.example/live.m3u8")
        self.assertIn("dab_input = command:", text)
        self.assertNotIn("dab_input_drift", text)
        self.assertIn("dab_input = alsa:plughw:1,0\n", self.encoder("source.1 = aac:alsa:plughw:1,0"))
        self.assertIn("dab_input = rtp:239.1.1.1:5004\n", self.encoder("source.1 = aac:rtp:239.1.1.1:5004"))

    def test_the_model_and_the_conversion_of_a_file(self):
        text = self.encoder("source.1 = aac:file:other.wav", "resample.1 = on", "psy_model.1 = tuned")
        for line in (f"dab_input = file:{self.folder / 'other.wav'}\n", "dab_input_resample = on\n", "psy_model = tuned\n"):
            self.assertIn(line, text)
        self.assertNotIn("command:", text)
        (self.folder / "tape.raw").write_bytes(bytes(400))
        config = self.config("source.1 = aac:file:tape.raw", "resample.1 = on", "input_rate.1 = 44100")
        text = config.encoder_text(1, self.folder / "run")
        for line in ("dab_input_rate = 44100\n", "dab_input_resample = on\n", "dab_input_format = s16\n"):
            self.assertIn(line, text)
        self.assertEqual((config.audio_settings()[0]["resample"], config.audio_settings()[0]["input_rate"]), (True, 44100))
        for lines, words in ((("source.1 = silence", "psy_model.1 = tuned"), "goes with source"),
                             (("source.1 = aac:http://a.example/b", "resample.1 = on"), "aac:file:"),
                             (("source.1 = aac:file:other.wav", "resample.1 = on", "input_rate.1 = 44100"), "raw file"),
                             (("source.1 = aac:file:tape.raw", "input_rate.1 = 44100"), "raw file"),
                             (("source.1 = aac:file:tape.raw", "psy_model.1 = best"), "is one of")):
            with self.subTest(lines=lines), self.assertRaisesRegex(chain.ConfigError, words):
                self.config(*lines)

    def test_the_fields_a_request_may_carry(self):
        good = {"subchannel": 1, "codec": "aac", "input": "file:tape.raw", "psy_model": "classic", "resample": True,
                "input_rate": 32000}
        self.assertEqual(chain.chain_audio.parse_chosen([good]), [good])
        for change in ({"psy_model": "best"}, {"resample": "on"}, {"input_rate": 100}, {"resample": False},
                       {"input": "file:one.wav"}, {"input": "https://radio.example/a"}):
            with self.subTest(change=change), self.assertRaises(chain.chain_audio.AudioError):
                chain.chain_audio.parse_chosen([{**good, **change}])
        self.assertEqual(tuple(chain.chain_audio.OPTIONAL_FIELDS),
                         ("psy_model", "resample", "input_rate", "test_input", "input_backup", "stereo_alarm_after_s",
                          "packets"))

    def test_the_meters_are_written_apart_and_more_often(self):
        config = self.config("source.1 = aac:file:native.wav")
        text = config.encoder_text(1, self.folder / "run")
        self.assertIn(f"levels_file = {self.folder / 'out' / 'statistics_levels_1.json'}\n", text)
        self.assertIn("levels_interval_ms = 100\n", text)
        self.running = chain.Chain(config)
        self.assertEqual(self.running.publish_ms(), 100)
        self.assertEqual(self.running.statistics()["levels_interval_ms"], 100)
        (self.folder / "out").mkdir(exist_ok=True)
        config.levels_file(1).write_text('{"dab":{"silent":false,"peak_dbfs":[-6.0,-6.0]}}', encoding="utf-8")
        self.assertEqual(self.running.fresh_level(1)["peak_dbfs"], [-6.0, -6.0])
        os.utime(config.levels_file(1), (1, 1))
        self.assertIsNone(self.running.fresh_level(1))  # old: not believed
        off = self.config("source.1 = aac:file:native.wav", "levels_interval_ms = 0")
        self.assertNotIn("levels_file", off.encoder_text(1, self.folder / "run"))
        self.assertEqual(chain.Chain(off).publish_ms(), 1000)

    def test_mp2_needs_a_dab_component(self):
        config = self.config("source.5 = mp2:file:native.wav", "channel_mode.5 = dual_mono")
        text = config.encoder_text(5, self.folder / "run")
        self.assertIn("source = mp2\n", text)
        self.assertIn("channel_mode = dual_mono\n", text)
        self.assertEqual(config.encoder_ids(), [5])
        self.assertIn("input.5 = tcp:127.0.0.1:9006", config.mux_text(self.folder))

    def test_refused(self):
        for line, words in (("source.5 = aac:file:native.wav", "use mp2"), ("source.1 = mp2:file:native.wav", "use aac"),
                            ("source.1 = aac:file:missing.wav", "cannot read"), ("source.1 = aac:", "a source is"),
                            ("source.1 = aac:native.wav", "is followed by"), ("source.1 = aac:command:ls", "is not an input"),
                            ("source.1 = aac:https://user:secret@radio.example/live", "user name or password"),
                            ("source.1 = aac:https://radio.example/a b", "without spaces"),
                            ("source.1 = aac:alsa:-d", "device name"), ("sbr.1 = on", "goes with source"),
                            ("silence_after_s.1 = 9", "goes with source")):
            with self.subTest(line=line), self.assertRaisesRegex(chain.ConfigError, words):
                self.config(line)

    def test_a_missing_program_is_said(self):
        with mock.patch.object(chain.chain_audio, "which", lambda program: None):
            with self.assertRaisesRegex(chain.ConfigError, "needs the program ffmpeg"):
                self.config("source.1 = aac:https://radio.example/live")
            with self.assertRaisesRegex(chain.ConfigError, "package alsa-utils"):
                self.config("source.1 = aac:alsa:default")
            self.config("source.1 = aac:file:native.wav")  # the encoder reads this one by itself

    def test_statistics_and_audio_state(self):
        config = self.config("source.1 = aac:file:native.wav", "channel_mode.1 = mono")
        self.running = chain.Chain(config)
        report = self.running.statistics()["sources"][0]
        self.assertEqual((report["source"], report["codec"], report["input"], report["channel_mode"]),
                         ("external", "aac", "file", "mono"))
        self.assertEqual(report["audio"], {"state": "waiting", "restarts": None, "starved_frames": None, "level": None})
        self.assertNotIn("native.wav", json.dumps(self.running.statistics()["sources"]))

    def test_watch(self):
        source = self.config("source.1 = aac:https://radio.example/live").audio_sources()[1]
        watch = chain.chain_audio.Watch(1, source, 0.0)

        def status(frames, starved, silent=False):
            return {"frames": frames, "dab": {"input": {"starved_frames": starved, "restarts": 0}, "level": {"silent": silent}}}

        watch.update(status(20, 20), 0.5)
        self.assertEqual(watch.state, "starting")
        watch.update(status(500, 500), 12.0)
        self.assertEqual(watch.state, "no_audio")
        self.assertIn("https input", watch.message(status(500, 500)))
        watch.update(status(520, 501), 12.5)
        self.assertEqual(watch.state, "ok")
        watch.update(status(540, 501, silent=True), 13.0)
        self.assertEqual(watch.state, "silent")
        watch.update(status(560, 521, silent=True), 14.0)
        self.assertEqual(watch.state, "silent")  # a short gap changes nothing
        watch.update(status(800, 761), 17.0)
        self.assertEqual(watch.state, "no_audio")
        watch.lost(18.0)
        self.assertEqual(watch.report(None)["state"], "waiting")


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


class FurtherSourcesTest(Bench):
    """Test signals, a backup input, the stereo alarm and packet data, from the settings file and from the apply file."""

    def setUp(self):
        super().setUp()
        patcher = mock.patch.object(chain.chain_audio, "which", lambda program: f"/usr/bin/{program}")
        patcher.start()
        self.addCleanup(patcher.stop)
        (self.folder / "audio" / "slides").mkdir(parents=True)
        wav(self.folder / "audio" / "one.wav")
        wav(self.folder / "audio" / "tape.wav", rate=44100)

    def test_nothing_is_on_unless_written(self):
        config = self.config("source.1 = aac:file:audio/one.wav")
        text = config.encoder_text(1, self.folder / "run")
        for key in ("dab_input_backup", "stereo_alarm_after_s", "test:"):
            self.assertNotIn(key, text)
        self.assertNotIn("input_backup", config.audio_settings()[0])

    def test_written_in_the_settings_file(self):
        config = self.config("source.1 = aac:test:tone:400", "input_backup.1 = file:audio/tape.wav",
                             "backup_after_s.1 = 3", "backup_return_s.1 = 0", "stereo_alarm_after_s.1 = 20")
        text = config.encoder_text(1, self.folder / "run")
        for line in ("dab_input = test:tone:400\n", "dab_input_backup = command:exec ffmpeg ", "audio_1_backup.wav ",
                     "dab_input_format = s16\n", "dab_input_channels = 2\n", "dab_input_backup_after_s = 3\n",
                     "dab_input_backup_return_s = 0\n", "stereo_alarm_after_s = 20\n"):
            self.assertIn(line, text)
        self.assertEqual(config.audio_settings()[0]["input_backup"], "file:audio/tape.wav")
        for lines, words in ((("source.1 = silence", "input_backup.1 = test:noise"), "goes with source"),
                             (("source.1 = aac:test:noise", "backup_after_s.1 = 3"), "goes with input_backup"),
                             (("source.1 = aac:test:noise", "backup_after_s.1 = 0"), "must be from"),
                             (("source.1 = aac:test:tone:5",), "test: is followed"),
                             (("source.1 = silence", "stereo_alarm_after_s.1 = 5"), "goes with source")):
            with self.subTest(lines=lines), self.assertRaisesRegex(chain.ConfigError, words):
                self.config(*lines)

    def test_taken_from_the_apply_file(self):
        parse = chain.chain_audio.parse_chosen
        audio = {"subchannel": 1, "codec": "aac", "input": "test:channels", "input_backup": "file:one.wav",
                 "backup_after_s": 4, "backup_return_s": 2, "stereo_alarm_after_s": 30}
        data = {"subchannel": 5, "codec": "packets",
                "packets": [{"address": 2, "input": "udp:127.0.0.1:9130"}, {"address": 1, "input": "dir:slides"}]}
        self.assertEqual(parse([audio]), [audio])
        self.assertEqual([line["address"] for line in parse([data])[0]["packets"]], [1, 2])
        for wrong in ({**audio, "backup_after_s": 0}, {**audio, "input_backup": "file:../x"}, {**audio, "input": "test:hum"},
                      {key: value for key, value in audio.items() if key != "input_backup"}, {**data, "input": "test:noise"},
                      {**data, "packets": []}, {**data, "packets": [{"address": 0, "input": "dir:slides"}]},
                      {**data, "packets": [{"address": 1, "input": "dir:/etc"}]},
                      {**data, "packets": [{"address": 1, "input": "udp:name:9"}]},
                      {**data, "packets": data["packets"] + data["packets"]}):
            with self.subTest(wrong=wrong), self.assertRaises(chain.chain_audio.AudioError):
                parse([wrong])
        (self.folder / "multiplex.conf").write_text(
            MULTIPLEX.replace("component = 5 dab\n", "component = 5 packet\n"), encoding="utf-8")
        self.config("source.1 = silence", "audio_dir = audio")
        config = chain.Config(self.folder / "chain.conf", sources_override=parse([audio, data]))
        text = config.encoder_text(1, self.folder / "run")
        self.assertIn(f"dab_input_backup = file:{self.folder / 'audio' / 'one.wav'}\n", text)
        mux = config.mux_text(self.folder)
        self.assertIn(f"packet.5.1 = dir:{self.folder / 'audio' / 'slides'}\n", mux)
        self.assertIn("packet.5.2 = udp:127.0.0.1:9130\n", mux)
        first, second = config.audio_settings()
        self.assertEqual(first, {**audio, "channel_mode": None, "sbr": False, "silence_after_s": None,
                                 "tls_verify": True, "chosen": True})
        self.assertEqual(second, {**parse([data])[0], "chosen": True})
        with self.assertRaisesRegex(chain.ConfigError, "no such folder"):
            chain.Config(self.folder / "chain.conf", sources_override=parse(
                [{**data, "packets": [{"address": 1, "input": "dir:missing"}]}]))

    def test_the_backup_is_told(self):
        source = chain.chain_audio.AudioSource("aac", "test:sweep", self.folder)
        self.assertEqual(source.kind, "test")
        watch = chain.chain_audio.Watch(1, source, 0.0)
        status = {"frames": 9, "dab": {"input": {"restarts": 0, "starved_frames": 0,
                                                "backup": {"kind": "file", "active": True, "switches": 2}},
                                       "level": {"stereo_fault": "out_of_phase"}}}
        report = watch.report(status)
        self.assertEqual(report["backup"], {"active": True, "switches": 2})
        self.assertEqual(report["level"]["stereo_fault"], "out_of_phase")
        del status["dab"]["input"]["backup"]
        self.assertNotIn("backup", watch.report(status))


class ChosenSourcesTest(Bench):
    """The sources of the apply file: what is taken, what is refused, and the certificate of https:// addresses."""

    def setUp(self):
        super().setUp()
        patcher = mock.patch.object(chain.chain_audio, "which", lambda program: f"/usr/bin/{program}")
        patcher.start()
        self.addCleanup(patcher.stop)
        (self.folder / "audio").mkdir()
        wav(self.folder / "audio" / "one.wav")
        wav(self.folder / "outside.wav")

    settle = ApplyTest.settle

    def start(self, *lines):
        config = self.config("source.1 = silence", "apply_file = request.json", "apply_trial_ms = 15000",
                             "audio_dir = audio", *lines, stall_ms=20000)
        self.applier = chain.Applier(config)
        self.running = chain.Chain(self.applier.startup())
        self.running.apply = self.applier
        self.wait_for(lambda: all(child.status for child in self.running.children), "no status")

    def send(self, request_id, sources):
        created = datetime.datetime.now(datetime.timezone.utc).isoformat()
        (self.folder / "request.json").write_text(json.dumps(
            {"service": "synwave-apply", "request_id": request_id, "action": "apply", "created": created, "sources": sources}))
        self.running = self.applier.step(self.running)

    def encoder_settings(self):
        return (self.folder / "out" / "run" / "encoder_1.conf").read_text(encoding="utf-8")

    def test_chosen_sources_are_applied_kept_and_reverted(self):
        self.start()
        self.send("one", [{"subchannel": 1, "codec": "aac", "input": "https://radio.example/live",
                           "channel_mode": "mono", "sbr": True, "silence_after_s": 9}])
        report = self.settle()
        self.assertEqual((report["state"], report["takes_sources"], report["can_revert"]), ("applied", True, True))
        text = self.encoder_settings()
        for line in ("source = aac", "-tls_verify 1 ", "channel_mode = mono", "sbr = on", "silence_after_s = 9"):
            self.assertIn(line, text)
        self.assertEqual(self.running.statistics()["audio_settings"], [
            {"subchannel": 1, "codec": "aac", "input": "https://radio.example/live", "channel_mode": "mono", "sbr": True,
             "silence_after_s": 9, "tls_verify": True, "chosen": True}])
        self.assertNotIn("radio.example", json.dumps(self.running.statistics()["sources"]))
        again = chain.Applier(self.applier.base)
        self.assertTrue(again.startup().audio_settings()[0]["chosen"])
        self.send("two", [{"subchannel": 1, "codec": "aac", "input": "file:one.wav", "tls_verify": None}])
        self.assertEqual(self.settle()["state"], "applied")
        self.assertIn(f"dab_input = file:{self.folder / 'audio' / 'one.wav'}", self.encoder_settings())
        self.assertNotIn("channel_mode", self.encoder_settings())
        self.send("three", [])  # back to what the settings file says
        self.assertEqual(self.settle()["state"], "applied")
        self.assertEqual(self.running.statistics()["audio_settings"], [])
        self.assertIn("source = silence", self.encoder_settings())

    def test_the_certificate_can_be_left_unchecked_for_one_source(self):
        self.start()
        self.send("one", [{"subchannel": 1, "codec": "aac", "input": "https://radio.example/live", "tls_verify": False}])
        self.assertEqual(self.settle()["state"], "applied")
        self.assertNotIn("tls_verify", self.encoder_settings())
        self.assertIn("-tls_verify 1", self.config("source.1 = aac:https://a.example/b").encoder_text(1, self.folder / "r"))
        self.assertNotIn("-tls_verify", self.config("source.1 = aac:https://a.example/b", "tls_verify.1 = off")
                         .encoder_text(1, self.folder / "r"))
        with self.assertRaisesRegex(chain.ConfigError, "goes with source"):
            self.config("source.1 = silence", "tls_verify.1 = off")

    def test_what_is_refused(self):
        self.start()
        first = self.running
        good = {"subchannel": 1, "codec": "aac", "input": "https://radio.example/live"}
        cases = [{"input": value} for value in (
            "command:ls", "ls", "-i", "file:../outside.wav", "file:/etc/passwd", "file:-x.wav", "file:sub/../../outside.wav",
            f"file:{self.folder / 'outside.wav'}", "file:concat:one.wav", "sdp:../x.sdp", "file:missing.wav",
            "https://user:secret@radio.example/live", "https://radio.example/a b", "https://radio.example/a\nsbr = on",
            "https://radio.example/`id`", 'https://radio.example/"', "http:radio.example", "ftp://radio.example/a",
            "alsa:-d", "alsa:file:out", "alsa:plughw:1,0;id", "rtp:239.1.1.1:0", "rtp:-v:5004", "rtp:239.1.1.1:5004\n")]
        cases += [{"codec": "mp2"}, {"codec": "opus"}, {"channel_mode": "dual_mono"}, {"channel_mode": "x\ny"},
                  {"sbr": "on"}, {"silence_after_s": -1}, {"silence_after_s": True}, {"subchannel": 9}, {"subchannel": "1"},
                  {"subchannel": True}, {"tls_verify": "no"}, {"pad_file": "/etc/passwd"}]
        for number, change in enumerate(cases):
            with self.subTest(change=change):
                self.send(f"r{number}", [{**good, **change}])
                report = self.applier.report()
                self.assertEqual(report["state"], "rejected")
                self.assertNotIn("radio.example", report["detail"])
                self.assertNotIn(str(self.folder), report["detail"])
        self.send("twice", [good, good])
        self.assertEqual(self.applier.state, "rejected")
        self.assertIs(self.running, first)

    @unittest.skipUnless(hasattr(os, "symlink") and os.name == "posix", "needs symbolic links")
    def test_a_link_out_of_the_audio_folder_is_refused(self):
        self.start()
        os.symlink(self.folder / "outside.wav", self.folder / "audio" / "link.wav")
        self.send("one", [{"subchannel": 1, "codec": "aac", "input": "file:link.wav"}])
        self.assertEqual(self.applier.state, "rejected")

    def test_files_need_the_audio_folder(self):
        config = self.config("source.1 = silence", "apply_file = request.json")
        applier = chain.Applier(config)
        _, problem = applier.try_configuration(config.multiplex_file, None,
                                               [{"subchannel": 1, "codec": "aac", "input": "file:one.wav"}])
        self.assertIn("audio_dir", problem)


if __name__ == "__main__":
    unittest.main()
