"""WebSocket transport (RFC 6455), standard library only.

Why it exists: Cloudflare Tunnel carries HTTP and WebSocket but not raw TCP, so a watch that is
outside the office reaches the gateway as `wss://host/watch`. The bytes inside are exactly the same
frames as docs/PROTOCOL.md: a WebSocket connection is treated as the byte stream the TCP+TLS
transport already is, so the server logic does not change.

  watch --wss--> Cloudflare (public certificate, TLS ends here) --> cloudflared --> ws://127.0.0.1:PORT/watch

The listener is plain `ws://` and must stay on loopback: TLS is Cloudflare's job. The person is
still authenticated by the token in HELLO, inside the stream, exactly as on TCP.

Scope: server side only, binary messages, the opcodes a normal client uses (continuation, binary,
close, ping, pong). Text messages are refused (the protocol is binary).
"""

import asyncio
import base64
import hashlib
import os
import struct

GUID = b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
PATH = "/watch"
MAX_HEADER = 8192
MAX_MESSAGE = 1 << 20          # 1 MiB: the protocol's largest frame is 256 KiB
HANDSHAKE_TIMEOUT = 5.0
PING_EVERY = 25.0              # keeps idle connections alive through proxies (Cloudflare closes at 100 s)

CONTINUATION, TEXT, BINARY, CLOSE, PING, PONG = 0, 1, 2, 8, 9, 10


class WebSocketError(Exception):
    def __init__(self, message, code=1002):
        super().__init__(message)
        self.code = code


def accept_key(key):
    return base64.b64encode(hashlib.sha1(key.encode() + GUID).digest()).decode()


def build_frame(opcode, payload=b"", mask=None):
    """One unfragmented frame. `mask` (4 bytes) is for clients; servers send unmasked."""
    head = bytes([0x80 | opcode])
    n = len(payload)
    flag = 0x80 if mask else 0
    if n < 126:
        head += bytes([flag | n])
    elif n < 1 << 16:
        head += bytes([flag | 126]) + struct.pack(">H", n)
    else:
        head += bytes([flag | 127]) + struct.pack(">Q", n)
    if mask:
        payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        return head + mask + payload
    return head + payload


async def handshake(reader, writer, path=PATH):
    """Answer the HTTP upgrade. Returns the request headers (lowercase names) when the connection is
    now a WebSocket, or None when it was refused or answered as plain HTTP."""
    try:
        raw = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), HANDSHAKE_TIMEOUT)
    except (asyncio.IncompleteReadError, asyncio.LimitOverrunError, asyncio.TimeoutError):
        return None
    if len(raw) > MAX_HEADER:
        return None
    lines = raw.decode("latin-1").split("\r\n")
    try:
        method, target, _ = lines[0].split(" ", 2)
    except ValueError:
        return await _reply(writer, 400, "bad request")
    headers = {}
    for line in lines[1:]:
        if ":" in line:
            k, v = line.split(":", 1)
            headers[k.strip().lower()] = v.strip()
    if method == "GET" and target.split("?")[0] == "/health":
        return await _reply(writer, 200, "ok")
    if method != "GET" or target.split("?")[0] != path:
        return await _reply(writer, 404, "not found")
    if ("websocket" not in headers.get("upgrade", "").lower()
            or "upgrade" not in headers.get("connection", "").lower()
            or headers.get("sec-websocket-version") != "13" or not headers.get("sec-websocket-key")):
        return await _reply(writer, 426, "websocket required", {"Sec-WebSocket-Version": "13"})
    writer.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  f"Sec-WebSocket-Accept: {accept_key(headers['sec-websocket-key'])}\r\n\r\n").encode())
    await writer.drain()
    return headers


async def _reply(writer, status, text, extra=None):
    reasons = {200: "OK", 400: "Bad Request", 404: "Not Found", 426: "Upgrade Required"}
    body = text.encode()
    head = f"HTTP/1.1 {status} {reasons[status]}\r\nContent-Length: {len(body)}\r\nConnection: close\r\n"
    for k, v in (extra or {}).items():
        head += f"{k}: {v}\r\n"
    writer.write(head.encode() + b"\r\n" + body)
    try:
        await writer.drain()
    except ConnectionError:
        pass
    return None


def client_address(headers, writer, trust_proxy_header=True):
    """The caller's address. Behind cloudflared the socket peer is the proxy on loopback, so the real
    one is in CF-Connecting-IP; that header is believed ONLY when the peer is loopback, so nobody
    on the network can claim to be someone else."""
    peer = (writer.get_extra_info("peername") or ("?",))[0]
    if trust_proxy_header and peer in ("127.0.0.1", "::1"):
        real = (headers.get("cf-connecting-ip") or "").strip()
        if real and len(real) <= 45:
            return real
    return peer


