"""Asyncio server speaking the watch protocol (docs/PROTOCOL.md), with optional TLS.

One connection = one watch. Per connection: HELLO (authenticated), then any number of
utterances (AUDIO* + AUDIO_END) and FEEDBACK frames. Engines are CPU bound, so utterances are
served one at a time across all connections.
"""

import asyncio
import logging

from watchgw import websocket
from watchgw.throttle import FailureThrottle
from watchgw.protocol import (Frame, FrameType, ProtocolError, decode, encode, notice,
                              parse_feedback, parse_hello_full, parse_update_result, update_offer)

log = logging.getLogger("watchgw")
HELLO_TIMEOUT = 5.0
IDLE_TIMEOUT = 120.0
MAX_UTTERANCE = 30 * 16000 * 2  # 30 s of PCM
REPLY_CHUNK = 8192              # bytes of PCM per AUDIO_REPLY frame (256 ms)


class WatchServer:
    def __init__(self, gateway, authenticate, hello_timeout=HELLO_TIMEOUT,
                 idle_timeout=IDLE_TIMEOUT, max_utterance=MAX_UTTERANCE, notifier=None,
                 updates=None, on_update=None, throttle=None):
        self.notifier, self.updates, self.on_update = notifier, updates, on_update
        self.throttle = throttle if throttle is not None else FailureThrottle()
        self.gateway, self.authenticate = gateway, authenticate
        self.hello_timeout, self.idle_timeout = hello_timeout, idle_timeout
        self.max_utterance = max_utterance
        self._engine_lock = asyncio.Lock()
        self._servers = []

    async def start(self, host="127.0.0.1", port=0, ssl_context=None):
        server = await asyncio.start_server(self._connection, host, port, ssl=ssl_context)
        self._servers.append(server)
        return server.sockets[0].getsockname()[1]

    async def start_ws(self, host="127.0.0.1", port=0, path=websocket.PATH):
        """The same protocol over WebSocket (docs/CLOUDFLARE.md). Plain ws://: TLS is the proxy's job,
        so keep it on loopback and let cloudflared (or another proxy) publish it as wss://."""
        async def on_connect(reader, writer):
            headers = await websocket.handshake(reader, writer, path)
            if headers is None:
                writer.close()
                return
            address = websocket.client_address(headers, writer)
            await self._connection(websocket.WsReader(reader, writer),
                                   websocket.WsWriter(writer, address=address))
        server = await asyncio.start_server(on_connect, host, port)
        self._servers.append(server)
        return server.sockets[0].getsockname()[1]

    async def close(self):
        for server in self._servers:
            server.close()
        for server in self._servers:
            await server.wait_closed()

    async def _read_frame(self, reader, buffer, timeout):
        while True:
            frame, buffer = decode(buffer)
            if frame:
                return frame, buffer
            data = await asyncio.wait_for(reader.read(65536), timeout)
            if not data:
                raise ConnectionResetError
            buffer += data

    @staticmethod
    async def _send(writer, frame):
        writer.write(encode(frame))
        await writer.drain()

    async def _push_notices(self, person, writer, wlock, wake):
        """Deliver notices as they arrive, between (never inside) the frames of a reply."""
        while True:
            await wake.wait()
            wake.clear()
            while (item := self.notifier.take(person)) is not None:
                try:
                    async with wlock:
                        await self._send(writer, notice(item[0], item[1]))
                except ConnectionError:
                    self.notifier.put_back(person, item)
                    return

    async def _connection(self, reader, writer):
        buffer, credential, device, audio = b"", None, "watch", bytearray()
        pump = wake = person = None
        wlock = asyncio.Lock()
        source = (writer.get_extra_info("peername") or ("?",))[0]
        signed_in = False
        try:
            if self.throttle.blocked(source):
                log.warning("refused %s: locked out after repeated failures", source)
                await self._reject(reader, writer, b"too many attempts, try again later")
                return
            frame, buffer = await self._read_frame(reader, buffer, self.hello_timeout)
            if frame.type != FrameType.HELLO:
                raise ProtocolError("HELLO expected first")
            device, credential, version = parse_hello_full(frame)
            person = self.authenticate(credential)
            if not person:
                if self.throttle.failed(source):
                    log.warning("locking out %s after repeated sign-in failures", source)
                await self._reject(reader, writer, b"access denied")
                return
            signed_in = True
            self.throttle.ok(source)
            if self.notifier:
                loop, wake = asyncio.get_running_loop(), asyncio.Event()
                waker = lambda: loop.call_soon_threadsafe(wake.set)  # noqa: E731
                self.notifier.subscribe(person, waker)
                pump = asyncio.create_task(self._push_notices(person, writer, wlock, wake))
                wake.set()  # backlog from while the watch was offline
            offer = self.updates.offer_for(version) if self.updates and version else None
            if offer:
                async with wlock:
                    await self._send(writer, update_offer(offer.version, offer.size, offer.sha256, offer.notes))
            while True:
                frame, buffer = await self._read_frame(reader, buffer, self.idle_timeout)
                if frame.type == FrameType.AUDIO:
                    audio += frame.payload
                    if len(audio) > self.max_utterance:
                        raise ProtocolError("utterance too long")
                elif frame.type == FrameType.AUDIO_END:
                    pcm, audio = bytes(audio), bytearray()
                    await self._answer(writer, credential, pcm, device, wlock)
                elif frame.type == FrameType.UPDATE_ACCEPT:
                    await self._send_update(writer, wlock, frame.payload.decode(errors="replace"), person)
                elif frame.type == FrameType.UPDATE_RESULT:
                    ok, text = parse_update_result(frame)
                    log.info("update result from %s: %s %s", person, "ok" if ok else "failed", text)
                    if self.on_update:
                        self.on_update(person, text, ok)
                elif frame.type == FrameType.PING:   # idle watch: stay connected, and tell it we are here
                    async with wlock:
                        await self._send(writer, Frame(FrameType.PING))
                elif frame.type == FrameType.FEEDBACK:
                    positive, run_id = parse_feedback(frame)
                    self.gateway.thumbs(credential, run_id, positive)
                else:
                    raise ProtocolError(f"unexpected frame {frame.type.name}")
        except (ConnectionResetError, asyncio.IncompleteReadError, asyncio.TimeoutError):
            if not signed_in:   # connected and never signed in: counts like a failed attempt
                self.throttle.failed(source)
        except ProtocolError as exc:
            if not signed_in:
                self.throttle.failed(source)
            log.warning("protocol error from %s: %s", device, exc)
            try:
                await self._reject(reader, writer, str(exc).encode())
            except ConnectionError:
                pass
        finally:
            if pump:
                pump.cancel()
                self.notifier.unsubscribe(person, waker)
            writer.close()

    async def _send_update(self, writer, wlock, version, person):
        release = self.updates.latest() if self.updates else None
        if not release or release.version != version:
            async with wlock:
                await self._send(writer, Frame(FrameType.ERROR, b"no such update"))
            return
        log.info("sending update %s to %s", version, person)
        async with wlock:
            for block in self.updates.chunks(release, REPLY_CHUNK):
                await self._send(writer, Frame(FrameType.UPDATE_CHUNK, block))
            await self._send(writer, Frame(FrameType.UPDATE_END, release.signature))

    async def _reject(self, reader, writer, message):
        """Send ERROR, then let the peer finish what it is sending. Closing at once makes the OS
        reset the connection and the peer would never see the message."""
        await self._send(writer, Frame(FrameType.ERROR, message))
        try:
            await asyncio.wait_for(self._discard(reader), 1.0)
        except (asyncio.TimeoutError, ConnectionError):
            pass

    @staticmethod
    async def _discard(reader):
        while await reader.read(65536):
            pass

    async def _answer(self, writer, credential, pcm, device, wlock):
        loop = asyncio.get_running_loop()
        try:
            async with self._engine_lock:
                reply = await loop.run_in_executor(None, self.gateway.handle, credential, pcm, device)
        except Exception:
            log.exception("gateway failed on an utterance from %s", device)
            async with wlock:
                await self._send(writer, Frame(FrameType.ERROR, b"internal error"))
            return
        async with wlock:  # a notice never lands in the middle of a reply
            await self._send(writer, Frame(FrameType.TEXT, reply.text.encode()))
            for i in range(0, len(reply.audio), REPLY_CHUNK):
                await self._send(writer, Frame(FrameType.AUDIO_REPLY, reply.audio[i:i + REPLY_CHUNK]))
            await self._send(writer, Frame(FrameType.DONE, (reply.run_id or "").encode()))
