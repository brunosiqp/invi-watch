"""Simulated watch: speaks the same protocol as the firmware will. Used for tests and demos."""

import asyncio
from dataclasses import dataclass

from watchgw.protocol import (Frame, FrameType, decode, encode, feedback, hello, parse_notice,
                              parse_update_offer, update_result)

CHUNK = 3200  # 100 ms of PCM, like the firmware will send


@dataclass
class Answer:
    text: str
    audio: bytes
    run_id: str


class AccessDenied(Exception):
    pass


class SimulatedWatch:
    def __init__(self, host, port, device, credential, ssl_context=None, version=None, ws_path=None,
                 ws_headers=None):
        self.ws_headers = ws_headers
        self.host, self.port, self.device, self.credential = host, port, device, credential
        self.version, self.ws_path = version, ws_path   # ws_path="/watch": same protocol over WebSocket
        self.ssl_context = ssl_context
        self._reader = self._writer = None
        self._buffer = b""
        self.notices = []  # (severity, text) that arrived while we waited for something else

    async def connect(self):
        if self.ws_path:
            from watchgw import websocket
            self._reader, self._writer = await websocket.client_connect(
                self.host, self.port, self.ws_path, self.ssl_context, headers=self.ws_headers)
        else:
            self._reader, self._writer = await asyncio.open_connection(
                self.host, self.port, ssl=self.ssl_context,
                server_hostname=self.host if self.ssl_context else None)
        await self._send(hello(self.device, self.credential, self.version))

    async def close(self):
        self._writer.close()

    async def _send(self, frame):
        self._writer.write(encode(frame))
        await self._writer.drain()

    async def _next(self, timeout=60):
        while True:
            frame, self._buffer = decode(self._buffer)
            if frame:
                return frame
            data = await asyncio.wait_for(self._reader.read(65536), timeout)
            if not data:
                raise ConnectionResetError("server closed the connection")
            self._buffer += data

    async def ask(self, pcm, timeout=60):
        """Send one utterance and collect TEXT + AUDIO_REPLY until DONE."""
        try:
            for i in range(0, len(pcm), CHUNK):
                await self._send(Frame(FrameType.AUDIO, pcm[i:i + CHUNK]))
            await self._send(Frame(FrameType.AUDIO_END))
        except ConnectionError:
            pass  # the server may have refused us mid-send: its ERROR frame explains why
        text, audio = "", bytearray()
        while True:
            frame = await self._next(timeout)
            if frame.type == FrameType.TEXT:
                text = frame.payload.decode()
            elif frame.type == FrameType.AUDIO_REPLY:
                audio += frame.payload
            elif frame.type == FrameType.DONE:
                return Answer(text, bytes(audio), frame.payload.decode())
            elif frame.type == FrameType.NOTICE:
                self.notices.append(parse_notice(frame))
            elif frame.type == FrameType.ERROR:
                message = frame.payload.decode()
                raise AccessDenied(message) if "denied" in message else RuntimeError(message)

    async def ping(self, timeout=10):
        """What the firmware does when idle. Returns once the gateway echoes it."""
        await self._send(Frame(FrameType.PING))
        while (await self._next(timeout)).type != FrameType.PING:
            pass

    async def thumbs(self, positive, run_id):
        await self._send(feedback(positive, run_id))

    async def next_notice(self, timeout=10):
        """Wait for the next unprompted notice (returns (severity, text))."""
        if self.notices:
            return self.notices.pop(0)
        while True:
            frame = await self._next(timeout)
            if frame.type == FrameType.NOTICE:
                return parse_notice(frame)

    async def next_offer(self, timeout=10):
        """Wait for an UPDATE_OFFER. Returns (version, size, sha256_hex, notes)."""
        while True:
            frame = await self._next(timeout)
            if frame.type == FrameType.UPDATE_OFFER:
                return parse_update_offer(frame)

    async def install_update(self, version, timeout=30):
        """The person tapped 'install': accept, then collect the image. Returns (image, signature)."""
        await self._send(Frame(FrameType.UPDATE_ACCEPT, version.encode()))
        image = bytearray()
        while True:
            frame = await self._next(timeout)
            if frame.type == FrameType.UPDATE_CHUNK:
                image += frame.payload
            elif frame.type == FrameType.UPDATE_END:
                return bytes(image), frame.payload
            elif frame.type == FrameType.ERROR:
                raise RuntimeError(frame.payload.decode())

    async def report_update(self, ok, text):
        await self._send(update_result(ok, text))
