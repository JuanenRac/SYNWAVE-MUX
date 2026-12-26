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
import datetime
import json
import os
import shlex
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ETI_PORT, EDI_PORT, SOURCE_PORT = 19101, 19100, 19201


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


def external_encoders(folder: Path, options, text: str, environment: dict, decoder) -> None:
    """The two ways of an external DAB+ encoder, both with tests/external_encoder_stand_in.py in its place (it codes no
    audio): super frames on the standard output of a program that synwave-encoderd starts, and EDI (DSTI) over TCP to the
    multiplexer from a program that runs by itself."""
    work = folder / "external"
    work.mkdir()
    program = str(Path(options.dabframes).resolve())
    for name, arguments in (("piped", ["silence", "--bitrate", "64", "--superframes", "20", "--pad",
                                       str(folder / "chain_pad.conf")]),
                            ("units", ["test-units", "--bitrate", "64", "--superframes", "20"])):
        subprocess.run([program, *arguments, "--out", str(work / f"{name}.bin")], check=True)
    subprocess.run([program, "pack", "--bitrate", "64", "--in", str(work / "units.bin"), "--out", str(work / "sent.bin")],
                   check=True)
    stand_in = str(ROOT / "tests" / "external_encoder_stand_in.py")
    command = shlex.join([sys.executable, stand_in, "--stdout", str(work / "piped.bin")])
    (work / "external.conf").write_text(f"enabled = on\ncommand = {command}\nbitrate_kbps = 64\n", encoding="utf-8")
    multiplex = (folder / "multiplex.conf").read_text(encoding="utf-8")
    multiplex = multiplex.replace("[service 4001]", "[subchannel 2]\nbitrate_kbps = 64\nlevel = 3\n\n[service 4001]")
    multiplex += "\n[service 4003]\nlabel = Radio Three\nshort_label = Three\ncomponent = 2 dab+\n"
    (work / "multiplex.conf").write_text(multiplex, encoding="utf-8")
    for old, new in (("source.1 = silence", f"source.1 = tcp:127.0.0.1:{SOURCE_PORT}\nsource.2 = external:external.conf"),
                     ("pad_file.1 = chain_pad.conf", ""), ("channel_mode.1 = mono", ""), ("source.5 = file:test.mp2", "source.5 = none")):
        text = text.replace(old, new)
    text += "\nmux.prebuffer_frames = 20\n"  # room for the jitter of a loaded machine
    (work / "chain.conf").write_text(text, encoding="utf-8")

    def both(report) -> bool:
        if report["state"] != "running" or not report["mux"]:
            return False
        inputs = {item["subchannel"]: item for item in report["mux"]["inputs"]}
        return all(inputs[ident]["state"] == "ok" and inputs[ident]["packets"] > 0 for ident in (1, 2))

    encoder = subprocess.Popen([sys.executable, stand_in, "--edi", str(work / "sent.bin"), "--bitrate", "64",
                                "--port", str(SOURCE_PORT)])
    try:
        process = start(work)
        wait_for(work, both, "the external encoders did not arrive")
        time.sleep(6)
        report = statistics(work)
        if [item["source"] for item in report["sources"]][:2] != ["external", "external"]:
            fail(f"sources: {report['sources']}")
        rejected = [item["rejected"] for item in report["mux"]["inputs"] if item["subchannel"] in (1, 2)]
        if any(rejected):
            fail(f"the multiplexer rejected packets: {rejected}")
        stop(work, process)
    finally:
        encoder.kill()
        encoder.wait()
    for ident, name in ((1, "sent"), (2, "piped")):
        with open(work / "out" / "out.eti", "rb") as source:
            data, bitrate, transport = decoder.subchannel_of_eti(source, ident)
        if transport["errors"] or bitrate != 64:
            fail(f"ETI sub-channel {ident}: {transport['errors']} errors, {bitrate} kbit/s")
        result, _, _ = decoder.decode(data, bitrate)
        if result["counts"]["superframes"] < 20 or result["counts"]["access_unit_crc_errors"]:
            fail(f"external sub-channel {ident}: {result['counts']}")
        if (work / f"{name}.bin").read_bytes()[:960] not in data:
            fail(f"the first super frame of the {name} encoder is not in sub-channel {ident}")
        print(f"sub-channel {ident}: {result['counts']['superframes']} super frames of the {name} stand-in encoder")