class _ClientReader:
    def __init__(self, reader, writer):
        self._r, self._w, self._closed = reader, writer, False

    async def read(self, n=-1):
        if self._closed:
            return b""
        data = bytearray()
        try:
            while True:
                head = await self._r.readexactly(2)
                fin, opcode, n = head[0] & 0x80, head[0] & 0x0F, head[1] & 0x7F
                if n == 126:
                    n = struct.unpack(">H", await self._r.readexactly(2))[0]
                elif n == 127:
                    n = struct.unpack(">Q", await self._r.readexactly(8))[0]
                payload = await self._r.readexactly(n)
                if opcode == PING:
                    self._w.write(build_frame(PONG, payload, os.urandom(4)))
                elif opcode == CLOSE:
                    self._closed = True
                    return b""
                elif opcode in (BINARY, CONTINUATION):
                    data += payload
                    if fin:
                        return bytes(data)
        except (asyncio.IncompleteReadError, ConnectionError):
            self._closed = True
            return b""


class _ClientWriter:
    def __init__(self, writer):
        self._w = writer

    def write(self, data):
        self._w.write(build_frame(BINARY, bytes(data), os.urandom(4)))

    async def drain(self):
        await self._w.drain()

    def close(self):
        try:
            self._w.write(build_frame(CLOSE, struct.pack(">H", 1000), os.urandom(4)))
        except (ConnectionError, RuntimeError):
            pass
        self._w.close()


async def client_connect(host, port, path=PATH, ssl_context=None, server_hostname=None, headers=None):
    """Open a WebSocket to the gateway. Returns (reader, writer) shaped like StreamReader/Writer, so the
    simulated watch uses them exactly like a TCP connection."""
    reader, writer = await asyncio.open_connection(
        host, port, ssl=ssl_context, server_hostname=(server_hostname or host) if ssl_context else None)
    key = base64.b64encode(os.urandom(16)).decode()
    writer.write((f"GET {path} HTTP/1.1\r\nHost: {host}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n"
                  + "".join(f"{k}: {v}\r\n" for k, v in (headers or {}).items()) + "\r\n").encode())
    await writer.drain()
    head = (await reader.readuntil(b"\r\n\r\n")).decode("latin-1")
    if " 101 " not in head.split("\r\n")[0] or accept_key(key).lower() not in head.lower():
        writer.close()
        raise ConnectionError("websocket handshake refused: " + head.split("\r\n")[0])
    return _ClientReader(reader, writer), _ClientWriter(writer)


class WsReader:
    """Looks like an asyncio StreamReader: read() returns the bytes of the next binary message(s)."""

    def __init__(self, reader, writer, max_message=MAX_MESSAGE):
        self._r, self._w, self._max = reader, writer, max_message
        self._closed = False

    async def read(self, n=-1):
        if self._closed:
            return b""
        try:
            return await self._message()
        except (asyncio.IncompleteReadError, ConnectionError):
            self._closed = True
            return b""
        except WebSocketError as exc:
            self._closed = True
            self._send(CLOSE, struct.pack(">H", exc.code) + str(exc).encode()[:100])
            return b""

    async def _message(self):
        data, started = bytearray(), False
        while True:
            head = await self._r.readexactly(2)
            fin, opcode = head[0] & 0x80, head[0] & 0x0F
            if head[0] & 0x70:
                raise WebSocketError("reserved bits set")
            if not head[1] & 0x80:
                raise WebSocketError("client frames must be masked")
            n = head[1] & 0x7F
            if n == 126:
                n = struct.unpack(">H", await self._r.readexactly(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", await self._r.readexactly(8))[0]
            if n > self._max or len(data) + n > self._max:
                raise WebSocketError("message too big", 1009)
            mask = await self._r.readexactly(4)
            payload = bytearray(await self._r.readexactly(n))
            for i in range(n):
                payload[i] ^= mask[i % 4]
            if opcode >= 8:                      # control frames may arrive between fragments
                if not fin or n > 125:
                    raise WebSocketError("bad control frame")
                if opcode == PING:
                    self._send(PONG, bytes(payload))
                elif opcode == CLOSE:
                    self._closed = True
                    self._send(CLOSE, bytes(payload[:2]))
                    return b""
                continue
            if opcode == TEXT:
                raise WebSocketError("binary messages only", 1003)
            if opcode == CONTINUATION and not started:
                raise WebSocketError("unexpected continuation")
            if opcode == BINARY and started:
                raise WebSocketError("new message inside a fragmented one")
            started = True
            data += payload
            if fin:
                return bytes(data)

    def _send(self, opcode, payload=b""):
        try:
            self._w.write(build_frame(opcode, payload))
        except (ConnectionError, RuntimeError):
            pass


class WsWriter:
    """Looks like an asyncio StreamWriter: each write() becomes one binary message."""

    def __init__(self, writer, ping_every=PING_EVERY, address=None):
        self._w, self._address = writer, address
        self._ping = asyncio.get_running_loop().create_task(self._keepalive(ping_every)) if ping_every else None

    def write(self, data):
        self._w.write(build_frame(BINARY, bytes(data)))

    async def drain(self):
        await self._w.drain()

    def get_extra_info(self, name, default=None):
        if name == "peername" and self._address:
            return (self._address, 0)
        return self._w.get_extra_info(name, default)

    def close(self):
        if self._ping:
            self._ping.cancel()
        try:
            self._w.write(build_frame(CLOSE, struct.pack(">H", 1000)))
        except (ConnectionError, RuntimeError):
            pass
        self._w.close()

    async def _keepalive(self, every):
        while True:
            await asyncio.sleep(every)
            try:
                self._w.write(build_frame(PING))
            except (ConnectionError, RuntimeError):
                return
