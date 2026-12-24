#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/e2e_chain.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The chain service with the real programs, end to end on one computer: ETI and EDI to files and to the loopback address,
read back with the analyzers of SYNWAVE-TOOLS, and both programs killed and started again. Silent audio and test frames
(simulated data), no radio. The workflow `Chain` builds the programs and runs it:

    python3 tests/e2e_chain.py --muxd M --encoderd E --dabframes D --tools SYNWAVE-TOOLS/src
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ETI_PORT, EDI_PORT = 19101, 19100


def fail(message: str) -> None:
    print(f"CHAIN=FAIL {message}")
    sys.exit(1)


def statistics(folder: Path):
    try:
        return json.loads((folder / "out" / "statistics.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return None


def wait_for(folder: Path, condition, what: str, seconds: float = 30):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        report = statistics(folder)
        if report is not None and condition(report):
            return report
        time.sleep(0.2)
    fail(f"{what}: {json.dumps(statistics(folder))}")


def healthy(report) -> bool:
    mux = report["mux"]
    if report["state"] != "running" or not mux:
        return False
    first = next(item for item in mux["inputs"] if item["subchannel"] == 1)
    return first["state"] == "ok" and first["packets"] > 0


def take(port: int, size: int) -> bytes:
    with socket.create_connection(("127.0.0.1", port), timeout=10) as handle:
        data = b""
        while len(data) < size:
            piece = handle.recv(65536)
            if not piece:
                fail(f"port {port} closed the connection")
            data += piece
    return data


def start(folder: Path) -> subprocess.Popen:
    shutil.rmtree(folder / "out", ignore_errors=True)
    return subprocess.Popen([sys.executable, str(ROOT / "tools" / "synwave_chain.py"), "--config", str(folder / "chain.conf")])


def stop(folder: Path, process: subprocess.Popen) -> None:
    pids = [item["pid"] for item in statistics(folder)["processes"] if item["pid"]]
    process.send_signal(signal.SIGTERM)
    if process.wait(30) != 0:
        fail(f"the service ended with {process.returncode}")
    if statistics(folder)["state"] != "stopped":
        fail("the last statistics do not say stopped")
    for pid in pids:
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            continue
        fail(f"process {pid} is still running after the stop")


def main() -> None:
    parser = argparse.ArgumentParser()
    for name in ("--muxd", "--encoderd", "--dabframes", "--tools"):
        parser.add_argument(name, required=True)
    options = parser.parse_args()
    tools = Path(options.tools).resolve()
    sys.path.insert(0, str(tools))
    from synwave_tools import decoder

    folder = Path(tempfile.mkdtemp(prefix="synwave_chain_"))
    examples = ROOT / "docs" / "examples"
    for name in ("multiplex.conf", "chain_pad.conf"):
        shutil.copy(examples / name, folder / name)
    subprocess.run([str(Path(options.dabframes).resolve()), "mp2-test", "--bitrate", "48", "--mono", "--frames", "250",
                    "--out", str(folder / "test.mp2")], check=True)
    text = (examples / "chain.conf").read_text(encoding="utf-8")
    for old, new in (("encoder_program = synwave-encoderd", f"encoder_program = {Path(options.encoderd).resolve()}"),
                     ("mux_program = synwave-muxd", f"mux_program = {Path(options.muxd).resolve()}"),
                     ("data_dir = chain-out", "data_dir = out"), ("source.5 = none", "source.5 = file:test.mp2"),
                     ("statistics_interval_ms = 1000", "statistics_interval_ms = 200"),
                     ("# mux.eti_tcp_listen = 127.0.0.1:9101", f"mux.eti_tcp_listen = 127.0.0.1:{ETI_PORT}"),
                     ("# mux.edi_tcp_listen = 127.0.0.1:9100", f"mux.edi_tcp_listen = 127.0.0.1:{EDI_PORT}")):
        if old not in text:
            fail(f"the example no longer has the line: {old}")
        text = text.replace(old, new)
    (folder / "chain.conf").write_text(text, encoding="utf-8")

    # A clean run: what reaches the files.
    process = start(folder)
    wait_for(folder, healthy, "the chain did not start")
    time.sleep(6)
    stop(folder, process)
    environment = dict(os.environ, PYTHONPATH=str(tools))
    for module, name in (("synwave_tools.eti", "out.eti"), ("synwave_tools.edi", "out.edi")):
        done = subprocess.run([sys.executable, "-m", module, str(folder / "out" / name)], env=environment,
                              capture_output=True, text=True)
        print(done.stdout)
        if done.returncode != 0:
            fail(f"{module} refused {name}: {done.stderr}")
    with open(folder / "out" / "out.eti", "rb") as source:
        data, bitrate, transport = decoder.subchannel_of_eti(source, 1)
    if transport["errors"] or bitrate != 64:
        fail(f"ETI: {transport['errors']} errors, {bitrate} kbit/s")
    report, _, pads = decoder.decode(data, bitrate)
    print(decoder.text_report(report))
    if report["counts"]["superframes"] < 20 or report["counts"]["access_unit_crc_errors"]:
        fail(f"DAB+ sub-channel: {report['counts']}")
    if "SYNWAVE test signal, no audio" not in [label["text"] for label in pads.labels]:
        fail(f"the label did not arrive: {pads.labels}")
    with open(folder / "out" / "out.eti", "rb") as source:
        second, _, _ = decoder.subchannel_of_eti(source, 5)
    frame = (folder / "test.mp2").read_bytes()[:144]
    if frame not in second:
        fail("the frames of the file source did not arrive")

    # A second run: the live outputs, and each program killed once.
    process = start(folder)
    wait_for(folder, healthy, "the chain did not start again")
    live = take(ETI_PORT, 3 * 6144)
    if live[1:4] not in (bytes.fromhex("073ab6"), bytes.fromhex("f8c549")):
        fail(f"live ETI does not start with a frame: {live[:4].hex()}")
    if not take(EDI_PORT, 2000).startswith(b"AF"):
        fail("live EDI does not start with an AF packet")
    for name in ("encoder-1", "mux"):
        before = statistics(folder)
        victim = next(item for item in before["processes"] if item["name"] == name)
        os.kill(victim["pid"], signal.SIGKILL)

        def recovered(report, name=name, pid=victim["pid"]):
            item = next(item for item in report["processes"] if item["name"] == name)
            return item["pid"] not in (None, pid) and item["restarts"] >= 1 and healthy(report)

        wait_for(folder, recovered, f"{name} was not started again")
        print(f"{name}: killed and running again")
    take(ETI_PORT, 3 * 6144)
    stop(folder, process)
    shutil.rmtree(folder, ignore_errors=True)
    print("CHAIN=PASS")


if __name__ == "__main__":
    main()
