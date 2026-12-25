#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/e2e_stations.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Ten streaming stations end to end with the real programs on one Linux computer: ffmpeg, synwave-encoderd (ODR-AudioEnc
and ODR-PadEnc for one station and for an external encoder), synwave-muxd and the station service. The streams are tones of this test served on the loopback address with stream titles;
one is cut to see the backup address, the silence and the way back. The ETI is read back with SYNWAVE-TOOLS: every
sub-channel, its DAB+ super frames, its label and a slide. No radio. The workflow `Stations` runs it:

    python3 tests/e2e_stations.py --muxd M --tools SYNWAVE-TOOLS/src
"""
from __future__ import annotations

import argparse
import array
import io
import json
import os
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
API = "http://127.0.0.1:8480"
ETI_PORT = 9101
COUNT = 10
DOWN: set = set()  # mounts that are cut


def fail(message: str) -> None:
    print(f"STATIONS=FAIL {message}")
    sys.exit(1)


class Radio(BaseHTTPRequestHandler):
    """An Icecast style stream: /main/N and /backup/N repeat a tone at its own pace, with a title every 8000 bytes."""

    sounds: dict = {}

    def log_message(self, *args) -> None:
        pass

    def do_GET(self) -> None:
        _, kind, number = self.path.split("/")
        if self.path in DOWN:
            self.send_error(404)
            return
        number = int(number)  # it goes into a header of the answer
        sound = self.sounds[number]
        self.send_response(200)
        self.send_header("Content-Type", "audio/mpeg")
        self.send_header("icy-name", f"Test stream {number}")
        self.send_header("icy-metaint", "8000")
        self.end_headers()
        title = f"StreamTitle='Artist {number} - Song of {kind} {number}';".encode()
        block = bytes([(len(title) + 15) // 16]) + title + bytes(-len(title) % 16)
        at, sent, started = 0, 0, time.monotonic()
        try:
            while self.path not in DOWN:
                piece = (sound[at:] + sound)[:8000]
                at = (at + 8000) % len(sound)
                self.wfile.write(piece + block)
                sent += len(piece)
                time.sleep(max(0.0, sent / 16000.0 - 3.0 - (time.monotonic() - started)))  # 128 kbit/s, 3 s ahead
        except OSError:
            pass


def call(method: str, path: str, value=None, raw=None, token: str = ""):
    data = raw if raw is not None else None if value is None else json.dumps(value).encode()
    request = urllib.request.Request(API + path, data=data, method=method, headers={"Authorization": f"Bearer {token}"})
    with urllib.request.urlopen(request, timeout=10) as response:
        body = response.read()
    return json.loads(body)


def wait_for(token: str, condition, what: str, seconds: float = 90):
    end = time.monotonic() + seconds
    report = None
    while time.monotonic() < end:
        try:
            report = call("GET", "/status", token=token)
            if condition(report):
                return report
        except (OSError, ValueError):
            pass
        time.sleep(0.5)
    fail(f"{what}: {json.dumps(report)}")


def station_of(report: dict, ident: int) -> dict:
    return next(item for item in report["stations"] if item["id"] == ident)


def all_on_air(report: dict) -> bool:
    return (report["chain"]["state"] == "running" and len(report["stations"]) == COUNT and not report["alarms"]
            and all(item["on_air"] == "main" and item["mux_input"] == "ok" and item["levels"]["peak_l"] > -40
                    and item["title"] for item in report["stations"]))


def take_eti(seconds: float) -> bytes:
    with socket.create_connection(("127.0.0.1", ETI_PORT), timeout=10) as handle:
        data = bytearray()
        wanted = int(seconds / 0.024) * 6144
        while len(data) < wanted:
            piece = handle.recv(65536)
            if not piece:
                fail("the ETI port closed")
            data += piece
    return bytes(data[:wanted])


def check_channel_modes() -> None:
    """What the real ODR-AudioEnc makes of each channel mode, read from the headers of what it writes: parametric stereo
    only when it was chosen."""
    import random
    import station_model as model
    import synwave_stations as stations

    noise = random.Random(1)
    sound = bytes(noise.getrandbits(8) if at % 2 == 0 else noise.getrandbits(4) for at in range(48000 * 4 * 4))
    mono = stations.downmix(sound)
    # (codec, mode, bit rate) and what the header says: (SBR, stereo core, PS) for DAB+, the mode bits for Layer II.
    cases = [("dab+", "stereo", 32, (1, 1, 0)), ("dab+", "stereo", 48, (1, 1, 0)), ("dab+", "stereo", 96, (0, 1, 0)),
             ("dab+", "mono", 32, (1, 0, 0)), ("dab+", "parametric_stereo", 32, (1, 0, 1)),
             ("dab", "stereo", 128, 0), ("dab", "joint_stereo", 128, 1), ("dab", "dual_mono", 128, 2), ("dab", "mono", 96, 3)]
    for codec, mode, bitrate, expected in cases:
        item = model.station({"name": "Mode", "url": "http://example.org/a", "codec": codec, "channel_mode": mode,
                              "bitrate_kbps": bitrate}, 1)
        command = stations.encoder_commands(dict(stations.DEFAULTS, encoder="odr"), item, Path("."))[0]
        for option in ("-e", "-p", "-P"):  # to a file and without programme data
            at = command.index(option)
            del command[at:at + 2]
        with tempfile.TemporaryDirectory() as folder:
            target = Path(folder) / "out.bin"
            done = subprocess.run(command + ["-o", str(target)], input=mono if mode == "mono" else sound,
                                  capture_output=True, timeout=60)
            data = target.read_bytes() if target.is_file() else b""
        size = bitrate * 15 if codec == "dab+" else bitrate * 3  # a super frame of 120 ms, a frame of 24 ms
        if len(data) < 4 * size:
            fail(f"{codec} {mode} {bitrate}: {len(data)} bytes; {done.stderr[-2000:]!r}")
        last = data[(len(data) // size - 2) * size:][:size]
        if codec == "dab+":
            found = ((last[2] >> 5) & 1, (last[2] >> 4) & 1, (last[2] >> 3) & 1)
        else:
            found = last[3] >> 6 if last[0] == 0xFF else None
        if found != expected:
            fail(f"{codec} {mode} {bitrate} kbit/s: the header says {found}, expected {expected}")
        print(f"channel mode {codec} {mode} {bitrate} kbit/s: {found}")


def check_certificates(token: str, folder: Path) -> None:
    """https with a certificate that nobody signed, as a stream and as an HLS list read by the real ffmpeg: silent with
    the check on, heard with the switch of the station off."""
    from functools import partial
    from http.server import SimpleHTTPRequestHandler

    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=127.0.0.1",
                    "-addext", "subjectAltName=IP:127.0.0.1", "-keyout", str(folder / "key.pem"), "-out",
                    str(folder / "cert.pem")], check=True, capture_output=True)
    web = folder / "web"
    web.mkdir()
    subprocess.run(["ffmpeg", "-loglevel", "error", "-i", str(folder / "tone1.mp3"), "-c:a", "aac", "-f", "hls",
                    "-hls_time", "2", "-hls_playlist_type", "vod", str(web / "list.m3u8")], check=True)
    (web / "tone.mp3").write_bytes((folder / "tone1.mp3").read_bytes())

    class Files(SimpleHTTPRequestHandler):
        def log_message(self, *args) -> None:
            pass

    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(folder / "cert.pem", folder / "key.pem")
    server = ThreadingHTTPServer(("127.0.0.1", 0), partial(Files, directory=str(web)))
    server.daemon_threads = True
    server.socket = context.wrap_socket(server.socket, server_side=True)
    server.handle_error = lambda *args: None
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base = f"https://127.0.0.1:{server.server_port}"
    try:
        for name, state in (("tone.mp3", "off"), ("list.m3u8", "off")):
            call("POST", "/preview", {"url": f"{base}/{name}"}, token=token)
            wait_for(token, lambda r: r["preview"] and r["preview"]["certificate_refused"]
                     and r["preview"]["on_air"] == "silence", f"{name}: a bad certificate was not refused")
            call("POST", "/preview", {"url": f"{base}/{name}", "tls_verify": False}, token=token)
            wait_for(token, lambda r: r["preview"] and r["preview"]["tls"] == state and r["preview"]["levels"]
                     and r["preview"]["levels"]["peak_l"] > -40, f"{name}: not heard with the check off")
        call("POST", "/preview", {}, token=token)
        print("https: a bad certificate is refused; with the switch of the station off the stream and HLS are heard")
    finally:
        server.shutdown()
        server.server_close()


def check_external_and_network(token: str, folder: Path) -> None:
    """An encoder of the user over ZeroMQ, a further EDI destination and a change of names without a restart."""
    receiver = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    receiver.bind(("127.0.0.1", 12000))
    receiver.settimeout(10)
    call("PUT", "/network", {"zmq_enabled": True, "watch_multiplex": True, "destinations": [
        {"id": 1, "kind": "udp", "address": "127.0.0.1", "port": 12000, "enabled": True}]}, token=token)
    added = call("POST", "/stations", {"name": "External", "external_encoder": "zmq:127.0.0.1:9301", "bitrate_kbps": 64},
                 token=token)
    encoder = subprocess.Popen(["odr-audioenc", "-i", "-", "-f", "raw", "-b", "64", "-r", "48000", "-c", "2", "--sbr",
                                "-o", "tcp://127.0.0.1:9301"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL)

    def feed() -> None:
        due = time.monotonic()
        try:
            while encoder.poll() is None:
                encoder.stdin.write(bytes(4608))  # 24 ms
                encoder.stdin.flush()
                due += 0.024
                time.sleep(max(0.0, due - time.monotonic()))
        except OSError:
            pass

    threading.Thread(target=feed, daemon=True).start()
    try:
        report = wait_for(token, lambda r: r["chain"]["state"] == "running" and r["chain"]["frames"] > 300
                          and station_of(r, added["id"])["mux_input"] == "ok", "the external encoder does not arrive")
        print(f"external encoder over ZeroMQ: {station_of(report, added['id'])['on_air']}, input ok")
        if not receiver.recv(65536).startswith(b"AF"):
            fail("no EDI at the further destination")
        before = report["chain"]["frames"]
        call("PUT", "/stations/2", {"label": "Live label"}, token=token)
        time.sleep(5)
        after = call("GET", "/status", token=token)["chain"]["frames"]
        mux = json.loads((folder / "out" / "statistics.json").read_text(encoding="utf-8"))["mux"]
        if after <= before or mux.get("multiplex_updates", 0) < 1:
            fail(f"the label was not taken while running: frames {before} then {after}, {mux.get('multiplex_updates')}")
        print(f"live label change: frames {before} then {after}; further EDI destination received")
    finally:
        encoder.kill()
        encoder.wait(10)
        receiver.close()


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--muxd", required=True)
    parser.add_argument("--tools", required=True)
    parser.add_argument("--leveller", default="/opt/synwave/dab/libsynwave-leveller.so")  # the installed one
    options = parser.parse_args()
    sys.path.insert(0, str(Path(options.tools).resolve()))
    from synwave_tools import decoder

    check_channel_modes()
    folder = Path(tempfile.mkdtemp(prefix="synwave_stations_"))
    for number in range(1, COUNT + 1):
        target = folder / f"tone{number}.mp3"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i",
                        f"sine=frequency={200 + number * 70}:sample_rate=48000:duration=20", "-ac", "2", "-b:a", "128k",
                        "-write_xing", "0", "-id3v2_version", "0", str(target)], check=True)
        Radio.sounds[number] = target.read_bytes()
    radio = ThreadingHTTPServer(("127.0.0.1", 0), Radio)
    radio.daemon_threads = True
    threading.Thread(target=radio.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{radio.server_port}"

    player = folder / "player.py"  # stands for aplay: keeps what would be played
    player.write_text("#!/usr/bin/env python3\nimport sys\nwith open(sys.argv[0] + '.pcm', 'ab') as out:\n"
                      "    while True:\n        piece = sys.stdin.buffer.read1(4096)\n        if not piece:\n"
                      "            break\n        out.write(piece)\n        out.flush()\n", encoding="utf-8")
    player.chmod(0o755)
    entries = [{"id": n, "name": f"Test Radio {n}", "url": f"{base}/main/{n}", "backup_url": f"{base}/backup/{n}",
                "sbr": n == 2,  # at 96 kbit/s the encoder uses SBR only when told to
                "encoder": "odr" if n == 9 else ""}  # ours is the one of the service; one station asks for the other
               for n in range(1, COUNT + 1)]
    (folder / "seed.json").write_text(json.dumps({"stations": entries}), encoding="utf-8")
    (folder / "stations.conf").write_text(
        f"data_dir = out\nseed_file = seed.json\nmux_program = {Path(options.muxd).resolve()}\n"
        f"monitor_program = {player}\nstall_s = 4\nretry_s = 3\nretry_max_s = 10\nprobe_s = 5\nprobe_max_s = 10\n"
        "private_networks = 127.0.0.1\nwrite_edi_file = on\n"  # the EDI file is read below
        f"leveller_library = {Path(options.leveller).resolve()}\n", encoding="utf-8")
    service = subprocess.Popen([sys.executable, str(ROOT / "tools" / "synwave_stations.py"), "--config",
                                str(folder / "stations.conf")])
    try:
        end = time.monotonic() + 10
        while not (folder / "out" / "api-token").is_file() and time.monotonic() < end:
            time.sleep(0.1)
        token = (folder / "out" / "api-token").read_text().strip()

        picture = folder / "logo.png"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i", "color=red:size=400x400:duration=1",
                        "-frames:v", "1", str(picture)], check=True)
        wait_for(token, lambda r: len(r["stations"]) == COUNT, "the seed list was not loaded")
        call("PUT", "/stations/1/logo", raw=picture.read_bytes(), token=token)
        report = wait_for(token, all_on_air, "not all ten stations are on air")
        print(f"ten stations on air, {report['capacity']['used']} capacity units, levels of 1: "
              f"{station_of(report, 1)['levels']}")

        request = urllib.request.Request(API + "/listen/2", headers={"Authorization": f"Bearer {token}"})
        with urllib.request.urlopen(request, timeout=10) as response:
            sound = response.read(192000)
        samples = array.array("h", sound)
        if max(samples) < 500:
            fail("the audio to listen to is silent")
        call("POST", "/monitor", {"station": 3}, token=token)
        time.sleep(4)
        call("POST", "/monitor", {"station": None}, token=token)
        report = wait_for(token, all_on_air, "not all ten stations are on air")
        used = {item["id"]: item["encoder_in_use"] for item in report["stations"]}
        if used != {n: "odr" if n == 9 else "synwave" for n in range(1, COUNT + 1)}:
            fail(f"encoders in use: {used}; alarms {report['alarms']}")
        print(f"encoders: {used}")
        levelled = {item["leveller_in_use"] for item in report["stations"]}
        if levelled != {"synwave"}:
            fail(f"levellers in use: {levelled}; alarms {report['alarms']}")
        played = (folder / "player.py.pcm").read_bytes()
        if len(played) < 300000:
            fail(f"the audio output got {len(played)} bytes")
        print(f"listen: {len(sound)} bytes; audio output: {len(played)} bytes")

        time.sleep(20)  # the label and the slide are carried in the PAD
        eti = take_eti(25)
        seen: dict = {}  # X-PAD application types of sub-channel 1, to say what arrived if the slide does not
        from synwave_tools import pad as pad_module
        sub_field = pad_module.PadDecoder._sub_field

        def counted(self, application, data):
            seen[(application, len(data))] = seen.get((application, len(data)), 0) + 1
            sub_field(self, application, data)

        pad_module.PadDecoder._sub_field = counted
        for ident in range(1, COUNT + 1):
            data, bitrate, transport = decoder.subchannel_of_eti(io.BytesIO(eti), ident)
            if transport["errors"] or bitrate != 96:
                fail(f"ETI of sub-channel {ident}: {transport['errors']} errors, {bitrate} kbit/s {transport['issues']}")
            seen.clear()
            found, _, pads = decoder.decode(data, bitrate)
            labels = [label["text"] for label in pads.labels]
            if found["audio"].get("sbr") is not (ident == 2) or found["audio"].get("ps"):
                fail(f"SBR of sub-channel {ident}: {found['audio']}")
            if found["counts"]["superframes"] < 80 or found["counts"]["access_unit_crc_errors"]:
                fail(f"DAB+ of sub-channel {ident}: {found['counts']} {found['issues']}")
            if f"Artist {ident} - Song of main {ident}" not in labels:
                fail(f"label of sub-channel {ident}: {labels} {found['pad']}")
            if ident == 1:
                if not pads.slides:
                    slides = folder / "out" / "run" / "station_1" / "slides"
                    files = [(item.name, item.stat().st_size) for item in slides.iterdir()]
                    fail(f"no slide in sub-channel 1: {pads.errors} {found['pad']}; (application, bytes): {sorted(seen.items())}; "
                         f"slides folder: {files}")
                print(f"slide received: {len(pads.slides[0]['data'])} bytes")
            print(f"sub-channel {ident}: {found['counts']['superframes']} super frames, label '{labels[-1]}'")
        (folder / "sample.eti").write_bytes(eti)
        environment = dict(os.environ, PYTHONPATH=str(Path(options.tools).resolve()))
        for module, name in (("synwave_tools.eti", "sample.eti"), ("synwave_tools.edi", "out/chain/out.edi")):
            done = subprocess.run([sys.executable, "-m", module, str(folder / name)], env=environment,
                                  capture_output=True, text=True)
            print(done.stdout[-3000:])
            if done.returncode != 0:
                fail(f"{module} refused {name}: {done.stderr}")

        DOWN.add("/main/4")
        report = wait_for(token, lambda r: station_of(r, 4)["on_air"] == "backup", "no backup address")
        if {"code": "BACKUP", "severity": "warning", "station": 4} not in report["alarms"]:
            fail(f"no backup warning: {report['alarms']}")
        DOWN.add("/backup/4")
        report = wait_for(token, lambda r: any(a["code"] == "SILENCE" and a["station"] == 4 for a in r["alarms"]),
                          "no silence alarm")
        if station_of(report, 4)["mux_input"] != "ok":
            fail(f"a station in silence no longer feeds the multiplexer: {station_of(report, 4)}")
        DOWN.clear()
        wait_for(token, all_on_air, "the main address did not come back")
        print("stream cut: backup, silence with alarm and back")

        call("DELETE", "/stations/10", token=token)
        wait_for(token, lambda r: len(r["stations"]) == 9 and r["chain"]["state"] == "running"
                 and all(item["mux_input"] == "ok" for item in r["stations"]), "the multiplex without station 10")
        call("POST", "/stations", {"name": "Test Radio 10", "url": f"{base}/main/10"}, token=token)
        wait_for(token, all_on_air, "station 10 did not come back")
        print("station removed and added again")

        # A person changes the multiplex: its name, a DAB (MPEG Layer II) station, the order; saves it, empties it, loads it.
        call("PUT", "/ensemble", {"label": "Edited mux", "id": "E1C1", "ecc": "E2"}, token=token)
        call("PUT", "/stations/1", {"codec": "dab", "bitrate_kbps": 128}, token=token)
        call("POST", "/order", {"ids": [2, 1, *range(3, COUNT + 1)]}, token=token)
        wait_for(token, lambda r: r["ensemble"]["label"] == "Edited mux" and all_on_air(r), "the edited multiplex is not on air")
        time.sleep(5)
        data, bitrate, transport = decoder.subchannel_of_eti(io.BytesIO(take_eti(3)), 1)
        if transport["errors"] or bitrate != 128 or not any(data):
            fail(f"DAB audio of sub-channel 1: {transport['errors']} errors, {bitrate} kbit/s {transport['issues']}")
        print(f"DAB (Layer II) sub-channel at {bitrate} kbit/s, {len(data)} bytes")
        call("POST", "/setups", {"action": "save", "name": "Bench"}, token=token)
        call("POST", "/output", {"running": False}, token=token)
        wait_for(token, lambda r: r["output"] is False and not r["alarms"]
                 and all(item["levels"] and item["levels"]["peak_l"] > -40 for item in r["stations"]),
                 "with the output stopped the streams are not measured")
        call("POST", "/setups", {"action": "new"}, token=token)
        wait_for(token, lambda r: not r["stations"], "the multiplex was not emptied")
        call("POST", "/preview", {"url": f"{base}/main/5"}, token=token)
        wait_for(token, lambda r: r["preview"] and r["preview"]["levels"] and r["preview"]["levels"]["peak_l"] > -40,
                 "no levels of the stream under test")
        call("POST", "/preview", {}, token=token)
        call("POST", "/setups", {"action": "load", "name": "Bench"}, token=token)
        call("POST", "/output", {"running": True}, token=token)
        wait_for(token, lambda r: all_on_air(r) and r["setup"] == {"name": "Bench", "modified": False},
                 "the saved multiplex did not come back")
        print("ensemble, DAB station, order, save, stop, empty, preview, load and start")
        check_certificates(token, folder)
        check_external_and_network(token, folder)
    finally:
        service.terminate()
        try:
            service.wait(30)
        except subprocess.TimeoutExpired:
            service.kill()
    print("STATIONS=PASS")


if __name__ == "__main__":
    main()
