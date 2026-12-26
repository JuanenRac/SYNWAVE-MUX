// =============================================================================
// SYNWAVE - include/synwave/stream.hpp
// Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
// GPL-3.0-or-later - see LICENSE
// =============================================================================
#pragma once

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <list>
#include <string>
#include <vector>

#include "synwave/udp.hpp"

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#endif

namespace synwave::mux::net {

// Non-blocking IPv4 sockets for a service that must never stop to wait for another program: a TCP server that takes the
// frames of one source, a TCP server that hands the output to the programs connected to it, and a UDP input. Addresses are
// numbers only, so nothing ever waits for a name server. Also the splitter of a TCP stream into AF packets.

using Bytes = std::vector<std::uint8_t>;

namespace detail {

inline bool non_blocking(udp::Handle handle) {
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(handle, FIONBIO, &on) == 0;
#else
    const int flags = fcntl(handle, F_GETFL, 0);
    return flags >= 0 && fcntl(handle, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

inline bool would_block() {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

// A bound, non-blocking socket, IPv4 or IPv6. `type` is SOCK_STREAM or SOCK_DGRAM; `port` gets the port in use. A datagram
// socket on a multicast address joins the group, and several programs of the computer may then listen to it.
inline udp::Handle bound(int type, const std::string& address, std::uint32_t wanted, std::uint32_t& port) {
    udp::Address local;
    if (!udp::resolve(address, wanted, local) || (local.multicast && type != SOCK_DGRAM)) {
        return udp::kNone;
    }
    const udp::Handle first = udp::detail::open_socket();  // also starts the sockets of Windows
    if (first == udp::kNone) {
        return udp::kNone;
    }
    udp::detail::close_socket(first);
    const udp::Handle handle = socket(local.family(), type, type == SOCK_STREAM ? IPPROTO_TCP : IPPROTO_UDP);
    if (handle == udp::kNone) {
        return udp::kNone;
    }
    const auto option = [handle](int level, int name, const void* value, std::size_t size) {
        return setsockopt(handle, level, name, static_cast<const char*>(value), static_cast<socklen_t>(size)) == 0;
    };
    const int on = 1;
    if (type == SOCK_STREAM || local.multicast) {
        option(SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    }
    if (local.family() == AF_INET6 && !option(IPPROTO_IPV6, IPV6_V6ONLY, &on, sizeof(on))) {
        udp::detail::close_socket(handle);
        return udp::kNone;
    }
    udp::Address at = local;
#ifdef _WIN32
    if (local.multicast) {  // Windows does not bind to a group: any address, and only what was joined arrives
        if (local.family() == AF_INET) {
            reinterpret_cast<sockaddr_in*>(&at.store)->sin_addr = in_addr{};
        } else {
            reinterpret_cast<sockaddr_in6*>(&at.store)->sin6_addr = in6_addr{};
        }
    }
#endif
    sockaddr_storage name{};
    socklen_t length = sizeof(name);
    if (bind(handle, at.get(), at.length) != 0 || (type == SOCK_STREAM && listen(handle, 8) != 0) || !non_blocking(handle) ||
        getsockname(handle, reinterpret_cast<sockaddr*>(&name), &length) != 0) {
        udp::detail::close_socket(handle);
        return udp::kNone;
    }
    if (local.multicast) {
        bool joined = false;
        if (local.source_specific && local.family() == AF_INET) {
            ip_mreq_source group{};
            group.imr_multiaddr = reinterpret_cast<const sockaddr_in*>(&local.store)->sin_addr;
            group.imr_interface = local.interface4;
            group.imr_sourceaddr = reinterpret_cast<const sockaddr_in*>(&local.source)->sin_addr;
            joined = option(IPPROTO_IP, IP_ADD_SOURCE_MEMBERSHIP, &group, sizeof(group));
        } else if (local.source_specific) {
            group_source_req group{};
            group.gsr_interface = local.interface6;
            std::memcpy(&group.gsr_group, &local.store, sizeof(sockaddr_in6));
            std::memcpy(&group.gsr_source, &local.source, sizeof(sockaddr_in6));
            joined = option(IPPROTO_IPV6, MCAST_JOIN_SOURCE_GROUP, &group, sizeof(group));
        } else if (local.family() == AF_INET) {
            ip_mreq group{};
            group.imr_multiaddr = reinterpret_cast<const sockaddr_in*>(&local.store)->sin_addr;
            group.imr_interface = local.interface4;
            joined = option(IPPROTO_IP, IP_ADD_MEMBERSHIP, &group, sizeof(group));
        } else {
            ipv6_mreq group{};
            group.ipv6mr_multiaddr = reinterpret_cast<const sockaddr_in6*>(&local.store)->sin6_addr;
            group.ipv6mr_interface = local.interface6;
#ifdef _WIN32
            joined = option(IPPROTO_IPV6, IPV6_ADD_MEMBERSHIP, &group, sizeof(group));
#else
            joined = option(IPPROTO_IPV6, IPV6_JOIN_GROUP, &group, sizeof(group));
#endif
        }
        if (!joined) {
            udp::detail::close_socket(handle);
            return udp::kNone;
        }
    }
    port = ntohs(name.ss_family == AF_INET6 ? reinterpret_cast<const sockaddr_in6*>(&name)->sin6_port
                                            : reinterpret_cast<const sockaddr_in*>(&name)->sin_port);
    return handle;
}

inline long receive(udp::Handle handle, std::uint8_t* data, std::size_t size) {
#ifdef _WIN32
    return recv(handle, reinterpret_cast<char*>(data), static_cast<int>(size), 0);
#else
    return static_cast<long>(recv(handle, data, size, 0));
#endif
}

inline long transmit(udp::Handle handle, const std::uint8_t* data, std::size_t size) {
#ifdef _WIN32
    return send(handle, reinterpret_cast<const char*>(data), static_cast<int>(size), 0);
#else
    return static_cast<long>(send(handle, data, size, MSG_NOSIGNAL));
#endif
}

}  // namespace detail

// Connects to a server, to push a stream to it or to take the one it serves. Nothing ever waits: the connection is made in
// the background and, when it fails or ends, tried again after `retry_ms`. What is sent while there is no connection is
// discarded (it is a live stream), and a server that does not read in time is disconnected.
class TcpClient {
public:
    static constexpr std::size_t kMaxPending = 1U << 20;
    static constexpr std::int64_t kRetryMs = 1000;

    TcpClient() = default;
    TcpClient(const TcpClient&) = delete;
    TcpClient& operator=(const TcpClient&) = delete;
    ~TcpClient() { close(); }

    // False when the address is not a unicast IPv4 or IPv6 address with a port. The connection itself is made by maintain().
    bool open(const std::string& address, std::uint32_t port) {
        close();
        enabled_ = port != 0 && udp::resolve(address, port, target_) && !target_.multicast;
        return enabled_;
    }

    // Starts, completes or starts again the connection.
    void maintain(std::int64_t now_ms) {
        if (!enabled_ || connected_) {
            return;
        }
        if (handle_ == udp::kNone) {
            if (tried_ && now_ms - last_try_ms_ < kRetryMs) {
                return;
            }
            tried_ = true;
            last_try_ms_ = now_ms;
            start();
            return;
        }
#ifdef _WIN32
        WSAPOLLFD wait{handle_, POLLWRNORM, 0};
        const int ready = WSAPoll(&wait, 1, 0);
#else
        pollfd wait{handle_, POLLOUT, 0};
        const int ready = ::poll(&wait, 1, 0);
#endif
        if (ready <= 0) {
            if (now_ms - last_try_ms_ >= 5 * kRetryMs) {
                drop();
            }
            return;
        }
        int error = 0;
        socklen_t length = sizeof(error);
        if (getsockopt(handle_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 || error != 0) {
            drop();
            return;
        }
        connected_ = true;
        ++connections_;
    }

    void send(const Bytes& data) {
        if (!connected_) {
            return;
        }
        if (pending_.size() + data.size() > kMaxPending) {
            drop();
            return;
        }
        pending_.insert(pending_.end(), data.begin(), data.end());
        flush();
    }

    // Writes what is still waiting.
    void flush() {
        if (!connected_ || pending_.empty()) {
            return;
        }
        const long sent = detail::transmit(handle_, pending_.data(), pending_.size());
        if (sent >= 0) {
            pending_.erase(pending_.begin(), pending_.begin() + sent);
        } else if (!detail::would_block()) {
            drop();
        }
    }

    // Appends the bytes that have arrived, at most `limit` in one call.
    void receive(Bytes& out, std::size_t limit = 65536) {
        std::uint8_t buffer[4096];
        std::size_t taken = 0;
        while (connected_ && taken < limit) {
            const long got = detail::receive(handle_, buffer, sizeof(buffer));
            if (got > 0) {
                out.insert(out.end(), buffer, buffer + got);
                taken += static_cast<std::size_t>(got);
            } else {
                if (got == 0 || !detail::would_block()) {
                    drop();
                }
                break;
            }
        }
    }

    bool connected() const { return connected_; }
    std::size_t connections() const { return connections_; }

    void close() {
        drop();
        enabled_ = false;
        tried_ = false;
    }

private:
    void start() {
        const udp::Handle first = udp::detail::open_socket();  // also starts the sockets of Windows
        if (first == udp::kNone) {
            return;
        }
        udp::detail::close_socket(first);
        handle_ = socket(target_.family(), SOCK_STREAM, IPPROTO_TCP);
        if (handle_ == udp::kNone) {
            return;
        }
        if (!detail::non_blocking(handle_)) {
            drop();
            return;
        }
        if (connect(handle_, target_.get(), target_.length) == 0) {
            connected_ = true;
            ++connections_;
            return;
        }
#ifdef _WIN32
        const bool waiting = WSAGetLastError() == WSAEWOULDBLOCK;
#else
        const bool waiting = errno == EINPROGRESS;
#endif
        if (!waiting) {
            drop();
        }
    }

    void drop() {
        if (handle_ != udp::kNone) {
            udp::detail::close_socket(handle_);
            handle_ = udp::kNone;
        }
        connected_ = false;
        pending_.clear();
    }

    udp::Handle handle_ = udp::kNone;
    udp::Address target_;
    Bytes pending_;
    std::int64_t last_try_ms_ = 0;
    std::size_t connections_ = 0;
    bool enabled_ = false;
    bool connected_ = false;
    bool tried_ = false;
};

// Listens for one source. A new connection replaces the old one, so a source that restarts is taken at once even when the
// old connection never closed.
class TcpSource {
public:
    TcpSource() = default;
    TcpSource(const TcpSource&) = delete;
    TcpSource& operator=(const TcpSource&) = delete;
    ~TcpSource() { close(); }

    bool open(const std::string& address, std::uint32_t port) {
        close();
        server_ = detail::bound(SOCK_STREAM, address, port, port_);
        return server_ != udp::kNone;
    }

    // Appends the bytes that have arrived, at most `limit` in one call.
    void poll(Bytes& out, std::size_t limit = 65536) {
        if (server_ == udp::kNone) {
            return;
        }
        const udp::Handle next = accept(server_, nullptr, nullptr);
        if (next != udp::kNone) {
            drop();
            if (detail::non_blocking(next)) {
                client_ = next;
                ++connections_;
            } else {
                udp::detail::close_socket(next);
            }
        }
        std::uint8_t buffer[4096];
        std::size_t taken = 0;
        while (client_ != udp::kNone && taken < limit) {
            const long got = detail::receive(client_, buffer, sizeof(buffer));
            if (got > 0) {
                out.insert(out.end(), buffer, buffer + got);
                taken += static_cast<std::size_t>(got);
            } else {
                if (got == 0 || !detail::would_block()) {
                    drop();
                }
                break;
            }
        }
    }

    // A few bytes back to the source (the handshake of a protocol). The connection is dropped when they do not go out.
    void reply(const Bytes& data) {
        if (client_ != udp::kNone && !data.empty() &&
            detail::transmit(client_, data.data(), data.size()) != static_cast<long>(data.size())) {
            drop();
        }
    }

    void disconnect() { drop(); }

    bool connected() const { return client_ != udp::kNone; }
    std::size_t connections() const { return connections_; }
    std::uint32_t port() const { return port_; }

    void close() {
        drop();
        if (server_ != udp::kNone) {
            udp::detail::close_socket(server_);
            server_ = udp::kNone;
        }
    }

private:
    void drop() {
        if (client_ != udp::kNone) {
            udp::detail::close_socket(client_);
            client_ = udp::kNone;
        }
    }

    udp::Handle server_ = udp::kNone;
    udp::Handle client_ = udp::kNone;
    std::uint32_t port_ = 0;
    std::size_t connections_ = 0;
};

// Hands the same bytes to every program connected to it. One that does not read in time is disconnected; the others and
// the service go on.
class TcpFanout {
public:
    static constexpr std::size_t kMaxClients = 8;
    static constexpr std::size_t kMaxPending = 1U << 20;

    TcpFanout() = default;
    TcpFanout(const TcpFanout&) = delete;
    TcpFanout& operator=(const TcpFanout&) = delete;
    ~TcpFanout() { close(); }

    bool open(const std::string& address, std::uint32_t port) {
        close();
        server_ = detail::bound(SOCK_STREAM, address, port, port_);
        return server_ != udp::kNone;
    }

    // Takes new connections and sends `data` to all of them.
    void send(const Bytes& data) {
        if (server_ == udp::kNone) {
            return;
        }
        const udp::Handle next = accept(server_, nullptr, nullptr);
        if (next != udp::kNone) {
            if (clients_.size() < kMaxClients && detail::non_blocking(next)) {
                clients_.push_back({next, {}});
            } else {
                udp::detail::close_socket(next);
            }
        }
        for (auto client = clients_.begin(); client != clients_.end();) {
            Bytes& pending = client->pending;
            bool alive = pending.size() + data.size() <= kMaxPending;
            if (alive) {
                pending.insert(pending.end(), data.begin(), data.end());
                const long sent = pending.empty() ? 0 : detail::transmit(client->handle, pending.data(), pending.size());
                if (sent >= 0) {
                    pending.erase(pending.begin(), pending.begin() + sent);
                } else {
                    alive = detail::would_block();
                }
            }
            if (alive) {
                ++client;
            } else {
                udp::detail::close_socket(client->handle);
                client = clients_.erase(client);
                ++dropped_;
            }
        }
    }

    std::size_t clients() const { return clients_.size(); }
    std::size_t dropped() const { return dropped_; }
    std::uint32_t port() const { return port_; }

    void close() {
        for (const Client& client : clients_) {
            udp::detail::close_socket(client.handle);
        }
        clients_.clear();
        if (server_ != udp::kNone) {
            udp::detail::close_socket(server_);
            server_ = udp::kNone;
        }
    }

private:
    struct Client {
        udp::Handle handle;
        Bytes pending;
    };
    udp::Handle server_ = udp::kNone;
    std::list<Client> clients_;
    std::uint32_t port_ = 0;
    std::size_t dropped_ = 0;
};

class UdpSource {
public:
    UdpSource() = default;
    UdpSource(const UdpSource&) = delete;
    UdpSource& operator=(const UdpSource&) = delete;
    ~UdpSource() { close(); }

    bool open(const std::string& address, std::uint32_t port) {
        close();
        handle_ = detail::bound(SOCK_DGRAM, address, port, port_);
        return handle_ != udp::kNone;
    }

    // The next datagram that has already arrived; false when there is none.
    bool receive(Bytes& out) {
        if (handle_ == udp::kNone) {
            return false;
        }
        out.resize(65536);
        const long got = detail::receive(handle_, out.data(), out.size());
        out.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
        return got > 0;
    }

    std::uint32_t port() const { return port_; }

    void close() {
        if (handle_ != udp::kNone) {
            udp::detail::close_socket(handle_);
            handle_ = udp::kNone;
        }
    }

private:
    udp::Handle handle_ = udp::kNone;
    std::uint32_t port_ = 0;
};

// Cuts a stream of bytes into AF packets by their header. After damage it looks for the next "AF"; the CRC of each packet
// is checked later by the reader of the packet.
class AfSplitter {
public:
    explicit AfSplitter(std::size_t max_payload = 65535) : max_payload_(max_payload) {}

    void push(const Bytes& data, std::vector<Bytes>& packets) {
        buffer_.insert(buffer_.end(), data.begin(), data.end());
        std::size_t at = 0;
        while (buffer_.size() - at >= edi::kAfHeaderBytes) {
            const std::uint8_t* head = buffer_.data() + at;
            const std::size_t payload = edi::detail_edi::be32(head + 2);
            if (head[0] != 'A' || head[1] != 'F' || payload > max_payload_) {
                ++at;
                ++skipped_;
                continue;
            }
            const std::size_t size = edi::kAfHeaderBytes + payload + edi::kCrcBytes;
            if (buffer_.size() - at < size) {
                break;
            }
            packets.emplace_back(head, head + size);
            at += size;
        }
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(at));
    }

    void reset() { buffer_.clear(); }
    std::size_t skipped_bytes() const { return skipped_; }

private:
    std::size_t max_payload_;
    Bytes buffer_;
    std::size_t skipped_ = 0;
};

}  // namespace synwave::mux::net
