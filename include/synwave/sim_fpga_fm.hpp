// =============================================================================
// SYNWAVE - include/synwave/sim_fpga_fm.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>

#include "synwave/fm_area.hpp"

// SIMULATED FPGA side of one FM channel. It takes blocks from the shared area, keeps them as the board memory would, and
// hands each one to a sink at its emission time, on a clock that only moves when advance() is called. It drives no
// hardware and nothing is emitted.

namespace synwave::mux {

enum class ChannelState : std::uint8_t { Off = 0, Fill = 1, Ready = 2, Run = 3, Empty = 4, Fault = 5 };

class SimFpgaFm {
public:
    static constexpr std::size_t kQueueDepth = 10;  // blocks held beyond the shared area
    static constexpr std::size_t kFillLevel = 4;
    static constexpr std::uint64_t kLinkPeriod = kTimeUnitsPerSecond / 10;

    using Samples = std::array<std::int32_t, kFmBlockSamples>;
    using Sink = std::function<void(const QueueItem&, const Samples&)>;

    // `clock_ppm` is the error of the simulated sample clock against the time of the caller.
    SimFpgaFm(FmArea area, Sink sink, double clock_ppm = 0.0) : area_(area), sink_(std::move(sink)), clock_ppm_(clock_ppm) {}

    std::uint64_t time_now() const { return time_; }
    ChannelState state() const { return state_; }
    std::uint32_t late() const { return late_; }
    std::uint32_t empties() const { return empty_; }
    std::uint32_t errors() const { return errors_; }
    std::uint64_t emitted() const { return emitted_; }

    // Fault injection: the sample clock is lost and every channel stops.
    void lose_clock() {
        ++epoch_;
        queue_.clear();
        state_ = ChannelState::Off;
        chained_ = false;
        publish();
    }

    // Moves the clock by `seconds` of the caller and does what falls due.
    void advance(double seconds) {
        elapsed_ns_ += static_cast<std::uint64_t>(seconds * 1e9 + 0.5);
        remainder_ += seconds * static_cast<double>(kTimeUnitsPerSecond) * (1.0 + clock_ppm_ * 1e-6);
        const std::uint64_t whole = static_cast<std::uint64_t>(remainder_ + 1e-6);
        remainder_ -= static_cast<double>(whole);
        time_ += whole;
        accept();
        emit();
        accept();
        if (time_ >= next_publish_) {
            next_publish_ = time_ + kLinkPeriod;
            publish();
        }
    }

    void publish() {
        LinkStatus s;
        s.state = state_ == ChannelState::Run ? LinkState::Running : state_ == ChannelState::Off ? LinkState::Stopped : LinkState::Fill;
        s.time_now = time_;
        s.monotonic_ns = elapsed_ns_;
        s.time_epoch = epoch_;
        s.active_generation = area_.generation();
        s.cnt_late = late_;
        s.cnt_empty = empty_;
        area_.write_link(s);
    }

private:
    struct Block {
        QueueItem item;
        Samples samples;
    };

    void accept() {
        if (!area_.valid()) {
            return;
        }
        if (area_.engine_id() != engine_) {
            engine_ = area_.engine_id();
            queue_.clear();
            state_ = ChannelState::Off;
            chained_ = false;
        }
        while (queue_.size() < kQueueDepth && !area_.empty()) {
            Block block;
            area_.take(block.item, block.samples.data());
            check(block);
        }
    }

    void check(const Block& block) {
        const QueueItem& item = block.item;
        const bool start = (item.flags & kFlagStart) != 0;
        if (item.length != kFmBlockBytes || item.format != kFormatFmMpx || item.reserved0 != 0 || item.reserved1 != 0 ||
            (item.flags & ~(kFlagStart | kFlagEnd)) != 0 || item.generation != area_.generation()) {
            ++errors_;
            queue_.clear();
            state_ = ChannelState::Fault;
            chained_ = false;
            return;
        }
        if (state_ == ChannelState::Fault) {
            return;
        }
        if (item.emit_time < time_) {
            ++late_;
            chained_ = false;
            publish();
            return;
        }
        if (start) {
            queue_.clear();
            state_ = ChannelState::Fill;
        } else if (!chained_ || item.emit_time != next_time_) {
            ++errors_;  // a gap without START: the channel waits for a new series
            return;
        }
        chained_ = (item.flags & kFlagEnd) == 0;
        next_time_ = item.emit_time + kTimeUnitsPerBlock;
        queue_.push_back(block);
        if (state_ == ChannelState::Fill && (queue_.size() >= kFillLevel || !chained_)) {
            state_ = ChannelState::Ready;
        } else if (state_ == ChannelState::Empty) {
            state_ = ChannelState::Fill;
        }
    }

    void emit() {
        while (!queue_.empty() && queue_.front().item.emit_time <= time_) {
            const Block& block = queue_.front();
            state_ = ChannelState::Run;
            running_until_ = block.item.emit_time + kTimeUnitsPerBlock;
            const bool end = (block.item.flags & kFlagEnd) != 0;
            if (sink_) {
                sink_(block.item, block.samples);
            }
            ++emitted_;
            queue_.pop_front();
            if (end) {
                state_ = ChannelState::Off;
            }
        }
        if (state_ == ChannelState::Run && queue_.empty() && time_ >= running_until_) {
            state_ = ChannelState::Empty;
            ++empty_;
            chained_ = false;
            publish();
        }
    }

    FmArea area_;
    Sink sink_;
    double clock_ppm_;
    std::deque<Block> queue_;
    ChannelState state_ = ChannelState::Off;
    std::uint64_t engine_ = 0;
    std::uint64_t time_ = 0;
    std::uint64_t next_time_ = 0;
    std::uint64_t running_until_ = 0;
    std::uint64_t next_publish_ = 0;
    std::uint64_t elapsed_ns_ = 0;
    std::uint64_t emitted_ = 0;
    double remainder_ = 0.0;
    std::uint32_t epoch_ = 1;
    std::uint32_t late_ = 0;
    std::uint32_t empty_ = 0;
    std::uint32_t errors_ = 0;
    bool chained_ = false;
};

}  // namespace synwave::mux
