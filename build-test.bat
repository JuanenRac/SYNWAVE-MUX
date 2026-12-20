@echo off
REM SYNWAVE-MUX - written by SYNWAVE-DOCS/tools/sync_ci_tools.py
REM Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
cd /d "%~dp0"
python tools/synwave_ci_validate.py
if errorlevel 1 exit /b 1
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
if errorlevel 1 exit /b 1
cmake --build build --config Debug
if errorlevel 1 exit /b 1
ctest --test-dir build -C Debug --output-on-failure
if errorlevel 1 exit /b 1
