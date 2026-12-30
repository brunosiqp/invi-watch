import argparse
import base64
import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import setup_watch as sw  # noqa: E402

from watchgw.auth import TokenAuth  # noqa: E402


class FakeWatch:
    """Answers like firmware/src/settings.cpp."""

    def __init__(self, networks=(), pcm=b""):
        self.stored, self.networks, self.pcm, self.out = {}, networks, pcm, []

    def write(self, data):
        cmd, _, rest = data.decode("ascii").strip().partition(" ")
        if cmd == "redes":
            self.out += [f"rede {power} {name.encode().hex()}" for name, power in self.networks]
        elif cmd == "gravar":
            key, _, value = rest.partition(" ")
            self.stored[key] = bytes.fromhex(value).decode()
        elif cmd == "microfone":
            self.out += ["pcm " + base64.b64encode(self.pcm[i:i + 48]).decode() for i in range(0, len(self.pcm), 48)]
            self.out.append(f"gravado {len(self.pcm)}")
        elif cmd == "info":
            self.out += ["versao=0.1.0", "wifi=sim 172.20.10.2 -50 dBm", "ruido"]
        elif cmd not in ("assinatura", "tom"):
            self.out.append("erro: comando ou valor invalido")
            return
        self.out.append("ok")

    def readline(self):
        return (self.out.pop(0) + "\r\n").encode() if self.out else b""


