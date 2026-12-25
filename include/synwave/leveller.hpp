// =============================================================================
// SYNWAVE - include/synwave/leveller.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Loudness leveller of one programme: 48 kHz stereo 16 bit in and out, towards -23 LUFS (ITU-R BS.1770 loudness, the level
// of EBU R 128) with a true peak limiter at -2 dBTP. Much lighter than a normaliser that works at 192 kHz:
//  - the gain follows the gated loudness of the last ten seconds and moves slowly, so the dynamics of the programme stay;
//  - it looks 400 ms ahead, so a louder or a new passage is met before it sounds;
//  - silence is never amplified;
//  - the limiter measures the peaks between samples at four times the rate.
// The output is the input delayed by delay_frames(); flush() gives what is left.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <utility>
#include <vector>

namespace synwave {

class Leveller {
public:
    static constexpr int kRate = 48000;
    static constexpr double kTargetLufs = -23.0;
    static constexpr double kCeilingDbtp = -2.0;

    Leveller() : delay_(kLookFrames * 2), limiter_(kDelay * 2) {}

    // Stereo frames the output is behind the input.
    static constexpr std::size_t delay_frames() { return kLookFrames + kDelay; }

    double gain_db() const { return applied_db_; }

    // Takes `frames` interleaved stereo frames and appends what comes out to `out`.
    void process(const std::int16_t* in, std::size_t frames, std::vector<std::int16_t>& out) {
        for (std::size_t i = 0; i < frames; ++i) {
            const double left = in[2 * i] / 32768.0, right = in[2 * i + 1] / 32768.0;
            measure(left, right, std::abs(static_cast<int>(in[2 * i])), std::abs(static_cast<int>(in[2 * i + 1])));
            if (waiting_ == kLookFrames) level(out);
            delay_[2 * write_] = static_cast<float>(left);
            delay_[2 * write_ + 1] = static_cast<float>(right);
            write_ = (write_ + 1) % kLookFrames;
            ++waiting_;
        }
    }

    // What still waits, at the end of the programme. The leveller starts again afterwards.
    void flush(std::vector<std::int16_t>& out) {
        while (waiting_ > 0) level(out);
        for (std::size_t i = 0; i < kDelay; ++i) limit(0.0, 0.0, out);
        *this = Leveller();
    }

private:
    static constexpr std::size_t kBlock = kRate / 10;  // 100 ms
    static constexpr std::size_t kLookFrames = 4 * kBlock;
    static constexpr std::size_t kWindow = 100;        // momentary values of the last 10 s
    static constexpr std::size_t kShort = 30;          // and of the last 3 s
    static constexpr std::size_t kSmooth = 240;        // 5 ms: the attack of the limiter
    static constexpr std::size_t kHold = kSmooth + 8;
    static constexpr std::size_t kDelay = kSmooth + 9;
    static constexpr std::size_t kTaps = 12;
    static constexpr int kQuiet = 33;                  // -60 dBFS, as the watch for dead air
    static constexpr double kMaxBoost = 30.0, kMaxCut = -30.0;

    struct Biquad {
        double b0, b1, b2, a1, a2;
        double z1 = 0, z2 = 0;
        double step(double x) {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };
    // The K weighting of ITU-R BS.1770 at 48 kHz: a high shelf, then a high pass.
    static Biquad shelf() {
        return {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585};
    }
    static Biquad high_pass() { return {1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621}; }

    static double lufs(double energy) { return -0.691 + 10.0 * std::log10(std::max(energy, 1e-12)); }

    void measure(double left, double right, int peak_left, int peak_right) {
        const double l = high_[0].step(shelf_[0].step(left)), r = high_[1].step(shelf_[1].step(right));
        energy_ += l * l + r * r;
        block_peak_ = std::max({block_peak_, peak_left, peak_right});
        if (++in_block_ < kBlock) return;
        blocks_[block_count_ % 4] = energy_ / kBlock;
        ++block_count_;
        const bool quiet = block_peak_ < kQuiet;
        energy_ = 0;
        in_block_ = 0;
        block_peak_ = 0;
        quiet_blocks_ = quiet ? quiet_blocks_ + 1 : 0;
        const std::size_t used = std::min<std::size_t>(block_count_, 4);
        double momentary = 0;
        for (std::size_t i = 0; i < used; ++i) momentary += blocks_[i];
        momentary /= static_cast<double>(used);
        if (block_count_ >= 4 && !quiet && lufs(momentary) > -70.0) {
            history_.push_back(momentary);
            if (history_.size() > kWindow) history_.pop_front();
            follow();
        }
        move_duck();
    }

    // Mean energy of the newest `count` values that pass the relative gate, 10 LU under their mean.
    double gated(std::size_t count) const {
        const std::size_t from = history_.size() > count ? history_.size() - count : 0;
        double sum = 0;
        for (std::size_t i = from; i < history_.size(); ++i) sum += history_[i];
        const double gate = sum / static_cast<double>(history_.size() - from) * 0.1;
        double kept = 0;
        std::size_t number = 0;
        for (std::size_t i = from; i < history_.size(); ++i) {
            if (history_[i] >= gate) {
                kept += history_[i];
                ++number;
            }
        }
        return kept / static_cast<double>(number);
    }

    // One step of the gain, every 100 ms of programme.
    void follow() {
        const double wanted = std::clamp(kTargetLufs - lufs(gated(kWindow)), kMaxCut, kMaxBoost);
        ++measured_;
        if (measured_ == 1) {  // the first measure is taken at once: nothing but silence has gone out before
            gain_db_ = applied_db_ = wanted;
            return;
        }
        double up = 0.1, down = 0.2;  // dB each 100 ms
        if (measured_ <= kShort) {    // finding the level of a new programme
            up = down = 0.6;
        } else if (lufs(gated(kShort)) + gain_db_ > kTargetLufs + 5.0) {  // much louder all at once
            down = 0.8;
        }
        gain_db_ += std::clamp(wanted - gain_db_, -down, up);
    }

