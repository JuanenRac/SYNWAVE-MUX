// =============================================================================
// SYNWAVE - include/synwave/rs.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace synwave::mux::rs {

// The Reed-Solomon code RS(255,207) of the PFT layer (ETSI TS 102 821 clause 7.3.1): GF(2^8) with x^8+x^4+x^3+x^2+1,
// generator roots alpha^1 to alpha^48, first data byte at the highest power. A shortened chunk of k data bytes is the
// code word whose data bytes k to 206 are zero and are not sent. The decoder corrects errors and erasures (lost bytes at
// known places) while twice the errors plus the erasures is at most 48.

constexpr std::size_t kData = 207;
constexpr std::size_t kParity = 48;
constexpr std::size_t kWord = kData + kParity;

namespace detail {

struct Field {
    std::array<std::uint8_t, 512> exp{};
    std::array<unsigned, 256> log{};
    Field() {
        unsigned value = 1;
        for (unsigned i = 0; i < 255; ++i) {
            exp[i] = static_cast<std::uint8_t>(value);
            exp[i + 255] = static_cast<std::uint8_t>(value);
            log[value] = i;
            value <<= 1;
            if ((value & 0x100U) != 0) {
                value ^= 0x11DU;
            }
        }
    }
    std::uint8_t mul(std::uint8_t a, std::uint8_t b) const { return a == 0 || b == 0 ? 0 : exp[log[a] + log[b]]; }
    std::uint8_t div(std::uint8_t a, std::uint8_t b) const { return a == 0 ? 0 : exp[log[a] + 255 - log[b]]; }
};

inline const Field& field() {
    static const Field f;
    return f;
}

// The generator polynomial, highest power first: g[0] = 1.
inline const std::array<std::uint8_t, kParity + 1>& generator() {
    static const std::array<std::uint8_t, kParity + 1> g = [] {
        std::array<std::uint8_t, kParity + 1> out{};
        out[0] = 1;
        for (unsigned root = 1; root <= kParity; ++root) {
            const std::uint8_t alpha = field().exp[root];
            for (std::size_t i = root; i > 0; --i) {
                out[i] = static_cast<std::uint8_t>(out[i] ^ field().mul(out[i - 1], alpha));
            }
        }
        return out;
    }();
    return g;
}

using Poly = std::vector<std::uint8_t>;  // lowest power first

// The value of a polynomial at x.
inline std::uint8_t evaluate(const Poly& p, std::uint8_t x) {
    std::uint8_t out = 0;
    for (std::size_t i = p.size(); i > 0; --i) {
        out = static_cast<std::uint8_t>(field().mul(out, x) ^ p[i - 1]);
    }
    return out;
}

inline bool syndromes(const std::array<std::uint8_t, kWord>& word, std::array<std::uint8_t, kParity>& out) {
    bool clean = true;
    for (unsigned j = 0; j < kParity; ++j) {
        const std::uint8_t alpha = field().exp[j + 1];
        std::uint8_t sum = 0;
        for (const std::uint8_t byte : word) {
            sum = static_cast<std::uint8_t>(field().mul(sum, alpha) ^ byte);
        }
        out[j] = sum;
        clean = clean && sum == 0;
    }
    return clean;
}

}  // namespace detail

namespace detail {

// For each feedback byte, its product with the 48 coefficients of the generator.
inline const std::array<std::array<std::uint8_t, kParity>, 256>& products() {
    static const std::array<std::array<std::uint8_t, kParity>, 256> table = [] {
        std::array<std::array<std::uint8_t, kParity>, 256> out{};
        for (unsigned feedback = 0; feedback < 256; ++feedback) {
            for (std::size_t j = 0; j < kParity; ++j) {
                out[feedback][j] = field().mul(static_cast<std::uint8_t>(feedback), generator()[j + 1]);
            }
        }
        return out;
    }();
    return table;
}

}  // namespace detail

// Writes the 48 parity bytes of a chunk of `k` data bytes (1 to 207). False on a bad size.
inline bool encode(const std::uint8_t* data, std::size_t k, std::uint8_t* parity) {
    if (k < 1 || k > kData) {
        return false;
    }
    const auto& table = detail::products();
    std::array<std::uint8_t, kParity + 1> rest{};  // one byte more, always zero, that is shifted in
    for (std::size_t i = 0; i < kData; ++i) {
        const auto& row = table[static_cast<std::uint8_t>((i < k ? data[i] : 0) ^ rest[0])];
        for (std::size_t j = 0; j < kParity; ++j) {
            rest[j] = static_cast<std::uint8_t>(rest[j + 1] ^ row[j]);
        }
    }
    std::copy(rest.begin(), rest.begin() + kParity, parity);
    return true;
}

