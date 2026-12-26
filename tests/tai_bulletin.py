#!/usr/bin/env python3
# =============================================================================
# SYNWAVE - tests/tai_bulletin.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""Writes a TAI-UTC bulletin (leap-seconds.list form) for the test runs, so that no program has to download one before
it can put a time stamp in EDI. It holds only the last step, 37 s, and says it lasts half a year from now: for tests,
never for a station.

    python3 tests/tai_bulletin.py FILE [FILE ...]
"""
from __future__ import annotations

import sys
import time
from pathlib import Path

NTP_UNIX = 2208988800


def main() -> None:
    expires = int(time.time()) + 180 * 86400 + NTP_UNIX
    text = f"#@\t{expires}\n3692217600\t37\t# 1 Jan 2017\n"
    for name in sys.argv[1:]:
        Path(name).write_text(text, encoding="ascii", newline="\n")
        print(f"TAI-UTC bulletin written to {name}")


if __name__ == "__main__":
    main()
