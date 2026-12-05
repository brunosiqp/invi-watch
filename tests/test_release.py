import json
import tempfile
import unittest
from pathlib import Path

from tools import fetch_release, release
from watchgw.updates import UpdateStore

try:
    import cryptography  # noqa: F401
    HAVE_CRYPTO = True
except ImportError:
    HAVE_CRYPTO = False

IMAGE = bytes(range(256)) * 20


class FetchTest(unittest.TestCase):
    def manifest(self, image=IMAGE, version="1.2.0"):
        import hashlib
        return json.dumps({"version": version, "size": len(image), "sha256": hashlib.sha256(image).hexdigest(),
                           "signature": "aa", "file": "fw.bin", "notes": ""}).encode()

    def test_installs_then_is_idempotent_and_the_gateway_accepts_it(self):
        with tempfile.TemporaryDirectory() as tmp:
            m = self.manifest()
            self.assertEqual(fetch_release.install(m, lambda name: IMAGE, tmp), "1.2.0")
            self.assertIsNone(fetch_release.install(m, lambda name: IMAGE, tmp))
            self.assertEqual(UpdateStore(tmp).offer_for("1.0.0").version, "1.2.0")

    def test_corrupt_download_is_refused_and_nothing_is_written(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(ValueError):
                fetch_release.install(self.manifest(), lambda name: IMAGE + b"x", tmp)
            self.assertEqual(list(Path(tmp).iterdir()), [])


@unittest.skipUnless(HAVE_CRYPTO, "needs the cryptography package")
class ReleaseTest(unittest.TestCase):
    def test_pack_signs_and_the_watch_side_check_passes_only_for_untouched_data(self):
        from cryptography.exceptions import InvalidSignature
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            pem, c_array = release.generate_key(tmp / "keys")
            self.assertIn("RELEASE_PUBLIC_KEY[65]", c_array)
            self.assertIn("0x04", c_array)                       # uncompressed point
            (tmp / "fw.bin").write_bytes(IMAGE)
            key = release.load_key(pem)
            manifest = release.pack(tmp / "fw.bin", "v1.2.0", key, tmp / "dist", "Novo visual")
            self.assertEqual(manifest["version"], "1.2.0")
            sig = bytes.fromhex(manifest["signature"])
            release.verify(key.public_key(), "1.2.0", manifest["size"], manifest["sha256"], sig)
            with self.assertRaises(InvalidSignature):            # different version: signature must not carry over
                release.verify(key.public_key(), "9.9.9", manifest["size"], manifest["sha256"], sig)
            self.assertIsNotNone(UpdateStore(tmp / "dist").offer_for("1.0.0"))


if __name__ == "__main__":
    unittest.main()
