// =============================================================================
// SYNWAVE - tests/test_ofdm.cpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#include "synwave/ofdm.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <vector>

#include "check.hpp"

using namespace synwave::mux;
using dab::Bits;
using dab::Sample;

namespace {

// The receiver side of the test: the bits of the 75 data symbols of a transmission frame, without noise.
Bits demodulate(const std::vector<Sample>& samples) {
    const auto carriers = dab::frequency_interleaver();
    std::vector<std::complex<double>> previous;
    Bits out((dab::kSymbols - 1) * 2 * dab::kCarriers);
    for (std::size_t l = 0; l < dab::kSymbols; ++l) {
        std::vector<std::complex<double>> x(dab::kFftSize);
        const std::size_t start = dab::kNullSamples + l * dab::kSymbolSamples + dab::kGuardSamples;
        for (std::size_t t = 0; t < dab::kFftSize; ++t) {
            x[t] = samples[start + t];
        }
        dab::fft(x, false);
        if (l > 0) {
            Bits::value_type* p = out.data() + (l - 1) * 2 * dab::kCarriers;
            for (std::size_t n = 0; n < dab::kCarriers; ++n) {
                const std::size_t bin = dab::carrier_bin(carriers[n]);
                const std::complex<double> y = x[bin] * std::conj(previous[bin]);
                p[n] = y.real() < 0 ? 1 : 0;
                p[n + dab::kCarriers] = y.imag() < 0 ? 1 : 0;
            }
        }
        previous = std::move(x);
    }
    return out;
}

// A hard-decision Viterbi decoder of the punctured code: `bytes` bytes of dispersed data from a punctured codeword.
std::vector<std::uint8_t> decode(const Bits& coded, const dab::Profile& profile, std::size_t bytes) {
    const std::size_t blocks = profile.l1 + profile.l2;
    std::vector<int> mother(blocks * 128 + dab::kTailBits, -1);  // -1: not sent
    std::size_t at = 0;
    for (std::size_t i = 0; i < mother.size(); ++i) {
        const bool sent = i < blocks * 128
                              ? ((dab::puncturing_vector(i / 128 < profile.l1 ? profile.pi1 : profile.pi2) >> (31 - i % 32)) & 1U) != 0
                              : ((dab::kTailVector >> (31 - (i - blocks * 128))) & 1U) != 0;
        if (sent) {
            mother[i] = coded.at(at++);
        }
    }
    const std::size_t steps = bytes * 8 + 6;
    const int far = std::numeric_limits<int>::max() / 2;
    std::vector<int> cost(64, far);
    cost[0] = 0;
    std::vector<std::vector<std::uint8_t>> from(steps, std::vector<std::uint8_t>(64, 0));
    for (std::size_t s = 0; s < steps; ++s) {
        std::vector<int> next(64, far);
        for (unsigned state = 0; state < 64; ++state) {
            for (unsigned bit = 0; bit < 2; ++bit) {
                const unsigned window = state | (bit << 6);
                int c = cost[state];
                for (std::size_t g = 0; g < 4; ++g) {
                    const int got = mother[s * 4 + g];
                    if (got >= 0 && got != static_cast<int>(dab::parity(window & dab::kGenerators[g]))) {
                        ++c;
                    }
                }
                const unsigned to = window >> 1;
                if (c < next[to]) {
                    next[to] = c;
                    from[s][to] = static_cast<std::uint8_t>(state);
                }
            }
        }
        cost = std::move(next);
    }
    Bits bits(steps);
    unsigned state = 0;
    for (std::size_t s = steps; s-- > 0;) {
        bits[s] = static_cast<std::uint8_t>(state >> 5);
        state = from[s][state];
    }
    bits.resize(bytes * 8);
    dab::disperse_energy(bits);
    std::vector<std::uint8_t> out(bytes, 0);
    for (std::size_t i = 0; i < bits.size(); ++i) {
        out[i / 8] = static_cast<std::uint8_t>(out[i / 8] | (bits[i] << (7 - i % 8)));
    }
    return out;
}

fic::Ensemble example() {
    fic::Ensemble e;
    e.eid = 0x4FFF;
    e.label = "SYNWAVE Lab";
    e.short_label = "SYNWAVE";
    e.sub_channels = {{1, 64, 3}, {5, 48, 1}};
    e.services = {{0x4001, "Radio One", "One", {{1, fic::kAsctyDabPlus}}}, {0x4002, "Radio Two", "Two", {{5, fic::kAsctyDabPlus}}}};
    return e;
}

}  // namespace