    // A boost is taken back during a silence and returns, with the look ahead, before the sound does.
    void move_duck() {
        if (quiet_blocks_ == 0) {
            duck_db_ = 0;
        } else if (quiet_blocks_ > 10) {
            duck_db_ += 0.6;
        }
        duck_db_ = std::clamp(duck_db_, 0.0, std::max(0.0, gain_db_));
    }

    // Takes the oldest frame of the look ahead, applies the gain and gives it to the limiter.
    void level(std::vector<std::int16_t>& out) {
        const std::size_t read = (write_ + kLookFrames - waiting_) % kLookFrames;
        --waiting_;
        const double aim = gain_db_ - duck_db_;
        // At most 100 dB each second, so that a step of the gain is not heard as a click.
        applied_db_ += std::clamp(aim - applied_db_, -100.0 / kRate, 100.0 / kRate);
        if (applied_db_ != factor_db_) {
            factor_db_ = applied_db_;
            factor_ = std::pow(10.0, applied_db_ / 20.0);
        }
        limit(delay_[2 * read] * factor_, delay_[2 * read + 1] * factor_, out);
    }

    // The peak between samples around the frame given six frames ago, at four times the rate (BS.1770, annex 2).
    double true_peak(double left, double right) {
        static constexpr double kPhase[2][kTaps] = {
            {0.0017089843750, 0.0109863281250, -0.0196533203125, 0.0332031250000, -0.0594482421875, 0.1373291015625,
             0.9721679687500, -0.1022949218750, 0.0476074218750, -0.0266113281250, 0.0148925781250, -0.0083007812500},
            {-0.0291748046875, 0.0292968750000, -0.0517578125000, 0.0891113281250, -0.1665039062500, 0.4650878906250,
             0.7797851562500, -0.2003173828125, 0.1015625000000, -0.0582275390625, 0.0330810546875, -0.0189208984375}};
        double peak = std::max(std::abs(left), std::abs(right));
        at_ = (at_ + 1) % kTaps;
        const double in[2] = {left, right};
        for (int side = 0; side < 2; ++side) {
            auto& ring = taps_[side];
            ring[at_] = ring[at_ + kTaps] = in[side];
            const double* newest = &ring[at_ + kTaps];
            for (const auto& phase : kPhase) {
                double forward = 0, backward = 0;  // the other two phases are these read backwards
                for (std::size_t i = 0; i < kTaps; ++i) {
                    const double value = newest[-static_cast<std::ptrdiff_t>(i)];
                    forward += phase[i] * value;
                    backward += phase[kTaps - 1 - i] * value;
                }
                peak = std::max({peak, std::abs(forward), std::abs(backward)});
            }
        }
        return peak;
    }

    void limit(double left, double right, std::vector<std::int16_t>& out) {
        // A little under the ceiling: the change of the gain itself and the 16 bit rounding add a trace.
        static const double ceiling = std::pow(10.0, (kCeilingDbtp - 0.3) / 20.0);
        static const double release = 1.0 - std::exp(-1.0 / (0.1 * kRate));
        const double peak = true_peak(left, right);
        const double needed = peak > ceiling ? ceiling / peak : 1.0;
        while (!minimum_.empty() && minimum_.back().second >= needed) minimum_.pop_back();
        minimum_.emplace_back(count_, needed);
        if (minimum_.front().first + kHold <= count_) minimum_.pop_front();
        held_ = std::min(minimum_.front().second, held_ + (1.0 - held_) * release);
        smooth_sum_ += held_ - smooth_[count_ % kSmooth];
        smooth_[count_ % kSmooth] = held_;
        const std::size_t slot = count_ % kDelay;
        if (count_ >= kDelay) {  // the slot holds the frame of kDelay frames ago
            const double gain = std::min(1.0, smooth_sum_ / kSmooth);
            for (std::size_t side = 0; side < 2; ++side) {
                const double value = std::round(limiter_[2 * slot + side] * gain * 32768.0);
                out.push_back(static_cast<std::int16_t>(std::clamp(value, -32768.0, 32767.0)));
            }
        }
        limiter_[2 * slot] = left;
        limiter_[2 * slot + 1] = right;
        ++count_;
    }

    static std::array<double, kSmooth> ones() {
        std::array<double, kSmooth> values{};
        values.fill(1.0);
        return values;
    }

    std::array<Biquad, 2> shelf_{shelf(), shelf()}, high_{high_pass(), high_pass()};
    std::array<double, 4> blocks_{};
    double energy_ = 0;
    std::size_t in_block_ = 0, block_count_ = 0, quiet_blocks_ = 0, measured_ = 0;
    int block_peak_ = 0;
    std::deque<double> history_;
    double gain_db_ = 0, applied_db_ = 0, duck_db_ = 0, factor_db_ = 0, factor_ = 1.0;

    std::vector<float> delay_;  // the look ahead
    std::size_t write_ = 0, waiting_ = 0;

    std::array<std::array<double, 2 * kTaps>, 2> taps_{};
    std::size_t at_ = 0, count_ = 0;
    std::deque<std::pair<std::size_t, double>> minimum_;  // the lowest gain needed of the last kHold frames
    double held_ = 1.0, smooth_sum_ = kSmooth;
    std::array<double, kSmooth> smooth_ = ones();
    std::vector<double> limiter_;
};

}  // namespace synwave
