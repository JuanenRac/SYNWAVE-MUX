// =============================================================================
// SYNWAVE - include/synwave/fm_area.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif

// Memory shared between the FM signal engine (the writer of blocks) and the program that feeds the FPGA (their reader).
// A header of 128 bytes is followed by 4 slots of 4096 bytes: 32 bytes of queue item and 960 samples of 32 bits.
// Little-endian hosts only.

namespace synwave::mux {

static_assert(std::endian::native == std::endian::little, "the shared area and the block file are little-endian");

constexpr std::size_t kFmBlockSamples = 960;
constexpr std::size_t kFmBlockBytes = kFmBlockSamples * sizeof(std::int32_t);
constexpr std::size_t kFmSlots = 4;
constexpr std::size_t kFmSlotBytes = 4096;
constexpr std::size_t kFmAreaHeaderBytes = 128;
constexpr std::size_t kFmAreaBytes = kFmAreaHeaderBytes + kFmSlots * kFmSlotBytes;
constexpr std::uint32_t kAreaMagic = 0x4D535753;  // "SWSM"
constexpr std::uint16_t kAreaVersion = 1;
constexpr double kFullScaleDeviationHz = 150000.0;  // a sample of 2^31 stands for this much
constexpr std::uint64_t kTimeUnitsPerSecond = 6144000;
constexpr std::uint64_t kTimeUnitsPerSample = 32;  // at 192 kHz
constexpr std::uint64_t kTimeUnitsPerBlock = kFmBlockSamples * kTimeUnitsPerSample;
constexpr std::uint8_t kFormatFmMpx = 1;
constexpr std::uint16_t kFlagStart = 1;
constexpr std::uint16_t kFlagEnd = 2;

struct QueueItem {
    std::uint32_t slot = 0;
    std::uint32_t length = 0;
    std::uint8_t format = 0;
    std::uint8_t reserved0 = 0;
    std::uint16_t flags = 0;
    std::uint32_t sequence = 0;
    std::uint32_t generation = 0;
    std::uint32_t reserved1 = 0;
    std::uint64_t emit_time = 0;
};
static_assert(sizeof(QueueItem) == 32, "the queue item is 32 bytes");

enum class EngineState : std::uint32_t { Idle = 0, Preroll = 1, Run = 2, Stopping = 3, Held = 4, Error = 5 };
enum class LinkState : std::uint32_t { Stopped = 0, Fill = 1, Running = 2, Restart = 3 };

// Fields the reading side refreshes together, under a sequence lock.
struct LinkStatus {
    LinkState state = LinkState::Stopped;
    std::uint64_t time_now = 0;
    std::uint64_t monotonic_ns = 0;
    std::uint32_t time_epoch = 0;
    std::uint32_t active_generation = 0;
    std::uint64_t pps_time = 0;
    std::uint64_t pps_tai_second = 0;
    std::uint32_t cnt_late = 0;
    std::uint32_t cnt_empty = 0;
};

// A view over kFmAreaBytes of memory aligned to 8 bytes. It owns nothing.
class FmArea {
public:
    explicit FmArea(std::byte* memory) : memory_(memory) {}

    // Writer side: the fixed fields of a new area. A new engine_id makes the reader empty the channel.
    void format(std::uint16_t channel, std::uint64_t engine_id, std::uint32_t generation) {
        std::memset(memory_, 0, kFmAreaBytes);
        store<std::uint16_t>(4, kAreaVersion);
        store<std::uint16_t>(6, channel);
        store<std::uint32_t>(8, static_cast<std::uint32_t>(kFmSlots));
        store<std::uint32_t>(12, static_cast<std::uint32_t>(kFmSlotBytes));
        store<std::uint64_t>(16, engine_id);
        store<std::uint32_t>(24, generation);
        store<std::uint32_t>(0, kAreaMagic);
    }

    bool valid() const {
        return load<std::uint32_t>(0) == kAreaMagic && load<std::uint16_t>(4) == kAreaVersion &&
               load<std::uint32_t>(8) == kFmSlots && load<std::uint32_t>(12) == kFmSlotBytes;
    }
    std::uint16_t channel() const { return load<std::uint16_t>(6); }
    std::uint64_t engine_id() const { return load<std::uint64_t>(16); }
    std::uint32_t generation() const { return load<std::uint32_t>(24); }
    EngineState engine_state() const { return static_cast<EngineState>(load<std::uint32_t>(28)); }
    void set_engine_state(EngineState state) { store<std::uint32_t>(28, static_cast<std::uint32_t>(state)); }

    std::uint32_t producer() const { return load<std::uint32_t>(32, std::memory_order_acquire); }
    std::uint32_t consumer() const { return load<std::uint32_t>(64, std::memory_order_acquire); }
    bool full() const { return producer() - consumer() >= kFmSlots; }
    bool empty() const { return producer() == consumer(); }

