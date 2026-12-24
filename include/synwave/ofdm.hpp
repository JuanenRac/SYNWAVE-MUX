// =============================================================================
// SYNWAVE - include/synwave/ofdm.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

#include "synwave/channel_coding.hpp"
#include "synwave/multiplex.hpp"

namespace synwave::mux::dab {

// The COFDM signal of DAB transmission mode I after ETSI EN 300 401 clause 14, as complex baseband samples in memory at
// 2 048 000 samples a second. It is a reference model for the modulator that is to be built in the FPGA: it computes samples
// on a host, drives no device and has not been compared with a receiver. No transmitter identification (TII).

constexpr std::size_t kCarriers = 1536;
constexpr std::size_t kFftSize = 2048;
constexpr std::size_t kGuardSamples = 504;
constexpr std::size_t kSymbolSamples = kFftSize + kGuardSamples;  // 2552
constexpr std::size_t kNullSamples = 2656;
constexpr std::size_t kSymbols = 76;  // the phase reference symbol, 3 of the FIC and 72 of the MSC
constexpr std::size_t kFrameSamples = kNullSamples + kSymbols * kSymbolSamples;  // 196 608: 96 ms
constexpr std::size_t kSampleRateHz = 2048000;
constexpr double kPi = 3.141592653589793238462643383279502884;

using Sample = std::complex<float>;

// Frequency interleaving (clause 14.6): the carrier, -768 to 768 without 0, of each of the 1536 QPSK symbols.
inline std::array<int, kCarriers> frequency_interleaver() {
    std::array<int, kCarriers> out{};
    unsigned value = 0;
    std::size_t n = 0;
    for (std::size_t i = 0; i < kFftSize; ++i) {
        if (value >= 256 && value <= 1792 && value != 1024) {
            out[n++] = static_cast<int>(value) - 1024;
        }
        value = (13 * value + 511) % kFftSize;
    }
    return out;
}

// The phase reference symbol (clause 14.3.2, tables 23 and 24): the phase of carrier k in quarters of a turn, 0 to 3.
inline unsigned phase_reference_quarters(int k) {
    static constexpr std::uint8_t h[4][32] = {
        {0, 2, 0, 0, 0, 0, 1, 1, 2, 0, 0, 0, 2, 2, 1, 1, 0, 2, 0, 0, 0, 0, 1, 1, 2, 0, 0, 0, 2, 2, 1, 1},
        {0, 3, 2, 3, 0, 1, 3, 0, 2, 1, 2, 3, 2, 3, 3, 0, 0, 3, 2, 3, 0, 1, 3, 0, 2, 1, 2, 3, 2, 3, 3, 0},
        {0, 0, 0, 2, 0, 2, 1, 3, 2, 2, 0, 2, 2, 0, 1, 3, 0, 0, 0, 2, 0, 2, 1, 3, 2, 2, 0, 2, 2, 0, 1, 3},
        {0, 1, 2, 1, 0, 3, 3, 2, 2, 3, 2, 1, 2, 1, 3, 2, 0, 1, 2, 1, 0, 3, 3, 2, 2, 3, 2, 1, 2, 1, 3, 2}};
    // i and n of table 23, one pair for each block of 32 carriers from -768 to 768.
    static constexpr std::uint8_t row[48] = {0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3,
                                             0, 3, 2, 1, 0, 3, 2, 1, 0, 3, 2, 1, 0, 3, 2, 1, 0, 3, 2, 1, 0, 3, 2, 1};
    static constexpr std::uint8_t shift[48] = {1, 2, 0, 1, 3, 2, 2, 3, 2, 1, 2, 3, 1, 2, 3, 3, 2, 2, 2, 1, 1, 3, 1, 2,
                                               3, 1, 1, 1, 2, 2, 1, 0, 2, 2, 3, 3, 0, 2, 1, 3, 3, 3, 3, 0, 3, 0, 1, 1};
    if (k == 0 || k < -768 || k > 768) {
        return 0;
    }
    const std::size_t block = k < 0 ? static_cast<std::size_t>(k + 768) / 32 : 24 + static_cast<std::size_t>(k - 1) / 32;
    const std::size_t j = k < 0 ? static_cast<std::size_t>(k + 768) % 32 : static_cast<std::size_t>(k - 1) % 32;
    return (h[row[block]][j] + shift[block]) % 4U;
}

// Radix-2 transform of a power of two of points, in place; `inverse` uses the positive exponent. No scaling.
inline void fft(std::vector<std::complex<double>>& x, bool inverse) {
    const std::size_t size = x.size();
    for (std::size_t i = 1, j = 0; i < size; ++i) {
        std::size_t bit = size >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j |= bit;
        if (i < j) {
            std::swap(x[i], x[j]);
        }
    }
    for (std::size_t length = 2; length <= size; length <<= 1) {
        const double step = (inverse ? 2.0 : -2.0) * kPi / static_cast<double>(length);
        for (std::size_t i = 0; i < length / 2; ++i) {
            const std::complex<double> w(std::cos(step * static_cast<double>(i)), std::sin(step * static_cast<double>(i)));
            for (std::size_t at = i; at < size; at += length) {
                const std::complex<double> a = x[at];
                const std::complex<double> b = x[at + length / 2] * w;
                x[at] = a + b;
                x[at + length / 2] = a - b;
            }
        }
    }
}

constexpr std::size_t carrier_bin(int k) { return k >= 0 ? static_cast<std::size_t>(k) : kFftSize - static_cast<std::size_t>(-k); }

enum class ModulatorResult {
    Pending,   // the frame was taken; the transmission frame is not complete
    Complete,  // `samples` holds a transmission frame
    Waiting,   // not the first logical frame of a transmission frame: coded and interleaved, not sent
    Rejected,  // the logical frame cannot be modulated; nothing was taken
};

// Takes logical frames of 24 ms in order and gives a transmission frame of 96 ms for every four, the first of them having a
// frame phase of 0 or 4 (the CIF count modulo 4 is 0). After a gap in the frame phase or a change of the sub-channels the
// time interleaving starts again, so the next 15 logical frames of the signal are not complete.
class Modulator {
public:
    Modulator() : carriers_(frequency_interleaver()) {}

