#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/e2e_audio.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The aac: and mp2: sources with the real programs: tones from WAV and MP3 files and from HTTP and HTTPS streams, every
channel mode, decoded from the ETI and EDI with the receiver dablin, which is not ours. The streams are then cut and come
back. Test tones (simulated programme), no radio. It needs Linux, ffmpeg, openssl and dablin:

    python3 tests/e2e_audio.py --muxd M --encoderd E --chain tools/synwave_chain.py --tools SYNWAVE-TOOLS/src
"""
from __future__ import annotations

import argparse
import array
import http.server
import json
import math
import shutil
import signal
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import wave
from pathlib import Path

RATE = 48000
LEFT, RIGHT = 1000, 440  # Hz of the tone of each channel
LEVEL_LEFT, LEVEL_RIGHT = 0.4, 0.3
TITLE = "SYNWAVE Test - Two Tones"
METAINT = 8000
MP3_BYTES_S = 24000  # 192 kbit/s

# sub-channel: (codec, input, channel mode, kbit/s, what the receiver calls it)
CASES = {
    1: ("aac", "file:native.wav", "stereo", 96, "Stereo"),
    2: ("aac", "file:native.wav", "mono", 48, "Mono"),
    3: ("aac", "https", "joint_stereo", 96, "Stereo"),
    4: ("aac", "http", "parametric_stereo", 48, "HE-AAC v2"),
    5: ("mp2", "file:tones.mp3", "stereo", 128, "Stereo"),
    6: ("mp2", "file:native.wav", "mono", 80, "Mono"),
    7: ("mp2", "file:native.wav", "joint_stereo", 128, "Stereo"),  # plain stereo in the frames that need nothing else
    8: ("mp2", "file:native.wav", "dual_mono", 128, "Dual"),
}


def fail(message: str) -> None:
    print(f"AUDIO=FAIL {message}", flush=True)
    sys.exit(1)


class Streams:
    """An Icecast style server of one MP3 in a loop, at its own speed. `cut()` ends every connection and refuses new ones
    until `open` is set again."""

    def __init__(self, audio: bytes, certificate: str = None):
        self.open = True
        self.connections = 0
        outer = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *arguments):
                pass

            def do_GET(self):
                if not outer.open:
                    self.send_error(503)
                    return
                outer.connections += 1
                titles = self.headers.get("Icy-MetaData") == "1"
                self.send_response(200)
                self.send_header("Content-Type", "audio/mpeg")
                if titles:
                    self.send_header("icy-metaint", str(METAINT))
                self.end_headers()
                block = f"StreamTitle='{TITLE}';".encode()
                block += bytes(-len(block) % 16)
                started, sent, left = time.monotonic() - 1.0, 0, METAINT
                try:
                    while outer.open:
                        at = sent % len(audio)
                        piece = audio[at:at + min(2000, left if titles else 2000)]
                        self.wfile.write(piece)
                        sent += len(piece)
                        left -= len(piece)
                        if titles and left == 0:
                            self.wfile.write(bytes([len(block) // 16]) + block)
                            left = METAINT
                        time.sleep(max(0.0, sent / MP3_BYTES_S - (time.monotonic() - started)))
                except OSError:
                    pass

        class Server(http.server.ThreadingHTTPServer):
            daemon_threads = True

            def handle_error(self, request, address):
                pass

        self.server = Server(("127.0.0.1", 0), Handler)
        if certificate:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.minimum_version = ssl.TLSVersion.TLSv1_2
            context.load_cert_chain(certificate)
            self.server.socket = context.wrap_socket(self.server.socket, server_side=True)
        self.port = self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()


def make_audio(folder: Path) -> None:
    frames = array.array("h")
    for n in range(RATE * 4):  # a whole number of periods of both tones, so that the loop has no step
        frames.append(round(32767 * LEVEL_LEFT * math.sin(2 * math.pi * LEFT * n / RATE)))
        frames.append(round(32767 * LEVEL_RIGHT * math.sin(2 * math.pi * RIGHT * n / RATE)))
    with wave.open(str(folder / "native.wav"), "wb") as sound:
        sound.setnchannels(2)
        sound.setsampwidth(2)
        sound.setframerate(RATE)
        sound.writeframes(frames.tobytes())
    subprocess.run(["ffmpeg", "-loglevel", "error", "-stream_loop", "4", "-i", str(folder / "native.wav"), "-ar", "44100",
                    "-b:a", "192k", "-write_xing", "0", "-id3v2_version", "0", str(folder / "tones.mp3")], check=True)
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=127.0.0.1",
                    "-keyout", str(folder / "key.pem"), "-out", str(folder / "cert.pem")], check=True, capture_output=True)
    (folder / "server.pem").write_bytes((folder / "cert.pem").read_bytes() + (folder / "key.pem").read_bytes())


def amplitude(samples, hz: int) -> float:
    """The middle value over windows of 0.1 s, so that a single break in the signal (a frame lost on a busy computer
    turns the phase of the tone) does not decide the figure."""
    window = RATE // 10
    values = sorted(tone(samples[at:at + window], hz) for at in range(0, len(samples) - window + 1, window))
    return values[len(values) // 2] if values else 0.0


def tone(samples, hz: int) -> float:
    step = 2 * math.pi * hz / RATE
    real = sum(value * math.cos(step * n) for n, value in enumerate(samples))
    imaginary = sum(value * math.sin(step * n) for n, value in enumerate(samples))
    return 2 * math.hypot(real, imaginary) / max(1, len(samples))


def receive(kind: str, path: Path, ident: int):
    """(left, right) of two seconds near the end, and the log of the receiver."""
    run = subprocess.run(["dablin", "-f", kind, "-s", f"0x{0x4000 + ident:04x}", "-p", str(path)], capture_output=True,
                         timeout=120)
    log = run.stderr.decode(errors="replace")
    pcm = array.array("f", run.stdout[: len(run.stdout) // 8 * 8])
    # Builds of the receiver differ in the samples they write: 16-bit ones read as floats are far out of range or NaN.
    if not all(-2.0 <= value <= 2.0 for value in pcm):
        whole = array.array("h", run.stdout[: len(run.stdout) // 4 * 4])
        pcm = array.array("f", (value / 32768.0 for value in whole))
    # Some builds of the receiver write one channel for mono Layer II, others two: the length of the ETI file tells.
    seconds = (path.parent / "out.eti").stat().st_size / 6144 * 0.024
    if len(pcm) < 1.5 * RATE * seconds:
        both = array.array("f", bytes(8 * len(pcm)))
        both[0::2] = both[1::2] = pcm
        pcm = both
    if len(pcm) < 2 * RATE * 6:
        fail(f"{kind} sub-channel {ident}: the receiver decoded only {len(pcm) / 2 / RATE:.1f} s\n{log[-2000:]}")
    end = len(pcm) - 2 * RATE
    piece = pcm[end - 4 * RATE:end]
    return piece[0::2], piece[1::2], log


def judge(kind: str, path: Path, ident: int) -> None:
    codec, _, mode, bitrate, called = CASES[ident]
    left, right, log = receive(kind, path, ident)
    found = [[amplitude(side, hz) for hz in (LEFT, RIGHT)] for side in (left, right)]
    words = f"{kind} sub-channel {ident} {codec} {mode} {bitrate}"
    print(f"{words}: left {found[0][0]:.3f}/{found[0][1]:.3f} right {found[1][0]:.3f}/{found[1][1]:.3f}", flush=True)
    if called not in log:
        fail(f"{words}: the receiver does not say {called}\n{log[-2000:]}")
    if mode == "mono":  # the two sides mixed, the same on both
        good = all(0.14 < a < 0.26 and 0.10 < b < 0.20 for a, b in found)
    elif mode == "parametric_stereo":  # only how loud each side is in a band: on its side, not alone
        good = found[0][0] > 0.25 and found[1][1] > 0.18 and found[0][1] < 0.1 and found[1][0] < 0.12
    else:
        good = (abs(found[0][0] - LEVEL_LEFT) < 0.05 and abs(found[1][1] - LEVEL_RIGHT) < 0.05
                and found[0][1] < 0.03 and found[1][0] < 0.03)
    if not good:
        fail(f"{words}: the tones did not come back\n{log[-2000:]}")


def statistics(folder: Path):
    try:
        return json.loads((folder / "out" / "statistics.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def wait_for(folder: Path, condition, what: str, seconds: float = 40):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        report = statistics(folder)
        if report is not None and condition(report):
            return report
        time.sleep(0.2)
    fail(f"{what}: {summary(statistics(folder))}")


def summary(report) -> str:
    if report is None:
        return "no statistics"
    mux = report["mux"] or {}
    audio = [(item["subchannel"], item["audio"]) for item in report["sources"]]
    return json.dumps({"state": report["state"], "frames": mux.get("frames"), "alarms": mux.get("alarms"),
                       "processes": [(item["name"], item["state"], item["restarts"], item["stalls"])
                                     for item in report["processes"]],
                       "audio": [(ident, found["state"], found["starved_frames"], found["restarts"]) for ident, found in audio],
                       "inputs": [(item["subchannel"], item["state"], item.get("underruns"))
                                  for item in mux.get("inputs", [])]})


def states(report) -> dict:
    return {item["subchannel"]: item["audio"]["state"] for item in report["sources"]}


def main() -> None:
    parser = argparse.ArgumentParser()
    for name in ("--muxd", "--encoderd", "--chain", "--tools"):
        parser.add_argument(name, required=True)
    options = parser.parse_args()
    sys.path.insert(0, str(Path(options.tools).resolve()))
    from synwave_tools import decoder

    folder = Path(tempfile.mkdtemp(prefix="synwave_audio_"))
    make_audio(folder)
    audio = (folder / "tones.mp3").read_bytes()
    plain, secure = Streams(audio), Streams(audio, str(folder / "server.pem"))
    addresses = {"http": f"http://127.0.0.1:{plain.port}/live", "https": f"https://127.0.0.1:{secure.port}/live"}

    multiplex = ["[ensemble]", "id = 4FFF", "label = SYNWAVE Audio", "short_label = SYNWAVE", "alarm = off"]
    services = []
    lines = ["multiplex_file = multiplex.conf", f"encoder_program = {Path(options.encoderd).resolve()}",
             f"mux_program = {Path(options.muxd).resolve()}", "data_dir = out", "statistics_interval_ms = 200",
             "encoder_port_base = 9600", "mux.prebuffer_frames = 20", "mux.eti_file = out.eti", "mux.edi_file = out.edi"]
    for ident, (codec, source, mode, bitrate, _) in CASES.items():
        multiplex += ["", f"[subchannel {ident}]", f"bitrate_kbps = {bitrate}", "level = 3"]
        multiplex += ["protection = uep"] if codec == "mp2" else []
        services += ["", f"[service {4000 + ident}]", f"label = Case {ident}", f"short_label = Case {ident}",
                     f"component = {ident} {'dab' if codec == 'mp2' else 'dab+'}"]
        lines += [f"source.{ident} = {codec}:{addresses.get(source, source)}", f"channel_mode.{ident} = {mode}"]
    lines.append("tls_verify.3 = off")  # the server of this test signs its own certificate; checked at the end
    (folder / "multiplex.conf").write_text("\n".join(multiplex + services) + "\n", encoding="utf-8")
    (folder / "chain.conf").write_text("\n".join(lines) + "\n", encoding="utf-8")

    service = [sys.executable, "-B", str(Path(options.chain).resolve()), "--config", str(folder / "chain.conf")]
    subprocess.run(service + ["--check"], check=True)

    def start():
        shutil.rmtree(folder / "out", ignore_errors=True)
        return subprocess.Popen(service)

    def stop(process):
        process.send_signal(signal.SIGTERM)
        if process.wait(30) != 0:
            fail(f"the service ended with {process.returncode}")

    everything = lambda report: report["state"] == "running" and set(states(report).values()) == {"ok"}

    process = start()
    try:
        report = wait_for(folder, everything, "not every source gives audio")
        for item in report["sources"]:
            peaks = item["audio"]["level"]["peak_dbfs"]
            print(f"sub-channel {item['subchannel']} {item['codec']} {item['input']}: VU {peaks} dBFS")
            if not all(-20 < value < -3 for value in peaks):
                fail(f"the VU meters of sub-channel {item['subchannel']} say {peaks}")
        time.sleep(12)
        stop(process)
        for ident in CASES:
            judge("eti", folder / "out" / "out.eti", ident)
        for ident in (3, 7):
            judge("edi", folder / "out" / "out.edi", ident)
        with open(folder / "out" / "out.eti", "rb") as source:
            data, bitrate, transport = decoder.subchannel_of_eti(source, 4)
        # Zeros stand where the encoder had not connected yet and after it was stopped; the super frames cut there are left out.
        size = bitrate * 3
        coded = [at for at in range(0, len(data), size) if any(data[at:at + size])]
        data = data[coded[0]:coded[-1] - 10 * size]
        result, _, pads = decoder.decode(data, bitrate)
        labels = [label["text"] for label in pads.labels]
        if transport["errors"] or result["counts"]["access_unit_crc_errors"] or TITLE not in labels:
            fail(f"sub-channel 4: {transport['errors']} ETI errors, {result['counts']}, labels {labels}")
        print(f"the title of the stream is the label: {TITLE}")

        # The streams are cut: the multiplex goes on, the statistics say which sources have no audio, and they come back.
        process = start()
        wait_for(folder, everything, "the chain did not start again")
        plain.open = secure.open = False
        report = wait_for(folder, lambda found: states(found)[3] == states(found)[4] == "no_audio", "the cut is not told")
        if report["state"] != "degraded" or states(report)[1] != "ok":
            fail(f"after the cut: {report['state']} {states(report)}")
        frames = report["mux"]["frames"]
        time.sleep(3)
        if statistics(folder)["mux"]["frames"] <= frames:
            fail(f"the multiplexer stopped with the streams: {frames} frames before, then {summary(statistics(folder))}")
        plain.open = secure.open = True
        wait_for(folder, everything, "the streams did not come back", 90)
        print(f"reconnected: {plain.connections} HTTP and {secure.connections} HTTPS connections")
        stop(process)

        # As shipped the certificate is checked: the same server, which nobody vouches for, gives no audio.
        (folder / "chain.conf").write_text("\n".join(lines[:-1]) + "\n", encoding="utf-8")
        process = start()
        report = wait_for(folder, lambda found: states(found)[3] == "no_audio" and states(found)[4] == "ok",
                          "a certificate that is not trusted was accepted")
        print("a certificate that nobody vouches for is refused")
        stop(process)

        # A test signal, a backup that takes over from a silent file, and the alarm of a side that is silent.
        for name, loud in (("silent.wav", 0), ("left.wav", 12000)):
            with wave.open(str(folder / name), "wb") as sound:
                sound.setparams((2, 2, RATE, 0, "NONE", "not compressed"))
                pair = array.array("h")
                for n in range(RATE):
                    pair.extend((loud if n % 48 < 24 else -loud, 0))
                sound.writeframes(pair.tobytes())
        changed = ("source.1 ", "source.2 ", "source.3 ", "tls_verify")
        further = [line for line in lines if not line.startswith(changed)]
        further += ["source.1 = aac:file:silent.wav", "input_backup.1 = test:tone", "backup_after_s.1 = 2",
                    "source.2 = aac:file:left.wav", "stereo_alarm_after_s.2 = 2", "source.3 = aac:test:sweep"]
        (folder / "chain.conf").write_text("\n".join(further) + "\n", encoding="utf-8")
        process = start()

        def told(found) -> bool:
            by_id = {item["subchannel"]: item["audio"] for item in found["sources"]}
            return (by_id[1].get("backup", {}).get("active") is True and by_id[1]["state"] == "ok"
                    and (by_id[2]["level"] or {}).get("stereo_fault") == "right_silent" and by_id[3]["state"] == "ok")

        wait_for(folder, told, "the backup, the stereo alarm or the test signal is not told")
        print("a backup input took over, a silent side is told and a test signal is coded")
        stop(process)
    finally:
        if process.poll() is None:  # ended in order, so that it takes its programs with it
            process.terminate()
            try:
                process.wait(30)
            except subprocess.TimeoutExpired:
                process.kill()
    shutil.rmtree(folder, ignore_errors=True)
    print("AUDIO=PASS")


if __name__ == "__main__":
    main()
