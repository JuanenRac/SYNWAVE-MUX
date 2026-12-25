#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/test_stations.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The station service without ffmpeg or an encoder: what is refused, the store and the multiplex, the order of the
sources with stand-in decoders on a clock of the test, the meter, the stream metadata and the API on the loopback."""
from __future__ import annotations

import array
import http.client
import io
import json
import math
import subprocess
import ssl
import shutil
import os
import re
import socketserver
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import chain_network  # noqa: E402
import station_audio as audio  # noqa: E402
import station_model as model  # noqa: E402
import station_net as net  # noqa: E402
import station_text as words  # noqa: E402
import synwave_stations as stations  # noqa: E402

LOUD = array.array("h", [8000, -4000] * (audio.CHUNK // 4)).tobytes()
ENSEMBLE = {"id": "E5F0", "label": "SYNWAVE TEST", "short_label": "SYNWAVE", "ecc": "E2", "lto_half_hours": "2"}


class Model(unittest.TestCase):
    def test_a_station_is_filled_in_from_its_name_and_address(self):
        entry = model.station({"name": "Radio Clásica de España", "url": "https://example.org/a.mp3"}, 3)
        self.assertEqual(entry["label"], "Radio Clasica de")
        self.assertEqual(entry["short_label"], "Radio")
        self.assertEqual((entry["sid"], entry["bitrate_kbps"], entry["loudness"]), ("E504", 96, True))

    def test_what_is_refused_names_its_field(self):
        good = {"name": "One", "url": "http://example.org/a"}
        for change, field in (({"name": ""}, "name"), ({"url": "file:///etc/passwd"}, "url"), ({"url": ""}, "url"),
                              ({"backup_url": "ftp://x"}, "backup_url"), ({"fallback_file": "../x.wav"}, "fallback_file"),
                              ({"label": "Ñandú"}, "label"), ({"short_label": "zz"}, "short_label"),
                              ({"bitrate_kbps": 100}, "bitrate_kbps"), ({"genre": 40}, "genre"), ({"sid": "12"}, "sid"),
                              ({"loudness": "yes"}, "loudness"), ({"other": 1}, "other"), ({"text": "a\nb"}, "text")):
            with self.assertRaises(model.StationError, msg=str(change)) as raised:
                model.station({**good, **change}, 1)
            self.assertEqual(raised.exception.field, field, str(change))

    def test_the_store_adds_changes_removes_and_reads_back(self):
        with tempfile.TemporaryDirectory() as folder:
            store = model.Store(Path(folder) / "stations.json")
            first = store.add({"name": "One", "url": "http://example.org/1"})
            second = store.add({"name": "Two", "url": "http://example.org/2"})
            self.assertEqual((first["id"], second["id"]), (1, 2))
            changed = store.change(1, {"name": "Another name"})
            self.assertEqual(changed["label"], "Another name")
            with self.assertRaises(model.StationError):
                store.change(2, {"sid": first["sid"]})
            store.remove(1)
            self.assertEqual([item["id"] for item in model.Store(store.path).stations], [2])
            self.assertEqual(store.add({"name": "Three", "url": "http://example.org/3"})["id"], 1)
            with self.assertRaises(KeyError):
                store.remove(9)

    def test_the_design_load_of_24_and_32_stations_fits_and_one_more_does_not(self):
        for count, bitrate in ((24, 48), (32, 32)):
            with tempfile.TemporaryDirectory() as folder:
                store = model.Store(Path(folder) / "stations.json")
                for number in range(count):
                    store.add({"name": f"S{number}", "url": "http://example.org/x", "bitrate_kbps": bitrate})
                self.assertLessEqual(model.capacity(store.stations), 864)
                text = model.multiplex_text({"id": "E5F0", "label": "Load", "short_label": "Load", "ecc": "E2",
                                             "lto_half_hours": 0}, store.stations)
                self.assertEqual(text.count("[service "), count)
                with self.assertRaises(model.StationError) as raised:
                    store.add({"name": "More", "url": "http://example.org/x", "bitrate_kbps": bitrate})
                self.assertEqual(raised.exception.code, "too_many" if count == 32 else "capacity")

    def test_ten_stations_of_96_kbit_fit_and_thirteen_do_not(self):
        with tempfile.TemporaryDirectory() as folder:
            store = model.Store(Path(folder) / "stations.json")
            for number in range(12):
                store.add({"name": f"S{number}", "url": "http://example.org/x"})
            self.assertEqual(model.capacity(store.stations), 864)
            with self.assertRaises(model.StationError):
                store.add({"name": "Full", "url": "http://example.org/x"})

    def test_the_example_stations_are_ten_and_accepted(self):
        found = model.Store.read(ROOT / "docs" / "examples" / "stations.example.json")
        self.assertEqual(len(found), 10)
        self.assertLessEqual(model.capacity(found), model.CAPACITY_UNITS)

    def test_the_multiplex_has_one_service_for_each_enabled_station(self):
        items = [model.station({"name": "One", "url": "http://example.org/1", "genre": 10}, 1),
                 model.station({"name": "Off", "url": "http://example.org/2", "enabled": False}, 2)]
        text = model.multiplex_text(ENSEMBLE, items)
        for line in ("label = SYNWAVE TEST", "ecc = E2", "[subchannel 1]", "bitrate_kbps = 96", "[service E502]",
                     "component = 1 dab+", "slideshow = on", "programme_type = 10", "language = 0A"):
            self.assertIn(line, text)
        self.assertNotIn("[subchannel 2]", text)


class Editing(unittest.TestCase):
    def station(self, **more):
        return {"name": "One", "url": "http://example.org/1", **more}

    def test_dab_and_dab_plus_protection_and_capacity(self):
        mp2 = model.station(self.station(codec="dab", bitrate_kbps=128, protection=2), 1)
        self.assertEqual((model.units(mp2), model.units(model.station(self.station(), 2))), (116, 72))
        self.assertIn("protection = uep", model.multiplex_text(
            {"id": "E5F0", "label": "Test", "short_label": "Test", "ecc": "E2", "lto_half_hours": 2}, [mp2]))
        text = model.multiplex_text(ENSEMBLE, [mp2])
        self.assertIn("component = 1 dab\n", text)
        self.assertIn("level = 2", text)
        for change, code in (({"codec": "dab", "bitrate_kbps": 72}, "bitrate_dab"), ({"codec": "mp3"}, "codec"),
                             ({"codec": "dab", "sbr": True}, "sbr_dab"), ({"codec": "dab", "bitrate_kbps": 112, "protection": 1}, "protection_dab"),
                             ({"protection": 5}, "range")):
            with self.assertRaises(model.StationError) as raised:
                model.station(self.station(**change), 1)
            self.assertEqual(raised.exception.code, code)
        self.assertEqual(model.station(self.station(bitrate_kbps=104), 1)["bitrate_kbps"], 104)
        config = dict(stations.DEFAULTS, encoder="odr")
        self.assertIn("--dab", stations.encoder_commands(config, mp2, Path("run"))[0])

    def test_the_ensemble_is_checked(self):
        good = {"label": "Mi Multiplex", "id": "e1c1", "ecc": "e2"}
        self.assertEqual(model.ensemble(good), {"label": "Mi Multiplex", "short_label": "Mi", "id": "E1C1", "ecc": "E2"})
        for change, field in (({"label": "Ñ"}, "ensemble_label"), ({"label": "x" * 17}, "ensemble_label"),
                              ({"short_label": "zzz"}, "ensemble_short_label"), ({"id": "0000"}, "ensemble_id"),
                              ({"ecc": "1"}, "ecc")):
            with self.assertRaises(model.StationError) as raised:
                model.ensemble({**good, **change})
            self.assertEqual(raised.exception.field, field)

    def test_order_and_whole_setups(self):
        with tempfile.TemporaryDirectory() as folder:
            store = model.Store(Path(folder) / "stations.json")
            store.add(self.station())
            store.add(self.station(name="Two"))
            store.order([2, 1])
            self.assertEqual([item["id"] for item in model.Store(store.path).stations], [2, 1])
            with self.assertRaises(model.StationError):
                store.order([2])
            logos = Path(folder) / "logos"
            logos.mkdir()
            (logos / "1.upload").write_bytes(b"picture")
            setups = model.Setups(Path(folder) / "setups")
            setups.write("Sunday", None, store.stations, logos)
            with self.assertRaises(model.StationError) as raised:
                setups.write("sunday", None, store.stations, logos)
            self.assertEqual(raised.exception.code, "setup_exists")
            kept = setups.read("Sunday")
            self.assertEqual([item["id"] for item in kept["stations"]], [2, 1])
            self.assertEqual((kept["logos"] / "1.upload").read_bytes(), b"picture")
            self.assertEqual(setups.list(), [{"name": "Sunday", "stations": 2, "used_cu": 144}])
            for wrong in ("../x", ".x", "", "a/b"):
                with self.assertRaises(model.StationError):
                    setups.read(wrong)
            setups.delete("Sunday")
            self.assertEqual(setups.list(), [])

    def test_the_meter_holds_peaks_and_marks_clipping_and_silence(self):
        meter = audio.Meter()
        meter.add(array.array("h", [32767, 1000] * (audio.CHUNK // 4)).tobytes())
        for _ in range(20):
            meter.add(audio.SILENCE)
        levels = meter.levels()
        self.assertEqual((levels["clip_l"], levels["clip_r"], levels["silent"], levels["hold_l"]), (True, False, True, 0.0))
        self.assertLess(levels["peak_l"], -80)
        for _ in range(200):
            meter.add(audio.SILENCE)
        self.assertFalse(meter.levels()["clip_l"])
        self.assertLess(meter.levels()["hold_l"], -20)


class FakeDecoder:
    def __init__(self, clock, kind):
        self.clock, self.kind = clock, kind
        self.started = self.last_data = clock()
        self.data, self.ended, self.stopped = 0, False, False
        self.quiet = False
        self.title, self.headers, self.logo_url = "", {}, ""

    def feed(self, seconds):
        self.data += int(seconds * audio.SECOND)
        self.last_data = self.clock()

    def buffered(self):
        return self.data

    def take(self):
        if self.data < audio.CHUNK:
            return None
        self.data -= audio.CHUNK
        return audio.SILENCE if self.quiet else LOUD

    def heard(self):
        return not self.quiet

    def stop(self):
        self.stopped = True


class Measuring(unittest.TestCase):
    def test_dead_air_is_told_as_by_looking_at_every_sample(self):
        for length in (2, 200, audio.LOOK_FIRST, 2304):
            for value, at in ((0, 0), (32, 1), (-32, 1), (33, length - 1), (-33, length - 1), (32767, length // 2), (-32768, 0)):
                samples = array.array("h", bytes(2 * length))
                samples[at] = value
                self.assertEqual(audio.sounds(samples), abs(value) >= audio.QUIET_PEAK, (length, value, at))
        self.assertFalse(audio.sounds(array.array("h")))

    def test_the_meter_gives_the_exact_figures(self):
        samples = array.array("h", [(number * 7919) % 65536 - 32768 for number in range(audio.CHUNK // 2)])
        meter = audio.Meter()
        meter.add(samples.tobytes())
        for side, key in ((samples[0::2], "l"), (samples[1::2], "r")):
            levels = meter.levels()
            self.assertEqual(levels[f"peak_{key}"], audio.dbfs(max(abs(value) for value in side)))
            self.assertEqual(levels[f"rms_{key}"], audio.dbfs(math.sqrt(sum(value * value for value in side) / len(side))))


class Encoders(unittest.TestCase):
    """Which encoder a station gets, the settings of ours and when ODR-AudioEnc takes over."""

    BOTH = {"synwave": True, "odr": True}

    def station(self, **change):
        return model.station({"name": "One", "url": "http://radio.example/a", **change}, 2)

    def test_ours_is_the_one_as_shipped_and_odr_can_be_chosen(self):
        config = dict(stations.DEFAULTS)
        self.assertEqual(config["encoder"], "synwave")
        command, padder = stations.encoder_commands(config, self.station(), Path("run"))
        self.assertIn("synwave-encoderd", command[0])
        self.assertIsNone(padder)  # label and slides are its own
        self.assertEqual(stations.encoder_of(config, self.station(), "", self.BOTH), ("synwave", ""))
        self.assertEqual(stations.encoder_of(config, self.station(), "odr", self.BOTH), ("odr", ""))
        self.assertEqual(stations.encoder_of(config, self.station(encoder="synwave"), "odr", self.BOTH), ("synwave", ""))
        self.assertEqual(stations.encoder_of(config, self.station(encoder="odr"), "", self.BOTH), ("odr", ""))
        with self.assertRaises(model.StationError) as refused:
            self.station(encoder="other")
        self.assertEqual(refused.exception.code, "encoder")

    def test_odr_takes_over_when_ours_is_not_installed_unless_switched_off(self):
        config, only_odr = dict(stations.DEFAULTS), {"synwave": False, "odr": True}
        self.assertEqual(stations.encoder_of(config, self.station(), "", only_odr), ("odr", "not_installed"))
        self.assertEqual(stations.encoder_of(config, self.station(), "", {"synwave": False, "odr": False}), ("synwave", ""))
        config["encoder_fallback"] = "off"
        self.assertEqual(stations.encoder_of(config, self.station(), "", only_odr), ("synwave", ""))

    def test_the_settings_of_ours_follow_the_station(self):
        config = dict(stations.DEFAULTS)
        text = stations.native_settings(config, self.station())
        for line in ("source = aac", "bitrate_kbps = 96", "channel_mode = stereo", "edi_connect = 127.0.0.1:9003",
                     "dab_input = tcp:127.0.0.1:9303", "dab_input_channels = 2", "dls_file = dls.txt", "slides_dir = slides"):
            self.assertIn(line + "\n", text)
        self.assertNotIn("sbr", text)  # at 96 kbit/s only when asked
        self.assertIn("sbr = on", stations.native_settings(config, self.station(sbr=True)))
        self.assertIn("sbr = on", stations.native_settings(config, self.station(bitrate_kbps=64)))
        mono = stations.native_settings(config, self.station(channel_mode="mono"))
        self.assertIn("dab_input_channels = 1", mono)
        dab = stations.native_settings(config, self.station(codec="dab", bitrate_kbps=128, channel_mode="joint_stereo"))
        self.assertIn("source = mp2", dab)
        self.assertNotIn("sbr", dab)
        self.assertIn("charset = ebu", stations.native_pad(self.station()))

    def test_ending_again_and_again_counts_as_failing(self):
        with tempfile.TemporaryDirectory() as folder:
            sink = stations.NativeSink([sys.executable, "-c", "pass"], folder, 1, Path(folder) / "encoder.json")
            try:
                for _ in range(stations.FAILURES_MAX + 1):
                    sink.due = 0.0
                    sink.supervise()
                    if sink.process is not None:
                        sink.process.wait(30)
                self.assertTrue(sink.broken)
                starts = sink.starts
                sink.due = 0.0
                sink.supervise()
                self.assertEqual(sink.starts, starts)  # not started again: the other encoder takes the station
                sink.replaceable = False  # no other encoder: ours is tried again
                sink.due = 0.0
                sink.supervise()
                self.assertEqual(sink.starts, starts + 1)
            finally:
                sink.close()


class Order(unittest.TestCase):
    def setUp(self):
        self.now = 1000.0
        self.opened: list = []
        self.alive = {"main": True, "backup": True, "file": True}
        self.selector = audio.Selector([("main", "m"), ("backup", "b"), ("file", "f")], self.make, lambda: self.now,
                                       connect_s=10, stall_s=4, dead_air_s=1, retry_s=5, probe_s=20)

    def make(self, kind, spec):
        decoder = FakeDecoder(lambda: self.now, kind)
        self.opened.append(decoder)
        return decoder

    def run_for(self, seconds):
        for _ in range(int(seconds / audio.FRAME_S)):
            self.now += audio.FRAME_S
            for decoder in self.opened:
                if not decoder.stopped and self.alive[decoder.kind] and decoder.data < audio.SECOND * 4:
                    decoder.feed(audio.FRAME_S * 2)
            self.selector.frame()

    def test_the_main_address_plays_after_its_prebuffer(self):
        self.run_for(0.5)
        self.assertEqual(self.selector.on_air, "silence")
        self.run_for(2)
        self.assertEqual(self.selector.on_air, "main")

    def test_backup_then_file_then_silence_and_back(self):
        self.run_for(3)
        self.alive["main"] = False
        self.run_for(20)
        self.assertEqual(self.selector.on_air, "backup")
        self.alive["backup"] = False
        self.run_for(10)
        self.assertEqual(self.selector.on_air, "file")
        self.alive["file"] = False
        self.run_for(12)
        self.assertEqual(self.selector.on_air, "silence")
        self.assertTrue(self.selector.failed_round)
        self.alive["main"] = True
        self.run_for(40)
        self.assertEqual(self.selector.on_air, "main")
        self.assertFalse(self.selector.failed_round)

    def test_the_main_address_is_taken_back_without_a_gap_once_it_sounds(self):
        self.run_for(3)
        self.alive["main"] = False
        self.run_for(20)
        self.assertEqual(self.selector.on_air, "backup")
        self.alive["main"] = True
        seen = set()
        for _ in range(int(45 / audio.FRAME_S)):
            self.run_for(audio.FRAME_S)
            seen.add(self.selector.on_air)
        self.assertEqual(seen, {"backup", "main"})
        self.assertEqual(self.selector.on_air, "main")

    def test_dead_air_leaves_the_main_address(self):
        self.run_for(3)
        self.opened[0].quiet = True
        self.run_for(8)
        self.assertEqual(self.selector.on_air, "backup")


class Parts(unittest.TestCase):
    def test_the_meter_gives_peak_and_rms_in_dbfs(self):
        meter = audio.Meter()
        meter.add(LOUD)
        levels = meter.levels()
        self.assertAlmostEqual(levels["peak_l"], -12.2, delta=0.1)
        self.assertAlmostEqual(levels["peak_r"], -18.3, delta=0.1)
        self.assertAlmostEqual(levels["rms_l"], -12.2, delta=0.1)
        self.assertEqual(audio.Meter().levels()["peak_l"], -90.0)

    def test_titles_are_taken_out_of_an_icy_stream(self):
        block = "StreamTitle='Artista - Canción';StreamUrl='http://x/y.jpg';".encode("latin-1")
        block += bytes(-len(block) % 16)
        stream = io.BytesIO(b"abcd" + bytes([len(block) // 16]) + block + b"efgh" + b"\0" + b"ij")
        sound, found = bytearray(), []
        audio.split_icy(stream.read, 4, sound.extend, found.append)
        self.assertEqual(bytes(sound), b"abcdefghij")
        self.assertEqual(audio.icy_block(found[0]), {"title": "Artista - Canción", "url": "http://x/y.jpg"})

    def test_a_playlist_gives_its_first_address(self):
        self.assertEqual(audio.playlist_entry("[playlist]\nFile1=http://a/b\n", "http://x/p.pls"), "http://a/b")
        self.assertEqual(audio.playlist_entry("#EXTM3U\n/c?x=1\n", "http://x/p.m3u"), "http://x/c?x=1")
        self.assertIsNone(audio.playlist_entry("#EXTM3U\n", "http://x/p.m3u"))

    def test_the_commands_of_the_encoder(self):
        item = model.station({"name": "One", "url": "http://example.org/1"}, 2)
        config = dict(stations.DEFAULTS, encoder="odr")
        encoder, padder = stations.encoder_commands(config, item, Path("run"))
        self.assertEqual(encoder[0], "odr-audioenc")
        self.assertIn("tcp://127.0.0.1:9003", encoder)
        self.assertEqual(encoder[encoder.index("-b") + 1], "96")
        self.assertEqual(padder[0], "odr-padenc")
        self.assertEqual(padder[padder.index("-o") + 1], encoder[encoder.index("-P") + 1])
        config.update(encoder="custom", encoder_command="mine --rate {bitrate} --to {port}")
        self.assertEqual(stations.encoder_commands(config, item, Path("run")), (["mine", "--rate", "96", "--to", "9003"], None))

    def test_sbr_is_off_as_shipped_and_reaches_an_encoder_that_can_take_it(self):
        config = dict(stations.DEFAULTS, encoder="odr")
        off = model.station({"name": "One", "url": "http://radio.example/a"}, 1)
        on = model.station({"name": "One", "url": "http://radio.example/a", "sbr": True}, 1)
        self.assertIs(off["sbr"], False)
        for wrong in ("on", 1, None):
            with self.assertRaises(model.StationError) as refused:
                model.station({"name": "One", "url": "http://radio.example/a", "sbr": wrong}, 1)
            self.assertEqual(refused.exception.field, "sbr")
        plain, _ = stations.encoder_commands(config, off, Path("run"))
        with_sbr, _ = stations.encoder_commands(config, on, Path("run"))
        for option in ("--sbr", "--ps", "--aaclc"):
            self.assertNotIn(option, plain)
        self.assertEqual(with_sbr, [*plain, "--sbr"])
        self.assertTrue(stations.sbr_available(config))
        config.update(encoder="custom", encoder_command="mine --sbr={sbr}")
        self.assertEqual(stations.encoder_commands(config, on, Path("run")), (["mine", "--sbr=1"], None))
        self.assertEqual(stations.encoder_commands(config, off, Path("run")), (["mine", "--sbr=0"], None))
        self.assertTrue(stations.sbr_available(config))
        config.update(encoder_command="mine --rate {bitrate}")
        self.assertFalse(stations.sbr_available(config))
        config.update(encoder="none", encoder_command="mine --sbr={sbr}")
        self.assertFalse(stations.sbr_available(config))

    def test_only_pictures_of_the_internet_are_followed(self):
        for url in ("http://127.0.0.1/a.png", "http://192.168.1.1/a.png", "http://169.254.169.254/a.jpg", "file:///a.png"):
            self.assertFalse(stations.public_address(url), url)
        self.assertEqual(stations.picture_kind(b"\x89PNG\r\n\x1a\n...."), "png")
        self.assertEqual(stations.picture_kind(b"#EXTM3U"), "")


class Server(socketserver.ThreadingTCPServer):
    """A stream server of the test on the loopback address: each path has its answer."""

    daemon_threads = True

    def __init__(self, answers: dict):
        class Handler(socketserver.BaseRequestHandler):
            def handle(handler):
                request = handler.request.recv(4096).decode("latin-1")
                path = request.split(" ")[1] if " " in request else ""
                handler.server.seen.append(path)
                handler.request.sendall(answers.get(path, b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"))

        super().__init__(("127.0.0.1", 0), Handler)
        self.seen: list = []
        self.base = f"http://127.0.0.1:{self.server_address[1]}"
        threading.Thread(target=self.serve_forever, daemon=True).start()


def ok(body: bytes, kind: str = "audio/mpeg") -> bytes:
    return f"HTTP/1.1 200 OK\r\nContent-Type: {kind}\r\nContent-Length: {len(body)}\r\n\r\n".encode() + body


def moved(target: str) -> bytes:
    return f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\n\r\n".encode()


class Network(unittest.TestCase):
    OPEN = net.Policy(["127.0.0.1"])

    def serve(self, answers):
        server = Server(answers)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return server

    def test_only_the_internet_and_the_named_networks_are_reached(self):
        closed = net.Policy()
        for address in ("127.0.0.1", "10.1.2.3", "192.168.1.1", "172.20.0.1", "169.254.169.254", "0.0.0.0", "::1",
                        "fe80::1", "fd00::1", "::ffff:127.0.0.1", "100.64.0.1", "224.0.0.1"):
            self.assertFalse(closed.permits(address), address)
        self.assertTrue(closed.permits("93.184.216.34"))
        mine = net.Policy.parse("192.168.1.0/24, 10.0.0.5")
        self.assertEqual([mine.permits(a) for a in ("192.168.1.9", "192.168.2.9", "10.0.0.5", "10.0.0.6")],
                         [True, False, True, False])
        with self.assertRaises(net.Blocked):
            closed.resolve("localhost", 80)
        for address in ("file:///etc/passwd", "ftp://example.org/a", "concat:a|b", "http://"):
            with self.assertRaises(net.Blocked, msg=address):
                net.split(address)

    def test_a_redirection_is_followed_and_checked_like_the_first_address(self):
        server = self.serve({"/a": moved("/b"), "/b": ok(b"sound"), "/file": moved("file:///etc/passwd"),
                             "/inside": moved("http://127.0.0.2:9/secret"), "/round": moved("/round")})
        with net.open_url(server.base + "/a", self.OPEN, {}) as response:
            self.assertEqual((response.read(), response.url), (b"sound", server.base + "/b"))
        for path, refusal in (("/file", net.Blocked), ("/inside", net.Blocked), ("/round", net.HttpStatus),
                              ("/none", net.HttpStatus)):
            with self.assertRaises(refusal, msg=path):
                net.open_url(server.base + path, self.OPEN, {})
        with self.assertRaises(net.Blocked):
            net.open_url(server.base + "/a", net.Policy(), {})

    def test_an_old_shoutcast_server_is_understood(self):
        server = self.serve({"/": b"ICY 200 OK\r\nicy-metaint: 8000\r\nContent-Type: audio/mpeg\r\n\r\nabc"})
        with net.open_url(server.base + "/", self.OPEN, {}) as response:
            self.assertEqual((response.headers["icy-metaint"], response.read()), ("8000", b"abc"))

    def test_the_proxy_of_ffmpeg_applies_the_same_rule(self):
        server = self.serve({"/a?x=1": ok(b"segment")})
        refused: list = []
        for policy, expected in ((self.OPEN, 200), (net.Policy(), 403)):
            proxy = net.Proxy(policy, refused.append)
            self.addCleanup(proxy.close)
            link = http.client.HTTPConnection("127.0.0.1", proxy.server_address[1], timeout=10)
            link.request("GET", server.base + "/a?x=1")
            answer = link.getresponse()
            self.assertEqual(answer.status, expected)
            answer.read()
            link.close()
            tunnel = http.client.HTTPConnection("127.0.0.1", proxy.server_address[1], timeout=10)
            tunnel.set_tunnel("127.0.0.1", server.server_address[1])
            if expected == 200:
                tunnel.request("GET", "/a?x=1")
                self.assertEqual(tunnel.getresponse().read(), b"segment")
            else:
                with self.assertRaises(OSError):
                    tunnel.request("GET", "/a?x=1")
            tunnel.close()
        self.assertEqual((len(refused), server.seen), (2, ["/a?x=1", "/a?x=1"]))

    def test_each_try_takes_the_next_address_of_a_playlist(self):
        server = self.serve({"/list.pls": ok(b"[playlist]\nFile1=/dead\nFile2=/alive\n", "audio/x-scpls"),
                             "/alive": ok(b"sound"), "/inside.m3u": ok(b"#EXTM3U\nhttp://127.0.0.2:9/x\n", "audio/x-mpegurl")})
        first = audio.Decoder(server.base + "/list.pls", False, False, policy=self.OPEN, entry=0)
        with self.assertRaises(net.HttpStatus):
            first._open()
        second = audio.Decoder(server.base + "/list.pls", False, False, policy=self.OPEN, entry=1)
        address, response = second._open()
        response.close()
        self.assertEqual(address, server.base + "/alive")
        with self.assertRaises(net.Blocked):
            audio.Decoder(server.base + "/inside.m3u", False, False, policy=self.OPEN)._open()

    def test_a_refused_address_is_marked_and_no_program_is_started(self):
        decoder = audio.Decoder("http://127.0.0.1:1/a", False, False, ffmpeg="no-such-program")
        decoder._run()
        self.assertEqual((decoder.blocked, decoder.ended, decoder.process), (True, True, None))


def self_signed(folder: Path):
    """A certificate of this test alone for 127.0.0.1, made with openssl; None when there is no openssl."""
    openssl = shutil.which("openssl")
    if not openssl:
        return None
    (folder / "openssl.cnf").write_text("[req]\ndistinguished_name=d\n[d]\n", encoding="ascii")
    environment = {key: value for key, value in os.environ.items() if key != "OPENSSL_CONF"}
    subprocess.run([openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-config", "openssl.cnf",
                    "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1", "-keyout", "key.pem", "-out",
                    "cert.pem"], cwd=folder, env=environment, check=True, capture_output=True)
    return folder / "cert.pem", folder / "key.pem"


class Certificates(unittest.TestCase):
    OPEN = net.Policy(["127.0.0.1"])

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        made = self_signed(Path(temporary.name))
        if made is None:
            self.skipTest("no openssl")
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(*made)
        server = Server({"/a": ok(b"abc"), "/live.m3u8": ok(b"#EXTM3U\n#EXT-X-VERSION:3\n", "application/vnd.apple.mpegurl")})
        server.socket = context.wrap_socket(server.socket, server_side=True)
        server.handle_error = lambda *args: None
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        self.base = server.base.replace("http://", "https://")

    def test_a_bad_certificate_is_refused_unless_the_station_says_otherwise(self):
        with self.assertRaises(ssl.SSLCertVerificationError):
            net.open_url(self.base + "/a", self.OPEN, {})
        with net.open_url(self.base + "/a", self.OPEN, {}, verify=False) as response:
            self.assertEqual(response.read(), b"abc")

    def test_ffmpeg_never_gets_an_address_whose_certificate_failed(self):
        for path in ("/a", "/live.m3u8"):
            decoder = audio.Decoder(self.base + path, False, False, ffmpeg="no-such-program", policy=self.OPEN,
                                    proxy="http://127.0.0.1:1")
            decoder._run()
            self.assertTrue(decoder.certificate, path)
            self.assertIsNone(decoder.process)

    def test_an_hls_list_is_admitted_and_marked_and_ffmpeg_is_told_what_to_check(self):
        decoder = audio.Decoder(self.base + "/live.m3u8", False, False, policy=self.OPEN, verify=False)
        self.assertEqual(decoder._open(), (self.base + "/live.m3u8", None))
        self.assertTrue(decoder.hls)
        command = decoder._command(self.base + "/live.m3u8", False)
        self.assertEqual(command[command.index("-tls_verify") + 1], "0")
        decoder.verify = True
        command = decoder._command(self.base + "/live.m3u8", False)
        self.assertEqual(command[command.index("-tls_verify") + 1], "1")
        self.assertNotIn("-tls_verify", decoder._command("http://example.org/a.m3u8", False))

    def test_each_station_has_its_switch_and_says_what_is_checked(self):
        entry = model.station({"name": "One", "url": "https://example.org/a"}, 1)
        self.assertIs(entry["tls_verify"], True)
        self.assertEqual(model.tls_state(entry), "verified")
        self.assertEqual(model.tls_state(entry, hls=True), "address_only")
        self.assertEqual(model.tls_state({**entry, "url": "https://example.org/a.m3u8"}), "address_only")
        self.assertEqual(model.tls_state({**entry, "tls_verify": False}), "off")
        self.assertEqual(model.tls_state({**entry, "url": "http://example.org/a"}), "none")
        with self.assertRaises(model.StationError) as raised:
            model.station({"name": "One", "url": "https://example.org/a", "tls_verify": "no"}, 1)
        self.assertEqual(raised.exception.field, "tls_verify")


class Text(unittest.TestCase):
    def test_titles_in_any_character_set_become_a_label_a_receiver_can_show(self):
        cases = ((b"Caf\xc3\xa9 - Ni\xc3\xb1a", "Café - Niña"), (b"Caf\xe9 \x93Uno\x94 \x96 Dos", 'Café "Uno" - Dos'),
                 (b"Caf\xc3\x83\xc2\xa9", "Café"), (b"\xef\xbb\xbfAC&amp;DC\x00\r\n - T.N.T.", "AC&DC - T.N.T."),
                 ("Дима Билан".encode(), ""), ("宇多田ヒカル - First Love".encode(), "- First Love"), (b" - ", ""),
                 ("DJ 🎵 Set".encode(), "DJ Set"), (b"##### parameters { x", "parameters ( x"))
        for raw, label in cases:
            self.assertEqual(words.dab_label(words.stream_text(raw)), label, raw)
        long = words.dab_label("palabra " * 40)
        self.assertLessEqual(len(long), 128)
        self.assertTrue(long.endswith("palabra"))
        self.assertTrue(all(c in words.EBU_LATIN for c in long))
        self.assertEqual(audio.icy_block(b"StreamTitle='Guns N';' Roses';StreamUrl='';")["title"], "Guns N';' Roses")

    def test_the_title_of_an_ogg_stream(self):
        def page(flags, segments, body):
            return b"OggS\0" + bytes([flags]) + bytes(20) + bytes([len(segments)]) + bytes(segments) + body

        def comments(*entries):
            packet = b"OpusTags" + (3).to_bytes(4, "little") + b"enc" + len(entries).to_bytes(4, "little")
            return packet + b"".join(len(e).to_bytes(4, "little") + e for e in entries)

        packet = comments(b"ARTIST=Bj\xc3\xb6rk", b"title=" + b"x" * 300)
        stream = b"junk" + page(0, [255], packet[:255]) + page(1, [len(packet) - 255], packet[255:])
        found: list = []
        reader = words.OggTitles(found.append)
        for at in range(0, len(stream), 7):
            reader.feed(stream[at:at + 7])
        self.assertEqual(found, ["Björk - " + "x" * 256])
        reader.feed(page(0, [8], b"notatags") + b"OggS" + b"\xff" * 40)


class LongRunning(unittest.TestCase):
    def test_a_source_that_keeps_failing_is_asked_for_less_often(self):
        now, opened = [0.0], []

        def make(kind, spec):
            decoder = FakeDecoder(lambda: now[0], kind)
            decoder.ended = True
            opened.append(now[0])
            return decoder

        selector = audio.Selector([("main", "m")], make, lambda: now[0], retry_s=2, retry_max_s=16, jitter=lambda: 1.0)
        while now[0] < 80:
            now[0] += audio.FRAME_S
            selector.frame()
        gaps = [round(b - a) for a, b in zip(opened, opened[1:], strict=False)]
        self.assertEqual(gaps[:5], [2, 4, 8, 16, 16])

    def test_ten_seconds_of_audio_start_the_wait_again(self):
        now = [0.0]
        selector = audio.Selector([("main", "m")], lambda k, s: FakeDecoder(lambda: now[0], k), lambda: now[0], retry_s=2)
        selector.rounds = 5
        for _ in range(int(14 / audio.FRAME_S)):
            now[0] += audio.FRAME_S
            selector.frame()
            selector.decoder.feed(audio.FRAME_S)
            selector.decoder.data = max(selector.decoder.data, audio.SECOND * 3)
        self.assertEqual(selector.rounds, 0)

    def test_the_clock_of_a_live_stream_is_followed(self):
        for rate in (1.0005, 0.9995):
            decoder = audio.Decoder("x", False, False)
            decoder.drift = audio.Drift()
            decoder.buffer = bytearray(audio.SECOND * 3)
            owed = 0.0
            for _ in range(int(3600 / audio.FRAME_S)):
                owed += audio.CHUNK * rate / 4
                decoder.buffer += bytes(int(owed) * 4)
                owed -= int(owed)
                self.assertEqual(len(decoder.take()), audio.CHUNK)
            waiting = decoder.buffered() / audio.SECOND
            # One hour at 500 ppm is 1.8 s: without the correction the buffer would hold 4.8 s or 1.2 s.
            self.assertAlmostEqual(waiting, 3.0, delta=1.0, msg=rate)
            self.assertGreater(decoder.drift.dropped if rate > 1 else decoder.drift.added, 1000)

    def test_a_frame_is_taken_out_or_repeated_where_the_sound_is_quietest(self):
        piece = array.array("h", [500, 500, 0, 1, 300, 300]).tobytes()
        self.assertEqual(array.array("h", audio.stretch(piece, -1)).tolist(), [500, 500, 300, 300])
        self.assertEqual(array.array("h", audio.stretch(piece, 1)).tolist(), [500, 500, 0, 1, 0, 1, 300, 300])

    def test_parametric_stereo_is_only_used_when_chosen(self):
        config = dict(stations.DEFAULTS, encoder="odr")
        custom = dict(config, encoder="custom", encoder_command="mine --sbr={sbr} --ps={ps}")
        for bitrate, mode, sbr, options in ((32, "stereo", False, ["--sbr"]), (48, "stereo", True, ["--sbr"]),
                                            (48, "mono", False, ["--sbr"]), (56, "stereo", False, []),
                                            (96, "stereo", True, ["--sbr"]), (32, "parametric_stereo", False, ["--ps"]),
                                            (96, "parametric_stereo", True, ["--ps"])):
            item = model.station({"name": "One", "url": "http://radio.example/a", "sbr": sbr, "bitrate_kbps": bitrate,
                                  "channel_mode": mode}, 1)
            command = stations.encoder_commands(config, item, Path("run"))[0]
            self.assertEqual([part for part in command if part in ("--sbr", "--ps", "--aaclc")], options, (bitrate, mode, sbr))
            self.assertEqual(command[command.index("-c") + 1], "1" if mode == "mono" else "2")
            expected = [f"--sbr={int(bool(options))}", f"--ps={int(mode == 'parametric_stereo')}"]
            self.assertEqual(stations.encoder_commands(custom, item, Path("run"))[0], ["mine", *expected])

    def test_channel_modes_are_those_the_encoder_takes(self):
        config = dict(stations.DEFAULTS, encoder="odr")
        self.assertEqual(stations.channel_modes(config),
                         {"dab+": ["stereo", "mono", "parametric_stereo"], "dab": ["stereo", "joint_stereo", "dual_mono", "mono"]})
        for mode, letter in (("stereo", "s"), ("joint_stereo", "j"), ("dual_mono", "d"), ("mono", "m")):
            item = model.station({"name": "One", "url": "http://radio.example/a", "codec": "dab", "bitrate_kbps": 128,
                                  "channel_mode": mode}, 1)
            self.assertIn(f"--dabmode={letter}", stations.encoder_commands(config, item, Path("run"))[0])
        for wrong in ({"codec": "dab", "channel_mode": "parametric_stereo"}, {"channel_mode": "joint_stereo"},
                      {"channel_mode": "surround"}):
            with self.assertRaises(model.StationError) as refused:
                model.station({"name": "One", "url": "http://radio.example/a", "bitrate_kbps": 128, **wrong}, 1)
            self.assertEqual(refused.exception.field, "channel_mode")
        config.update(encoder="custom", encoder_command="mine -c {channels}")
        self.assertEqual(stations.channel_modes(config), {"dab+": ["stereo", "mono"], "dab": ["stereo", "mono"]})
        config.update(encoder_command="mine")
        self.assertEqual(stations.channel_modes(config), {})
        config.update(encoder="none")
        self.assertEqual(stations.channel_modes(config), {})
        both = array.array("h", [100, 300, -5, -5, 32767, 32767]).tobytes()
        self.assertEqual(array.array("h", stations.downmix(both)).tolist(), [200, -5, 32767])

    def test_the_network_settings_are_checked(self):
        given = {"zmq_enabled": True, "watch_multiplex": True,
                 "inputs": [{"subchannel": 1, "address": "127.0.0.1", "port": 9201}],
                 "destinations": [{"id": 2, "kind": "udp", "address": "192.0.2.1", "port": 12000, "pft": True, "fec": 2, "enabled": True},
                                  {"id": 1, "kind": "tcp", "address": "192.0.2.2", "port": 9100}]}
        network = chain_network.parse(given)
        settings = chain_network.mux_settings(network)
        self.assertEqual(settings["destination.2"], "udp:192.0.2.1:12000 pft fec=2")
        self.assertEqual((settings["destination.1.enabled"], settings["zmq_enabled"]), ("off", "on"))
        self.assertEqual(chain_network.from_settings(settings, {1: ("zmq", "127.0.0.1:9201")}), network)
        one = given["destinations"][0]
        for change, field in (({"zmq_enabled": "on"}, "zmq_enabled"), ({"colour": 1}, "network"),
                              ({"destinations": [{**one, "address": "example.org"}]}, "address"),
                              ({"destinations": [{**one, "id": 17}]}, "destination"),
                              ({"destinations": [{**one, "pft": False}]}, "fec"), ({"destinations": [one, one]}, "destination"),
                              ({"inputs": [{"subchannel": 1, "address": "127.0.0.1", "port": 0}]}, "port")):
            with self.assertRaises(chain_network.NetworkError, msg=str(change)) as refused:
                chain_network.parse(change)
            self.assertEqual(refused.exception.field, field, str(change))

    def test_private_networks_of_the_settings(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "stations.conf"
            path.write_text("private_networks = 192.168.1.0/24, 10.0.0.1\n", encoding="utf-8")
            self.assertIn("10.0.0.1", stations.load_config(path)["private_networks"])
            path.write_text("private_networks = lan\n", encoding="utf-8")
            with self.assertRaises(stations.ConfigError):
                stations.load_config(path)


class Api(unittest.TestCase):
    TOKEN = "test-value-for-the-api-0001"

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        folder = Path(self.temporary.name)
        missing = str(folder / "no-such-program")
        (folder / "stations.conf").write_text(
            f"data_dir = data\nencoder = none\nffmpeg_program = {missing}\nmux_program = {missing}\n", encoding="utf-8")
        self.service = stations.Service(stations.load_config(folder / "stations.conf"))
        self.server = ThreadingHTTPServer(("127.0.0.1", 0), stations.handler_of(self.service, self.TOKEN))
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.service.stop()
        self.temporary.cleanup()

    def ask(self, method, path, value=None, raw=None, token=TOKEN):
        data = raw if raw is not None else None if value is None else json.dumps(value).encode()
        request = urllib.request.Request(f"http://127.0.0.1:{self.server.server_port}{path}", data=data, method=method,
                                         headers={"Authorization": f"Bearer {token}"})
        try:
            with urllib.request.urlopen(request, timeout=10) as response:
                return response.status, response.read()
        except urllib.error.HTTPError as error:
            with error:
                return error.code, error.read()

    def test_add_change_remove_and_the_status(self):
        self.assertEqual(self.ask("GET", "/status", token="wrong")[0], 401)
        status, body = self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a"})
        self.assertEqual(status, 201, body)
        status, body = self.ask("PUT", "/stations/1", {"text": "Hello"})
        self.assertEqual(json.loads(body)["text"], "Hello")
        report = json.loads(self.ask("GET", "/status")[1])
        self.assertFalse(report["on_air_rf"])
        self.assertEqual(report["capacity"], {"used": 72, "total": 864})
        entry = report["stations"][0]
        # No source sounds, so there are no levels: silence that was made here is not shown as a measurement.
        self.assertEqual((entry["on_air"], entry["levels"], entry["label_on_air"]), ("silence", None, "Hello"))
        status, body = self.ask("POST", "/stations", {"name": "Bad", "url": "file:///x"})
        self.assertEqual((status, json.loads(body)["field"]), (400, "url"))
        self.assertEqual(self.ask("POST", "/monitor", {"station": 7})[0], 404)
        self.assertEqual(self.ask("DELETE", "/stations/1")[0], 200)
        self.assertEqual(self.ask("DELETE", "/stations/1")[0], 404)

    def test_the_logo_is_kept_and_only_pictures_are_taken(self):
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a"})
        picture = b"\x89PNG\r\n\x1a\nnot really"
        self.assertEqual(self.ask("PUT", "/stations/1/logo", raw=b"text")[0], 400)
        self.assertEqual(self.ask("PUT", "/stations/1/logo", raw=picture)[0], 200)
        self.assertEqual(self.ask("GET", "/stations/1/logo"), (200, picture))
        self.assertEqual(self.ask("DELETE", "/stations/1/logo")[0], 200)
        self.assertEqual(self.ask("GET", "/stations/1/logo")[0], 404)

    def test_a_whole_multiplex_is_made_and_changed_through_the_api(self):
        status, body = self.ask("PUT", "/ensemble", {"label": "Mi Multiplex", "id": "E1C1", "ecc": "E2"})
        self.assertEqual(status, 200, body)
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a"})
        self.ask("POST", "/stations", {"name": "Two", "url": "http://127.0.0.1:1/b", "codec": "dab", "bitrate_kbps": 128})
        self.assertEqual(self.ask("POST", "/order", {"ids": [2, 1]})[0], 200)
        self.assertEqual(self.ask("POST", "/setups", {"action": "save", "name": "Test"})[0], 200)
        report = json.loads(self.ask("GET", "/status")[1])
        self.assertEqual((report["ensemble"]["label"], report["setup"], report["output"]),
                         ("Mi Multiplex", {"name": "Test", "modified": False}, True))
        self.assertEqual([item["id"] for item in report["stations"]], [2, 1])
        self.assertEqual(self.ask("POST", "/output", {"running": False})[0], 200)
        self.assertFalse(self.service.chain_settings()[2])
        self.assertEqual(self.ask("POST", "/setups", {"action": "new"})[0], 200)
        self.assertEqual(json.loads(self.ask("GET", "/status")[1])["stations"], [])
        self.assertEqual(self.ask("POST", "/setups", {"action": "load", "name": "Test"})[0], 200)
        self.assertEqual(len(json.loads(self.ask("GET", "/status")[1])["stations"]), 2)
        status, body = self.ask("POST", "/setups", {"action": "load", "name": "No"})
        self.assertEqual((status, json.loads(body)["code"]), (400, "setup_missing"))
        status, body = self.ask("POST", "/preview", {"url": "http://127.0.0.1:1/c"})
        self.assertEqual(status, 200, body)
        self.assertIsNone(json.loads(self.ask("GET", "/levels")[1])["preview"]["levels"])
        self.assertEqual(self.ask("POST", "/preview", {})[0], 200)

    def test_the_chain_settings_follow_the_list(self):
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a"})
        self.ask("PUT", "/files", {"eti": True, "edi": True})
        multiplex, settings, active = self.service.chain_settings()
        self.assertTrue(active)
        self.assertIn("component = 1 dab+", multiplex)
        for line in ("source.1 = tcp:127.0.0.1:9002", "mux.eti_file = out.eti", "mux.edi_file = out.edi",
                     "mux.eti_tcp_listen = 127.0.0.1:9101"):
            self.assertIn(line, settings)

    def test_an_external_encoder_is_an_input_of_a_station(self):
        status, body = self.ask("POST", "/stations", {"name": "Out", "external_encoder": "zmq:127.0.0.1:9201"})
        self.assertEqual(status, 201, body)
        report = json.loads(self.ask("GET", "/status")[1])
        entry = report["stations"][0]
        self.assertEqual((entry["on_air"], entry["levels"], entry["external_encoder"]),
                         ("external", None, "zmq:127.0.0.1:9201"))
        self.assertIn({"code": "ZMQ_OFF", "severity": "critical", "station": 1}, report["alarms"])
        self.assertNotIn("source.1", self.service.chain_settings()[1])  # off: it must not stop the whole multiplex
        self.assertEqual(self.ask("PUT", "/network", {"zmq_enabled": True})[0], 200)
        self.assertIn("source.1 = zmq:127.0.0.1:9201", self.service.chain_settings()[1])
        self.assertNotIn("ZMQ_OFF", [alarm["code"] for alarm in json.loads(self.ask("GET", "/status")[1])["alarms"]])
        for path, value in (("/monitor", {"station": 1}), ("/preview", {"station": 1})):
            status, body = self.ask("POST", path, value)
            self.assertEqual((status, json.loads(body)["code"]), (400, "external_audio"), path)
        self.assertEqual(self.ask("GET", "/listen/1")[0], 400)
        for value, code in (("zmq:localhost:1", "external_encoder"), ("tcp:127.0.0.1:9101", "port_taken")):
            status, body = self.ask("PUT", "/stations/1", {"external_encoder": value})
            self.assertEqual((status, json.loads(body)["code"]), (400, code))
        status, body = self.ask("POST", "/stations", {"name": "Two", "external_encoder": "tcp:127.0.0.1:9201"})
        self.assertEqual((status, json.loads(body)["code"]), (400, "port_taken"))
        self.assertEqual(self.ask("PUT", "/stations/1", {"external_encoder": "udp:127.0.0.1:9201"})[0], 200)
        self.assertIn("source.1 = udp:127.0.0.1:9201", self.service.chain_settings()[1])

    def test_network_settings_outputs_and_channel_mode_are_reported(self):
        report = json.loads(self.ask("GET", "/status")[1])
        self.assertNotIn("channel_modes", report)  # no encoder here
        self.assertEqual(report["network"], chain_network.empty())
        self.assertEqual((report["outputs"]["edi_udp"], report["outputs"]["eti_tcp_listen"]), ("", "127.0.0.1:9101"))
        self.assertEqual((report["outputs"]["eti_file"], report["outputs"]["edi_file"]), ("", ""))  # as shipped
        destination = {"id": 1, "kind": "udp", "address": "192.0.2.1", "port": 12000, "enabled": True}
        self.assertEqual(self.ask("PUT", "/network", {"destinations": [destination], "watch_multiplex": True})[0], 200)
        self.assertEqual(json.loads(self.ask("GET", "/status")[1])["outputs"]["edi_udp"], "192.0.2.1:12000")
        settings = self.service.chain_settings()[1]
        for line in ("mux.destination.1 = udp:192.0.2.1:12000", "mux.destination.1.enabled = on", "mux.watch_multiplex = on"):
            self.assertIn(line, settings)
        self.assertEqual(model.Store(self.service.store.path).network, self.service.store.network)
        status, body = self.ask("PUT", "/network", {"inputs": [{"subchannel": 1, "address": "127.0.0.1", "port": 9201}]})
        self.assertEqual((status, json.loads(body)["code"]), (400, "use_station"))
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a"})
        status, body = self.ask("PUT", "/stations/1", {"channel_mode": "mono"})
        self.assertEqual((status, json.loads(body)["code"]), (400, "channel_mode"))

    def test_writing_eti_and_edi_to_files_can_be_switched_off(self):
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a"})
        self.assertEqual(json.loads(self.ask("GET", "/status")[1])["files"], {"eti": False, "edi": False})  # as shipped
        self.assertNotIn("_file = out.", self.service.chain_settings()[1])
        status, body = self.ask("PUT", "/files", {"eti": True, "edi": True})
        self.assertEqual((status, json.loads(body)["files"]), (200, {"eti": True, "edi": True}))
        self.assertIn("mux.eti_file = out.eti", self.service.chain_settings()[1])
        status, body = self.ask("PUT", "/files", {"eti": False})
        self.assertEqual((status, json.loads(body)["files"]), (200, {"eti": False, "edi": True}))
        settings = self.service.chain_settings()[1]
        self.assertNotIn("mux.eti_file", settings)
        self.assertIn("mux.edi_file = out.edi", settings)
        self.assertEqual(self.ask("PUT", "/files", {"edi": False})[0], 200)
        report = json.loads(self.ask("GET", "/status")[1])
        self.assertEqual((report["outputs"]["eti_file"], report["outputs"]["edi_file"]), ("", ""))
        self.assertEqual(report["outputs"]["eti_tcp_listen"], "127.0.0.1:9101")  # the live outputs go on
        self.assertNotIn("_file = out.", self.service.chain_settings()[1])
        self.assertEqual(model.Store(self.service.store.path).files, {"eti": False, "edi": False})
        for value, code in (({"eti": "no"}, "boolean"), ({"wav": True}, "files")):
            status, body = self.ask("PUT", "/files", value)
            self.assertEqual((status, json.loads(body)["code"]), (400, code))
        self.service.store.files = {}
        self.service.config["write_eti_file"] = "on"  # the settings file, when nothing was chosen
        self.assertEqual(self.service.files(), {"eti": True, "edi": False})

    def test_the_general_encoder_is_chosen_from_the_interface_and_kept(self):
        self.assertIn(self.ask("PUT", "/encoder", {"encoder": "odr"})[0], (200,))
        self.assertEqual(json.loads(self.ask("GET", "/status")[1])["encoder"], "odr")
        self.assertEqual(model.Store(self.service.store.path).encoder, "odr")
        self.assertEqual(self.ask("PUT", "/encoder", {"encoder": ""})[0], 200)
        self.assertEqual(json.loads(self.ask("GET", "/status")[1])["encoder"], self.service.config["encoder"])
        for value in ({"encoder": "custom"}, {}, {"encoder": "odr", "other": 1}):
            status, body = self.ask("PUT", "/encoder", value)
            self.assertEqual((status, json.loads(body)["code"]), (400, "encoder"), value)

    def test_the_leveller_is_chosen_for_the_service_and_for_a_station(self):
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a"})
        self.ask("POST", "/stations", {"name": "Two", "url": "http://127.0.0.1:1/b", "leveller": "loudnorm"})
        report = json.loads(self.ask("GET", "/status")[1])
        self.assertEqual((report["leveller"], report["levellers"]), ("synwave", {"synwave": False, "loudnorm": True}))
        self.assertEqual(report["loudness_target"], {"lufs": -23.0, "true_peak_dbtp": -2.0})
        # Ours is not on this computer: loudnorm takes over and says so; a station that asked for loudnorm has no alarm.
        self.assertEqual([item["leveller_in_use"] for item in report["stations"]], ["loudnorm", "loudnorm"])
        self.assertEqual([alarm["station"] for alarm in report["alarms"] if alarm["code"] == "LEVELLER_FALLBACK"], [1])
        self.service.config["leveller_fallback"] = "off"
        self.assertEqual(self.ask("PUT", "/leveller", {"leveller": "loudnorm"})[0], 200)
        self.assertEqual(model.Store(self.service.store.path).leveller, "loudnorm")
        self.assertEqual(self.service.channels[1].leveller_kind, "loudnorm")
        self.assertEqual(self.ask("PUT", "/leveller", {"leveller": ""})[0], 200)
        self.assertEqual(self.service.channels[1].leveller_kind, "")  # no fallback: left as it is
        status, body = self.ask("PUT", "/stations/1", {"loudness": False})
        self.assertEqual(status, 200, body)
        self.assertEqual((self.service.channels[1].leveller_kind, self.service.channels[1].leveller_missing), ("", ""))
        for value in ({"leveller": "other"}, {}, {"leveller": "synwave", "other": 1}):
            status, body = self.ask("PUT", "/leveller", value)
            self.assertEqual((status, json.loads(body)["code"]), (400, "leveller"), value)
        status, body = self.ask("PUT", "/stations/1", {"leveller": "other"})
        self.assertEqual((status, json.loads(body)["code"]), (400, "leveller"))

    def test_every_language_of_the_standard_is_offered_and_taken(self):
        languages = json.loads(self.ask("GET", "/status")[1])["languages"]
        codes = [entry["code"] for entry in languages]
        self.assertEqual(codes, sorted(set(codes)))
        self.assertEqual(codes, [*range(0x2C), 0x40, *range(0x45, 0x80)])
        for tag in ("es", "en", "de", "fr", "it", "pt", "ru", "uk", "ar", "zh", "hi", "ja", "ko", "tr", "el", "he"):
            self.assertIn(tag, [entry["tag"] for entry in languages])
        status, body = self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a", "language": 0x7E})
        self.assertEqual(status, 201, body)
        self.assertIn("language = 7E", self.service.chain_settings()[0])

    def test_only_names_change_without_stopping_the_multiplexer(self):
        class Running:
            def poll(self):
                return None

        stopped = []
        self.service.stop_chain = lambda: stopped.append(True)
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a"})
        self.ask("PUT", "/network", {"watch_multiplex": True})
        multiplex, settings, _ = self.service.chain_settings()
        self.service.chain, self.service.chain_text = Running(), multiplex + settings
        self.service.chain_parts = (settings, stations.organisation(multiplex))
        self.ask("PUT", "/stations/1", {"label": "New name"})
        self.service.chain_due = 0.0
        self.service.supervise_chain()
        self.assertEqual(stopped, [])
        self.assertIn("label = New name", (self.service.data / "chain" / "multiplex.conf").read_text(encoding="utf-8"))
        self.ask("PUT", "/stations/1", {"bitrate_kbps": 64})
        self.service.chain_due = 0.0
        self.service.supervise_chain()
        self.assertEqual(stopped, [True])
        self.service.chain = None

    def test_the_alarms_name_the_source_of_this_moment(self):
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a", "backup_url": "http://127.0.0.1:1/b"})
        channel = self.service.channels[1]
        with self.service.lock:
            # The backup sounds, and the event of the change is not written yet.
            channel.selector.index, channel.selector.decoder = 1, channel.selector._open(1)
            channel.selector.got_audio, channel.on_air = True, "silence"
            codes = [alarm["code"] for alarm in channel.alarms("ok")]
        self.assertIn("BACKUP", codes)


class InstalledFiles(unittest.TestCase):
    """Every module of this folder that an installed program imports is copied by the installers too."""

    def test_the_installers_copy_what_the_programs_import(self):
        tools = ROOT / "tools"
        for installer in ("install_stations.sh", "install_chain.sh"):
            script = (tools / installer).read_text(encoding="utf-8")
            copied = re.search(r"^for name in ([^;]*\.py[^;]*); do$", script, re.MULTILINE).group(1).split()
            for name in copied:
                wanted = re.findall(r"^(?:import|from) (\w+)", (tools / name).read_text(encoding="utf-8"), re.MULTILINE)
                for module in wanted:
                    if (tools / f"{module}.py").is_file():
                        self.assertIn(f"{module}.py", copied, f"{installer}: {name} imports {module}")


class Capabilities(unittest.TestCase):
    def test_what_each_encoder_takes_and_the_model_of_ours(self):
        ours, odr = stations.capabilities({"synwave": True, "odr": False}, "synwave")
        self.assertEqual((ours["id"], ours["installed"], ours["default"]), ("synwave", True, True))
        self.assertEqual((odr["id"], odr["installed"], odr["default"]), ("odr", False, False))
        self.assertEqual(max(ours["codecs"]["dab+"]["channel_modes"]["mono"]), 192)
        self.assertEqual(max(odr["codecs"]["dab+"]["channel_modes"]["mono"]), 144)
        self.assertEqual([option["field"] for option in ours["options"]], ["psy_model"])
        self.assertEqual(odr["options"], [])
        item = model.station({"name": "One", "url": "http://example.org/1", "psy_model": "tuned"}, 1)
        self.assertIn("psy_model = tuned\n", stations.native_settings(stations.DEFAULTS, item))
        self.assertNotIn("psy_model", stations.native_settings(stations.DEFAULTS, {**item, "psy_model": ""}))
        with self.assertRaises(model.StationError):
            model.station({"name": "One", "url": "http://example.org/1", "psy_model": "other"}, 1)


if __name__ == "__main__":
    unittest.main()
