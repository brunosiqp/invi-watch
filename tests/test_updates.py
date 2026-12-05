import hashlib
import json
import tempfile
import unittest
from pathlib import Path

from watchgw.auth import TokenAuth
from watchgw.client import SimulatedWatch
from watchgw.gateway import BrainReply, Gateway
from watchgw.protocol import hello, parse_hello, parse_hello_full
from watchgw.review import JsonlReviewQueue
from watchgw.server import WatchServer
from watchgw.trace import JsonlTracer
from watchgw.updates import UpdateStore, parse_version, signed_message
from watchgw.voice import TextSTT, TextTTS

IMAGE = bytes(range(256)) * 100   # 25,600 bytes: several 8 KiB chunks
SIGNATURE = bytes.fromhex("3045022100aa")


def write_release(folder, version="1.2.0", image=IMAGE, tamper=False):
    folder = Path(folder)
    (folder / "fw.bin").write_bytes(image + (b"x" if tamper else b""))
    (folder / "manifest.json").write_text(json.dumps({
        "version": version, "size": len(image), "sha256": hashlib.sha256(image).hexdigest(),
        "signature": SIGNATURE.hex(), "file": "fw.bin", "notes": "Novo visual"}), encoding="utf-8")


class VersionTest(unittest.TestCase):
    def test_parse_and_compare(self):
        self.assertEqual(parse_version("v1.2.3"), (1, 2, 3))
        self.assertIsNone(parse_version("1.2"))
        self.assertGreater(parse_version("1.10.0"), parse_version("1.9.9"))

    def test_hello_carries_version_and_stays_compatible(self):
        self.assertEqual(parse_hello_full(hello("w1", "tok", "1.0.0")), ("w1", "tok", "1.0.0"))
        self.assertEqual(parse_hello(hello("w1", "tok")), ("w1", "tok"))

    def test_signed_message_is_stable(self):
        self.assertEqual(signed_message("1.2.0", 5, "ab"), b"invi-watch-fw\n1.2.0\n5\nab")


class StoreTest(unittest.TestCase):
    def test_offers_only_newer_valid_releases(self):
        with tempfile.TemporaryDirectory() as tmp:
            store = UpdateStore(tmp)
            self.assertIsNone(store.offer_for("1.0.0"))        # nothing published yet
            write_release(tmp)
            self.assertEqual(store.offer_for("1.1.9").version, "1.2.0")
            self.assertIsNone(store.offer_for("1.2.0"))        # already current
            self.assertIsNone(store.offer_for("garbage"))
            write_release(tmp, version="1.3.0", tamper=True)    # file does not match the manifest
            self.assertIsNone(store.offer_for("1.0.0"))


class UpdateFlowTest(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.auth = TokenAuth(path=self.folder / "tokens.json")
        self.token = self.auth.add("person-1")
        self.gateway = Gateway(TextSTT(), TextTTS(), lambda q: BrainReply("ok", ["d"]), self.auth,
                               JsonlTracer(self.folder), JsonlReviewQueue(self.folder))
        (self.folder / "updates").mkdir()
        self.results = []

    async def serve(self):
        server = WatchServer(self.gateway, self.auth, updates=UpdateStore(self.folder / "updates"),
                             on_update=lambda *a: self.results.append(a))
        port = await server.start()
        self.addAsyncCleanup(server.close)
        return port

    async def test_offer_tap_download_verify_and_report(self):
        write_release(self.folder / "updates")
        port = await self.serve()
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token, version="1.0.0")
        await watch.connect()
        version, size, sha, notes = await watch.next_offer()
        self.assertEqual((version, size, notes), ("1.2.0", len(IMAGE), "Novo visual"))
        image, signature = await watch.install_update(version)
        self.assertEqual(hashlib.sha256(image).hexdigest(), sha)
        self.assertEqual(signature, SIGNATURE)
        await watch.report_update(True, version)
        await watch.close()
        import asyncio
        await asyncio.sleep(.2)
        self.assertEqual(self.results, [("person-1", "1.2.0", True)])

    async def test_up_to_date_watch_gets_no_offer_and_cannot_pull_one(self):
        write_release(self.folder / "updates")
        port = await self.serve()
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token, version="1.2.0")
        await watch.connect()
        with self.assertRaises(Exception):
            await watch.next_offer(timeout=.5)
        with self.assertRaises(RuntimeError):               # asking for a version that is not published
            await watch.install_update("9.9.9")

    async def test_old_watch_without_version_still_works(self):
        write_release(self.folder / "updates")
        port = await self.serve()
        watch = SimulatedWatch("127.0.0.1", port, "w1", self.token)
        await watch.connect()
        self.assertEqual((await watch.ask(b"hello")).text, "ok")


if __name__ == "__main__":
    unittest.main()
