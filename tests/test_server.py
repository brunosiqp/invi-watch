import asyncio
import importlib.util
import shutil
import ssl
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

from watchgw.auth import TokenAuth, hash_token
from watchgw.client import AccessDenied, SimulatedWatch
from watchgw.gateway import BrainReply, Gateway
from watchgw.notices import CRITICAL, Notifier, WARNING
from watchgw.review import JsonlReviewQueue
from watchgw.server import WatchServer
from watchgw.trace import JsonlTracer
from watchgw.voice import TextSTT, TextTTS, pcm_to_wav, resample, wav_to_pcm


class ServerTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.auth = TokenAuth(path=self.folder / "tokens.json")
        self.token = self.auth.add("person-1")
        self.queue = JsonlReviewQueue(self.folder)
        self.gateway = Gateway(TextSTT(), TextTTS(),
                               lambda q: BrainReply(f"echo: {q}", ["doc"]),
                               self.auth, JsonlTracer(self.folder), self.queue)

    async def serve(self, ssl_server=None, **kw):
        server = WatchServer(self.gateway, self.auth, **kw)
        port = await server.start(ssl_context=ssl_server)
        self.addAsyncCleanup(server.close)
        return port

    async def test_full_exchange_and_thumbs(self):
        port = await self.serve()
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token)
        await watch.connect()
        answer = await watch.ask(b"what time is it?" * 400)  # several 100 ms chunks
        self.assertTrue(answer.text.startswith("echo: what time"))
        self.assertTrue(answer.audio)
        await watch.thumbs(False, answer.run_id)
        second = await watch.ask(b"another one")  # same connection, second utterance
        self.assertEqual(second.text, "echo: another one")
        await watch.close()
        self.assertEqual([i["kind"] for i in self.queue.pending()], ["thumbs_down"])

    async def test_notice_reaches_connected_watch_and_backlog_reaches_late_one(self):
        notifier = Notifier()
        notifier.publish("person-1", "queued while offline", WARNING)
        port = await self.serve(notifier=notifier)
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token)
        await watch.connect()
        self.assertEqual(await watch.next_notice(), (WARNING, "queued while offline"))
        notifier.publish("person-1", "disk full", CRITICAL)  # from another thread in real use
        self.assertEqual(await watch.next_notice(), (CRITICAL, "disk full"))
        notifier.publish("someone-else", "not for you")
        answer = await watch.ask(b"hello")  # conversation still works, notices never break it
        self.assertEqual(answer.text, "echo: hello")
        self.assertEqual(watch.notices, [])
        await watch.close()

    async def test_notice_during_a_reply_never_interleaves(self):
        notifier = Notifier()
        port = await self.serve(notifier=notifier)
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token)
        await watch.connect()
        for i in range(5):
            notifier.publish("person-1", f"n{i}")
        answer = await watch.ask(b"hello")
        self.assertEqual(answer.text, "echo: hello")
        got = [t for _, t in watch.notices]
        while len(got) < 5:
            got.append((await watch.next_notice())[1])
        self.assertEqual(got, [f"n{i}" for i in range(5)])
        await watch.close()

    async def test_bad_token_is_denied_before_any_audio(self):
        port = await self.serve()
        watch = SimulatedWatch("127.0.0.1", port, "w1", "wrong")
        await watch.connect()
        with self.assertRaises(AccessDenied):
            await watch.ask(b"hi")

    async def test_too_long_utterance_is_refused(self):
        port = await self.serve(max_utterance=1000)
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token)
        await watch.connect()
        with self.assertRaises(RuntimeError):
            await watch.ask(b"x" * 5000)

    @unittest.skipUnless(shutil.which("openssl") or importlib.util.find_spec("cryptography"), "openssl not available")
    async def test_tls_with_pinned_certificate(self):
        from make_dev_cert import make_cert
        cert, key = make_cert(self.folder / "certs")
        server_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        server_ctx.load_cert_chain(cert, key)
        port = await self.serve(ssl_server=server_ctx)
        client_ctx = ssl.create_default_context(cafile=str(cert))
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token, client_ctx)
        await watch.connect()
        self.assertEqual((await watch.ask(b"secure")).text, "echo: secure")
        await watch.close()
        # A client that does not trust the pinned certificate must fail.
        stranger = SimulatedWatch("127.0.0.1", port, "w1", self.token,
                                  ssl.create_default_context())
        with self.assertRaises(ssl.SSLError):
            await stranger.connect()

    async def test_ping_is_echoed_and_keeps_an_idle_watch_connected(self):
        port = await self.serve(idle_timeout=0.6)
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token)
        await watch.connect()
        for _ in range(4):                       # 1.2 s idle in total, twice the limit
            await asyncio.sleep(0.3)
            await watch.ping(timeout=2)
        self.assertEqual((await watch.ask(b"still here")).text, "echo: still here")
        await asyncio.sleep(1.0)                 # silent: dropped
        with self.assertRaises((ConnectionError, asyncio.IncompleteReadError)):
            await watch.ping(timeout=2)