    // Writes data, then the item, then moves the producer counter. False when there is no free slot.
    bool put(QueueItem item, const std::int32_t* samples) {
        if (full()) {
            return false;
        }
        const std::uint32_t count = load<std::uint32_t>(32);
        item.slot = count % kFmSlots;
        std::byte* slot = slot_memory(item.slot);
        std::memcpy(slot + kSlotDataOffset, samples, kFmBlockBytes);
        std::memcpy(slot, &item, sizeof(item));
        store<std::uint32_t>(32, count + 1, std::memory_order_release);
        return true;
    }

    // Reader side: copies the oldest block out and frees its slot. False when there is none.
    bool take(QueueItem& item, std::int32_t* samples) {
        if (empty()) {
            return false;
        }
        const std::uint32_t count = load<std::uint32_t>(64);
        const std::byte* slot = slot_memory(count % kFmSlots);
        std::memcpy(&item, slot, sizeof(item));
        std::memcpy(samples, slot + kSlotDataOffset, kFmBlockBytes);
        store<std::uint32_t>(64, count + 1, std::memory_order_release);
        return true;
    }

    void write_link(const LinkStatus& s) {
        const std::uint32_t lock = load<std::uint32_t>(120);
        store<std::uint32_t>(120, lock + 1);
        std::atomic_thread_fence(std::memory_order_release);
        store<std::uint32_t>(68, static_cast<std::uint32_t>(s.state));
        store<std::uint64_t>(72, s.time_now);
        store<std::uint64_t>(80, s.monotonic_ns);
        store<std::uint32_t>(88, s.time_epoch);
        store<std::uint32_t>(92, s.active_generation);
        store<std::uint64_t>(96, s.pps_time);
        store<std::uint64_t>(104, s.pps_tai_second);
        store<std::uint32_t>(112, s.cnt_late);
        store<std::uint32_t>(116, s.cnt_empty);
        store<std::uint32_t>(120, lock + 2, std::memory_order_release);
    }

    // False when the writer kept changing the fields; the caller tries again on its next tick.
    bool read_link(LinkStatus& s) const {
        for (int attempt = 0; attempt < 100; ++attempt) {
            const std::uint32_t before = load<std::uint32_t>(120, std::memory_order_acquire);
            if ((before & 1U) != 0) {
                continue;
            }
            LinkStatus r;
            r.state = static_cast<LinkState>(load<std::uint32_t>(68));
            r.time_now = load<std::uint64_t>(72);
            r.monotonic_ns = load<std::uint64_t>(80);
            r.time_epoch = load<std::uint32_t>(88);
            r.active_generation = load<std::uint32_t>(92);
            r.pps_time = load<std::uint64_t>(96);
            r.pps_tai_second = load<std::uint64_t>(104);
            r.cnt_late = load<std::uint32_t>(112);
            r.cnt_empty = load<std::uint32_t>(116);
            std::atomic_thread_fence(std::memory_order_acquire);
            if (load<std::uint32_t>(120) == before) {
                s = r;
                return true;
            }
        }
        return false;
    }

private:
    template <typename T>
    T load(std::size_t offset, std::memory_order order = std::memory_order_relaxed) const {
        return std::atomic_ref<T>(*reinterpret_cast<T*>(memory_ + offset)).load(order);
    }
    template <typename T>
    void store(std::size_t offset, T value, std::memory_order order = std::memory_order_relaxed) {
        std::atomic_ref<T>(*reinterpret_cast<T*>(memory_ + offset)).store(value, order);
    }
    static constexpr std::size_t kSlotDataOffset = sizeof(QueueItem);  // bytes: the samples follow the item

    std::byte* slot_memory(std::size_t slot) const { return memory_ + kFmAreaHeaderBytes + slot * kFmSlotBytes; }

    std::byte* memory_;
};

// The memory of one area: a memfd on Linux, whose descriptor another process can map, and plain memory elsewhere.
class SharedRegion {
public:
    SharedRegion() {
#if defined(__linux__)
        fd_ = memfd_create("synwave-fm-area", MFD_CLOEXEC);
        if (fd_ >= 0 && ftruncate(fd_, static_cast<off_t>(kFmAreaBytes)) == 0) {
            memory_ = map(fd_);
        }
#else
        fallback_.assign(kFmAreaBytes / sizeof(std::uint64_t), 0);
        memory_ = reinterpret_cast<std::byte*>(fallback_.data());
#endif
    }
    ~SharedRegion() {
#if defined(__linux__)
        if (memory_ != nullptr) {
            munmap(memory_, kFmAreaBytes);
        }
        if (fd_ >= 0) {
            close(fd_);
        }
#endif
    }
    SharedRegion(const SharedRegion&) = delete;
    SharedRegion& operator=(const SharedRegion&) = delete;

    std::byte* data() const { return memory_; }  // nullptr when the memory could not be made
    int descriptor() const { return fd_; }       // -1 without memfd

#if defined(__linux__)
    // A second mapping of a descriptor, as the reading process would make it; nullptr on failure.
    static std::byte* map(int fd) {
        void* at = mmap(nullptr, kFmAreaBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        return at == MAP_FAILED ? nullptr : static_cast<std::byte*>(at);
    }
#endif

private:
    std::byte* memory_ = nullptr;
    int fd_ = -1;
#if !defined(__linux__)
    std::vector<std::uint64_t> fallback_;
#endif
};

}  // namespace synwave::mux
