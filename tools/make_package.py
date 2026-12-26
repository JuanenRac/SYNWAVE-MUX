#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tools/make_package.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Packs the multiplexer, the leveller, the stations service and its installer into the installable package of one processor. It signs nothing.

    python3 tools/make_package.py --build build --out out --arch arm64|amd64

The arm64 package is synwave-mux-X.Y.Z.tgz (the name the compute module installs); the amd64 one ends in -amd64.tgz.
The signature of a package covers its part, its version and its SHA-256. Every program has to be an ELF of the
processor asked for.
"""
from __future__ import annotations

import argparse
import gzip
import io
import json
import os
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PART = "mux"
# the machine number of an ELF header
MACHINES = {"arm64": 0xB7, "amd64": 0x3E}
PROGRAMS = ("synwave-muxd", "libsynwave-leveller.so")
# (file of the repository, name in the package)
FILES = (("tools/install_stations.sh", "install_stations.sh"), ("docs/examples/stations.example.json", "stations.example.json"))
PYTHON = ("chain_audio.py", "chain_cpu.py", "chain_network.py", "synwave_stations.py", "station_audio.py",
          "station_languages.py", "station_leveller.py", "station_model.py", "station_net.py", "station_text.py", "synwave_chain.py")


def is_elf(data: bytes, arch: str) -> bool:
    return data[:5] == b"\x7fELF\x02" and int.from_bytes(data[18:20], "little") == MACHINES[arch]


def entries(build: Path, root: Path, version: str, arch: str) -> list[tuple[str, bytes, int]]:
    """(name in the package, content, mode), in a fixed order."""
    found = [("VERSION", (version + "\n").encode(), 0o644)]
    for name in PROGRAMS:
        data = (build / name).read_bytes()
        if not is_elf(data, arch):
            raise SystemExit(f"make_package: {name} is not a program for {arch}")
        found.append((name, data, 0o755))
    for source, name in (*FILES, *((f"tools/{item}", item) for item in PYTHON)):
        found.append((name, (root / source).read_bytes().replace(b"\r\n", b"\n"), 0o644))
    return found


def write(target: Path, files: list[tuple[str, bytes, int]], stamp: int) -> None:
    with open(target, "wb") as raw, gzip.GzipFile(filename="", mode="wb", fileobj=raw, compresslevel=9, mtime=0) as zipped:
        with tarfile.open(fileobj=zipped, mode="w", format=tarfile.GNU_FORMAT) as tar:
            for name, data, mode in files:
                info = tarfile.TarInfo(name)
                info.size, info.mode, info.mtime = len(data), mode, stamp
                tar.addfile(info, io.BytesIO(data))


def main(arguments: list[str] | None = None, root: Path = ROOT) -> int:
    parser = argparse.ArgumentParser(description="Pack the installable package of one processor (unsigned).")
    parser.add_argument("--build", required=True, help="folder with the built programs")
    parser.add_argument("--out", required=True)
    parser.add_argument("--arch", required=True, choices=sorted(MACHINES))
    o = parser.parse_args(arguments)
    version = os.environ.get("VERSION") or json.loads((root / "synwave.project.json").read_text(encoding="utf-8"))["version"]
    files = entries(Path(o.build), root, version, o.arch)
    out = Path(o.out)
    out.mkdir(parents=True, exist_ok=True)
    target = out / f"synwave-{PART}-{version}{'' if o.arch == 'arm64' else '-' + o.arch}.tgz"
    write(target, files, int(os.environ.get("SOURCE_DATE_EPOCH", "0")))
    print(f"{target.name}: {len(files)} files")
    return 0


if __name__ == "__main__":
    sys.exit(main())
