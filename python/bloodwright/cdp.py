import base64
import hashlib
import json
import os
import socket
import ssl
import struct
import time
from collections import deque
from collections.abc import Mapping, Sequence
from http.client import HTTPConnection, HTTPException, HTTPSConnection
from urllib.parse import SplitResult, urlsplit

from .launcher import BrowserProcess, Engine, launch_browser, timeout_seconds


_MAX_MESSAGE = 32 * 1024 * 1024
_MAX_HEADERS = 16_384
_MAX_DISCOVERY_BYTES = 65_536
_DEFAULT_MAX_EVENTS = 256
_RFC_GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def _url(input_url: str) -> SplitResult:
    try:
        if any(ord(char) <= 32 or ord(char) == 127 or char == "\\" for char in input_url):
            raise ValueError
        url = urlsplit(input_url)
        if (url.scheme in ("http", "https", "ws", "wss") and url.hostname and url.port != 0
                and not url.username and not url.password and not url.fragment and "@" not in url.netloc):
            return url
    except (ValueError, TypeError, AttributeError):
        pass
    raise ValueError("Expected a CDP HTTP(S) or WS(S) URL without user information or a fragment")


def _authority(url: SplitResult) -> tuple[str | None, int]:
    return url.hostname, url.port or (443 if url.scheme in ("https", "wss") else 80)


def _websocket_url(endpoint: str, timeout: float | None) -> SplitResult:
    url = _url(endpoint)
    if url.scheme in ("ws", "wss"):
        return url
    http = (HTTPSConnection if url.scheme == "https" else HTTPConnection)(url.hostname, url.port, timeout=timeout)
    path = url.path.rstrip("/") + "/json/version"
    if url.query:
        path += "?" + url.query
    try:
        http.request("GET", path)
        response = http.getresponse()
        if response.status != 200:
            raise ConnectionError(f"CDP discovery returned HTTP {response.status}")
        body = response.read(_MAX_DISCOVERY_BYTES + 1)
        if len(body) > _MAX_DISCOVERY_BYTES:
            raise ConnectionError("CDP discovery response was too large")
        payload = json.loads(body)
        ws = _url(payload["webSocketDebuggerUrl"])
    except (ValueError, TypeError, KeyError, IndexError, HTTPException, RecursionError):
        raise ConnectionError("CDP discovery did not return a valid WebSocket URL") from None
    finally:
        http.close()
    if ws.scheme not in ("ws", "wss"):
        raise ConnectionError("CDP discovery did not return a WebSocket URL")
    if url.scheme == "https" and ws.scheme != "wss":
        raise ConnectionError("HTTPS discovery returned an insecure WebSocket URL")
    if _authority(ws) != _authority(url):
        raise ConnectionError("CDP discovery returned a different WebSocket host or port")
    return ws


def _deadline(timeout: float | None) -> float | None:
    return time.monotonic() + timeout if timeout is not None else None


def _remaining(deadline: float | None) -> float | None:
    if deadline is None:
        return None
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("CDP operation timed out")
    return remaining


