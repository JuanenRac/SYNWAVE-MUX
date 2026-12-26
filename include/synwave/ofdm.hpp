// =============================================================================
// SYNWAVE - include/synwave/ofdm.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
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

// The COFDM signal of DAB after ETSI EN 300 401 clause 14 (transmission modes I to IV; II to IV are in its editions before
// 2.1.1), as complex baseband samples in memory at 2 048 000 samples a second. It is a reference model for the modulator that is to be built in the FPGA: it computes samples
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

// What changes with the transmission mode (clause 14.2, table of the parameters).
struct ModeParams {
    std::size_t carriers = 0;
    std::size_t fft = 0;
    std::size_t guard = 0;
    std::size_t null_samples = 0;
    std::size_t symbols = 0;       // the phase reference symbol and the data symbols after it
    std::size_t cifs = 0;          // CIFs in a transmission frame
    std::size_t fic_bits = 0;      // FIC bits of one CIF, coded
    constexpr std::size_t symbol_samples() const { return fft + guard; }
    constexpr std::size_t frame_samples() const { return null_samples + symbols * symbol_samples(); }
};

// Mode 1 to 4; all zero for another.
constexpr ModeParams mode_params(unsigned mode) {
    return mode == 1   ? ModeParams{kCarriers, kFftSize, kGuardSamples, kNullSamples, kSymbols, 4, kFicCodewordBits}
           : mode == 2 ? ModeParams{384, 512, 126, 664, 76, 1, kFicCodewordBits}
           : mode == 3 ? ModeParams{192, 256, 63, 345, 153, 1, 3072}
           : mode == 4 ? ModeParams{768, 1024, 252, 1328, 76, 2, kFicCodewordBits}
                       : ModeParams{};
}

// Frequency interleaving (clause 14.6): the carrier, -carriers/2 to carriers/2 without 0, of each QPSK symbol.
inline std::vector<int> frequency_interleaver(unsigned mode = 1) {
    const std::size_t size = mode_params(mode).fft;
    std::vector<int> out;
    std::size_t value = 0;
    for (std::size_t i = 0; i < size; ++i) {
        if (value >= size / 8 && value <= size - size / 8 && value != size / 2) {
            out.push_back(static_cast<int>(value) - static_cast<int>(size / 2));
        }
        value = (13 * value + size / 4 - 1) % size;
    }
    return out;
}

