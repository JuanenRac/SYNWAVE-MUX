// =============================================================================
// SYNWAVE - tests/test_fm_area.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
// Host checks of the shared memory area and of the simulated FPGA that reads it.
#include "synwave/fm_area.hpp"
#include "synwave/sim_fpga_fm.hpp"

#include <thread>
#include <vector>

#include "check.hpp"

namespace {

using namespace synwave::mux;

QueueItem item(std::uint32_t sequence, std::uint64_t time, std::uint16_t flags) {
    QueueItem i;
    i.length = static_cast<std::uint32_t>(kFmBlockBytes);
    i.format = kFormatFmMpx;
    i.flags = flags;
    i.sequence = sequence;
    i.generation = 1;
    i.emit_time = time;
    return i;
}

}  // namespace

int main() {
    SharedRegion region;
    CHECK(region.data() != nullptr);
    FmArea area(region.data());
    area.format(3, 77, 1);
    CHECK(area.valid() && area.channel() == 3 && area.engine_id() == 77 && area.empty() && !area.full());

    std::vector<std::int32_t> block(kFmBlockSamples, 5);
    std::vector<std::int32_t> back(kFmBlockSamples);
    QueueItem got;
    CHECK(!area.take(got, back.data()));
    for (std::uint32_t i = 0; i < kFmSlots; ++i) {
        CHECK(area.put(item(i, i, 0), block.data()));
    }
    CHECK(area.full() && !area.put(item(9, 9, 0), block.data()));
    CHECK(area.take(got, back.data()) && got.sequence == 0 && got.slot == 0 && back == block);

#if defined(__linux__)
    // A second mapping of the descriptor sees the same memory, as another process would.
    std::byte* second = SharedRegion::map(region.descriptor());
    CHECK(second != nullptr && second != region.data());
    FmArea view(second);
    CHECK(view.valid() && view.producer() == 4 && view.consumer() == 1);
    munmap(second, kFmAreaBytes);
#endif

    // Writer and reader in two threads: every block arrives once, in order and whole.
    area.format(0, 1, 1);
    constexpr std::int32_t kCount = 2000;
    std::thread writer([&area] {
        std::vector<std::int32_t> data(kFmBlockSamples);
        for (std::int32_t n = 0; n < kCount;) {
            data.assign(kFmBlockSamples, n);
            if (area.put(item(static_cast<std::uint32_t>(n), 0, 0), data.data())) {
                ++n;
            } else {
                std::this_thread::yield();
            }
        }
    });
    bool whole = true;
    for (std::int32_t n = 0; n < kCount;) {
        if (area.take(got, back.data())) {
            whole = whole && got.sequence == static_cast<std::uint32_t>(n) && back.front() == n && back.back() == n;
            ++n;
        } else {
            std::this_thread::yield();
        }
    }
    writer.join();
    CHECK(whole);

    // The simulated FPGA: blocks wait for their time, a gap leaves it empty, late blocks are counted.
    area.format(0, 2, 1);
    std::vector<std::uint64_t> times;
    SimFpgaFm fpga(area, [&times](const QueueItem& i, const SimFpgaFm::Samples&) { times.push_back(i.emit_time); });
    fpga.advance(0.005);
    LinkStatus link;
    CHECK(area.read_link(link) && link.time_now == 30720 && link.cnt_late == 0);
    const std::uint64_t first = fpga.time_now() + 5 * kTimeUnitsPerBlock;
    for (std::uint32_t i = 0; i < 4; ++i) {
        CHECK(area.put(item(i, first + i * kTimeUnitsPerBlock, i == 0 ? kFlagStart : 0), block.data()));
    }
    fpga.advance(0.005);
    CHECK(fpga.state() == ChannelState::Ready && times.empty());
    for (int i = 0; i < 20; ++i) {
        fpga.advance(0.005);
    }
    CHECK(times.size() == 4 && times.front() == first && fpga.state() == ChannelState::Empty && fpga.empties() == 1);
    CHECK(area.put(item(4, fpga.time_now() - 1, kFlagStart), block.data()));
    fpga.advance(0.005);
    CHECK(fpga.late() == 1 && times.size() == 4);
    // END closes the channel without counting it as empty.
    CHECK(area.put(item(5, fpga.time_now() + 2 * kTimeUnitsPerBlock, kFlagStart | kFlagEnd), block.data()));
    for (int i = 0; i < 4; ++i) {
        fpga.advance(0.005);
    }
    CHECK(times.size() == 5 && fpga.state() == ChannelState::Off && fpga.empties() == 1);
    // A wrong length faults the channel.
    QueueItem bad = item(6, fpga.time_now() + kTimeUnitsPerBlock * 2, kFlagStart);
    bad.length = 16;
    CHECK(area.put(bad, block.data()));
    fpga.advance(0.005);
    CHECK(fpga.state() == ChannelState::Fault && fpga.errors() == 1);
    return 0;
}
