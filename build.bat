@echo off
REM SYNWAVE-MUX - written by SYNWAVE-DOCS/tools/sync_ci_tools.py
cd /d "%~dp0"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
if errorlevel 1 exit /b 1
cmake --build build --config Debug
if errorlevel 1 exit /b 1
