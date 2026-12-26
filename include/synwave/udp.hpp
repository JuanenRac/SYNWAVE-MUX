// =============================================================================
// SYNWAVE - include/synwave/udp.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "synwave/edi_out.hpp"

namespace synwave::mux::udp {

// IPv4 datagrams, for the EDI output and its tests; the inputs also take IPv6 and join multicast groups (Address). The sender opens a socket only when the settings turn sending on; the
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

// The address of an input: numeric IPv4 or IPv6, with port. A multicast address may name the interface that joins the
// group: "239.1.2.3@192.168.1.5" (the address of the interface) and "ff15::1%eth0" (its name or number; a number only on
// Windows). The same "%" gives the interface of a link-local IPv6 address. "~" after all that names the one sender whose
// datagrams are wanted (source-specific multicast): "232.1.2.3~10.0.0.9", "ff35::1%eth0~fd00::2".
struct Address {
    sockaddr_storage store{};
    socklen_t length = 0;
    bool multicast = false;
    in_addr interface4{};  // any, unless written
    unsigned interface6 = 0;
    bool source_specific = false;
    sockaddr_storage source{};  // the only sender taken, of the family of the group

    int family() const { return store.ss_family; }
    const sockaddr* get() const { return reinterpret_cast<const sockaddr*>(&store); }
};

inline bool resolve(const std::string& written, std::uint32_t port, Address& out) {
    if (port > 65535) {
        return false;
    }
    const std::size_t tilde = written.find('~');
    const std::string text = written.substr(0, tilde);
    Address a;
    if (text.find(':') == std::string::npos) {  // IPv4
        const std::size_t at = text.find('@');
        const std::string host = text.substr(0, at);
        sockaddr_in v4{};
        v4.sin_family = AF_INET;
        v4.sin_port = htons(static_cast<std::uint16_t>(port));
        if (inet_pton(AF_INET, host.c_str(), &v4.sin_addr) != 1) {
            return false;
        }
        a.multicast = (ntohl(v4.sin_addr.s_addr) >> 28) == 0xEU;
        if (at != std::string::npos && (!a.multicast || inet_pton(AF_INET, text.c_str() + at + 1, &a.interface4) != 1)) {
            return false;
        }
        std::memcpy(&a.store, &v4, sizeof(v4));
        a.length = sizeof(v4);
    } else {
        const std::size_t percent = text.find('%');
        const std::string host = text.substr(0, percent);
        sockaddr_in6 v6{};
        v6.sin6_family = AF_INET6;
        v6.sin6_port = htons(static_cast<std::uint16_t>(port));
        if (inet_pton(AF_INET6, host.c_str(), &v6.sin6_addr) != 1) {
            return false;
        }
        a.multicast = v6.sin6_addr.s6_addr[0] == 0xFF;
        if (percent != std::string::npos) {
            const std::string name = text.substr(percent + 1);
            if (name.empty()) {
                return false;
            }
            char* end = nullptr;
            unsigned long index = std::strtoul(name.c_str(), &end, 10);
            if (*end != '\0') {
#ifdef _WIN32
                return false;
#else
                index = if_nametoindex(name.c_str());
#endif
            }
            if (index == 0 || index > 0xFFFFFFFFUL) {
                return false;
            }
            a.interface6 = static_cast<unsigned>(index);
            v6.sin6_scope_id = a.interface6;
        }
        std::memcpy(&a.store, &v6, sizeof(v6));
        a.length = sizeof(v6);
    }
    if (tilde != std::string::npos) {
        const std::string sender = written.substr(tilde + 1);
        if (!a.multicast) {
            return false;
        }
        if (a.family() == AF_INET) {
            sockaddr_in v4{};
            v4.sin_family = AF_INET;
            if (inet_pton(AF_INET, sender.c_str(), &v4.sin_addr) != 1 || v4.sin_addr.s_addr == 0 ||
                (ntohl(v4.sin_addr.s_addr) >> 28) >= 0xEU) {
                return false;
            }
            std::memcpy(&a.source, &v4, sizeof(v4));
        } else {
            sockaddr_in6 v6{};
            v6.sin6_family = AF_INET6;
            if (inet_pton(AF_INET6, sender.c_str(), &v6.sin6_addr) != 1 || v6.sin6_addr.s6_addr[0] == 0xFF ||
                IN6_IS_ADDR_UNSPECIFIED(&v6.sin6_addr)) {
                return false;
            }
            std::memcpy(&a.source, &v6, sizeof(v6));
        }
        a.source_specific = true;
    }
    out = a;
    return true;
}

// Splits "ADDRESS:PORT" of an input; an IPv6 address is written in brackets, "[::1]:12000".
inline bool split_endpoint(std::string_view text, std::string& address, std::uint32_t& port) {
    const std::size_t colon = text.rfind(':');
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == text.size() || text.size() - colon > 6) {
        return false;
    }
    std::uint32_t number = 0;
    for (std::size_t i = colon + 1; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        number = number * 10 + static_cast<std::uint32_t>(text[i] - '0');
    }
    std::string_view host = text.substr(0, colon);
    const bool bracketed = host.size() > 2 && host.front() == '[' && host.back() == ']';
    if (bracketed) {
        host = host.substr(1, host.size() - 2);
    }
    if (number > 65535 || bracketed != (host.find(':') != std::string_view::npos) ||
        host.find_first_of("[]") != std::string_view::npos) {
        return false;
    }
    address = std::string(host);
    port = number;
    return true;
}

// "239.1.2.3@192.168.1.5" and "ff15::1%2" without the interface and without the sender of "~".
inline std::string bare_address(const std::string& address) { return address.substr(0, address.find_first_of("@%~")); }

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
