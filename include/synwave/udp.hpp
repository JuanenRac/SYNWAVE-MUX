// =============================================================================
// SYNWAVE - include/synwave/udp.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "synwave/edi_out.hpp"

namespace synwave::mux::udp {

// IPv4 datagrams, for the EDI output and its tests. The sender opens a socket only when the settings turn sending on; the
// receiver only when open() is called, and it listens on the loopback address unless told otherwise.

#ifdef _WIN32
using Handle = SOCKET;
constexpr Handle kNone = INVALID_SOCKET;
#else
using Handle = int;
constexpr Handle kNone = -1;
#endif

namespace detail {

inline Handle open_socket() {
#ifdef _WIN32
    static const bool started = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!started) {
        return kNone;
    }
#endif
    return socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
}

inline void close_socket(Handle handle) {
#ifdef _WIN32
    closesocket(handle);
#else
    close(handle);
#endif
}

inline bool endpoint(const std::string& address, std::uint32_t port, sockaddr_in& out) {
    out = sockaddr_in{};
    out.sin_family = AF_INET;
    out.sin_port = htons(static_cast<std::uint16_t>(port));
    return port <= 65535 && inet_pton(AF_INET, address.c_str(), &out.sin_addr) == 1;
}

}  // namespace detail

class Sender {
public:
    Sender() = default;
    Sender(const Sender&) = delete;
    Sender& operator=(const Sender&) = delete;
    ~Sender() { close(); }

    // An empty string on success. With udp_enabled off nothing is opened and every send() is refused.
    std::string open(const edi::OutputConfig& config) {
        close();
        const std::string problem = edi::validate(config);
        if (!problem.empty() || !config.udp_enabled) {
            return problem;
        }
        if (!detail::endpoint(config.udp_address, config.udp_port, target_)) {
            return "udp_address must be an IPv4 address";
        }
        handle_ = detail::open_socket();
        return handle_ == kNone ? "cannot open a UDP socket" : std::string();
    }

    bool is_open() const { return handle_ != kNone; }

    bool send(const std::vector<std::uint8_t>& datagram) {
        if (!is_open() || datagram.empty()) {
            return false;
        }
        const auto sent = sendto(handle_, reinterpret_cast<const char*>(datagram.data()),
#ifdef _WIN32
                                 static_cast<int>(datagram.size()),
#else
                                 datagram.size(),
#endif
                                 0, reinterpret_cast<const sockaddr*>(&target_), sizeof(target_));
        return sent >= 0 && static_cast<std::size_t>(sent) == datagram.size();
    }

    void close() {
        if (handle_ != kNone) {
            detail::close_socket(handle_);
            handle_ = kNone;
        }
    }

private:
    Handle handle_ = kNone;
    sockaddr_in target_{};
};

class Receiver {
public:
    Receiver() = default;
    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;
    ~Receiver() { close(); }

    // Listens on address:port; port 0 takes a free one (see port()). False when it cannot.
    bool open(std::uint32_t port = 0, const std::string& address = "127.0.0.1", unsigned timeout_ms = 1000) {
        close();
        sockaddr_in local{};
        if (!detail::endpoint(address, port, local)) {
            return false;
        }
        handle_ = detail::open_socket();
        if (handle_ == kNone) {
            return false;
        }
#ifdef _WIN32
        const DWORD wait = timeout_ms;
#else
        timeval wait{};
        wait.tv_sec = static_cast<time_t>(timeout_ms / 1000U);
        wait.tv_usec = static_cast<suseconds_t>((timeout_ms % 1000U) * 1000U);
#endif
        socklen_t length = sizeof(local);
        if (setsockopt(handle_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&wait), sizeof(wait)) != 0 ||
            bind(handle_, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) != 0 ||
            getsockname(handle_, reinterpret_cast<sockaddr*>(&local), &length) != 0) {
            close();
            return false;
        }
        port_ = ntohs(local.sin_port);
        return true;
    }

    std::uint32_t port() const { return port_; }

    // The next datagram; false when none arrives in time. With `from`, also the address of the sender.
    bool receive(std::vector<std::uint8_t>& out, std::string* from = nullptr) {
        if (handle_ == kNone) {
            return false;
        }
        std::vector<std::uint8_t> buffer(65536);
        sockaddr_in sender{};
        socklen_t sender_length = sizeof(sender);
        const auto got = recvfrom(handle_, reinterpret_cast<char*>(buffer.data()),
#ifdef _WIN32
                                  static_cast<int>(buffer.size()),
#else
                                  buffer.size(),
#endif
                                  0, reinterpret_cast<sockaddr*>(&sender), &sender_length);
        if (got <= 0) {
            return false;
        }
        buffer.resize(static_cast<std::size_t>(got));
        out = std::move(buffer);
        if (from != nullptr) {
            char text[INET_ADDRSTRLEN] = {};
            *from = inet_ntop(AF_INET, &sender.sin_addr, text, sizeof(text)) != nullptr ? text : "";
        }
        return true;
    }

    void close() {
        if (handle_ != kNone) {
            detail::close_socket(handle_);
            handle_ = kNone;
        }
        port_ = 0;
    }

private:
    Handle handle_ = kNone;
    std::uint32_t port_ = 0;
};

}  // namespace synwave::mux::udp