class _WebSocket:
    def __init__(self, sock: socket.socket) -> None:
        self.socket = sock
        self.buffer = bytearray()

    @classmethod
    def connect(cls, url: SplitResult, timeout: float | None) -> "_WebSocket":
        deadline = _deadline(timeout)
        port = url.port or (443 if url.scheme == "wss" else 80)
        sock = socket.create_connection((url.hostname, port), timeout=_remaining(deadline))
        try:
            if url.scheme == "wss":
                sock.settimeout(_remaining(deadline))
                sock = ssl.create_default_context().wrap_socket(sock, server_hostname=url.hostname)
            ws = cls(sock)
            ws._upgrade(url, deadline)
            return ws
        except BaseException:
            sock.close()
            raise

    def _recv(self, count: int, deadline: float | None) -> bytes:
        self.socket.settimeout(_remaining(deadline))
        part = self.socket.recv(count)
        if not part:
            raise ConnectionError("CDP WebSocket closed")
        return part

    def _read(self, count: int, deadline: float | None) -> bytes:
        while len(self.buffer) < count:
            self.buffer.extend(self._recv(65536, deadline))
        data = bytes(self.buffer[:count])
        del self.buffer[:count]
        return data

    def _upgrade(self, url: SplitResult, deadline: float | None) -> None:
        key = base64.b64encode(os.urandom(16))
        target = url.path or "/"
        if url.query:
            target += "?" + url.query
        self.socket.settimeout(_remaining(deadline))
        self.socket.sendall(
            f"GET {target} HTTP/1.1\r\nHost: {url.netloc}\r\n".encode("ascii")
            + b"Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
            + b"Sec-WebSocket-Key: " + key + b"\r\n\r\n"
        )
        while (end := self.buffer.find(b"\r\n\r\n")) < 0:
            if len(self.buffer) >= _MAX_HEADERS:
                raise ConnectionError("CDP WebSocket handshake was too large")
            self.buffer.extend(self._recv(min(4096, _MAX_HEADERS - len(self.buffer)), deadline))
        lines = bytes(self.buffer[:end]).split(b"\r\n")
        del self.buffer[:end + 4]
        headers: dict[bytes, bytes] = {}
        for line in lines[1:]:
            name, _, value = line.partition(b":")
            name = name.lower()
            headers[name] = headers[name] + b"," + value.strip() if name in headers else value.strip()
        expected = base64.b64encode(hashlib.sha1(key + _RFC_GUID).digest())
        connection = headers.get(b"connection", b"").lower().split(b",")
        if (lines[0].split()[:2] != [b"HTTP/1.1", b"101"]
                or headers.get(b"upgrade", b"").lower() != b"websocket"
                or b"upgrade" not in [item.strip() for item in connection]
                or headers.get(b"sec-websocket-accept") != expected
                or b"sec-websocket-extensions" in headers or b"sec-websocket-protocol" in headers):
            raise ConnectionError("CDP WebSocket handshake failed")

    def _send(self, opcode: int, data: bytes, deadline: float | None) -> None:
        size = len(data)
        if size > _MAX_MESSAGE:
            raise ValueError("CDP message is too large")
        flags = bytes([0x80 | opcode])
        if size < 126:
            flags += bytes([0x80 | size])
        elif size < 65536:
            flags += b"\xfe" + struct.pack("!H", size)
        else:
            flags += b"\xff" + struct.pack("!Q", size)
        mask = os.urandom(4)
        key = (mask * ((size + 3) // 4))[:size]
        payload = (int.from_bytes(data, "little") ^ int.from_bytes(key, "little")).to_bytes(size, "little")
        self.socket.settimeout(_remaining(deadline))
        self.socket.sendall(flags + mask + payload)

    def send_text(self, data: bytes, deadline: float | None) -> None:
        self._send(1, data, deadline)

    def read_text(self, deadline: float | None) -> bytes:
        fragmented = False
        message = bytearray()
        while True:
            first, second = self._read(2, deadline)
            fin, opcode = bool(first & 0x80), first & 0x0f
            control = opcode >= 8
            size = second & 0x7f
            if first & 0x70 or second & 0x80 or (control and (not fin or size >= 126)):
                raise ConnectionError("Invalid CDP WebSocket frame")
            if size in (126, 127):
                count, lower_bound = (2, 126) if size == 126 else (8, 65536)
                size = int.from_bytes(self._read(count, deadline), "big")
                if size < lower_bound:
                    raise ConnectionError("Invalid CDP WebSocket frame length")
            if not control and len(message) + size > _MAX_MESSAGE:
                raise ConnectionError("CDP WebSocket message is too large")
            payload = self._read(size, deadline)
            if opcode == 8:
                try:
                    self._send(8, payload, deadline)
                finally:
                    self.socket.close()
                raise ConnectionError("CDP WebSocket closed")
            if opcode == 9:
                self._send(10, payload, deadline)
                continue
            if opcode == 10:
                continue
            if opcode != (0 if fragmented else 1):
                raise ConnectionError("Expected a CDP WebSocket text message")
            if fin and not fragmented:
                return payload
            message.extend(payload)
            if fin:
                return bytes(message)
            fragmented = True

    def close(self) -> None:
        try:
            self._send(8, b"\x03\xe8", _deadline(0.5))
        except OSError:
            pass
        finally:
            self.socket.close()


class CDPError(RuntimeError):
    def __init__(self, method: str, error: dict) -> None:
        self.method = method
        self.code = error.get("code")
        super().__init__(error.get("message", "CDP command failed"))


def _event_capacity(max_events: int) -> int:
    if not isinstance(max_events, int) or max_events < 0:
        raise ValueError("max_events must be a non-negative integer")
    return max_events


class CDPClient:
    """A synchronous CDP client. Commands are sequential; events received during a command are queued."""

    def __init__(
        self, websocket: _WebSocket, wait: float | None, local: BrowserProcess | None = None,
        *, max_events: int = _DEFAULT_MAX_EVENTS,
    ) -> None:
        self._websocket = websocket
        self._wait = wait
        self._local = local
        self._closed = False
        self._id = 0
        self.events: deque[dict] = deque(maxlen=_event_capacity(max_events))
        self._dropped_events = 0

    @property
    def dropped_events(self) -> int:
        """The lifetime number of received events lost to queue overflow."""
        return self._dropped_events

    @property
    def pid(self) -> int | None:
        return self._local.pid if self._local else None

    def send(self, method: str, params: Mapping | None = None, session_id: str | None = None) -> dict:
        if self._closed:
            raise ConnectionError("CDP client is closed")
        self._id += 1
        command = {"id": self._id, "method": method, "params": dict(params or {})}
        if session_id is not None:
            command["sessionId"] = session_id
        request = json.dumps(command, allow_nan=False, separators=(",", ":")).encode("utf-8")
        deadline = _deadline(self._wait)
        try:
            self._websocket.send_text(request, deadline)
            while True:
                try:
                    message = json.loads(self._websocket.read_text(deadline).decode("utf-8"))
                except (ValueError, RecursionError):
                    raise ConnectionError("Invalid CDP message") from None
                if not isinstance(message, dict):
                    raise ConnectionError("Invalid CDP message")
                if message.get("id") == self._id:
                    if isinstance(message.get("error"), dict):
                        raise CDPError(method, message["error"])
                    return message.get("result", {})
                if isinstance(message.get("method"), str):
                    if len(self.events) == self.events.maxlen:
                        self._dropped_events += 1
                    self.events.append(message)
        except OSError:
            self.close()
            raise

    def close(self) -> None:
        if not self._closed:
            self._closed = True
            try:
                self._websocket.close()
            finally:
                if self._local:
                    self._local.close()

    def __enter__(self) -> "CDPClient":
        return self

    def __exit__(self, *_exc: object) -> None:
        self.close()


def connect_direct(
    endpoint: str, *, timeout: float | None = None, max_events: int = _DEFAULT_MAX_EVENTS
) -> CDPClient:
    wait = timeout_seconds(timeout)
    capacity = _event_capacity(max_events)
    return CDPClient(_WebSocket.connect(_websocket_url(endpoint, wait), wait), wait, max_events=capacity)


def launch_direct(
    *,
    engine: Engine = "auto",
    executable_path: str | os.PathLike | None = None,
    cdp_url: str | None = None,
    headless: bool = True,
    args: Sequence[str] | None = None,
    low_memory: bool = True,
    autoplay: bool = False,
    mute_audio: bool = False,
    env: Mapping[str, str] | None = None,
    timeout: float | None = None,
    max_events: int = _DEFAULT_MAX_EVENTS,
) -> CDPClient:
    if cdp_url is not None:
        return connect_direct(cdp_url, timeout=timeout, max_events=max_events)
    wait = timeout_seconds(timeout)
    capacity = _event_capacity(max_events)
    local = launch_browser(engine=engine, executable_path=executable_path, headless=headless,
                           args=args, low_memory=low_memory, autoplay=autoplay,
                           mute_audio=mute_audio, env=env, timeout=timeout)
    try:
        return CDPClient(_WebSocket.connect(_url(local.endpoint), wait), wait, local, max_events=capacity)
    except BaseException:
        local.close()
        raise
