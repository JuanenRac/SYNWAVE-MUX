// =============================================================================
// SYNWAVE - include/synwave/zmq.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "synwave/stream.hpp"

namespace synwave::mux::zmq {

// The input of an audio encoder that publishes over ZeroMQ, as ODR-AudioEnc does. Written from the public wire
// protocol (ZMTP 3.0, rfc.zeromq.org/spec/23) without the ZeroMQ library: the multiplexer listens, the encoder connects
// and publishes, and this side subscribes to everything. Only the NULL mechanism: there is no authentication or
// encryption, so listen on the loopback address or on a network you trust.

using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t kGreetingBytes = 64;
constexpr std::size_t kMaxMessage = 65536;  // a DAB+ super frame at 384 kbit/s is 5760 bytes
constexpr std::size_t kHeaderBytes = 12;    // of an encoder message

// The protocol of one connection, on bytes only.
class Subscriber {
public:
    // What to send as soon as the connection is there.
    static Bytes greeting() {
        Bytes out(kGreetingBytes, 0);
        out[0] = 0xFF;
        out[9] = 0x7F;
        out[10] = 3;  // version 3.0: subscriptions then travel as messages
        const std::string_view mechanism = "NULL";
        for (std::size_t i = 0; i < mechanism.size(); ++i) {
            out[12 + i] = static_cast<std::uint8_t>(mechanism[i]);
        }
        return out;
    }

    void reset() { *this = Subscriber(); }

    // Takes what has arrived: whole messages go to `messages`, what has to be answered is appended to `reply`. False when
    // the peer does not speak the protocol; the connection is then to be closed.
    bool feed(const Bytes& data, Bytes& reply, std::vector<Bytes>& messages) {
        if (broken_) {
            return false;
        }
        buffer_.insert(buffer_.end(), data.begin(), data.end());
        std::size_t at = 0;
        if (!greeted_) {
            if (!buffer_.empty() && buffer_[0] != 0xFF) {
                return fail();
            }
            if (buffer_.size() < kGreetingBytes) {
                return true;
            }
            const std::string_view mechanism(reinterpret_cast<const char*>(buffer_.data() + 12), 5);
            if (buffer_[9] != 0x7F || buffer_[10] < 3 || mechanism != std::string_view("NULL\0", 5)) {
                return fail();
            }
            greeted_ = true;
            at = kGreetingBytes;
            append_ready(reply);
        }
        while (buffer_.size() - at >= 2) {
            const unsigned flags = buffer_[at];
            const bool more = (flags & 0x01U) != 0;
            const bool wide = (flags & 0x02U) != 0;
            const bool command = (flags & 0x04U) != 0;
            const std::size_t head = wide ? 9U : 2U;
            if ((flags & 0xF8U) != 0 || buffer_.size() - at < head) {
                if ((flags & 0xF8U) != 0) {
                    return fail();
                }
                break;
            }
            std::uint64_t size = 0;
            for (std::size_t i = 1; i < head; ++i) {
                size = (size << 8) | buffer_[at + i];
            }
            if (size > kMaxMessage) {
                return fail();
            }
            if (buffer_.size() - at - head < size) {
                break;
            }
            const auto from = buffer_.begin() + static_cast<std::ptrdiff_t>(at + head);
            const Bytes body(from, from + static_cast<std::ptrdiff_t>(size));
            at += head + static_cast<std::size_t>(size);
            if (command) {
                if (!ready_ && body.size() >= 6 && std::string_view(reinterpret_cast<const char*>(body.data()), 6) == "\5READY") {
                    ready_ = true;
                    reply.insert(reply.end(), {0x00, 0x01, 0x01});  // subscribe to every message
                }
                continue;  // other commands (a heartbeat) need no answer here
            }
            if (!ready_ || message_.size() + body.size() > kMaxMessage) {
                return fail();
            }
            message_.insert(message_.end(), body.begin(), body.end());
            if (!more) {
                messages.push_back(std::move(message_));
                message_.clear();
            }
        }
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(at));
        return true;
    }

    bool ready() const { return ready_; }

private:
    bool fail() {
        broken_ = true;
        return false;
    }

    static void append_ready(Bytes& out) {
        Bytes body = {5, 'R', 'E', 'A', 'D', 'Y', 11};
        for (const char c : std::string_view("Socket-Type")) {
            body.push_back(static_cast<std::uint8_t>(c));
        }
        body.insert(body.end(), {0, 0, 0, 3, 'S', 'U', 'B'});
        out.push_back(0x04);
        out.push_back(static_cast<std::uint8_t>(body.size()));
        out.insert(out.end(), body.begin(), body.end());
    }

    Bytes buffer_;
    Bytes message_;
    bool greeted_ = false;
    bool ready_ = false;
    bool broken_ = false;
};

// What an encoder says about one message of audio.
struct EncoderMessage {
    unsigned encoder = 0;   // 1 AAC (DAB+), 2 MPEG-1 Layer II, as the publisher numbers them
    int level_left = 0;     // highest sample of the audio it came from, 0 to 32767
    int level_right = 0;
    Bytes data;             // coded audio of the sub-channel
};

// The message of ODR-AudioEnc: version 1, encoder, size and two audio levels (little-endian), then the coded audio. False
// for anything else.
inline bool parse_encoder_message(const Bytes& in, EncoderMessage& out) {
    if (in.size() <= kHeaderBytes) {
        return false;
    }
    const auto le16 = [&in](std::size_t at) { return static_cast<unsigned>(in[at]) | (static_cast<unsigned>(in[at + 1]) << 8); };
    const std::size_t size = le16(4) | (static_cast<std::size_t>(le16(6)) << 16);
    if (le16(0) != 1 || size != in.size() - kHeaderBytes) {
        return false;
    }
    out.encoder = le16(2);
    out.level_left = static_cast<std::int16_t>(le16(8));
    out.level_right = static_cast<std::int16_t>(le16(10));
    out.data.assign(in.begin() + static_cast<std::ptrdiff_t>(kHeaderBytes), in.end());
    return true;
}

// Listens for one publisher. A new connection replaces the old one, so an encoder that starts again is taken at once.
class Source {
public:
    bool open(const std::string& address, std::uint32_t port) { return server_.open(address, port); }

    // Appends the messages that have arrived.
    void poll(std::vector<Bytes>& messages) {
        Bytes data;
        server_.poll(data);
        if (server_.connections() != connections_) {
            connections_ = server_.connections();
            protocol_.reset();
            server_.reply(Subscriber::greeting());
        }
        Bytes answer;
        if (!protocol_.feed(data, answer, messages)) {
            server_.disconnect();
            protocol_.reset();
            return;
        }
        if (!answer.empty()) {
            server_.reply(answer);
        }
    }

    std::size_t connections() const { return connections_; }
    std::uint32_t port() const { return server_.port(); }

private:
    net::TcpSource server_;
    Subscriber protocol_;
    std::size_t connections_ = 0;
};

}  // namespace synwave::mux::zmq
