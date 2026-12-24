// =============================================================================
// SYNWAVE - include/synwave/sim_input_module.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

#include "synwave/rtp.hpp"

// SIMULATED input module: it makes the RTP packets of a test tone, with its signal state in the header extension, on a
// clock that only moves when advance() is called. There is no capture and no hardware behind it.

namespace synwave::mux {

enum class SimState : std::uint8_t {
    On = 0,
    Lost,      // no packets at all
    NoSignal,  // packets of zeros, "signal present" off
    Unlocked,  // packets of audio, "locked" off
    Silent,    // packets of zeros that claim a signal
    Frozen,    // the same packet again and again
    Inverted   // right channel in opposite phase
};

struct SimModuleSettings {
    rtp::Format format;
    double tone_hz = 997.0;  // no whole number of periods in 100 ms, so the tone never looks frozen
    double level = 0.3;      // peak of the tone
    double clock_ppm = 0.0;  // error of the clock of the module
    double loss = 0.0;       // probability of losing a packet, from a fixed seed
    std::uint32_t ssrc = 0x53494D31;
};

class SimInputModule {
public:
    static constexpr std::size_t kFrames = 48;  // 1 ms at 48 kHz

    explicit SimInputModule(const SimModuleSettings& settings) : settings_(settings), random_(settings.ssrc) {}

    void set_state(SimState state) { state_ = state; }
    SimState state() const { return state_; }

    // Gives the packets of `seconds` to `send(const std::vector<std::uint8_t>&)`.
    template <typename Send>
    void advance(double seconds, Send send) {
        owed_ += seconds * settings_.format.rate_hz * (1.0 + settings_.clock_ppm * 1e-6);
        while (owed_ >= static_cast<double>(kFrames)) {
            owed_ -= static_cast<double>(kFrames);
            make();
            const bool dropped = settings_.loss > 0.0 && std::uniform_real_distribution<double>(0.0, 1.0)(random_) < settings_.loss;
            if (state_ != SimState::Lost && !dropped) {
                send(packet_);
            }
            ++sequence_;
            timestamp_ += static_cast<std::uint32_t>(kFrames);
        }
    }

private:
    void make() {
        std::array<float, 2 * kFrames> samples{};
        const unsigned channels = settings_.format.channels;
        const bool quiet = state_ == SimState::NoSignal || state_ == SimState::Silent;
        for (std::size_t n = 0; n < kFrames; ++n) {
            const std::uint64_t at = state_ == SimState::Frozen ? n : frame_ + n;
            const double s = quiet ? 0.0
                                   : settings_.level * std::sin(6.283185307179586 * settings_.tone_hz * static_cast<double>(at) /
                                                                settings_.format.rate_hz);
            for (unsigned c = 0; c < channels; ++c) {
                samples[n * channels + c] = static_cast<float>(c == 1 && state_ == SimState::Inverted ? -s : s);
            }
        }
        frame_ += kFrames;
        std::uint8_t flags = rtp::kModulePresent | rtp::kModuleLocked;
        if (state_ == SimState::NoSignal) {
            flags = rtp::kModuleLocked;
        } else if (state_ == SimState::Unlocked) {
            flags = rtp::kModulePresent;
        }
        rtp::write(packet_, settings_.format, sequence_, timestamp_, settings_.ssrc, samples.data(), kFrames, flags);
    }

    SimModuleSettings settings_;
    std::mt19937 random_;
    std::vector<std::uint8_t> packet_;
    std::uint64_t frame_ = 0;
    double owed_ = 0.0;
    std::uint32_t timestamp_ = 0;
    std::uint16_t sequence_ = 0;
    SimState state_ = SimState::On;
};

}  // namespace synwave::mux
