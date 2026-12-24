// =============================================================================
// SYNWAVE - tools/synwave_signal_fm.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// FM signal engine against a SIMULATED FPGA: a WAV file in, a file of composite blocks out. Nothing is transmitted and no
// device is driven. With --scenario, two simulated input modules instead of the WAV file. See docs/RUNNING.md.
#include <exception>
#include <string>
#include <vector>

#include "synwave/signal_inputs_run.hpp"

int main(int argc, char** argv) {
    try {
        const std::vector<std::string> arguments(argv + 1, argv + argc);
        for (const std::string& argument : arguments) {
            if (argument == "--scenario") {
                return synwave::mux::fmrun::scenario_program(arguments);
            }
        }
        return synwave::mux::fmrun::main_program(arguments);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "synwave-signal-fm: %s\n", error.what());
        return 1;
    }
}
