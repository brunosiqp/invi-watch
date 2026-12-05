import tempfile
import unittest
from pathlib import Path

from watchgw.auth import TokenAuth
from watchgw.client import AccessDenied, SimulatedWatch
from watchgw.gateway import BrainReply, Gateway
from watchgw.review import JsonlReviewQueue
from watchgw.server import WatchServer
from watchgw.throttle import FailureThrottle
from watchgw.trace import JsonlTracer
from watchgw.voice import TextSTT, TextTTS


class ThrottleTest(unittest.TestCase):
    def setUp(self):
        self.now = 0.0
        self.t = FailureThrottle(max_failures=3, window=60, lockout=300, clock=lambda: self.now)

    def test_locks_after_the_limit_and_unlocks_after_the_lockout(self):
        self.assertFalse(self.t.failed("a"))
        self.assertFalse(self.t.failed("a"))
        self.assertTrue(self.t.failed("a"))
        self.assertTrue(self.t.blocked("a"))
        self.assertFalse(self.t.blocked("b"))            # others are unaffected
        self.now = 299
        self.assertTrue(self.t.blocked("a"))
        self.now = 301
        self.assertFalse(self.t.blocked("a"))

    def test_old_failures_expire_and_success_clears(self):
        self.t.failed("a"); self.t.failed("a")
        self.now = 61                                      # outside the window: starts over
        self.assertFalse(self.t.failed("a"))
        self.t.ok("a")
        self.assertFalse(self.t.failed("a")); self.assertFalse(self.t.failed("a"))
        self.assertFalse(self.t.blocked("a"))

    def test_memory_stays_bounded(self):
        t = FailureThrottle(max_sources=50, clock=lambda: self.now)
        for i in range(500):
            t.failed(f"ip{i}")
        self.assertLessEqual(len(t._failures), 51)


class LockoutTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        folder = Path(tmp.name)
        self.auth = TokenAuth(path=folder / "tokens.json")
        self.token = self.auth.add("person-1")
        gateway = Gateway(TextSTT(), TextTTS(), lambda q: BrainReply("ok", ["d"]), self.auth,
                          JsonlTracer(folder), JsonlReviewQueue(folder))
        self.server = WatchServer(gateway, self.auth, throttle=FailureThrottle(max_failures=3))
        self.addAsyncCleanup(self.server.close)

    async def fail_once(self, port, **kw):
        watch = SimulatedWatch("127.0.0.1", port, "w1", "wrong", **kw)
        await watch.connect()
        with self.assertRaises(AccessDenied):
            await watch.ask(b"hi")

    async def test_tcp_source_is_locked_out_even_with_the_right_token(self):
        port = await self.server.start()
        for _ in range(3):
            await self.fail_once(port)
        good = SimulatedWatch("127.0.0.1", port, "w1", self.token)
        await good.connect()
        with self.assertRaises(RuntimeError) as ctx:      # refused before the token is even looked at
            await good.ask(b"hi")
        self.assertIn("too many attempts", str(ctx.exception))

    async def test_behind_cloudflare_each_real_address_is_tracked_separately(self):
        port = await self.server.start_ws()
        for _ in range(3):
            await self.fail_once(port, ws_path="/watch", ws_headers={"CF-Connecting-IP": "203.0.113.9"})
        other = SimulatedWatch("127.0.0.1", port, "w1", self.token, ws_path="/watch",
                               ws_headers={"CF-Connecting-IP": "198.51.100.7"})
        await other.connect()
        self.assertEqual((await other.ask(b"hello")).text, "ok")      # a different person is fine
        locked = SimulatedWatch("127.0.0.1", port, "w1", self.token, ws_path="/watch",
                                ws_headers={"CF-Connecting-IP": "203.0.113.9"})
        await locked.connect()
        with self.assertRaises(RuntimeError):
            await locked.ask(b"hello")

    async def test_a_good_sign_in_resets_the_count(self):
        port = await self.server.start()
        for _ in range(2):
            await self.fail_once(port)
        good = SimulatedWatch("127.0.0.1", port, "w1", self.token)
        await good.connect()
        await good.ask(b"hello")
        await good.close()
        for _ in range(2):                                 # two more failures are still under the limit
            await self.fail_once(port)


if __name__ == "__main__":
    unittest.main()
