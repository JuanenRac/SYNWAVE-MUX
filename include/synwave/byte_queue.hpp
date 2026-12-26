// =============================================================================
// SYNWAVE - include/synwave/byte_queue.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace synwave::mux {

// Bytes waiting in order, in one block of memory that is used again: what a sub-channel holds between its source and the
// multiplex. It moves what is left to the front only when the free room at the front is the larger part.
class ByteQueue {
public:
    std::size_t size() const { return data_.size() - head_; }

    void push(const std::uint8_t* bytes, std::size_t count) {
        if (head_ > 0 && (head_ >= size() || data_.size() + count > data_.capacity())) {
            data_.erase(data_.begin(), data_.begin() + static_cast<std::ptrdiff_t>(head_));
            head_ = 0;
        }
        data_.insert(data_.end(), bytes, bytes + count);
    }

    // The first `count` bytes (no more than size()) into `out`, and out of the queue.
    void take(std::size_t count, std::vector<std::uint8_t>& out) {
        const auto from = data_.begin() + static_cast<std::ptrdiff_t>(head_);
        out.assign(from, from + static_cast<std::ptrdiff_t>(count));
        drop(count);
    }

    void drop(std::size_t count) {
        head_ += std::min(count, size());
        if (head_ == data_.size()) {
            clear();
        }
    }

    void clear() {
        data_.clear();
        head_ = 0;
    }

private:
    std::vector<std::uint8_t> data_;
    std::size_t head_ = 0;
};

}  // namespace synwave::mux