    ModulatorResult push(const LogicalFrame& frame, std::vector<Sample>& samples) {
        std::vector<Layout> layout;
        if (!check(frame, layout)) {
            return ModulatorResult::Rejected;
        }
        if (!layout_known_ || layout != layout_ || frame.frame_phase != next_phase_) {
            interleavers_.clear();
            held_ = 0;
            layout_ = std::move(layout);
            layout_known_ = true;
        }
        next_phase_ = (frame.frame_phase + 1) % 8U;

        Bits cif = prbs(kCifBits);  // the padding of the capacity units that no sub-channel uses (clause 13)
        for (const Stream& s : frame.streams) {
            const Bits coded = interleavers_[s.scid].next(code_sub_channel(s.data, level_of(s.tpl), protection_of(s.tpl)));
            std::copy(coded.begin(), coded.end(), cif.begin() + static_cast<std::ptrdiff_t>(s.sad * kCuBits));
        }
        if (held_ == 0 && frame.frame_phase % 4 != 0) {
            return ModulatorResult::Waiting;
        }
        fic_[held_] = code_fic(frame.fic);
        cif_[held_] = std::move(cif);
        if (++held_ < fic::kCifsPerPeriod) {
            return ModulatorResult::Pending;
        }
        held_ = 0;
        modulate(samples);
        return ModulatorResult::Complete;
    }

private:
    struct Layout {
        unsigned scid = 0;
        unsigned sad = 0;
        unsigned tpl = 0;
        std::size_t size = 0;
        bool operator!=(const Layout& o) const { return scid != o.scid || sad != o.sad || tpl != o.tpl || size != o.size; }
        bool operator==(const Layout& o) const { return !(*this != o); }
    };

