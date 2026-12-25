# =============================================================================
# SYNWAVE - tools/station_net.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""What the station service may connect to. The address of a stream, of a playlist, of a redirection, of a segment and of a
logo is not trusted: only http and https, and only addresses of the internet unless the operator has named the network.
The name is resolved once and the connection goes to the address that was checked. A small proxy on the loopback address
puts ffmpeg under the same rule."""
from __future__ import annotations

import http.client
import ipaddress
import select
import socket
import socketserver
import ssl
import threading
import urllib.parse

REDIRECTS_MAX = 5


class Blocked(OSError):
    """The address is not allowed."""


class HttpStatus(OSError):
    """The server answered with an error."""


class Policy:
    """`allowed`: addresses or networks outside the internet that the operator permits, such as 192.168.1.0/24."""

    def __init__(self, allowed=()):
        self.allowed = tuple(ipaddress.ip_network(item, strict=False) for item in allowed)

    @classmethod
    def parse(cls, text: str) -> "Policy":
        return cls(text.replace(",", " ").split())

    def permits(self, address: str) -> bool:
        found = ipaddress.ip_address(address.split("%")[0])
        found = getattr(found, "ipv4_mapped", None) or found
        if found.is_global and not found.is_multicast:
            return True
        return any(found.version == network.version and found in network for network in self.allowed)

    def resolve(self, host: str, port: int) -> list:
        """The entries of getaddrinfo, all of them permitted; one address that is not refuses the name."""
        try:
            found = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM)
        except (UnicodeError, ValueError) as error:
            raise OSError(f"cannot resolve {host!r}") from error
        if not found or not all(self.permits(entry[4][0]) for entry in found):
            raise Blocked(f"{host} is not an address of the internet (private_networks of the settings allows one)")
        return found

    def connect(self, host: str, port: int, timeout: float) -> socket.socket:
        error: OSError = OSError(f"cannot reach {host}")
        for family, kind, protocol, _, address in self.resolve(host, port):
            link = socket.socket(family, kind, protocol)
            try:
                link.settimeout(timeout)
                link.connect(address)
                return link
            except OSError as failure:
                link.close()
                error = failure
        raise error


class _Response(http.client.HTTPResponse):
    """Old Shoutcast servers answer "ICY 200 OK"."""

    def _read_status(self):
        if self.fp.peek(3)[:3] == b"ICY":
            parts = self.fp.readline(65537).decode("latin-1").split(None, 2)
            if len(parts) >= 2 and parts[1].isdigit():
                return "HTTP/1.0", int(parts[1]), parts[2].strip() if len(parts) > 2 else ""
            raise http.client.BadStatusLine(" ".join(parts))
        return super()._read_status()


def _unchecked_context() -> ssl.SSLContext:
    """For a station whose certificate check the operator switched off: still TLS 1.2 or newer, any certificate."""
    context = ssl.create_default_context()
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE
    return context


def _connection(parts, policy: Policy, timeout: float, verify: bool):
    secure = parts.scheme == "https"
    port = parts.port or (443 if secure else 80)
    base = http.client.HTTPSConnection if secure else http.client.HTTPConnection

    class Checked(base):
        response_class = _Response

        def connect(self):
            link = policy.connect(self.host, port, self.timeout)
            if secure:
                context = self._context if verify else _unchecked_context()
                link = context.wrap_socket(link, server_hostname=self.host)
            self.sock = link

    return Checked(parts.hostname, port, timeout=timeout)


def split(url: str):
    """The parts of an http or https address; Blocked for anything else, such as a file."""
    try:
        parts = urllib.parse.urlsplit(url)
        parts.port  # noqa: B018 - a port that is not a number raises here
    except ValueError as error:
        raise Blocked(f"not an address: {url!r}") from error
    if parts.scheme not in ("http", "https") or not parts.hostname:
        raise Blocked("only http and https addresses are followed")
    return parts


def open_url(url: str, policy: Policy, headers: dict, timeout: float = 15.0, verify: bool = True):
    """GET with every redirection checked like the first address. The answer has `url`, the address that gave it.
    With `verify` a bad certificate of an https address raises ssl.SSLCertVerificationError."""
    for _ in range(REDIRECTS_MAX + 1):
        parts = split(url)
        link = _connection(parts, policy, timeout, verify)
        path = (parts.path or "/") + (f"?{parts.query}" if parts.query else "")
        # A title or a path written with other characters than ASCII is sent escaped.
        path = urllib.parse.quote(path, safe="/?&=%#:;,+@!$'()*[]~-._")
        link.request("GET", path, headers={**headers, "Connection": "close"})
        response = link.getresponse()
        if link.sock is not None:
            link.sock.close()  # the answer keeps its own hold of the connection until it is closed
            link.sock = None
        if response.status in (301, 302, 303, 307, 308):
            target = response.headers.get("Location", "")
            response.close()
            url = urllib.parse.urljoin(url, target)
            continue
        if response.status != 200:
            response.close()
            raise HttpStatus(f"status {response.status}")
        response.url = url
        return response
    raise HttpStatus("too many redirections")


class _Tunnel(socketserver.BaseRequestHandler):
    """One request of ffmpeg: CONNECT host:port, or a whole http address as a proxy gets it."""

    def handle(self) -> None:
        client = self.request
        client.settimeout(20)
        head = b""
        while b"\r\n\r\n" not in head:
            piece = client.recv(4096)
            if not piece or len(head) > 32768:
                return
            head += piece
        head, _, rest = head.partition(b"\r\n\r\n")
        lines = head.decode("latin-1").split("\r\n")
        words = lines[0].split(" ")
        if len(words) != 3:
            return
        method, target, version = words
        policy = self.server.policy
        try:
            if method == "CONNECT":
                host, _, port = target.rpartition(":")
                server = policy.connect(host.strip("[]"), int(port), 15)
                client.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")
            else:
                parts = split(target)
                if parts.scheme != "http":
                    raise Blocked("https goes through CONNECT")
                server = policy.connect(parts.hostname, parts.port or 80, 15)
                path = (parts.path or "/") + (f"?{parts.query}" if parts.query else "")
                kept = [line for line in lines[1:] if not line.lower().startswith(("connection:", "proxy-"))]
                request = "\r\n".join([f"{method} {path} {version}", *kept, "Connection: close"]) + "\r\n\r\n"
                server.sendall(request.encode("latin-1"))
        except Blocked as error:
            self.server.refused(str(error))
            client.sendall(b"HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
            return
        except (OSError, ValueError):
            client.sendall(b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
            return
        with server:
            if rest:
                server.sendall(rest)
            client.settimeout(60)
            server.settimeout(60)
            ends = {client: server, server: client}
            while True:
                ready = select.select(list(ends), [], [], 60)[0]
                if not ready:
                    return
                for source in ready:
                    piece = source.recv(65536)
                    if not piece:
                        return
                    ends[source].sendall(piece)


class Proxy(socketserver.ThreadingTCPServer):
    daemon_threads = True
    block_on_close = False

    def __init__(self, policy: Policy, refused=lambda message: None):
        super().__init__(("127.0.0.1", 0), _Tunnel)
        self.policy, self.refused = policy, refused
        threading.Thread(target=self.serve_forever, daemon=True).start()

    @property
    def url(self) -> str:
        return f"http://127.0.0.1:{self.server_address[1]}"

    def handle_error(self, request, client_address) -> None:
        pass  # ffmpeg or the server went away

    def close(self) -> None:
        self.shutdown()
        self.server_close()
