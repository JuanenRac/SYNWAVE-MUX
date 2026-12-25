#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/e2e_leveller.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Our leveller against the loudnorm filter of ffmpeg: loudness and true peak of the same programmes, both measured with
the ebur128 meter of ffmpeg, and the processor time of twelve stations decoded and levelled with each one.

    python3 e2e_leveller.py --leveller LIBRARY [--stations 12] [--seconds 60]
"""
from __future__ import annotations

import argparse
import os
import re
import resource
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import station_audio as audio  # noqa: E402
import station_leveller as levelling  # noqa: E402

# name -> (ffmpeg filter that makes the programme from pink noise and a tone, allowed distance from -23 LUFS)
VOICE = "volume='if(lt(mod(t,3),2.4),0.3+0.7*abs(sin(2*PI*1.7*t)),0.002)':eval=frame"
PROGRAMMES = {
    "loud": ("volume=4dB", 1.0),
    "quiet": ("volume=-28dB", 1.0),
    "voice": (VOICE + ",volume=-6dB", 1.5),
    "steps": ("volume='if(lt(t,20),0.04,if(lt(t,40),0.8,0.15))':eval=frame", 3.0),
}


def fail(message: str) -> None:
    print(f"LEVELLER=FAIL {message}")
    sys.exit(1)


def make(folder: Path, name: str, shape: str, seconds: int) -> Path:
    target = folder / f"{name}.mp3"  # 44.1 kHz, so that the decoding resamples as for most stations
    graph = ("anoisesrc=color=pink:sample_rate=44100:amplitude=0.5:seed=7[n];sine=frequency=330:sample_rate=44100[s];"
             f"[n][s]amix=inputs=2,{shape},aformat=channel_layouts=stereo")
    subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-filter_complex", graph, "-t", str(seconds), "-b:a", "128k",
                    str(target)], check=True)
    return target


def decoded(source: Path, library) -> bytes:
    """The whole programme as a station gets it: with `library` our leveller, without it loudnorm."""
    command = audio.Decoder("", False, library is None)._command("pipe:0", True)
    with source.open("rb") as data:
        done = subprocess.run(command, stdin=data, capture_output=True, check=True)
    if library is None:
        return done.stdout
    leveller = levelling.Leveller(library)
    pieces = [leveller.process(done.stdout[at:at + 65536]) for at in range(0, len(done.stdout), 65536)]
    return b"".join(pieces) + leveller.flush()


def measure(pcm: bytes) -> tuple:
    done = subprocess.run(["ffmpeg", "-hide_banner", "-nostats", "-f", "s16le", "-ar", "48000", "-ac", "2", "-i", "pipe:0",
                           "-af", "ebur128=peak=true:framelog=quiet", "-f", "null", "-"], input=pcm,
                          capture_output=True, check=True)
    summary = done.stderr.decode("utf-8", "replace").split("Summary:")[-1]
    loudness, peak = re.search(r"I:\s+(-?[\d.]+) LUFS", summary), re.search(r"Peak:\s+(-?[\d.]+) dBFS", summary)
    if not loudness or not peak:
        fail(f"no measure: {summary}")
    return float(loudness.group(1)), float(peak.group(1))


def used() -> float:
    own, children = resource.getrusage(resource.RUSAGE_SELF), resource.getrusage(resource.RUSAGE_CHILDREN)
    return own.ru_utime + own.ru_stime + children.ru_utime + children.ru_stime


def load(source: Path, library, stations: int, seconds: int) -> float:
    """Processor time, as a share of one processor in %, of one station that plays in real time."""
    before = used()

    def station() -> None:
        own = None if library is None else levelling.Leveller(library)
        decoder = audio.Decoder(str(source), True, library is None, limit_s=1.0, leveller=own).start()
        taken, end = 0, time.monotonic() + 600
        while taken < seconds * audio.SECOND and time.monotonic() < end:
            piece = decoder.take()
            if piece is None:
                if decoder.ended:
                    break
                time.sleep(0.02)
            else:
                taken += len(piece)
        decoder.stop()
        if taken < seconds * audio.SECOND:
            fail(f"a station gave only {taken / audio.SECOND:.1f} s")

    threads = [threading.Thread(target=station) for _ in range(stations)]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    return 100.0 * (used() - before) / (stations * seconds)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--leveller", required=True)
    parser.add_argument("--stations", type=int, default=12)
    parser.add_argument("--seconds", type=int, default=60)
    options = parser.parse_args()
    library = levelling.Library.open(options.leveller)
    if library is None:
        fail(f"cannot load {options.leveller}")
    lines = [f"Loudness (LUFS) and true peak (dBTP) on {os.uname().machine}, measured with ffmpeg ebur128",
             "programme | source | loudnorm | synwave"]
    wrong = []
    with tempfile.TemporaryDirectory() as name:
        folder = Path(name)
        for programme, (shape, margin) in PROGRAMMES.items():
            source = make(folder, programme, shape, options.seconds)
            raw = subprocess.run(["ffmpeg", "-loglevel", "error", "-i", str(source), "-ar", "48000", "-ac", "2", "-f", "s16le",
                                  "pipe:1"], capture_output=True, check=True).stdout
            found = {"source": measure(raw), "loudnorm": measure(decoded(source, None)),
                     "synwave": measure(decoded(source, library))}
            lines.append(programme + " | " + " | ".join(f"{i:.1f} / {p:.1f}" for i, p in found.values()))
            loudness, peak = found["synwave"]
            if abs(loudness + 23.0) > margin or peak > -1.8:
                wrong.append(f"{programme}: {loudness} LUFS, {peak} dBTP")
        source = folder / "voice.mp3"
        shares = {kind: load(source, part, options.stations, options.seconds)
                  for kind, part in (("loudnorm", None), ("synwave", library))}
    lines.append(f"processor of one station (ffmpeg and service), {options.stations} at once, {os.cpu_count()} processors: "
                 + ", ".join(f"{kind} {share:.2f} % of one processor" for kind, share in shares.items()))
    text = "\n".join(lines)
    print(text)
    if os.environ.get("LEVELLER_REPORT"):
        Path(os.environ["LEVELLER_REPORT"]).write_text(text + "\n", encoding="utf-8")
    if wrong:
        fail("; ".join(wrong))
    if shares["synwave"] > shares["loudnorm"] / 2:
        fail("our leveller does not take half the processor of loudnorm")
    print("LEVELLER=PASS")


if __name__ == "__main__":
    main()