    // The type and protection level of ETS 300 799, table 6 (see tpl_of()).
    static fic::Protection protection_of(unsigned tpl) {
        return (tpl & 0x20U) == 0 ? fic::Protection::Uep : (tpl & 0x04U) != 0 ? fic::Protection::EepB : fic::Protection::EepA;
    }
    static unsigned level_of(unsigned tpl) { return (tpl & ((tpl & 0x20U) == 0 ? 0x07U : 0x03U)) + 1; }

    // A protection profile of the standard, inside the CIF and not over another sub-channel.
    static bool check(const LogicalFrame& frame, std::vector<Layout>& layout) {
        if (!usable(frame)) {
            return false;
        }
        std::array<bool, fic::kCapacityUnits> used{};
        std::array<bool, 64> ids{};
        for (const Stream& s : frame.streams) {
            const bool known_type = (s.tpl & 0x38U) == 0x10U || (s.tpl & 0x38U) == 0x20U;  // unequal, or set A or B
            if (!known_type || s.data.size() % 24 != 0 || s.data.size() > 1824 * 3 || ids[s.scid]) {
                return false;
            }
            ids[s.scid] = true;
            const unsigned units =
                fic::capacity_units(static_cast<unsigned>(s.data.size() / 3), level_of(s.tpl), protection_of(s.tpl));
            if (units == 0 || s.sad + units > fic::kCapacityUnits) {
                return false;
            }
            for (unsigned u = s.sad; u < s.sad + units; ++u) {
                if (used[u]) {
                    return false;
                }
                used[u] = true;
            }
            layout.push_back(Layout{s.scid, s.sad, s.tpl, s.data.size()});
        }
        return true;
    }

    void modulate(std::vector<Sample>& samples) const {
        // The bits of the 75 symbols after the phase reference: the FIC codewords, then the CIFs (clause 14.4).
        Bits bits;
        bits.reserve((kSymbols - 1) * 2 * kCarriers);
        for (const Bits& part : fic_) {
            bits.insert(bits.end(), part.begin(), part.end());
        }
        for (const Bits& part : cif_) {
            bits.insert(bits.end(), part.begin(), part.end());
        }

        samples.assign(kFrameSamples, Sample(0.0F, 0.0F));  // the null symbol stays at zero
        std::vector<std::complex<double>> z(kCarriers);
        for (std::size_t n = 0; n < kCarriers; ++n) {
            z[n] = std::polar(1.0, kPi / 2.0 * phase_reference_quarters(carriers_[n]));
        }
        const double half = std::sqrt(0.5);
        std::vector<std::complex<double>> spectrum(kFftSize);
        for (std::size_t l = 0; l < kSymbols; ++l) {
            if (l > 0) {
                const std::uint8_t* p = bits.data() + (l - 1) * 2 * kCarriers;
                for (std::size_t n = 0; n < kCarriers; ++n) {
                    // QPSK (clause 14.5), then differential on the same carrier (clause 14.7).
                    z[n] *= std::complex<double>(p[n] ? -half : half, p[n + kCarriers] ? -half : half);
                }
            }
            std::fill(spectrum.begin(), spectrum.end(), std::complex<double>());
            for (std::size_t n = 0; n < kCarriers; ++n) {
                spectrum[carrier_bin(carriers_[n])] = z[n];
            }
            fft(spectrum, true);
            const double scale = 1.0 / std::sqrt(static_cast<double>(kCarriers));  // mean power of a symbol is 1
            Sample* out = samples.data() + kNullSamples + l * kSymbolSamples;
            for (std::size_t t = 0; t < kSymbolSamples; ++t) {
                const std::complex<double> v = spectrum[(t + kFftSize - kGuardSamples) % kFftSize] * scale;
                out[t] = Sample(static_cast<float>(v.real()), static_cast<float>(v.imag()));
            }
        }
    }

    std::array<int, kCarriers> carriers_;
    std::map<unsigned, TimeInterleaver> interleavers_;
    std::vector<Layout> layout_;
    std::array<Bits, fic::kCifsPerPeriod> fic_;
    std::array<Bits, fic::kCifsPerPeriod> cif_;
    std::size_t held_ = 0;
    unsigned next_phase_ = 0;
    bool layout_known_ = false;
};

}  // namespace synwave::mux::dab