class SetupWatchTest(unittest.TestCase):
    def setUp(self):
        self.printed = io.StringIO()
        redirect = contextlib.redirect_stdout(self.printed)
        redirect.__enter__()
        self.addCleanup(redirect.__exit__, None, None, None)

    def test_iphone_name_with_curly_apostrophe_survives(self):
        name = "iPhone de D’Ávila"
        watch = FakeWatch([("Vizinho", -80), (name, -70), (name, -40)])
        answers = iter(["9", "1", ""])                      # 9 does not exist: asked again
        self.assertTrue(sw.setup_wifi(sw.Console(watch), lambda _: next(answers), lambda _: "sen ha'\"ç"))
        self.assertEqual(watch.stored["ssid1"], name)       # strongest first, repeated names merged
        self.assertEqual(watch.stored["pass1"], "sen ha'\"ç")
        self.assertEqual([watch.stored[k] for k in ("ssid2", "pass2", "ssid3", "pass3")], [""] * 4)
        self.assertNotIn("sen ha", self.printed.getvalue())

    def test_no_choice_changes_nothing(self):
        watch = FakeWatch([("Rede", -50)])
        self.assertFalse(sw.setup_wifi(sw.Console(watch), lambda _: "", lambda _: "x"))
        self.assertEqual(watch.stored, {})

    def test_token_goes_only_to_the_watch(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "tokens.json"
            old = TokenAuth(path=path).add("bruno")
            watch = FakeWatch()
            args = argparse.Namespace(url="wss://relogio.example.com/watch", cert=None, tokens=str(path),
                                      person="bruno", device="pulso-01")
            sw.setup_gateway(sw.Console(watch), args)
            token, auth = watch.stored["token"], TokenAuth(path=path)
            self.assertEqual(auth(token), "bruno")
            self.assertIsNone(auth(old))
            self.assertNotIn(token, path.read_text() + self.printed.getvalue())
        self.assertEqual((watch.stored["host"], watch.stored["port"], watch.stored["path"]),
                         ("relogio.example.com", "443", "/watch"))

    def test_local_network_needs_the_certificate_and_refuses_the_key(self):
        args = argparse.Namespace(url="tls://192.168.0.10:8443", cert=None, tokens=None, person=None, device="d")
        with self.assertRaises(sw.WatchError):
            sw.setup_gateway(sw.Console(FakeWatch()), args)
        with tempfile.TemporaryDirectory() as tmp:
            args.cert = str(Path(tmp) / "k")
            Path(args.cert).write_text("-----BEGIN PRIVATE KEY-----")
            with self.assertRaises(sw.WatchError):
                sw.setup_gateway(sw.Console(FakeWatch()), args)

    def test_urls(self):
        self.assertEqual(sw.parse_url("tls://10.0.0.5"), ("10.0.0.5", 8443, ""))
        self.assertEqual(sw.parse_url("wss://a.b"), ("a.b", 443, "/watch"))
        for bad in ("http://a", "a.b", "ws://a/watch"):     # never without TLS
            with self.assertRaises(sw.WatchError):
                sw.parse_url(bad)

    def test_bench_judges_the_microphone(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "m.wav"
            loud = (12000).to_bytes(2, "little", signed=True) * 1600
            self.assertTrue(sw.bench(sw.Console(FakeWatch(pcm=loud)), out, lambda _: "s"))
            self.assertEqual(out.stat().st_size, 44 + len(loud))
            self.assertFalse(sw.bench(sw.Console(FakeWatch(pcm=bytes(3200))), out, lambda _: "s"))
            self.assertFalse(sw.bench(sw.Console(FakeWatch(pcm=loud)), out, lambda _: "n"))

    def test_opening_the_port_does_not_restart_the_watch(self):
        from types import ModuleType
        from unittest import mock
        opened = []

        class Serial:
            def __init__(self, port, *_, **__):
                self.port, self.dtr, self.rts = port, True, True
                if port:
                    self.open()

            def open(self):
                opened.append((self.port, self.dtr, self.rts))

            def reset_input_buffer(self):
                pass
        serial, tools = ModuleType("serial"), ModuleType("serial.tools")
        serial.Serial, serial.tools, tools.list_ports = Serial, tools, None
        with mock.patch.dict(sys.modules, {"serial": serial, "serial.tools": tools}):
            sw.open_port("COM9")
        self.assertEqual(opened, [("COM9", False, False)])

    def test_reads_in_blocks_and_never_tears_a_line(self):
        class Port:
            blocks, sizes = [b"um\ndo", b"", b"is\ntr\xc3", b"\xaas\n"], []

            @property
            def in_waiting(self):
                return len(self.blocks[0]) if self.blocks else 0

            def read(self, size):
                self.sizes.append(size)
                return self.blocks.pop(0) if self.blocks else b""
        port = Port()
        lines = sw.LinePort(port)
        self.assertEqual([lines.readline() for _ in range(5)],
                         [b"um\n", b"", b"dois\n", "três\n".encode(), b""])   # b"" = the port timed out
        self.assertEqual(port.sizes[0], 5)                                    # the whole block, not a byte

    def test_a_recording_cut_on_the_way_is_not_blamed_on_the_microphone(self):
        with tempfile.TemporaryDirectory() as tmp:
            for damage in (lambda out: out.__setitem__(3, out[3][:40]), lambda out: out.pop(3),
                           lambda out: out.__setitem__(3, out[3][:9] + out[3][20:])):
                watch = FakeWatch(pcm=bytes(4800))
                write = watch.write
                watch.write = lambda data: (write(data), damage(watch.out))
                with self.assertRaisesRegex(sw.WatchError, "incompleta"):
                    sw.record(sw.Console(watch), Path(tmp) / "m.wav")

    def test_info_and_refusal(self):
        console = sw.Console(FakeWatch())
        self.assertEqual(console.info()["versao"], "0.1.0")
        with self.assertRaises(sw.WatchError):
            console.command("inexistente")
        with self.assertRaises(sw.WatchError):
            sw.Console(argparse.Namespace(write=lambda d: None, readline=lambda: b"")).command("info", timeout=0.05)


class LateAnswerTest(unittest.TestCase):
    def test_an_old_answer_is_not_taken_for_the_next_one(self):
        class Serial:
            def __init__(self):
                self.data = b"hora=1\nok\nhora=2\nok\n"      # two questions we had given up on

            in_waiting = property(lambda self: len(self.data))

            def read(self, size):
                out, self.data = self.data[:size], self.data[size:]
                return out

            def write(self, data):
                self.data += b"tela=relogio\nok\n"

            def reset_input_buffer(self):
                self.data = b""
        port = sw.LinePort(Serial())
        port.readline()                                       # one of them is already half read
        self.assertEqual(sw.Console(port).command("tela"), ["tela=relogio"])


if __name__ == "__main__":
    unittest.main()
