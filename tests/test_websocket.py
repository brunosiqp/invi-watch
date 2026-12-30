import asyncio
import hashlib
import json
import struct
import tempfile
import unittest
from pathlib import Path

from watchgw import websocket as ws
from watchgw.auth import TokenAuth
from watchgw.client import AccessDenied, SimulatedWatch
from watchgw.gateway import BrainReply, Gateway
from watchgw.notices import INFO, Notifier
from watchgw.review import JsonlReviewQueue
from watchgw.server import WatchServer
from watchgw.trace import JsonlTracer
from watchgw.updates import UpdateStore
from watchgw.voice import TextSTT, TextTTS

MASK = b"\x01\x02\x03\x04"


class FrameTest(unittest.TestCase):
    def test_accept_key_matches_the_rfc_example(self):
        self.assertEqual(ws.accept_key("dGhlIHNhbXBsZSBub25jZQ=="), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=")

    def test_frame_lengths(self):
        for n, head in ((5, 2), (200, 4), (70000, 10)):
            self.assertEqual(len(ws.build_frame(ws.BINARY, b"x" * n)), head + n)
        self.assertEqual(len(ws.build_frame(ws.BINARY, b"abc", MASK)), 2 + 4 + 3)


class WsServerTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.auth = TokenAuth(path=self.folder / "tokens.json")
        self.token = self.auth.add("person-1")
        self.gateway = Gateway(TextSTT(), TextTTS(), lambda q: BrainReply("ok " + q, ["d"]), self.auth,
                               JsonlTracer(self.folder), JsonlReviewQueue(self.folder))
        self.notifier = Notifier()
        (self.folder / "updates").mkdir()
        self.server = WatchServer(self.gateway, self.auth, notifier=self.notifier,
                                  updates=UpdateStore(self.folder / "updates"))
        self.port = await self.server.start_ws()
        self.addAsyncCleanup(self.server.close)

    def watch(self, **kw):
        return SimulatedWatch("127.0.0.1", self.port, "w1", self.token, ws_path="/watch", **kw)

    async def raw(self, request):
        r, w = await asyncio.open_connection("127.0.0.1", self.port)
        w.write(request)
        await w.drain()
        data = await asyncio.wait_for(r.read(4096), 2)
        w.close()
        return data

    async def test_question_and_answer_over_websocket(self):
        watch = self.watch()
        await watch.connect()
        answer = await watch.ask(b"hello there")
        self.assertEqual(answer.text, "ok hello there")
        self.assertTrue(answer.audio)
        await watch.close()

    async def test_ping_over_websocket(self):
        watch = self.watch()
        await watch.connect()
        await watch.ping(timeout=3)
        self.assertEqual((await watch.ask(b"x")).text, "ok x")
        await watch.close()

    async def test_wrong_token_is_denied_like_on_tcp(self):
        watch = SimulatedWatch("127.0.0.1", self.port, "w1", "nope", ws_path="/watch")
        await watch.connect()
        with self.assertRaises(AccessDenied):
            await watch.ask(b"hello")

    async def test_notice_is_pushed(self):
        watch = self.watch()
        await watch.connect()
        await asyncio.sleep(.1)
        self.notifier.publish("person-1", "Disco cheio", INFO)
        self.assertEqual(await watch.next_notice(timeout=3), (INFO, "Disco cheio"))
        await watch.close()

    async def test_update_download_over_websocket(self):
        image = bytes(range(256)) * 100
        (self.folder / "updates" / "fw.bin").write_bytes(image)
        (self.folder / "updates" / "manifest.json").write_text(json.dumps({
            "version": "1.2.0", "size": len(image), "sha256": hashlib.sha256(image).hexdigest(),
            "signature": "aa", "file": "fw.bin", "notes": ""}), encoding="utf-8")
        watch = self.watch(version="1.0.0")
        await watch.connect()
        version, _, _, _ = await watch.next_offer()
        got, sig = await watch.install_update(version)
        self.assertEqual(got, image)
        await watch.close()

    async def test_health_and_wrong_path_and_plain_http(self):
        self.assertIn(b"200 OK", await self.raw(b"GET /health HTTP/1.1\r\nHost: x\r\n\r\n"))
        self.assertIn(b"404", await self.raw(b"GET /other HTTP/1.1\r\nHost: x\r\n\r\n"))
        self.assertIn(b"426", await self.raw(b"GET /watch HTTP/1.1\r\nHost: x\r\n\r\n"))

    async def test_unmasked_text_and_oversized_frames_are_refused(self):
        for frame in (b"\x82\x01x",                                   # binary, not masked
                      b"\x81\x81" + MASK + b"x",                       # text message
                      b"\x82\xff" + struct.pack(">Q", 1 << 40) + MASK):  # absurd length
            r, w = await asyncio.open_connection("127.0.0.1", self.port)
            w.write(b"GET /watch HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                    b"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n")
            await r.readuntil(b"\r\n\r\n")
            w.write(frame)
            data = await asyncio.wait_for(r.read(4096), 3)
            self.assertEqual(data[0] & 0x0F, ws.CLOSE)                # the server closes with a reason
            w.close()

    async def test_fragmented_message_and_ping_are_handled(self):
        r, w = await asyncio.open_connection("127.0.0.1", self.port)
        w.write(b"GET /watch HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                b"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n")
        await r.readuntil(b"\r\n\r\n")
        from watchgw.protocol import Frame, FrameType, decode, encode, hello
        data = encode(hello("w1", self.token)) + encode(Frame(FrameType.AUDIO_END))
        half = len(data) // 2
        w.write(bytes([0x02, 0x80 | half]) + MASK + bytes(b ^ MASK[i % 4] for i, b in enumerate(data[:half])))  # BINARY, fin=0
        w.write(ws.build_frame(ws.PING, b"hi", MASK))                                                    # ping between fragments
        rest = data[half:]
        w.write(bytes([0x80, 0x80 | len(rest)]) + MASK + bytes(b ^ MASK[i % 4] for i, b in enumerate(rest)))  # CONTINUATION, fin
        buf = b""
        while True:                                              # expect the pong, then a reply to the utterance
            buf += await asyncio.wait_for(r.read(65536), 5)
            if b"\x8a\x02hi" in buf and buf.count(b"\x82") >= 1:
                break
        w.close()


if __name__ == "__main__":
    unittest.main()
