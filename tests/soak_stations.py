#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/soak_stations.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Ten streaming stations for a long time with sources that fail now and then, on one Linux computer with the real programs.

The sources are tones of this test on the loopback address: MP3 and AAC with ICY titles in several character sets, Ogg
Vorbis and Opus with comments, live HLS over HTTPS with a certificate of its own, a redirection, a .pls with a dead first
entry, an .m3u to a server whose clock is off, a source that goes silent and an old "ICY 200 OK" server with a fallback file.
They drop connections, answer errors, stall and send silence in turns; a second loopback address stands for a machine of the
internal network and must never be asked. At the end every station has to be back, the multiplex must have gone out without
a hole, and the processes and their memory must not have grown. The CPU time and the memory are measured from /proc.
No radio. The workflow `Soak` runs it:

    python3 tests/soak_stations.py --muxd M --minutes 30
"""
from __future__ import annotations

import argparse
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
API = "http://127.0.0.1:8480"
FRAME_BYTES = 6144
SETTLE_S = 180  # the last part runs without faults
TICKS = os.sysconf("SC_CLK_TCK")
SOUNDS: dict = {}
SEGMENTS: list = []
INSIDE: list = []  # requests that reached the "internal" machine
STARTED = time.monotonic()
FAULTS_UNTIL = [0.0]
TITLES = {1: ("cp1252", "Se\u00f1or \u201cUno\u201d \u2013 Caf\u00e9 {n}"), 2: ("utf-8", "Bj\u00f6rk \u2019{n}\u2019 \U0001f3b5"),
          6: ("latin-1", "Ni\u00f1a {n}"), 7: ("utf-8", "\u0414\u0438\u043c\u0430 {n}"), 8: ("utf-8", "AC&amp;DC {n}"),
          9: ("utf-8", "Nine {n}"), 10: ("utf-8", "Ten {n}")}


def fail(message: str) -> None:
    print(f"SOAK=FAIL {message}")
    sys.exit(1)


def fault(period: float, length: float, offset: float) -> bool:
    """Whether a fault of this cycle is on now."""
    now = time.monotonic()
    return now < FAULTS_UNTIL[0] and (now - STARTED + offset) % period < length and now - STARTED > 60


class Quiet(BaseHTTPRequestHandler):
    def log_message(self, *args) -> None:
        pass

    def answer(self, status: int, kind: str = "text/plain", body: bytes = b"", more=()) -> None:
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        for key, value in more:
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)

    def stream(self, sound: bytes, kind: str, number: int, rate: float = 1.0, loop: bool = True, silent=lambda: False,
               quiet: bytes = b"", cut=lambda: False, stall=lambda: False, old: bool = False) -> None:
        """A live stream of `sound` (about 16000 bytes each second) at `rate` times real time."""
        icy = self.headers.get("Icy-MetaData") == "1" and number in TITLES
        if old:
            self.wfile.write(b"ICY 200 OK\r\n")
        else:
            self.send_response(200)
        self.send_header("Content-Type", kind)
        if icy:
            self.send_header("icy-name", f"Source {number}")
            self.send_header("icy-metaint", "8000")
        self.end_headers()
        at, sent, started, piece_count = 0, 0, time.monotonic(), 0
        try:
            while not cut():
                if stall():
                    time.sleep(1)
                    started += 1
                    continue
                source = quiet if silent() and quiet else sound
                if not loop and at >= len(source):
                    return
                piece = source[at % len(source): at % len(source) + 4000]
                at += len(piece)
                piece_count += 1
                if icy:
                    # The metadata comes after every 8000 bytes of audio, whatever the pieces are.
                    self.icy_left = getattr(self, "icy_left", 8000)
                    while len(piece) >= self.icy_left:
                        self.wfile.write(piece[: self.icy_left])
                        piece = piece[self.icy_left:]
                        encoding, title = TITLES[number]
                        text = f"StreamTitle='{title.format(n=piece_count // 40)}';".encode(encoding, "replace")
                        self.wfile.write(bytes([(len(text) + 15) // 16]) + text + bytes(-len(text) % 16))
                        self.icy_left = 8000
                    self.icy_left -= len(piece)
                self.wfile.write(piece)
                sent += 4000
                time.sleep(max(0.0, sent / (16000.0 * rate) - 3.0 - (time.monotonic() - started)))
        except OSError:
            pass


class Radio(Quiet):
    def do_GET(self) -> None:
        name = self.path.strip("/")
        if name == "mp3":  # 1: drops the connection
            self.stream(SOUNDS["mp3"], "audio/mpeg", 1, cut=lambda: fault(97, 5, 0))
        elif name == "aac":  # 2: answers 404 for a while
            if fault(131, 25, 30):
                return self.answer(404)
            self.stream(SOUNDS["aac"], "audio/aac", 2, cut=lambda: fault(131, 25, 30))
        elif name == "vorbis":  # 3: ends after each file
            self.stream(SOUNDS["vorbis"], "application/ogg", 3, loop=False)
        elif name == "opus":  # 4: ends after each file
            self.stream(SOUNDS["opus"], "audio/ogg", 4, loop=False)
        elif name == "moved":  # 6: a redirection to a stream that stalls without closing
            self.answer(302, more=(("Location", "/moved2"),))
        elif name == "moved2":
            self.stream(SOUNDS["mp3"], "audio/mpeg", 6, stall=lambda: fault(113, 20, 60))
        elif name == "list.pls":  # 7: the first entry is dead
            self.answer(200, "audio/x-scpls", b"[playlist]\nFile1=/dead\nFile2=/mp3b\nNumberOfEntries=2\n")
        elif name == "mp3b":
            self.stream(SOUNDS["mp3"], "audio/mpeg", 7, cut=lambda: fault(149, 5, 20))
        elif name == "list.m3u":  # 8: a server whose clock is off
            self.answer(200, "audio/x-mpegurl", b"#EXTM3U\n#EXTINF:-1,drifting\n/drift\n")
        elif name == "drift":
            self.stream(SOUNDS["mp3"], "audio/mpeg", 8, rate=1.001)
        elif name == "silent":  # 9: sends silence for a while
            self.stream(SOUNDS["mp3"], "audio/mpeg", 9, silent=lambda: fault(127, 30, 50), quiet=SOUNDS["quiet"])
        elif name == "to-inside":  # the backup of 9 points into the "internal network"
            self.answer(302, more=(("Location", f"http://127.0.0.2:{self.server.inside_port}/admin"),))
        elif name == "old":  # 10: an old server that goes away altogether
            if fault(163, 40, 100):
                return self.answer(503)
            self.stream(SOUNDS["mp3"], "audio/mpeg", 10, old=True, cut=lambda: fault(163, 40, 100))
        elif name == "inside.m3u8":  # a playlist of the internet whose segments are inside
            segment = f"http://127.0.0.2:{self.server.inside_port}/segment.ts"
            self.answer(200, "application/vnd.apple.mpegurl",
                        f"#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4,\n{segment}\n#EXT-X-ENDLIST\n".encode())
        else:
            self.answer(404)


class Hls(Quiet):
    def do_GET(self) -> None:
        name = self.path.strip("/")
        if fault(139, 30, 75):  # 5: the server of the segments fails
            return self.answer(503)
        if name == "live.m3u8":
            newest = int((time.monotonic() - STARTED) / 4)
            lines = ["#EXTM3U", "#EXT-X-VERSION:3", "#EXT-X-TARGETDURATION:4", f"#EXT-X-MEDIA-SEQUENCE:{newest}"]
            for number in range(newest, newest + 4):
                if number % len(SEGMENTS) == 0:
                    lines.append("#EXT-X-DISCONTINUITY")
                lines += ["#EXTINF:4.0,", f"s{number}.ts"]
            return self.answer(200, "application/vnd.apple.mpegurl", ("\n".join(lines) + "\n").encode())
        if name.startswith("s") and name.endswith(".ts") and name[1:-3].isdigit():
            number = int(name[1:-3])
            return self.answer(200, "video/mp2t", SEGMENTS[number % len(SEGMENTS)])
        self.answer(404)


class Inside(Quiet):
    def do_GET(self) -> None:
        INSIDE.append(self.path)
        self.answer(200, "audio/mpeg", SOUNDS["mp3"][:65536])


def serve(address: str, handler, context=None) -> int:
    server = ThreadingHTTPServer((address, 0), handler)
    server.daemon_threads = True
    server.handle_error = lambda request, client: None
    if context is not None:
        server.socket = context.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    handler.server_instance = server
    return server.server_port


def make_sounds(folder: Path) -> None:
    def ffmpeg(*arguments) -> None:
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", *arguments], check=True)

    def tone(frequency: int, seconds: int) -> list:
        return ["-f", "lavfi", "-i", f"sine=frequency={frequency}:sample_rate=48000:duration={seconds}", "-ac", "2"]

    for name, frequency, seconds, codec in (
            ("mp3", 440, 30, ["-b:a", "128k", "-write_xing", "0", "-id3v2_version", "0", "-f", "mp3"]),
            ("aac", 550, 30, ["-c:a", "aac", "-b:a", "128k", "-f", "adts"]),
            ("vorbis", 660, 100, ["-c:a", "libvorbis", "-b:a", "128k", "-metadata", "title=Ogg", "-metadata",
                                  "artist=Vorbis", "-f", "ogg"]),
            ("opus", 770, 80, ["-c:a", "libopus", "-b:a", "128k", "-metadata", "title=Ogg", "-metadata", "artist=Opus",
                               "-f", "ogg"])):
        target = folder / name
        ffmpeg(*tone(frequency, seconds), *codec, str(target))
        SOUNDS[name] = target.read_bytes()
    ffmpeg("-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo", "-t", "30", "-b:a", "128k", "-write_xing", "0",
           "-id3v2_version", "0", "-f", "mp3", str(folder / "quiet"))
    SOUNDS["quiet"] = (folder / "quiet").read_bytes()
    ffmpeg(*tone(880, 20), "-c:a", "aac", "-b:a", "96k", "-f", "segment", "-segment_time", "4", str(folder / "seg%d.ts"))
    SEGMENTS.extend((folder / f"seg{n}.ts").read_bytes() for n in range(5))


def processes(parent: int) -> dict:
    """pid -> (name, CPU seconds, resident bytes, state) of a process and everything it started."""
    found: dict = {}
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit():
            continue
        try:
            text = (entry / "stat").read_text()
        except OSError:
            continue
        name = text[text.index("(") + 1: text.rindex(")")]
        fields = text[text.rindex(")") + 2:].split()
        found[int(entry.name)] = (int(fields[1]), name, (int(fields[11]) + int(fields[12])) / TICKS,
                                  int(fields[21]) * os.sysconf("SC_PAGE_SIZE"), fields[0])
    family = {parent}
    while True:
        more = {pid for pid, row in found.items() if row[0] in family} - family
        if not more:
            break
        family |= more
    return {pid: found[pid][1:] for pid in family if pid in found}


def call(method: str, path: str, value=None, token: str = ""):
    data = None if value is None else json.dumps(value).encode()
    request = urllib.request.Request(API + path, data=data, method=method, headers={"Authorization": f"Bearer {token}"})
    with urllib.request.urlopen(request, timeout=20) as response:
        return json.loads(response.read())


class Eti(threading.Thread):
    """Counts the frames of the live ETI output, and the longest time without one."""

    def __init__(self):
        super().__init__(daemon=True)
        self.bytes, self.longest, self.first, self.stopped, self.closed = 0, 0.0, None, False, 0

    def run(self) -> None:
        last = None
        while not self.stopped:
            try:
                with socket.create_connection(("127.0.0.1", 9101), timeout=5) as link:
                    while not self.stopped:
                        piece = link.recv(65536)
                        if not piece:
                            break
                        now = time.monotonic()
                        if last is not None:
                            self.longest = max(self.longest, now - last)
                        else:
                            self.first = now
                        last = now
                        self.bytes += len(piece)
                if not self.stopped:  # closed by the service, not by the end of this test
                    self.closed += 1
            except OSError:
                time.sleep(0.5)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--muxd", required=True)
    parser.add_argument("--minutes", type=float, default=15)
    parser.add_argument("--leveller", default="/opt/synwave/dab/libsynwave-leveller.so")  # the installed one
    options = parser.parse_args()
    seconds = max(options.minutes * 60, SETTLE_S + 240)

    folder = Path(tempfile.mkdtemp(prefix="synwave_soak_"))
    make_sounds(folder)
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1", "-subj", "/CN=127.0.0.1",
                    "-keyout", str(folder / "key.pem"), "-out", str(folder / "cert.pem")], check=True, capture_output=True)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(folder / "cert.pem", folder / "key.pem")
    inside_port = serve("127.0.0.2", Inside)
    radio_port = serve("127.0.0.1", Radio)
    Radio.server_instance.inside_port = inside_port
    hls_port = serve("127.0.0.1", Hls, context)
    base = f"http://127.0.0.1:{radio_port}"

    urls = {1: f"{base}/mp3", 2: f"{base}/aac", 3: f"{base}/vorbis", 4: f"{base}/opus",
            5: f"https://127.0.0.1:{hls_port}/live.m3u8", 6: f"{base}/moved", 7: f"{base}/list.pls", 8: f"{base}/list.m3u",
            9: f"{base}/silent", 10: f"{base}/old"}
    entries = [{"id": n, "name": f"Soak Radio {n}", "url": url, "bitrate_kbps": 48 if n == 2 else 96, "sbr": n == 2}
               for n, url in urls.items()]
    entries[4]["tls_verify"] = False  # the HTTPS server of this test signs its own certificate
    entries[8]["backup_url"] = f"{base}/to-inside"
    entries[9]["fallback_file"] = "reserve.mp3"
    (folder / "seed.json").write_text(json.dumps({"stations": entries}), encoding="utf-8")
    (folder / "out" / "media").mkdir(parents=True)
    (folder / "out" / "media" / "reserve.mp3").write_bytes(SOUNDS["mp3"])
    (folder / "stations.conf").write_text(
        f"data_dir = out\nseed_file = seed.json\nmux_program = {Path(options.muxd).resolve()}\nprivate_networks = 127.0.0.1\n"
        f"leveller_library = {Path(options.leveller).resolve()}\n"
        "stall_s = 6\ndead_air_s = 8\nretry_s = 2\nretry_max_s = 30\nprobe_s = 10\nprobe_max_s = 60\n", encoding="utf-8")
    log = (folder / "service.log").open("w+")
    service = subprocess.Popen([sys.executable, str(ROOT / "tools" / "synwave_stations.py"), "--config",
                                str(folder / "stations.conf")], stderr=log)
    samples: list = []
    seen: dict = {n: {"main": 0, "other": 0, "titles": set()} for n in urls}
    cpu: dict = {}
    eti = Eti()
    try:
        end = time.monotonic() + 15
        while not (folder / "out" / "api-token").is_file() and time.monotonic() < end:
            time.sleep(0.1)
        token = (folder / "out" / "api-token").read_text().strip()
        picture = folder / "logo.png"  # transparent with a dark mark: it has to stay visible on the slide
        subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-f", "lavfi", "-i",
                        "color=black@0.0:size=600x200:duration=1,format=rgba,drawbox=x=200:y=50:w=200:h=100:color=black:t=fill:replace=1",
                        "-frames:v", "1", str(picture)], check=True)
        request = urllib.request.Request(API + "/stations/1/logo", data=picture.read_bytes(), method="PUT",
                                         headers={"Authorization": f"Bearer {token}"})
        urllib.request.urlopen(request, timeout=20).close()

        started = time.monotonic()
        FAULTS_UNTIL[0] = started + seconds - SETTLE_S
        time.sleep(30)
        eti.start()
        call("POST", "/preview", {"url": f"{base}/inside.m3u8"}, token)  # segments inside: refused by the proxy
        next_print = 0.0
        while time.monotonic() - started < seconds:
            time.sleep(5)
            if service.poll() is not None:
                fail(f"the service ended with {service.returncode}")
            report = call("GET", "/status", token=token)
            for item in report["stations"]:
                row = seen[item["id"]]
                row["main" if item["on_air"] == "main" else "other"] += 1
                if item["label_on_air"]:
                    row["titles"].add(item["label_on_air"])
            tree = processes(service.pid)
            for pid, row in tree.items():
                name, used = row[0], row[1]
                cpu[(pid, name)] = used
            names = [row[0] for row in tree.values()]
            samples.append({"t": time.monotonic() - started, "rss": sum(row[2] for row in tree.values()),
                            "service": tree[service.pid][2], "ffmpeg": names.count("ffmpeg"),
                            "zombies": sum(row[3] == "Z" for row in tree.values()), "count": len(tree)})
            if time.monotonic() >= next_print:
                next_print = time.monotonic() + 120
                state = " ".join(f"{i['id']}:{i['on_air'][0]}" for i in report["stations"])
                print(f"t={samples[-1]['t']:6.0f}s  {state}  rss={samples[-1]['rss'] / 1e6:.0f} MB  "
                      f"processes={len(tree)}", flush=True)
        # Every station has to sound on its main address again; the Ogg sources end after each file, so each one is given
        # some seconds in which to be seen sounding.
        final: dict = {}
        away = dict.fromkeys(urls, None)
        until = time.monotonic() + 60
        while away and time.monotonic() < until:
            final = call("GET", "/status", token=token)
            for item in final["stations"]:
                if (item["on_air"] == "main" and item["mux_input"] == "ok" and item["levels"]
                        and item["levels"]["peak_l"] > -40):
                    away.pop(item["id"], None)
                elif item["id"] in away:
                    away[item["id"]] = (item["on_air"], item["mux_input"], item["levels"], item["alarms"])
            time.sleep(1)
        slide = folder / "out" / "run" / "station_1" / "slides" / "logo.jpg"
        if not slide.is_file() or slide.stat().st_size > 50 * 1024:
            fail("the slide of the logo is missing or too large")
        probe = subprocess.run(["ffmpeg", "-loglevel", "error", "-i", str(slide), "-vf", "crop=4:4:158:118", "-f",
                                "rawvideo", "-pix_fmt", "gray", "-"], check=True, capture_output=True).stdout
        corner = subprocess.run(["ffmpeg", "-loglevel", "error", "-i", str(slide), "-vf", "crop=4:4:4:4", "-f", "rawvideo",
                                 "-pix_fmt", "gray", "-"], check=True, capture_output=True).stdout
        if max(probe) > 60 or min(corner) < 200:
            fail(f"the dark mark of a transparent logo is lost: centre {max(probe)}, corner {min(corner)}")
        elapsed = time.monotonic() - eti.first if eti.first else 0
        eti.stopped = True
    finally:
        service.terminate()
        try:
            service.wait(40)
        except subprocess.TimeoutExpired:
            service.kill()
            print("the service had to be killed")
        log.seek(0)
        messages = log.read()
        print(messages[-6000:])

    third = len(samples) // 3
    median = lambda rows, key: sorted(row[key] for row in rows)[len(rows) // 2]  # noqa: E731
    total_cpu = sum(cpu.values())
    by_name: dict = {}
    for (_, name), used in cpu.items():
        by_name[name] = by_name.get(name, 0.0) + used
    frames = eti.bytes // FRAME_BYTES
    lines = [f"Ten stations for {samples[-1]['t'] / 60:.1f} minutes on {os.uname().machine}, {os.cpu_count()} processors",
             f"CPU: {100 * total_cpu / samples[-1]['t']:.0f} % of one processor, "
             + ", ".join(f"{name} {100 * used / samples[-1]['t']:.1f} %" for name, used in
                         sorted(by_name.items(), key=lambda item: -item[1])[:6]),
             f"memory of all processes: {median(samples[:third], 'rss') / 1e6:.0f} MB at the start, "
             f"{median(samples[-third:], 'rss') / 1e6:.0f} MB at the end, {max(s['rss'] for s in samples) / 1e6:.0f} MB peak "
             "(shared pages counted in each)",
             f"memory of the station service: {median(samples[:third], 'service') / 1e6:.0f} MB to "
             f"{median(samples[-third:], 'service') / 1e6:.0f} MB",
             f"ETI: {frames} frames in {elapsed:.0f} s ({frames * 0.024 / max(elapsed, 1):.3f} of real time), longest gap "
             f"{eti.longest:.2f} s", f"ffmpeg processes: at most {max(s['ffmpeg'] for s in samples)}",
             "share of the time on the main address: "
             + ", ".join(f"{n}: {100 * row['main'] / max(1, row['main'] + row['other']):.0f} %" for n, row in seen.items())]
    report_text = "\n".join(lines)
    print(report_text)
    if os.environ.get("SOAK_REPORT"):
        Path(os.environ["SOAK_REPORT"]).write_text(report_text + "\n", encoding="utf-8")

    if away:
        fail(f"stations are not back: {away}")
    if INSIDE:
        fail(f"the internal address was asked {len(INSIDE)} times")
    if "refused" not in messages:
        fail("nothing was refused: the addresses inside were not tried")
    if "Traceback" in messages:
        fail("an error of the program in its messages")
    for number, text in ((1, "Se\u00f1or \"Uno\" - Caf\u00e9"), (3, "Vorbis - Ogg"), (4, "Opus - Ogg"), (7, "Soak Radio 7"),
                         (8, "AC&DC"), (10, "Ten ")):
        if not any(text in title for title in seen[number]["titles"]):
            fail(f"label of station {number}: {sorted(seen[number]['titles'])[:6]}")
    if eti.closed or frames * 0.024 < 0.97 * elapsed or eti.longest > 2.0:
        fail("the multiplex did not go out without a hole")
    if max(s["zombies"] for s in samples[-third:]) > 2 or max(s["ffmpeg"] for s in samples) > 22:
        fail("processes are left behind")
    if median(samples[-third:], "service") > median(samples[:third], "service") + 40e6:
        fail("the memory of the station service grows")
    if median(samples[-third:], "rss") > 1.25 * median(samples[:third], "rss") + 50e6:
        fail("the memory of all processes grows")
    time.sleep(2)
    left = [pid for (pid, name) in cpu if pid != service.pid and Path(f"/proc/{pid}/stat").exists()
            and name in ("ffmpeg", "synwave-encoder", "synwave-encoderd", "odr-audioenc", "odr-padenc", "synwave-muxd")]
    if left:
        fail(f"programs still run after the service ended: {left[:10]}")
    print("SOAK=PASS")


if __name__ == "__main__":
    main()
