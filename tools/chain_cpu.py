#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tools/chain_cpu.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Which cores the programs of a chain run on (cpu_affinity, cpu_affinity.mux and cpu_affinity.N).

"auto" keeps them on the fast cores of a machine that has two kinds (such as 4x Cortex-A76 + 4x Cortex-A55) and
restricts nothing where all are alike; "off" restricts nothing; a list such as 4-7 or 0,2 is taken as written. The same
rule as synwave_core.outputs, with the same cases (tests/data/affinity_cases.json). Linux only: elsewhere nothing is
restricted.
"""
from __future__ import annotations

import os
import re
from pathlib import Path

CPU_MAX = 1023
SYSFS = Path("/sys/devices/system/cpu")


def topology(root: Path = SYSFS) -> dict:
    """{cpu: capacity}; where the kernel gives none, the highest frequency. {} when neither is known for every CPU."""
    folders = sorted((path for path in root.glob("cpu[0-9]*") if path.name[3:].isdigit()), key=lambda path: int(path.name[3:]))
    for name in ("cpu_capacity", "cpufreq/cpuinfo_max_freq"):
        found = {}
        for folder in folders:
            try:
                found[int(folder.name[3:])] = int((folder / name).read_text().strip())
            except (OSError, ValueError):
                break
        if found and len(found) == len(folders):
            return found
    return {}


def big_cores(capacities: dict) -> list:
    """The fast cores: at least half way between the slowest and the fastest; empty when all are alike."""
    if not capacities:
        return []
    low, high = min(capacities.values()), max(capacities.values())
    return [] if low == high else sorted(cpu for cpu, value in capacities.items() if 2 * value >= low + high)


def affinity_cpus(setting: str, capacities: dict) -> list:
    """The cores asked for; empty: not restricted. ValueError for a setting that is not understood."""
    if setting == "off":
        return []
    if setting == "auto":
        return big_cores(capacities)
    if not re.fullmatch(r"\d{1,4}(-\d{1,4})?(,\d{1,4}(-\d{1,4})?)*", setting):
        raise ValueError("cpu_affinity is auto, off or a list such as 4-7 or 0,2")
    found = set()
    for part in setting.split(","):
        first, _, last = part.partition("-")
        low, high = int(first), int(last or first)
        if low > high or high > CPU_MAX:
            raise ValueError("cpu_affinity names a range that does not exist")
        found.update(range(low, high + 1))
    return sorted(found)


def usable(cpus: list) -> list:
    """Those of `cpus` this process may run on; empty (not restricted) when there is none or the system cannot say."""
    if not cpus or not hasattr(os, "sched_getaffinity"):
        return []
    return sorted(set(cpus) & os.sched_getaffinity(0))


def pin(cpus: list):
    """What a child runs before its program to stay on `cpus`; None when nothing is restricted."""
    if not cpus:
        return None
    return lambda: os.sched_setaffinity(0, cpus)
