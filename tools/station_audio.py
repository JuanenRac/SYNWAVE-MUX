# =============================================================================
# SYNWAVE - tools/station_audio.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The audio of one station: decoding a stream or a file with ffmpeg to 48 kHz stereo, the title and the data the stream
carries, the choice between main address, backup address, fallback file and silence, the drift of the clock of a live
stream and the level meter. The audio only goes to the programs of this computer."""
from __future__ import annotations

import array
import http.client
import math
import operator
import os
import random
import re
import socket
import ssl
import subprocess
import threading
import time
from collections import deque
from urllib.parse import urljoin, urlsplit

import station_net as net
from station_text import OggTitles, stream_text

RATE = 48000
FRAME_S = 0.024
CHUNK = int(RATE * FRAME_S) * 4  # bytes of 24 ms of 16-bit stereo
SECOND = RATE * 4
SILENCE = bytes(CHUNK)
QUIET_PEAK = 33  # -60 dBFS: below this it counts as dead air
USER_AGENT = "synwave-stations/1.0"
REMOTE_PROTOCOLS = "http,https,httpproxy,tcp,tls,crypto,hls,data"


# Python 3.12 adds up products far faster; before it, the same sum one by one.
sum_of_products = getattr(math, "sumprod", None) or (lambda first, second: sum(map(operator.mul, first, second)))
LOOK_FIRST = 256  # samples looked at before the whole block: audio that sounds is known by them


def sounds(samples) -> bool:
    """Whether 16 bit samples hold something louder than dead air. Stops at the first samples when they already do."""
    head = samples[:LOOK_FIRST].tolist()
    if not head:
        return False
    if max(head) >= QUIET_PEAK or min(head) <= -QUIET_PEAK:
        return True
    rest = samples[LOOK_FIRST:].tolist()
    return bool(rest) and (max(rest) >= QUIET_PEAK or min(rest) <= -QUIET_PEAK)


def dbfs(value: float) -> float:
    return -90.0 if value < 1 else round(max(-90.0, 20 * math.log10(value / 32768.0)), 1)


class Meter:
    """The level of the audio that goes to the encoder, measured on its samples, for each channel: peak of the last 120 ms,
    RMS of the last third of a second, the highest peak of the last 1.5 s (held, then falling 20 dB each second), whether a
    sample reached full scale in the last 2 s and whether it is dead air."""

    PEAK_BLOCKS = 5
    HOLD_BLOCKS = int(1.5 / FRAME_S)
    CLIP_BLOCKS = int(2.0 / FRAME_S)
    FALL = 10 ** (-20 * FRAME_S / 20)

    def __init__(self, window: int = 13):
        self.blocks: deque = deque(maxlen=window)
        self.held = [0.0, 0.0]
        self.age = [0, 0]
        self.clipped = [0, 0]

    def add(self, chunk: bytes) -> int:
        samples = array.array("h", chunk).tolist()  # a list is measured much faster than an array
        values = []
        for side, channel in enumerate((samples[0::2], samples[1::2])):
            peak = max(max(channel), -min(channel)) if channel else 0
            if peak >= self.held[side]:
                self.held[side], self.age[side] = peak, 0
            else:
                self.age[side] += 1
                if self.age[side] > self.HOLD_BLOCKS:
                    self.held[side] = max(peak, self.held[side] * self.FALL)
            self.clipped[side] = self.CLIP_BLOCKS if peak >= 32767 else max(0, self.clipped[side] - 1)
            values += [peak, sum_of_products(channel, channel) / max(1, len(channel))]
        self.blocks.append(values)
        return max(values[0], values[2])

    def levels(self) -> dict:
        blocks = list(self.blocks) or [[0, 0, 0, 0]]
        newest = blocks[-self.PEAK_BLOCKS:]
        return {"peak_l": dbfs(max(b[0] for b in newest)), "peak_r": dbfs(max(b[2] for b in newest)),
                "rms_l": dbfs(math.sqrt(sum(b[1] for b in blocks) / len(blocks))),
                "rms_r": dbfs(math.sqrt(sum(b[3] for b in blocks) / len(blocks))),
                "hold_l": dbfs(self.held[0]), "hold_r": dbfs(self.held[1]),
                "clip_l": self.clipped[0] > 0, "clip_r": self.clipped[1] > 0,
                "silent": max(max(b[0], b[2]) for b in blocks) < QUIET_PEAK}


def icy_block(block: bytes) -> dict:
    """{"title", "url"} of one metadata block of an Icecast or Shoutcast stream."""
    found = {}
    block = block.rstrip(b"\0")
    for key, name in ((b"StreamTitle='", "title"), (b"StreamUrl='", "url")):
        # A title may hold "';" itself: it ends where the next field starts or where the block ends.
        match = re.search(key + rb"(.*?)';(?=\s*(?:Stream[A-Za-z]*='|$))", block, re.DOTALL) or \
            re.search(key + rb"(.*?)';", block, re.DOTALL)
        if match:
            found[name] = stream_text(match.group(1))
    return found


def split_icy(read, interval: int, audio, metadata) -> None:
    """Takes the metadata blocks out of a stream: `read(n)` gives bytes, `audio` and `metadata` get the two parts."""
    def exactly(count: int) -> bytes:
        data = b""
        while len(data) < count:
            piece = read(count - len(data))
            if not piece:
                raise EOFError
            data += piece
        return data

    while True:
        left = interval
        while left:
            piece = read(min(left, 4096))
            if not piece:
                return
            audio(piece)
            left -= len(piece)
        try:
            length = exactly(1)[0] * 16
            if length:
                metadata(exactly(length))
        except EOFError:
            return


def playlist_entries(text: str, base: str) -> list:
    """The addresses of a .pls or .m3u playlist, in its order; only http and https."""
    entries: list = []
    for line in text.lstrip("\ufeff").splitlines():
        line = line.strip()
        if line.lower().startswith("file") and "=" in line:
            line = line.split("=", 1)[1].strip()
        elif not line or line.startswith(("#", "[")) or re.match(r"[A-Za-z]+[0-9]*=", line):
            continue
        try:
            found = urljoin(base, line)
            if urlsplit(found).scheme in ("http", "https"):
                entries.append(found)
        except ValueError:
            continue
    return entries[:64]


def playlist_entry(text: str, base: str):
    """The first address of a playlist, or None."""
    return next(iter(playlist_entries(text, base)), None)


class Drift:
    """A live stream runs on the clock of its server. The audio that waits is held near the level it had at the start by
    leaving out, or saying twice, one sample frame of a 24 ms block (under 0.1 %), at its quietest place."""

    SETTLE = int(10 / FRAME_S)
    TAU_BLOCKS = 30 / FRAME_S
    BAND_S = 0.75

    def __init__(self):
        self.blocks = 0
        self.level = self.target = 0.0
        self.dropped = self.added = 0

    def step(self, waiting_s: float) -> int:
        """-1: take one frame more than a block, 1: one frame less, 0: as it is."""
        self.blocks += 1
        if self.blocks <= self.SETTLE:
            self.level += (waiting_s - self.level) / self.blocks
            self.target = max(1.0, self.level)
            return 0
        self.level += (waiting_s - self.level) / self.TAU_BLOCKS
        if self.level > self.target + self.BAND_S:
            self.dropped += 1
            return -1
        if self.level < self.target - self.BAND_S:
            self.added += 1
            return 1
        return 0


def stretch(piece: bytes, step: int) -> bytes:
    """`piece` with one stereo sample frame taken out (step -1) or repeated (1) where the sound is quietest."""
    samples = array.array("h", piece)
    loudness = list(map(operator.add, map(abs, samples[0::2]), map(abs, samples[1::2])))
    at = 2 * loudness.index(min(loudness))
    if step < 0:
        del samples[at:at + 2]
    else:
        samples[at:at] = samples[at:at + 2]
    return samples.tobytes()


class Decoder:
    """One source as PCM: ffmpeg, fed by this process when the stream carries titles. Reading stops while `limit_s`
    seconds wait to be taken, so a file or a segmented stream is read at the pace of the output. `loudness` levels it with
    the filter of ffmpeg; `leveller` (a station_leveller.Leveller) does it here instead, on what ffmpeg decodes."""

    def __init__(self, spec: str, is_file: bool, loudness: bool, ffmpeg: str = "ffmpeg", limit_s: float = 30.0,
                 policy=None, proxy: str = "", entry: int = 0, verify: bool = True, leveller=None):
        self.spec, self.is_file, self.loudness, self.ffmpeg = spec, is_file, loudness, ffmpeg
        self.leveller = leveller
        self.policy, self.proxy, self.entry = policy or net.Policy(), proxy, entry
        self.blocked = False  # refused by the policy
        self.verify = verify  # the certificate of an https address has to be good
        self.certificate = False  # refused because of its certificate
        self.hls = False  # an HLS playlist: ffmpeg reads it, and the addresses it names are not checked for certificates
        self.drift = None  # only for a live stream that is read as it comes
        self.limit = int(limit_s * SECOND)
        self.buffer = bytearray()
        self.lock = threading.Condition()
        self.process = None
        self.response = None
        self.stopped = False
        self.ended = False
        self.started = self.last_data = time.monotonic()
        self.title = ""
        self.headers: dict = {}
        self.logo_url = ""
        self.loud_at = None  # when something louder than dead air last arrived

    def start(self):
        threading.Thread(target=self._run, daemon=True).start()
        return self

    def _command(self, source: str, fed: bool) -> list:
        command = [self.ffmpeg, "-hide_banner", "-loglevel", "error"]
        if self.is_file:
            command += ["-stream_loop", "-1", "-protocol_whitelist", "file,pipe"]
        elif not fed:
            command += ["-protocol_whitelist", REMOTE_PROTOCOLS, "-rw_timeout", "15000000"]
        else:
            command += ["-protocol_whitelist", "pipe,crypto,data"]
        if not fed and not self.is_file and source.lower().startswith("https://"):
            # ffmpeg does not check by itself. In HLS the check covers this address only, not the ones it names.
            command += ["-tls_verify", "1" if self.verify else "0"]
        command += ["-i", source, "-vn", "-sn", "-dn"]
        if self.loudness and self.leveller is None:  # EBU R 128 towards -23 LUFS, the level of DAB
            command += ["-af", "loudnorm=I=-23:TP=-2:LRA=11"]
        return command + ["-ar", str(RATE), "-ac", "2", "-f", "s16le", "pipe:1"]

    def _open(self):
        """The stream of an address as (address, response); response None when ffmpeg has to read the address itself.
        Every address is checked: the one given, those of its redirections and the one taken from a playlist."""
        address = self.spec
        for _ in range(3):
            if net.split(address).path.lower().endswith(".m3u8"):
                self.hls = True
                return self._checked_playlist(address), None
            try:
                response = net.open_url(address, self.policy, {"Icy-MetaData": "1", "User-Agent": USER_AGENT},
                                        verify=self.verify)
            except (ssl.SSLCertVerificationError, net.Blocked, net.HttpStatus, ConnectionError, TimeoutError, socket.gaierror):
                raise
            except (OSError, http.client.HTTPException, ValueError):
                return address, None  # an odd server or certificate: ffmpeg decides, through the proxy
            address = response.url
            kind = (response.headers.get("Content-Type") or "").lower()
            path = urlsplit(address).path.lower()
            if "mpegurl" in kind or "scpls" in kind or path.endswith((".pls", ".m3u")):
                text = response.read(65536).decode("utf-8", "replace")
                response.close()
                if "#EXT-X-" in text:
                    self.hls = True
                    return address, None
                entries = playlist_entries(text, address)
                if not entries:
                    raise OSError("the playlist names no address")
                address = entries[self.entry % len(entries)]
                continue
            return address, response
        raise OSError("playlists inside playlists")

    def _checked_playlist(self, address: str) -> str:
        """The address of an HLS playlist for ffmpeg, after its certificate and those of its redirections were checked."""
        if not self.verify:
            return address
        try:
            with net.open_url(address, self.policy, {"User-Agent": USER_AGENT}, verify=True) as response:
                return response.url
        except (ssl.SSLCertVerificationError, net.Blocked):
            raise
        except (OSError, http.client.HTTPException, ValueError):
            return address  # an odd server: ffmpeg decides, and checks the certificate itself

    def _feed(self, response, interval: int) -> None:
        sink = self.process.stdin
        ogg = None

        def metadata(block: bytes) -> None:
            found = icy_block(block)
            if "title" in found:
                self.title = found["title"]
            url = found.get("url", "")
            if urlsplit(url).path.lower().endswith((".jpg", ".jpeg", ".png")):
                self.logo_url = url

        def ogg_title(title: str) -> None:
            self.title = title

        def audio(piece: bytes) -> None:
            nonlocal ogg
            if ogg is None:
                ogg = OggTitles(ogg_title) if piece.startswith(b"OggS") else False
            if ogg:
                ogg.feed(piece)
            sink.write(piece)

        try:
            if interval:
                split_icy(response.read1, interval, audio, metadata)
            else:
                while True:
                    piece = response.read1(4096)
                    if not piece:
                        break
                    audio(piece)
        except (OSError, ValueError, AttributeError, http.client.HTTPException):
            pass
        finally:
            try:
                sink.close()
            except OSError:
                pass

    def _environment(self) -> dict:
        """ffmpeg takes every address of the internet through the proxy, which applies the same policy."""
        environment = {key: value for key, value in os.environ.items() if key.lower() not in ("http_proxy", "no_proxy")}
        if self.proxy:
            environment["http_proxy"] = self.proxy
        return environment

    def _run(self) -> None:
        try:
            try:
                source, response = (self.spec, None) if self.is_file else self._open()
            except net.Blocked:
                self.blocked = True
                return
            except ssl.SSLCertVerificationError:
                self.certificate = True
                return
            self.response = response
            if self.stopped:
                return
            if response is None and not self.is_file and not self.proxy:
                return  # never an address of the network without the proxy
            self.process = subprocess.Popen(self._command("pipe:0" if response else source, response is not None),
                                            stdin=subprocess.PIPE if response else subprocess.DEVNULL,
                                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=self._environment())
            if self.stopped:
                self.process.kill()
            if response:
                self.headers = {key.lower(): stream_text(value.encode("latin-1", "replace"))
                                for key, value in response.headers.items() if key.lower().startswith("icy-")}
                self.logo_url = self.headers.get("icy-logo", "")
                interval = self.headers.get("icy-metaint", "")
                self.drift = Drift()
                threading.Thread(target=self._feed, args=(response, int(interval) if interval.isdigit() else 0),
                                 daemon=True).start()
            while not self.stopped:
                piece = self.process.stdout.read1(65536)
                if not piece:
                    if self.leveller is not None and not self.stopped:
                        self._keep(self.leveller.flush())  # what it still held at the end
                    break
                self._keep(piece if self.leveller is None else self.leveller.process(piece))
        except (OSError, ValueError, http.client.HTTPException):
            pass
        finally:
            self.ended = True
            self.stop()

    def _keep(self, piece: bytes) -> None:
        """Adds audio to what waits to be taken, and waits while that is enough."""
        if not piece:
            with self.lock:
                self.last_data = time.monotonic()  # the leveller is filling its look ahead
            return
        if sounds(array.array("h", piece[: len(piece) // 2 * 2])):
            self.loud_at = time.monotonic()
        with self.lock:
            self.buffer += piece
            self.last_data = time.monotonic()
            while len(self.buffer) >= self.limit and not self.stopped:
                self.lock.wait(0.5)
                self.last_data = time.monotonic()  # waiting for the output is not a stall

    def buffered(self) -> int:
        return len(self.buffer)

    def heard(self) -> bool:
        """Whether what is waiting holds something louder than dead air."""
        return self.loud_at is not None

    def take(self, count: int = CHUNK):
        with self.lock:
            if len(self.buffer) < count:
                return None
            step = 0
            if self.drift is not None and count == CHUNK:
                step = self.drift.step(len(self.buffer) / SECOND)
                if len(self.buffer) < count - step * 4:
                    step = 0
            size = count - step * 4  # one stereo sample frame is 4 bytes
            piece = bytes(memoryview(self.buffer)[:size])  # one copy, not two
            del self.buffer[:size]
            self.lock.notify_all()
        return stretch(piece, step) if step else piece

    def stop(self) -> None:
        self.stopped = True
        process = self.process
        if process is not None:
            try:
                process.kill()
                process.wait(5)
            except (OSError, subprocess.SubprocessError):
                pass
        response, self.response = self.response, None
        if response is not None:
            # Closing while another thread reads can wait for it; the socket is shut down first.
            try:
                response.fp.raw._sock.shutdown(socket.SHUT_RDWR)
            except (OSError, AttributeError):
                pass


class Selector:
    """Main address, then backup, then fallback file, then silence. While another source than the first plays, the first is
    tried again beside it and taken back once it sounds. A source that keeps failing is asked for less and less often: the
    wait doubles from `retry_s` up to `retry_max_s` (and from `probe_s` up to `probe_max_s`), and starts again once audio
    has arrived for ten seconds."""

    STEADY_S = 10.0

    def __init__(self, sources: list, factory, clock=time.monotonic, prebuffer_s: float = 2.0, connect_s: float = 20.0,
                 stall_s: float = 8.0, dead_air_s: float = 30.0, retry_s: float = 2.0, probe_s: float = 30.0,
                 retry_max_s: float = 120.0, probe_max_s: float = 300.0, jitter=lambda: random.uniform(0.85, 1.15)):
        self.sources = sources  # [(kind "main" | "backup" | "file", address or path)]
        self.factory, self.clock = factory, clock
        self.prebuffer = int(prebuffer_s * SECOND)
        self.connect_s, self.stall_s, self.dead_air_s = connect_s, stall_s, dead_air_s
        self.retry_s, self.probe_s = retry_s, probe_s
        self.retry_max_s, self.probe_max_s, self.jitter = retry_max_s, probe_max_s, jitter
        self.rounds = self.probes = 0  # failures in a row, of every source and of the first one
        self.good_s = 0.0
        self.blocked = False  # the last source that failed was refused by the policy
        self.certificate = False  # the last source that failed had a bad certificate
        self.index = 0
        self.decoder = self.probe = None
        self.playing = False
        self.got_audio = False
        self.quiet_s = 0.0
        self.retry_at = self.probe_at = clock()
        self.switches = 0
        self.failed_round = False  # every source failed once and none has sounded since

    @property
    def on_air(self) -> str:
        if self.decoder is None or not self.got_audio:
            return "silence"
        return self.sources[self.index][0]

    @property
    def dead_air(self) -> bool:
        return self.quiet_s >= self.dead_air_s

    def _open(self, index: int):
        kind, spec = self.sources[index]
        return self.factory(kind, spec)

    def _use(self, index: int) -> None:
        self.index, self.decoder = index, self._open(index)
        self.playing = self.got_audio = False
        self.quiet_s = self.good_s = 0.0
        self.probe_at = self.clock() + self._wait(self.probe_s, self.probe_max_s, self.probes)

    def _wait(self, first: float, most: float, failures: int) -> float:
        return min(max(first, most), first * 2 ** min(failures, 16)) * self.jitter()

    def _fail(self, now: float) -> None:
        self.blocked = getattr(self.decoder, "blocked", False)
        self.certificate = getattr(self.decoder, "certificate", False)
        self.decoder.stop()
        self.decoder = None
        self.switches += 1
        if self.probe is not None:
            self.probe.stop()
            self.probe = None
        if self.index + 1 < len(self.sources):
            self._use(self.index + 1)
        else:
            self.index, self.retry_at = 0, now + self._wait(self.retry_s, self.retry_max_s, self.rounds)
            self.rounds += 1
            self.failed_round = True

    def frame(self) -> bytes:
        """The next 24 ms."""
        now = self.clock()
        if not self.sources:
            return SILENCE
        if self.decoder is None:
            if now < self.retry_at:
                return SILENCE
            self._use(0)
        self._try_first(now)
        decoder, chunk = self.decoder, None
        if not self.playing and (decoder.buffered() >= self.prebuffer or (decoder.ended and decoder.buffered() >= CHUNK)):
            self.playing = True
        if self.playing:
            chunk = decoder.take()
            if chunk is None:
                self.playing = False
        if chunk is None:
            limit = self.stall_s if self.got_audio else self.connect_s
            silent_for = now - (decoder.last_data if self.got_audio else decoder.started)
            if (decoder.ended and decoder.buffered() < CHUNK) or (silent_for > limit and decoder.buffered() < CHUNK):
                self._fail(now)
            return SILENCE
        self.got_audio, self.failed_round, self.blocked, self.certificate = True, False, False, False
        self.good_s += FRAME_S
        if self.good_s >= self.STEADY_S:
            self.rounds = 0
            if self.index == 0:
                self.probes = 0
        if not sounds(array.array("h", chunk)):
            self.quiet_s += FRAME_S
            if self.dead_air and self.index + 1 < len(self.sources):
                self._fail(now)
        else:
            self.quiet_s = 0.0
        return chunk

    def _try_first(self, now: float) -> None:
        if self.probe is None:
            if self.index > 0 and now >= self.probe_at:
                self.probe = self._open(0)
            return
        if self.probe.buffered() >= self.prebuffer and self.probe.heard():
            self.decoder.stop()
            self.decoder, self.probe, self.index = self.probe, None, 0
            self.playing, self.got_audio, self.quiet_s = True, True, 0.0
            self.good_s = 0.0
            self.switches += 1
        elif self.probe.ended or now - self.probe.started > max(self.connect_s, self.probe_s):
            self.probe.stop()
            self.probes += 1
            self.probe, self.probe_at = None, now + self._wait(self.probe_s, self.probe_max_s, self.probes)

    def stop(self) -> None:
        for decoder in (self.decoder, self.probe):
            if decoder is not None:
                decoder.stop()
        self.decoder = self.probe = None
