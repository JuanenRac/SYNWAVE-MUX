@echo off
REM SYNWAVE-MUX - written by SYNWAVE-DOCS/tools/sync_ci_tools.py
REM Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
cd /d "%~dp0"
ctest --test-dir build -C Debug --output-on-failure
if errorlevel 1 exit /b 1
