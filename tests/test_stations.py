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
import io
import json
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

import station_audio as audio  # noqa: E402
import station_model as model  # noqa: E402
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
        config = dict(stations.DEFAULTS)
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
        config = dict(stations.DEFAULTS)
        encoder, padder = stations.encoder_commands(config, item, Path("run"))
        self.assertEqual(encoder[0], "odr-audioenc")
        self.assertIn("tcp://127.0.0.1:9003", encoder)
        self.assertEqual(encoder[encoder.index("-b") + 1], "96")
        self.assertEqual(padder[0], "odr-padenc")
        self.assertEqual(padder[padder.index("-o") + 1], encoder[encoder.index("-P") + 1])
        config.update(encoder="custom", encoder_command="mine --rate {bitrate} --to {port}")
        self.assertEqual(stations.encoder_commands(config, item, Path("run")), (["mine", "--rate", "96", "--to", "9003"], None))

    def test_sbr_is_off_as_shipped_and_reaches_an_encoder_that_can_take_it(self):
        config = dict(stations.DEFAULTS)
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
        multiplex, settings, active = self.service.chain_settings()
        self.assertTrue(active)
        self.assertIn("component = 1 dab+", multiplex)
        for line in ("source.1 = tcp:127.0.0.1:9002", "mux.eti_file = out.eti", "mux.edi_file = out.edi",
                     "mux.eti_tcp_listen = 127.0.0.1:9101"):
            self.assertIn(line, settings)

    def test_the_alarms_name_the_source_of_this_moment(self):
        self.ask("POST", "/stations", {"name": "One", "url": "http://127.0.0.1:1/a", "backup_url": "http://127.0.0.1:1/b"})
        channel = self.service.channels[1]
        with self.service.lock:
            # The backup sounds, and the event of the change is not written yet.
            channel.selector.index, channel.selector.decoder = 1, channel.selector._open(1)
            channel.selector.got_audio, channel.on_air = True, "silence"
            codes = [alarm["code"] for alarm in channel.alarms("ok")]
        self.assertIn("BACKUP", codes)


if __name__ == "__main__":
    unittest.main()
