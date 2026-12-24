# =============================================================================
# SYNWAVE - tools/station_audio.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The audio of one station: decoding a stream or a file with ffmpeg to 48 kHz stereo, the title and the data the stream
carries, the choice between main address, backup address, fallback file and silence, and the level meter. The audio only
goes to the programs of this computer."""
from __future__ import annotations

import array
import math
import operator
import re
import socket
import subprocess
import threading
import time
import urllib.request
from collections import deque
from urllib.parse import urljoin, urlsplit

RATE = 48000
FRAME_S = 0.024
CHUNK = int(RATE * FRAME_S) * 4  # bytes of 24 ms of 16-bit stereo
SECOND = RATE * 4
SILENCE = bytes(CHUNK)
QUIET_PEAK = 33  # -60 dBFS: below this it counts as dead air
USER_AGENT = "synwave-stations/1.0"
REMOTE_PROTOCOLS = "http,https,tcp,tls,crypto,hls"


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
        samples = array.array("h", chunk)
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
            values += [peak, sum(map(operator.mul, channel, channel)) / max(1, len(channel))]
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


def stream_text(raw: bytes) -> str:
    """Titles come as UTF-8 or as ISO Latin 1; control characters become spaces."""
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError:
        text = raw.decode("latin-1")
    return " ".join("".join(c if c.isprintable() else " " for c in text).split())[:256]


def icy_block(block: bytes) -> dict:
    """{"title", "url"} of one metadata block of an Icecast or Shoutcast stream."""
    found = {}
    block = block.rstrip(b"\0")
    for key, name in ((b"StreamTitle='", "title"), (b"StreamUrl='", "url")):
        match = re.search(key + rb"(.*?)';", block, re.DOTALL)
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


def playlist_entry(text: str, base: str):
    """The first address of a .pls or .m3u playlist, or None."""
    for line in text.splitlines():
        line = line.strip()
        if line.lower().startswith("file") and "=" in line:
            line = line.split("=", 1)[1].strip()
        elif not line or line.startswith(("#", "[")) or re.match(r"[A-Za-z]+[0-9]*=", line):
            continue
        found = urljoin(base, line)
        if urlsplit(found).scheme in ("http", "https"):
            return found
    return None


class Decoder:
    """One source as PCM: ffmpeg, fed by this process when the stream carries titles. Reading stops while `limit_s`
    seconds wait to be taken, so a file or a segmented stream is read at the pace of the output."""

    def __init__(self, spec: str, is_file: bool, loudness: bool, ffmpeg: str = "ffmpeg", limit_s: float = 30.0):
        self.spec, self.is_file, self.loudness, self.ffmpeg = spec, is_file, loudness, ffmpeg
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
        command += ["-i", source, "-vn", "-sn", "-dn"]
        if self.loudness:  # EBU R 128 towards -23 LUFS, the level of DAB
            command += ["-af", "loudnorm=I=-23:TP=-2:LRA=11"]
        return command + ["-ar", str(RATE), "-ac", "2", "-f", "s16le", "pipe:1"]

    def _open(self):
        """The stream of an address as (address, response); response None when ffmpeg has to read the address itself."""
        address = self.spec
        for _ in range(3):
            if urlsplit(address).path.lower().endswith(".m3u8"):
                return address, None
            request = urllib.request.Request(address, headers={"Icy-MetaData": "1", "User-Agent": USER_AGENT})
            try:
                response = urllib.request.urlopen(request, timeout=15)
            except Exception:  # an old server that answers "ICY 200 OK", or no server: ffmpeg decides
                return address, None
            kind = (response.headers.get("Content-Type") or "").lower()
            path = urlsplit(response.geturl()).path.lower()
            if "mpegurl" in kind or "scpls" in kind or path.endswith((".pls", ".m3u")):
                text = response.read(65536).decode("utf-8", "replace")
                response.close()
                if "#EXT-X-" in text:
                    return address, None
                address = playlist_entry(text, address)
                if address is None:
                    return self.spec, None
                continue
            return address, response
        return address, None

    def _feed(self, response, interval: int) -> None:
        sink = self.process.stdin

        def metadata(block: bytes) -> None:
            found = icy_block(block)
            if "title" in found:
                self.title = found["title"]
            url = found.get("url", "")
            if urlsplit(url).path.lower().endswith((".jpg", ".jpeg", ".png")):
                self.logo_url = url

        try:
            if interval:
                split_icy(response.read1, interval, sink.write, metadata)
            else:
                while True:
                    piece = response.read1(4096)
                    if not piece:
                        break
                    sink.write(piece)
        except (OSError, ValueError, AttributeError):
            pass
        finally:
            try:
                sink.close()
            except OSError:
                pass

    def _run(self) -> None:
        try:
            source, response = (self.spec, None) if self.is_file else self._open()
            self.response = response
            if self.stopped:
                return
            self.process = subprocess.Popen(self._command("pipe:0" if response else source, response is not None),
                                            stdin=subprocess.PIPE if response else subprocess.DEVNULL,
                                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            if self.stopped:
                self.process.kill()
            if response:
                self.headers = {key.lower(): stream_text(value.encode("latin-1", "replace"))
                                for key, value in response.headers.items() if key.lower().startswith("icy-")}
                self.logo_url = self.headers.get("icy-logo", "")
                interval = self.headers.get("icy-metaint", "")
                threading.Thread(target=self._feed, args=(response, int(interval) if interval.isdigit() else 0),
                                 daemon=True).start()
            while not self.stopped:
                piece = self.process.stdout.read1(65536)
                if not piece:
                    break
                samples = array.array("h", piece[: len(piece) // 2 * 2])
                if samples and max(max(samples), -min(samples)) >= QUIET_PEAK:
                    self.loud_at = time.monotonic()
                with self.lock:
                    self.buffer += piece
                    self.last_data = time.monotonic()
                    while len(self.buffer) >= self.limit and not self.stopped:
                        self.lock.wait(0.5)
                        self.last_data = time.monotonic()  # waiting for the output is not a stall
        except (OSError, ValueError):
            pass
        finally:
            self.ended = True
            self.stop()

    def buffered(self) -> int:
        return len(self.buffer)

    def heard(self) -> bool:
        """Whether what is waiting holds something louder than dead air."""
        return self.loud_at is not None

    def take(self, count: int = CHUNK):
        with self.lock:
            if len(self.buffer) < count:
                return None
            piece = bytes(self.buffer[:count])
            del self.buffer[:count]
            self.lock.notify_all()
            return piece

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
    tried again beside it and taken back once it sounds."""

    def __init__(self, sources: list, factory, clock=time.monotonic, prebuffer_s: float = 2.0, connect_s: float = 20.0,
                 stall_s: float = 8.0, dead_air_s: float = 30.0, retry_s: float = 10.0, probe_s: float = 30.0):
        self.sources = sources  # [(kind "main" | "backup" | "file", address or path)]
        self.factory, self.clock = factory, clock
        self.prebuffer = int(prebuffer_s * SECOND)
        self.connect_s, self.stall_s, self.dead_air_s = connect_s, stall_s, dead_air_s
        self.retry_s, self.probe_s = retry_s, probe_s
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
        self.quiet_s = 0.0
        self.probe_at = self.clock() + self.probe_s

    def _fail(self, now: float) -> None:
        self.decoder.stop()
        self.decoder = None
        self.switches += 1
        if self.probe is not None:
            self.probe.stop()
            self.probe = None
        if self.index + 1 < len(self.sources):
            self._use(self.index + 1)
        else:
            self.index, self.retry_at, self.failed_round = 0, now + self.retry_s, True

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
        self.got_audio, self.failed_round = True, False
        samples = array.array("h", chunk)
        if max(max(samples), -min(samples)) < QUIET_PEAK:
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
            self.switches += 1
        elif self.probe.ended or now - self.probe.started > max(self.connect_s, self.probe_s):
            self.probe.stop()
            self.probe, self.probe_at = None, now + self.probe_s

    def stop(self) -> None:
        for decoder in (self.decoder, self.probe):
            if decoder is not None:
                decoder.stop()
        self.decoder = self.probe = None