// The phase reference symbol (clause 14.3.2): the phase of carrier k in quarters of a turn, 0 to 3.
inline unsigned phase_reference_quarters(int k, unsigned mode = 1) {
    static constexpr std::uint8_t h[4][32] = {
        {0, 2, 0, 0, 0, 0, 1, 1, 2, 0, 0, 0, 2, 2, 1, 1, 0, 2, 0, 0, 0, 0, 1, 1, 2, 0, 0, 0, 2, 2, 1, 1},
        {0, 3, 2, 3, 0, 1, 3, 0, 2, 1, 2, 3, 2, 3, 3, 0, 0, 3, 2, 3, 0, 1, 3, 0, 2, 1, 2, 3, 2, 3, 3, 0},
        {0, 0, 0, 2, 0, 2, 1, 3, 2, 2, 0, 2, 2, 0, 1, 3, 0, 0, 0, 2, 0, 2, 1, 3, 2, 2, 0, 2, 2, 0, 1, 3},
        {0, 1, 2, 1, 0, 3, 3, 2, 2, 3, 2, 1, 2, 1, 3, 2, 0, 1, 2, 1, 0, 3, 3, 2, 2, 3, 2, 1, 2, 1, 3, 2}};
    // i and n for each block of 32 carriers, from the lowest carrier to the highest.
    struct Block {
        std::uint8_t i;
        std::uint8_t n;
    };
    static constexpr Block one[48] = {
        {0, 1}, {1, 2}, {2, 0}, {3, 1}, {0, 3}, {1, 2}, {2, 2}, {3, 3}, {0, 2}, {1, 1}, {2, 2}, {3, 3},
        {0, 1}, {1, 2}, {2, 3}, {3, 3}, {0, 2}, {1, 2}, {2, 2}, {3, 1}, {0, 1}, {1, 3}, {2, 1}, {3, 2},
        {0, 3}, {3, 1}, {2, 1}, {1, 1}, {0, 2}, {3, 2}, {2, 1}, {1, 0}, {0, 2}, {3, 2}, {2, 3}, {1, 3},
        {0, 0}, {3, 2}, {2, 1}, {1, 3}, {0, 3}, {3, 3}, {2, 3}, {1, 0}, {0, 3}, {3, 0}, {2, 1}, {1, 1}};
    static constexpr Block two[12] = {{0, 2}, {1, 3}, {2, 2}, {3, 2}, {0, 1}, {1, 2},
                                      {2, 0}, {1, 2}, {0, 2}, {3, 1}, {2, 0}, {1, 3}};
    static constexpr Block three[6] = {{0, 2}, {1, 3}, {2, 0}, {3, 2}, {2, 2}, {1, 2}};
    static constexpr Block four[24] = {
        {0, 0}, {1, 1}, {2, 1}, {3, 2}, {0, 2}, {1, 2}, {2, 0}, {3, 3}, {0, 3}, {1, 1}, {2, 3}, {3, 2},
        {0, 0}, {3, 1}, {2, 0}, {1, 2}, {0, 0}, {3, 1}, {2, 2}, {1, 2}, {0, 2}, {3, 1}, {2, 3}, {1, 0}};
    const Block* blocks = mode == 1 ? one : mode == 2 ? two : mode == 3 ? three : mode == 4 ? four : nullptr;
    const int edge = static_cast<int>(mode_params(mode).carriers / 2);
    if (blocks == nullptr || k == 0 || k < -edge || k > edge) {
        return 0;
    }
    const std::size_t at = static_cast<std::size_t>(k < 0 ? k + edge : edge + k - 1);
    const Block& block = blocks[at / 32];
    return (h[block.i][at % 32] + block.n) % 4U;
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

constexpr std::size_t carrier_bin(int k, std::size_t fft = kFftSize) {
    return k >= 0 ? static_cast<std::size_t>(k) : fft - static_cast<std::size_t>(-k);
}

enum class ModulatorResult {
    Pending,   // the frame was taken; the transmission frame is not complete
    Complete,  // `samples` holds a transmission frame
    Waiting,   // not the first logical frame of a transmission frame: coded and interleaved, not sent
    Rejected,  // the logical frame cannot be modulated; nothing was taken
};

// Takes logical frames of 24 ms in order and gives the transmission frames of their mode: one for every four logical frames
// in mode I, for every one in modes II and III and for every two in mode IV, the first of them having a CIF count that is a
// multiple of that number. After a gap in the frame phase or a change of mode the time interleaving starts again, so the
// next 15 logical frames of the signal are not complete. A multiplex reconfiguration goes through without that.
class Modulator {
public:
    ModulatorResult push(const LogicalFrame& frame, std::vector<Sample>& samples) {
        if (!check(frame)) {
            return ModulatorResult::Rejected;
        }
        const unsigned mode = frame.mode_id == 0 ? 4U : frame.mode_id;
        if (mode != mode_ || frame.frame_phase != next_phase_) {
            if (mode != mode_) {
                mode_ = mode;
                params_ = mode_params(mode);
                carriers_ = frequency_interleaver(mode);
                fic_.resize(params_.cifs);
                cif_.resize(params_.cifs);
            }
            interleavers_.clear();
            held_ = 0;
        }
        next_phase_ = (frame.frame_phase + 1) % 8U;

        Bits cif = prbs(kCifBits);  // the padding of the capacity units that no sub-channel uses (clause 13)
        std::map<unsigned, TimeInterleaver> kept;
        const auto place = [this, &cif, &kept](const Stream& s, Bits coded, std::size_t units) {
            TimeInterleaver& interleaver = kept[s.scid];
            const auto found = interleavers_.find(s.scid);
            if (found != interleavers_.end()) {
                interleaver = std::move(found->second);
            }
            const Bits out = interleaver.next(std::move(coded), units * kCuBits);
            std::copy(out.begin(), out.end(), cif.begin() + static_cast<std::ptrdiff_t>(s.sad * kCuBits));
        };
        for (const Stream& s : frame.streams) {
            place(s, code_sub_channel(s.data, level_of(s.tpl), protection_of(s.tpl)), allocation(s));
        }
        for (const Stream& s : frame.draining) {
            place(s, Bits(), s.cus);
        }
        interleavers_ = std::move(kept);
        if (held_ == 0 && frame.frame_phase % params_.cifs != 0) {
            return ModulatorResult::Waiting;
        }
        fic_[held_] = code_fic(frame.fic);
        cif_[held_] = std::move(cif);
        if (++held_ < params_.cifs) {
            return ModulatorResult::Pending;
        }
        held_ = 0;
        modulate(samples);
        return ModulatorResult::Complete;
    }

private:
    // The type and protection level of ETS 300 799, table 6 (see tpl_of()).
    static fic::Protection protection_of(unsigned tpl) {
        return (tpl & 0x20U) == 0 ? fic::Protection::Uep : (tpl & 0x04U) != 0 ? fic::Protection::EepB : fic::Protection::EepA;
    }
    static unsigned level_of(unsigned tpl) { return (tpl & ((tpl & 0x20U) == 0 ? 0x07U : 0x03U)) + 1; }

    static unsigned data_units(const Stream& s) {
        return fic::capacity_units(static_cast<unsigned>(s.data.size() / 3), level_of(s.tpl), protection_of(s.tpl));
    }
    static unsigned allocation(const Stream& s) { return s.cus != 0 ? s.cus : data_units(s); }

    // Protection profiles of the standard, inside the CIF and not over another sub-channel.
    static bool check(const LogicalFrame& frame) {
        if (!usable(frame)) {
            return false;
        }
        std::array<bool, fic::kCapacityUnits> used{};
        std::array<bool, 64> ids{};
        const auto take = [&used, &ids](const Stream& s, unsigned units) {
            if (s.scid > 63 || ids[s.scid] || units == 0 || s.sad + units > fic::kCapacityUnits) {
                return false;
            }
            ids[s.scid] = true;
            for (unsigned u = s.sad; u < s.sad + units; ++u) {
                if (used[u]) {
                    return false;
                }
                used[u] = true;
            }
            return true;
        };
        for (const Stream& s : frame.streams) {
            const bool known_type = (s.tpl & 0x38U) == 0x10U || (s.tpl & 0x38U) == 0x20U;  // unequal, or set A or B
            if (!known_type || s.data.size() % 24 != 0 || s.data.size() > 1824 * 3 || data_units(s) == 0 ||
                (s.cus != 0 && s.cus < data_units(s)) || !take(s, allocation(s))) {
                return false;
            }
        }
        return std::all_of(frame.draining.begin(), frame.draining.end(), [&take](const Stream& s) { return take(s, s.cus); });
    }

    void modulate(std::vector<Sample>& samples) const {
        const std::size_t carriers = params_.carriers;
        // The bits of the symbols after the phase reference: the FIC codewords, then the CIFs (clause 14.4).
        Bits bits;
        bits.reserve((params_.symbols - 1) * 2 * carriers);
        for (const Bits& part : fic_) {
            bits.insert(bits.end(), part.begin(), part.end());
        }
        for (const Bits& part : cif_) {
            bits.insert(bits.end(), part.begin(), part.end());
        }

        samples.assign(params_.frame_samples(), Sample(0.0F, 0.0F));  // the null symbol stays at zero
        std::vector<std::complex<double>> z(carriers);
        for (std::size_t n = 0; n < carriers; ++n) {
            z[n] = std::polar(1.0, kPi / 2.0 * phase_reference_quarters(carriers_[n], mode_));
        }
        const double half = std::sqrt(0.5);
        std::vector<std::complex<double>> spectrum(params_.fft);
        for (std::size_t l = 0; l < params_.symbols; ++l) {
            if (l > 0) {
                const std::uint8_t* p = bits.data() + (l - 1) * 2 * carriers;
                for (std::size_t n = 0; n < carriers; ++n) {
                    // QPSK (clause 14.5), then differential on the same carrier (clause 14.7).
                    z[n] *= std::complex<double>(p[n] ? -half : half, p[n + carriers] ? -half : half);
                }
            }
            std::fill(spectrum.begin(), spectrum.end(), std::complex<double>());
            for (std::size_t n = 0; n < carriers; ++n) {
                spectrum[carrier_bin(carriers_[n], params_.fft)] = z[n];
            }
            fft(spectrum, true);
            const double scale = 1.0 / std::sqrt(static_cast<double>(carriers));  // mean power of a symbol is 1
            Sample* out = samples.data() + params_.null_samples + l * params_.symbol_samples();
            for (std::size_t t = 0; t < params_.symbol_samples(); ++t) {
                const std::complex<double> v = spectrum[(t + params_.fft - params_.guard) % params_.fft] * scale;
                out[t] = Sample(static_cast<float>(v.real()), static_cast<float>(v.imag()));
            }
        }
    }

    unsigned mode_ = 0;
    ModeParams params_;
    std::vector<int> carriers_;
    std::map<unsigned, TimeInterleaver> interleavers_;
    std::vector<Bits> fic_;
    std::vector<Bits> cif_;
    std::size_t held_ = 0;
    unsigned next_phase_ = 0;
};

}  // namespace synwave::mux::dab