// Repairs a chunk of k data bytes followed by its 48 parity bytes, in place. `erasures` names the positions (0 to k+47,
// each once) whose bytes are not known. False when the chunk cannot be repaired; it is then left as it was.
inline bool decode(std::uint8_t* chunk, std::size_t k, const std::vector<std::size_t>& erasures) {
    if (k < 1 || k > kData || erasures.size() > kParity) {
        return false;
    }
    const detail::Field& f = detail::field();
    std::array<std::uint8_t, kWord> word{};
    std::copy_n(chunk, k, word.begin());
    std::copy_n(chunk + k, kParity, word.begin() + kData);

    std::array<std::uint8_t, kParity> s{};
    if (detail::syndromes(word, s)) {
        return true;
    }

    // Berlekamp-Massey started from the erasure locator. The locator of position i of the word is alpha^(254 - i).
    detail::Poly lambda = {1};
    for (const std::size_t at : erasures) {
        if (at >= k + kParity) {
            return false;
        }
        const std::size_t position = at < k ? at : at + (kData - k);
        const std::uint8_t x = f.exp[kWord - 1 - position];
        lambda.push_back(0);
        for (std::size_t i = lambda.size() - 1; i > 0; --i) {
            lambda[i] = static_cast<std::uint8_t>(lambda[i] ^ f.mul(lambda[i - 1], x));
        }
    }
    const std::size_t erased = erasures.size();
    detail::Poly previous = lambda;
    std::size_t length = erased;
    for (std::size_t r = erased + 1; r <= kParity; ++r) {
        std::uint8_t delta = 0;
        for (std::size_t i = 0; i < lambda.size() && i < r; ++i) {
            delta = static_cast<std::uint8_t>(delta ^ f.mul(lambda[i], s[r - 1 - i]));
        }
        previous.insert(previous.begin(), 0);  // times x
        if (delta == 0) {
            continue;
        }
        detail::Poly next = lambda;
        next.resize(std::max(lambda.size(), previous.size()), 0);
        for (std::size_t i = 0; i < previous.size(); ++i) {
            next[i] = static_cast<std::uint8_t>(next[i] ^ f.mul(delta, previous[i]));
        }
        if (2 * length <= r + erased - 1) {
            previous = lambda;
            for (std::uint8_t& c : previous) {
                c = f.div(c, delta);
            }
            length = r + erased - length;
        }
        lambda = std::move(next);
    }
    while (lambda.size() > 1 && lambda.back() == 0) {
        lambda.pop_back();
    }
    const std::size_t degree = lambda.size() - 1;
    if (degree != length || degree > kParity || 2 * degree > kParity + erased) {
        return false;
    }

    // Error evaluator and formal derivative, then search and repair (Forney).
    detail::Poly omega(kParity, 0);
    for (std::size_t i = 0; i < kParity; ++i) {
        for (std::size_t j = 0; j <= i && j < lambda.size(); ++j) {
            omega[i] = static_cast<std::uint8_t>(omega[i] ^ f.mul(lambda[j], s[i - j]));
        }
    }
    detail::Poly derivative(degree == 0 ? 1 : degree, 0);
    for (std::size_t i = 1; i <= degree; i += 2) {
        derivative[i - 1] = lambda[i];
    }
    std::size_t found = 0;
    for (std::size_t position = 0; position < kWord; ++position) {
        const std::uint8_t inverse = f.exp[(255 - (kWord - 1 - position)) % 255];
        if (detail::evaluate(lambda, inverse) != 0) {
            continue;
        }
        ++found;
        const std::uint8_t slope = detail::evaluate(derivative, inverse);
        if (slope == 0 || (position >= k && position < kData)) {  // a repair in the bytes that are never sent
            return false;
        }
        word[position] = static_cast<std::uint8_t>(word[position] ^ f.div(detail::evaluate(omega, inverse), slope));
    }
    if (found != degree || !detail::syndromes(word, s)) {
        return false;
    }
    std::copy_n(word.begin(), k, chunk);
    std::copy_n(word.begin() + kData, kParity, chunk + k);
    return true;
}

}  // namespace synwave::mux::rs
