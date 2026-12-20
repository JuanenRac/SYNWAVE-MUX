#!/usr/bin/env bash
# SYNWAVE-MUX. Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>. GPL-3.0-or-later.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
ctest --test-dir build -C Debug --output-on-failure