class TokenFileTest(unittest.TestCase):
    def test_a_running_gateway_follows_the_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "tokens.json"
            running = TokenAuth(path=path)                    # started before anybody had a token
            token = TokenAuth(path=path).add("person-1")      # another program adds one
            self.assertEqual(running(token), "person-1")
            path.write_text("{half", encoding="utf-8")
            self.assertEqual(running(token), "person-1")      # unreadable: keeps the last good state
            path.write_text("{}", encoding="utf-8")
            self.assertIsNone(running(token))                 # revoked by hand
            again = TokenAuth(path=path).add("person-1")
            self.assertEqual(running(again), "person-1")
            path.unlink()
            self.assertIsNone(running(again))


class ReviewTest(unittest.TestCase):
    def test_decisions_are_append_only_and_drive_pending_and_approved(self):
        from watchgw import review
        with tempfile.TemporaryDirectory() as tmp:
            q = review.JsonlReviewQueue(tmp)
            a = q.add("teaching", "p1", "r1", "o prazo e 24h")
            b = q.add("teaching", "p1", "r2", "texto ruim")
            q.add("thumbs_up", "p1", "r3")
            self.assertEqual(len(q.pending()), 3)
            q.decide(a["id"], "approved", "rev1", edited_text="O prazo e de 24 horas.")
            q.decide(b["id"], "rejected", "rev1", note="impreciso")
            self.assertEqual([i["kind"] for i in q.pending()], ["thumbs_up"])
            (ok,) = q.approved()
            self.assertEqual((ok["text"], ok["reviewer"]), ("O prazo e de 24 horas.", "rev1"))
            self.assertIn("o prazo e 24h", (Path(tmp) / "review_queue.jsonl").read_text())  # untouched
            with self.assertRaises(ValueError):
                q.decide(a["id"], "rejected", "rev2")  # no second decision
            with self.assertRaises(KeyError):
                q.decide("nope", "approved", "rev1")

    def test_cli(self):
        from watchgw import review
        with tempfile.TemporaryDirectory() as tmp:
            item = review.JsonlReviewQueue(tmp).add("teaching", "p1", "r1", "x")
            self.assertEqual(review.main([tmp, "approve", item["id"], "--reviewer", "bruno"]), 0)
            self.assertEqual(review.main([tmp, "approve", item["id"], "--reviewer", "bruno"]), 1)
            self.assertEqual(len(review.JsonlReviewQueue(tmp).approved()), 1)


class AuthAndAudioTest(unittest.TestCase):
    def test_tokens_are_stored_hashed_and_revocable(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "t.json"
            auth = TokenAuth(path=path)
            token = auth.add("p1")
            self.assertNotIn(token, path.read_text())
            self.assertIn(hash_token(token), path.read_text())
            self.assertEqual(TokenAuth(path=path)(token), "p1")
            self.assertIsNone(auth("other"))
            auth.revoke("p1")
            self.assertIsNone(TokenAuth(path=path)(token))

    def test_wav_pcm_roundtrip_and_resample(self):
        pcm = b"\x01\x00" * 2205  # 2205 samples = 0.1 s at 22.05 kHz
        out, rate = wav_to_pcm(pcm_to_wav(pcm, 22050))
        self.assertEqual((out, rate), (pcm, 22050))
        try:
            import numpy  # noqa: F401
        except ImportError:
            self.skipTest("numpy not installed")
        self.assertAlmostEqual(len(resample(pcm, 22050)) / 2, 1600, delta=2)


if __name__ == "__main__":
    unittest.main()
