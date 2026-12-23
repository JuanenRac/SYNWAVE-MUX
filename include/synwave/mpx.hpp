// =============================================================================
// SYNWAVE - include/synwave/mpx.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "synwave/mpx_config.hpp"
#include "synwave/rds.hpp"

namespace synwave::mux {

// Model of the FM stereo composite (MPX) signal, one sample at a time:
//   audio_level * (L+R)/2                      mono sum, baseband
// + audio_level * (L-R)/2 * sin(2 * 38 kHz)    stereo difference, suppressed-carrier subcarrier at 38 kHz
// + pilot_level * sin(19 kHz)                  pilot, the phase reference of the other two
// + rds_level * data * sin(3 * 19 kHz)         RDS on 57 kHz, locked to the pilot
// The audio is expected to be already pre-emphasised and band-limited to 15 kHz. A sample of 1.0 stands for max_deviation_hz
// of carrier deviation. The model runs on a host with synthetic signals only; it drives no hardware.
class MpxEncoder {
public:
    explicit MpxEncoder(const MpxConfig& config) : config_(config), bits_(config) {
        const std::string problem = validate(config);
        if (!problem.empty()) {
            throw std::invalid_argument(problem);
        }
        step_ = kPilotHz / config.sample_rate_hz;
        current_bit_ = config.rds_enabled ? bits_.next_bit() : 0;
    }

    // One composite sample from one left and one right audio sample (clamped to -1..+1; a sample that is not a number counts as
    // silence, so a bad sample from upstream cannot put a non-finite value in the composite).
    double process(double left, double right) {
        const double l = std::isnan(left) ? 0.0 : std::clamp(left, -1.0, 1.0);
        const double r = std::isnan(right) ? 0.0 : std::clamp(right, -1.0, 1.0);
        const double mid = 0.5 * (l + r);
        const double side = 0.5 * (l - r);
        double out = config_.audio_level * mid;
        if (config_.stereo) {
            out += config_.audio_level * side * std::sin(kTwoPi * 2.0 * phase_);
            out += config_.pilot_level * std::sin(kTwoPi * phase_);
        }
        if (config_.rds_enabled) {
            const double bit_phase = (static_cast<double>(cycle_in_bit_) + phase_) / rds::kPilotCyclesPerBit;
            const double data = (current_bit_ != 0 ? 1.0 : -1.0) * std::sin(kTwoPi * bit_phase);
            out += config_.rds_level * data * std::sin(kTwoPi * 3.0 * phase_);
        }
        advance();
        return out;
    }

    // New RDS content (name, text, flags, frequencies, clock and other stations) while the composite runs; levels and
    // switches of the composite keep their values. An empty string on success; otherwise the problem, and nothing changes.
    std::string update_rds(const MpxConfig& source) {
        MpxConfig next = config_;
        next.rds_pi = source.rds_pi;
        next.rds_ps = source.rds_ps;
        next.rds_radiotext = source.rds_radiotext;
        next.rds_pty = source.rds_pty;
        next.rds_tp = source.rds_tp;
        next.rds_ta = source.rds_ta;
        next.rds_music = source.rds_music;
        next.rds_af = source.rds_af;
        next.rds_ct = source.rds_ct;
        next.rds_ct_offset_half_hours = source.rds_ct_offset_half_hours;
        next.rds_eon = source.rds_eon;
        next.rds_sequence = source.rds_sequence;
        const std::string problem = bits_.update(next);
        if (problem.empty()) {
            config_ = next;
        }
        return problem;
    }

    // UTC time of the next RDS group, for the clock-time (see rds::GroupScheduler::set_clock).
    void set_clock(double unix_seconds) { bits_.set_clock(unix_seconds); }

    // Carrier deviation, in hertz, that a composite sample stands for.
    double deviation_hz(double sample) const { return sample * config_.max_deviation_hz; }

    const MpxConfig& config() const { return config_; }

private:
    static constexpr double kTwoPi = 6.283185307179586476925286766559;

    void advance() {
        phase_ += step_;
        if (phase_ >= 1.0) {
            phase_ -= 1.0;
            if (++cycle_in_bit_ == rds::kPilotCyclesPerBit) {
                cycle_in_bit_ = 0;
                if (config_.rds_enabled) {
                    current_bit_ = bits_.next_bit();
                }
            }
        }
    }

    MpxConfig config_;
    rds::BitStream bits_;
    double step_ = 0.0;
    double phase_ = 0.0;
    int cycle_in_bit_ = 0;
    int current_bit_ = 0;
};

}  // namespace synwave::mux