def packet_mode(folder: Path, text: str) -> None:
    """source = packets with the real multiplexer: data groups of a folder travel in a packet mode sub-channel."""
    work = folder / "packets"
    (work / "groups").mkdir(parents=True)
    for name in ("chain_pad.conf", "test.mp2"):
        shutil.copy(folder / name, work / name)
    group = bytes(range(64))  # an MSC data group is opaque to the multiplexer
    (work / "groups" / "one.bin").write_bytes(group)
    multiplex = (folder / "multiplex.conf").read_text(encoding="utf-8")
    multiplex = multiplex.replace("[service 4001]", "[subchannel 3]\nbitrate_kbps = 16\nlevel = 3\n\n[service 4001]")
    multiplex += "\n[service E1C00099]\nlabel = Data service\nshort_label = Data\ncomponent = 3 packet\n"
    multiplex += "\n[component E1C00099 0]\npacket_address = 6\n"
    (work / "multiplex.conf").write_text(multiplex, encoding="utf-8")
    (work / "chain.conf").write_text(text + "\nsource.3 = packets\npacket.3.6 = dir:groups\n", encoding="utf-8")
    process = start(work)
    wait_for(work, healthy, "the chain with packet data did not start")
    time.sleep(3)
    stop(work, process)
    if group[:19] not in (work / "out" / "out.eti").read_bytes():
        fail("the data group did not arrive in the packets")
    print("packet mode: the data group of the folder is in the ETI")


def apply_configurations(folder: Path, text: str) -> None:
    """apply_file with the real programs: a good multiplex is taken and can be undone, a bad one changes nothing."""
    work = folder / "apply"
    work.mkdir()
    for name in ("multiplex.conf", "chain_pad.conf", "test.mp2"):
        shutil.copy(folder / name, work / name)
    (work / "chain.conf").write_text(text + "\napply_file = request.json\n", encoding="utf-8")
    original = (work / "multiplex.conf").read_text(encoding="utf-8")
    changed = original.replace("label = SYNWAVE Lab", "label = SYNWAVE Two")
    if changed == original:
        fail("the example multiplex no longer has the label that is changed here")

    def ask(request_id: str, state: str, label: str, multiplex: str = None) -> dict:
        request = {"service": "synwave-apply", "request_id": request_id, "action": "revert" if multiplex is None else "apply",
                   "created": datetime.datetime.now(datetime.timezone.utc).isoformat(), "multiplex": multiplex}
        (work / "request.tmp").write_text(json.dumps(request), encoding="utf-8")
        os.replace(work / "request.tmp", work / "request.json")
        report = wait_for(work, lambda found: found["apply"]["request_id"] == request_id
                          and found["apply"]["state"] != "applying" and healthy(found), f"request {request_id}")
        if (report["apply"]["state"], report["ensemble"]["label"]) != (state, label):
            fail(f"request {request_id}: {report['apply']} {report['ensemble']}")
        print(f"apply {request_id}: {state}, {label} {report['apply']['detail']}")
        return report

    process = start(work)
    before = wait_for(work, healthy, "the chain did not start")
    pids = [item["pid"] for item in before["processes"]]
    report = ask("bad", "rejected", "SYNWAVE Lab", original.replace("bitrate_kbps = 64", "bitrate_kbps = 7"))
    if [item["pid"] for item in report["processes"]] != pids:
        fail("an invalid configuration restarted a program")
    ask("good", "applied", "SYNWAVE Two", changed)
    take(ETI_PORT, 3 * 6144)
    ask("undo", "applied", "SYNWAVE Lab")
    stop(work, process)
    if (work / "multiplex.conf").read_text(encoding="utf-8") != original:
        fail("the file of the operator was written")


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
                     # The files are off in the example; this run reads them.
                     ("# mux.eti_file = out.eti", "mux.eti_file = out.eti"), ("# mux.edi_file = out.edi", "mux.edi_file = out.edi"),
                     ("statistics_interval_ms = 1000", "statistics_interval_ms = 200"),
                     ("# channel_mode.1 = stereo", "channel_mode.1 = mono"),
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
    if report["audio"].get("stereo") is not False:
        fail(f"mono was chosen for sub-channel 1: {report['audio']}")
    if "SYNWAVE test signal, no audio" not in [label["text"] for label in pads.labels]:
        fail(f"the label did not arrive: {pads.labels}")
    with open(folder / "out" / "out.eti", "rb") as source:
        second, _, _ = decoder.subchannel_of_eti(source, 5)
    frame = (folder / "test.mp2").read_bytes()[:144]
    if frame not in second:
        fail("the frames of the file source did not arrive")

    external_encoders(folder, options, text, environment, decoder)
    packet_mode(folder, text)
    apply_configurations(folder, text)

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