int main() {
    // Table 25: the frequency interleaver visits every carrier but the central one.
    const auto carriers = dab::frequency_interleaver();
    CHECK(carriers[0] == -513 && carriers[1] == -14 && carriers[2] == 329 && carriers[3] == 692 && carriers[4] == -733);
    CHECK(carriers[1535] == 197);
    const std::set<int> distinct(carriers.begin(), carriers.end());
    CHECK(distinct.size() == dab::kCarriers && distinct.count(0) == 0 && *distinct.begin() == -768 && *distinct.rbegin() == 768);
    // Phases worked by hand from tables 23 and 24: k = -768 (h0,0 + 1), -767 (h0,1 + 1), 1 (h0,0 + 3), 768 (h1,31 + 1).
    CHECK(dab::phase_reference_quarters(-768) == 1 && dab::phase_reference_quarters(-767) == 3);
    CHECK(dab::phase_reference_quarters(1) == 3 && dab::phase_reference_quarters(768) == 1);
    CHECK(dab::kFrameSamples == 196608);

    dab::Multiplexer mux;
    CHECK(mux.configure(example()).empty());
    dab::Modulator modulator;
    std::vector<Sample> samples;
    std::vector<dab::LogicalFrame> sent;
    std::vector<std::vector<Sample>> frames;
    for (unsigned n = 0; n < 24; ++n) {
        for (const auto& [id, size] : {std::pair<unsigned, std::size_t>{1, 192}, std::pair<unsigned, std::size_t>{5, 144}}) {
            std::vector<std::uint8_t> data(size);
            for (std::size_t i = 0; i < size; ++i) {
                data[i] = static_cast<std::uint8_t>(n * 31 + i * 7 + id);
            }
            CHECK(mux.push(id, data));
        }
        dab::LogicalFrame frame;
        CHECK(mux.next(frame));
        sent.push_back(frame);
        const dab::ModulatorResult result = modulator.push(frame, samples);
        CHECK(result == (n % 4 == 3 ? dab::ModulatorResult::Complete : dab::ModulatorResult::Pending));
        if (result == dab::ModulatorResult::Complete) {
            frames.push_back(samples);
        }
    }
    CHECK(frames.size() == 6);

    // The null symbol is silent, the guard interval repeats the end of its symbol and the mean power of a symbol is one.
    const std::vector<Sample>& first = frames[0];
    CHECK(first.size() == dab::kFrameSamples);
    for (std::size_t t = 0; t < dab::kNullSamples; ++t) {
        CHECK(first[t] == Sample(0.0F, 0.0F));
    }
    for (std::size_t l = 0; l < dab::kSymbols; ++l) {
        const std::size_t at = dab::kNullSamples + l * dab::kSymbolSamples;
        double power = 0.0;
        for (std::size_t t = 0; t < dab::kGuardSamples; ++t) {
            CHECK(first[at + t] == first[at + dab::kFftSize + t]);
        }
        for (std::size_t t = dab::kGuardSamples; t < dab::kSymbolSamples; ++t) {
            power += std::norm(first[at + t]);
        }
        CHECK(std::abs(power / dab::kFftSize - 1.0) < 1e-3);
    }

    // Read back: the FIC of the first transmission frame, and each sub-channel once the time interleaving has filled.
    std::vector<Bits> cifs;
    for (std::size_t f = 0; f < frames.size(); ++f) {
        const Bits bits = demodulate(frames[f]);
        for (std::size_t r = 0; r < 4; ++r) {
            const auto fic_at = bits.begin() + static_cast<std::ptrdiff_t>(r * dab::kFicCodewordBits);
            const Bits codeword(fic_at, fic_at + static_cast<std::ptrdiff_t>(dab::kFicCodewordBits));
            CHECK(decode(codeword, dab::Profile{21, 3, 16, 15}, 96) == sent[f * 4 + r].fic);
            const auto cif_at = bits.begin() + static_cast<std::ptrdiff_t>(4 * dab::kFicCodewordBits + r * dab::kCifBits);
            cifs.emplace_back(cif_at, cif_at + static_cast<std::ptrdiff_t>(dab::kCifBits));
        }
    }
    // Capacity units that no sub-channel uses carry the sequence: 48 units from 0 and 72 from 48 are used.
    const Bits padding = dab::prbs(dab::kCifBits);
    CHECK(std::equal(cifs[0].begin() + 120 * 64, cifs[0].end(), padding.begin() + 120 * 64));
    const struct {
        std::size_t stream, sad, units;
        unsigned rate, level;
    } layout[] = {{0, 0, 48, 64, 3}, {1, 48, 72, 48, 1}};
    CHECK(sent[0].streams[1].sad == 48);
    for (const auto& s : layout) {
        for (std::size_t r = 0; r + 15 < cifs.size(); ++r) {
            Bits codeword(s.units * 64);
            for (std::size_t i = 0; i < codeword.size(); ++i) {
                codeword[i] = cifs[r + dab::interleaving_delay(i)][s.sad * 64 + i];
            }
            CHECK(decode(codeword, dab::eep_a_profile(s.rate, s.level), s.rate * 3) == sent[r].streams[s.stream].data);
        }
    }

    // A transmission frame starts at a frame phase of 0 or 4; a gap starts again.
    dab::Modulator late;
    CHECK(late.push(sent[1], samples) == dab::ModulatorResult::Waiting);
    CHECK(late.push(sent[2], samples) == dab::ModulatorResult::Waiting);
    CHECK(late.push(sent[3], samples) == dab::ModulatorResult::Waiting);
    CHECK(late.push(sent[4], samples) == dab::ModulatorResult::Pending);
    CHECK(late.push(sent[6], samples) == dab::ModulatorResult::Waiting);

    // Frames that cannot be modulated are refused.
    dab::LogicalFrame bad = sent[0];
    bad.streams[1].sad = 0;  // over the first sub-channel
    CHECK(dab::Modulator().push(bad, samples) == dab::ModulatorResult::Rejected);
    bad = sent[0];
    bad.streams[0].tpl = 0x28;  // a reserved option
    CHECK(dab::Modulator().push(bad, samples) == dab::ModulatorResult::Rejected);
    bad = sent[0];
    bad.streams[1].sad = 800;  // beyond the last capacity unit
    CHECK(dab::Modulator().push(bad, samples) == dab::ModulatorResult::Rejected);
    bad = sent[0];
    bad.fic.pop_back();
    CHECK(dab::Modulator().push(bad, samples) == dab::ModulatorResult::Rejected);
    return 0;
}
