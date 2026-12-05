import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import make_watch_config as m  # noqa: E402


class ConfigTest(unittest.TestCase):
    def test_escapes_and_reads_secrets_from_env(self):
        with tempfile.TemporaryDirectory() as tmp:
            cert = Path(tmp) / "g.pem"
            cert.write_text("-----BEGIN CERTIFICATE-----\nAAA\n-----END CERTIFICATE-----\n", encoding="ascii")
            os.environ["WATCH_TOKEN"], os.environ["WIFI_PASS"] = "tok", 'p"a\\ss'
            out = Path(tmp) / "inc" / "config.h"
            m.main(["--host", "10.0.0.5", "--cert", str(cert), "--wifi-ssid", "Rede", "--out", str(out)])
            text = out.read_text(encoding="utf-8")
        self.assertIn('#define WIFI_PASS "p\\"a\\\\ss"', text)
        self.assertIn('#define WATCH_TOKEN "tok"', text)
        self.assertIn("BEGIN CERTIFICATE-----\\nAAA\\n", text)
        self.assertIn("#define GATEWAY_PORT 8443", text)

    def test_refuses_without_secrets(self):
        os.environ.pop("WATCH_TOKEN", None)
        with self.assertRaises(SystemExit):
            m.main(["--host", "h", "--cert", "x", "--wifi-ssid", "s"])


if __name__ == "__main__":
    unittest.main()
