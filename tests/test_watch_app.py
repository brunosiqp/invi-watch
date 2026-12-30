import hashlib
import json
import struct
import sys
import tempfile
import textwrap
import time
import unittest
import urllib.error
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import watch_flash as wf  # noqa: E402

try:
    from cryptography.hazmat.primitives.asymmetric import ec
except ImportError:
    ec = None

IMAGE = b"\xe9" + bytes(range(256)) * 40

# Stands in for esptool: keeps the "flash" in a file and prints progress the same way.
FAKE_ESPTOOL = textwrap.dedent("""
    import pathlib, sys
    flash = pathlib.Path(sys.argv[1]); args = sys.argv[2:]
    assert args[:3] == ["--chip", "esp32s3", "--port"], args
    cmd, rest = args[4], args[5:]
    data = bytearray(flash.read_bytes())
    if cmd == "read-flash":
        print("Reading... (50 %)", flush=True)
        size = int(rest[1], 0) if flash.stem != "cut" else 100
        pathlib.Path(rest[2]).write_bytes(data[int(rest[0], 0):][:size])
    elif cmd == "write-flash":
        for address, name in zip(rest[::2], rest[1::2]):
            blob = pathlib.Path(name).read_bytes(); a = int(address, 0); data[a:a + len(blob)] = blob
        flash.write_bytes(data)
    else:
        print("A fatal error occurred: Failed to connect to ESP32-S3: No serial data received."); sys.exit(2)
    print("Done (100.0%)")
""")


class FlashTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.flash = self.tmp / "flash"
        self.factory = b"\xe9" + b"factory!" * ((wf.FLASH_SIZE - 1) // 8) + b"1234567"
        self.flash.write_bytes(self.factory)
        self.seen = []

    def flasher(self, flash=None):
        script = self.tmp / "fake.py"
        script.write_text(FAKE_ESPTOOL)
        return wf.Flasher("COM9", self.seen.append, [sys.executable, str(script), str(flash or self.flash)])

    def files(self):
        parts = {"bootloader": b"\xe9boot", "partitions": b"\xaa\x50table", "firmware": IMAGE}
        for name, data in parts.items():
            (self.tmp / f"{name}.bin").write_bytes(data)
        return wf.local_build(self.tmp)

    def test_first_install_keeps_a_copy_and_can_go_back(self):
        backup = self.tmp / "keep" / "factory.bin"
        self.flasher().install(self.files(), backup)
        self.assertEqual(hashlib.sha256(backup.read_bytes()).digest(), hashlib.sha256(self.factory).digest())
        now = self.flash.read_bytes()
        self.assertTrue(now.startswith(b"\xe9boot") and now[0x8000:].startswith(b"\xaa\x50table"))
        self.assertTrue(now[wf.NVS:wf.APP0] == wf.blank(wf.APP0 - wf.NVS))
        self.assertTrue(now[wf.APP0:wf.APP0 + len(IMAGE)] == IMAGE)
        self.assertIn(0.5, self.seen)
        self.flasher().restore(backup)
        self.assertTrue(self.flash.read_bytes() == self.factory)

    def test_no_good_copy_means_nothing_is_written(self):
        cut = self.tmp / "cut.bin"
        cut.write_bytes(self.factory)
        with self.assertRaises(wf.FlashError):
            self.flasher(cut).install(self.files(), self.tmp / "b.bin")
        self.assertTrue(cut.read_bytes() == self.factory)
        self.assertFalse((self.tmp / "b.bin").exists())
        old = self.tmp / "old.bin"
        old.write_bytes(b"precious")                       # never overwritten, even when useless as a copy
        with self.assertRaises(wf.FlashError):
            self.flasher().install(self.files(), old)
        self.assertEqual(old.read_bytes(), b"precious")
        with self.assertRaises(wf.FlashError):
            self.flasher().restore(old)
        self.assertTrue(self.flash.read_bytes() == self.factory)

    def test_update_does_not_touch_the_settings(self):
        self.flasher().write(wf.update_plan(IMAGE))
        now = self.flash.read_bytes()
        self.assertTrue(now[:wf.OTADATA] == self.factory[:wf.OTADATA])
        self.assertTrue(now[wf.APP0 + len(IMAGE):] == self.factory[wf.APP0 + len(IMAGE):])

    def test_addresses_match_the_partition_table(self):
        table = {}
        for line in (wf.ROOT / "firmware" / "partitions.csv").read_text().splitlines():
            if line.strip() and not line.startswith("#"):
                f = [x.strip() for x in line.split(",")]
                table[f[0]] = (int(f[3], 0), f[4])
        self.assertEqual([table[n][0] for n in ("nvs", "otadata", "app0")], [wf.NVS, wf.OTADATA, wf.APP0])
        size = table["app0"][1]
        self.assertEqual(int(size[:-1]) * 1048576 if size.endswith("M") else int(size, 0), wf.APP_SIZE)
        self.assertEqual(table["app1"], (wf.APP0 + wf.APP_SIZE, size))
        spare, end = table["spare"][0], table["spare"][0] + int(table["spare"][1], 0)
        self.assertEqual((spare, wf.PICTURE_LOW - spare, wf.ANIMATION - spare), (wf.PICTURE, 0x70000, 0xE0000))  # picture.cpp, animation.cpp
        self.assertEqual(wf.ANIMATION_LOW, wf.ANIMATION + wf.ANIMATION_SIZE)
        diary = wf.ANIMATION_LOW + wf.ANIMATION_SIZE                     # 64 KB, firmware/src/diary.cpp
        self.assertEqual((diary - spare, wf.SOUND - spare), (0x6E0000, 0x6F0000))
        self.assertLessEqual(wf.SOUND + 16 + wf.SOUND_RATE * 2 * wf.SOUND_SECONDS, end)

    def test_errors_say_what_to_do(self):
        with self.assertRaisesRegex(wf.FlashError, "Segure BOOT"):
            self.flasher().run("unknown")
        self.assertIn("em uso", wf.explain("could not open port 'COM5': PermissionError"))
        for bad in (b"", b"MZ" * 1000, b"\xe9"):
            with self.assertRaises(wf.FlashError):
                wf.check_image(bad)


@unittest.skipUnless(ec, "needs the cryptography package")
class ReleaseTest(unittest.TestCase):
    def setUp(self):
        import release
        self.key = ec.generate_private_key(ec.SECP256R1())
        sha = hashlib.sha256(IMAGE).hexdigest()
        self.manifest = {"version": "0.2.0", "size": len(IMAGE), "sha256": sha, "file": "invi-watch-0.2.0.bin",
                         "signature": release.sign(self.key, "0.2.0", len(IMAGE), sha).hex(), "notes": ""}

    def test_only_an_authentic_release_is_accepted(self):
        def fetch(image=IMAGE, key=self.key, **changes):
            return wf.fetch_image({**self.manifest, **changes}, lambda url, limit: image, key.public_key())
        self.assertEqual(fetch(), IMAGE)
        for bad in (dict(image=IMAGE[:-1] + b"x"), dict(version="0.3.0"), dict(signature="aa"), dict(size=0),
                    dict(key=ec.generate_private_key(ec.SECP256R1()))):
            with self.assertRaises(wf.FlashError):
                fetch(**bad)

    def test_manifest(self):
        self.assertEqual(wf.latest_release(lambda url, limit: json.dumps(self.manifest).encode())["version"], "0.2.0")
        with self.assertRaises(wf.FlashError):
            wf.latest_release(lambda url, limit: json.dumps({**self.manifest, "file": "a/x.bin"}).encode())

        def missing(url, limit):
            raise urllib.error.HTTPError(url, 404, "Not Found", None, None)
        self.assertIsNone(wf.latest_release(missing))

    def test_the_key_of_the_watch_can_be_read(self):
        self.assertEqual(wf.public_key().curve.name, "secp256r1")


class WindowTest(unittest.TestCase):
    """The real window against the pretend watch. Skipped where there is no screen."""

    def setUp(self):
        try:
            import tkinter
            import watch_app
            self.root = tkinter.Tk()
        except Exception as exc:  # noqa: BLE001  (no tkinter or no display)
            self.skipTest(f"no window here: {exc}")
        self.root.withdraw()
        self.addCleanup(self.root.destroy)
        self.link = watch_app.Link(demo=True)
        self.app = watch_app.App(self.root, self.link, backup=Path(tempfile.gettempdir()) / "no-such-backup.bin")
        self.until(lambda: self.app.state)

    def until(self, ready, seconds=15):
        end = time.monotonic() + seconds
        while not ready():
            self.assertLess(time.monotonic(), end, self.app.status["text"])
            self.root.update()
            time.sleep(0.01)

    def act(self, action):
        action()
        self.assertTrue(self.app.busy)
        self.until(lambda: not self.app.busy)
        return self.app.status["text"]

    def buttons(self):
        return {b["text"]: b["state"] for b, _ in self.app.buttons}

    def test_shows_and_changes_the_watch(self):
        self.assertEqual(self.app.values["Bateria"]["text"], "82%, carregando")
        self.assertEqual(self.app.url.get(), "wss://relogio.example.com:443/watch")
        self.app.volume.set(55)
        self.assertIn("55", self.act(self.app.set_volume))
        self.assertEqual(self.link.demo.values["volume"], "55")

        self.act(self.app.scan)
        self.app.network.current(1)
        self.app.slot.current(1)
        self.app.password.set("segredo")
        shown = self.act(self.app.save_network)
        self.assertEqual((self.link.demo.values["ssid2"], self.link.demo.values["pass2"]), ("Escritório", "segredo"))
        self.assertEqual(self.link.demo.values["ssid1"], "iPhone")          # the others stay
        self.assertNotIn("segredo", shown + self.app.password.get())

    def test_a_watch_that_is_only_slow_is_never_taken_for_a_factory_one(self):
        answers = [{}, {}, {"versao": "0.1.0"}]
        self.link.state = lambda: answers.pop(0)
        self.assertFalse(self.link.is_factory())       # installing would erase its Wi-Fi and token
        self.link.state = lambda: {}
        self.assertTrue(self.link.is_factory())

    def test_the_automatic_tests_tell_what_failed(self):
        self.assertIn("Tudo passou", self.act(self.app.test_all))
        self.assertIn("Internet", self.app.report["text"])
        write = self.link.demo.write

        def broken(data):
            write(data)
            self.link.demo.out = [x.replace("internet=ok 640 ms", "internet=certificado trocado (-9984)").replace("bateria=82", "bateria=-1")
                                  for x in self.link.demo.out]
        self.link.demo.write = broken
        self.assertIn("Bateria, Internet", self.act(self.app.test_all))
        self.assertIn("inspeciona", self.app.report["text"])

    def test_steps_and_body(self):
        import watch_app
        self.assertIn("6.482 passos, cerca de 4,56 km", self.app.steps["text"])
        self.assertEqual(self.app.body["altura"].get(), "170")
        self.app.body["altura"].set("182")
        self.app.raise_on.set(False)
        self.act(self.app.save_health)
        self.assertEqual((self.link.demo.values["altura"], self.link.demo.values["levantar"]), ("182", "0"))
        self.app.body["peso"].set("setenta")
        self.app.body["altura"].set("190")
        self.assertIn("Peso: use", self.act(self.app.save_health))
        self.assertEqual(self.link.demo.values["altura"], "182")             # all or nothing
        self.assertEqual(watch_app.health_text({}), "—")                     # an older firmware
        self.assertNotIn("app Saúde", self.app.steps["text"])
        text = watch_app.health_text({"passos": "7000", "metros": "4900", "kcal": "320", "semana": "1,2", "sensor_movimento": "sim",
                                      "saude_iphone": str(int(time.time())), "treino": "35"})
        self.assertIn("320 kcal, 35 min de treino", text)
        self.assertIn("Vindos do app Saúde às " + time.strftime("%H:"), text)

    def test_diary_is_read_and_drawn(self):
        self.until(lambda: self.app.diary.entries)
        self.until(lambda: self.app.chart.run)
        self.assertEqual(len(self.app.diary.entries), 170)
        self.assertIn("a bateria foi de 100% para 4%", self.app.use["text"])
        chart = self.app.chart
        chart.winfo_width, chart.winfo_height = lambda: 600, lambda: 260
        chart.draw()
        chart.point_at(300)
        self.assertTrue(chart.find_withtag("mouse"))
        self.assertEqual(self.app.read_diary(170), 0)                        # nothing twice

    def test_touch_and_buttons(self):
        self.assertIn("respondem", self.act(self.app.test_presses))

    def test_pairing_is_shown(self):
        self.act(self.app.pair_iphone)
        self.until(lambda: self.app.values["iPhone"]["text"] == "esperando o código")

    def test_takes_the_network_of_this_computer_without_showing_the_password(self):
        import watch_app
        original = watch_app.pc_wifi.current
        self.addCleanup(setattr, watch_app.pc_wifi, "current", original)
        watch_app.pc_wifi.current = lambda: ("Escritório", "segredo")
        shown = self.act(self.app.use_pc_network)
        values = self.link.demo.values
        self.assertEqual((values["ssid1"], values["ssid2"], values["pass2"]), ("iPhone", "Escritório", "segredo"))
        self.assertIn("Escritório", shown)
        self.assertNotIn("segredo", shown)
        watch_app.pc_wifi.current = lambda: ("So 5 GHz", "segredo")
        self.assertIn("2,4 GHz", self.act(self.app.use_pc_network))
        self.assertEqual(watch_app.slot_for(["a", "b", "c"], "d", 2), 2)
        self.assertEqual(watch_app.slot_for(["", "b", ""], "b", 3), 2)

    def test_buttons_follow_what_is_possible(self):
        state = self.buttons()
        self.assertEqual((state["Mostrar"], state["Atualizar pelo cabo"], state["Voltar para a fábrica"]),
                         ("normal", "disabled", "disabled"))
        for version, expected in (("0.1.0", "disabled"), ("0.2.0", "normal")):
            self.app.release = {"version": version, "notes": ""}
            self.app.refresh()
            self.assertEqual(self.buttons()["Atualizar pelo cabo"], expected)
        self.app.state = {}                                                  # a watch with the factory firmware
        self.app.refresh()
        state = self.buttons()
        self.assertEqual((state["Instalar pela primeira vez"], state["Mostrar"]), ("normal", "disabled"))


class DiaryTest(unittest.TestCase):
    NOON = 1798635600

    def line(self, seq, minutes, percent, flags=0, lit=30, reason=0):
        return f"diario={seq},{self.NOON + minutes * 60},3900,{percent},{flags},300,{lit},2,1,1,500,300,{reason}"

    def test_a_day_off_the_cable(self):
        import watch_diary as wd
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "logs" / "diario.csv"
            d = wd.Diary(path)
            lines = [self.line(1, 0, 100, wd.CABLE, 300), self.line(2, 5, 100, 0, 300)]
            lines += [self.line(2 + i, 5 + i * 5, 100 - i) for i in range(1, 25)]
            lines += [self.line(27, 130, 75, wd.STARTED, reason=9), self.line(28, 200, 75, wd.CABLE)]
            self.assertEqual(d.add(lines), 28)
            self.assertEqual(d.add(lines), 0)
            text = wd.summary(d.off_cable())
            self.assertIn("2h05 fora do cabo: a bateria foi de 100% para 75%", text)
            self.assertIn("cerca de 8 horas", text)
            self.assertIn("50 toques", text)                  # what happened on the cable does not count
            self.assertIn("Reiniciou 1 vez: a energia caiu", text)

            again = wd.Diary(path)                            # it is all in the file, and asks only for what is new
            self.assertEqual(again.entries, d.entries)
            self.assertEqual((again.after(40), again.after(3)), (28, 0))   # 3: the area of the watch was erased

    def test_without_use_yet(self):
        import watch_diary as wd
        d = wd.Diary()
        self.assertIn("Ainda não há uso", wd.summary(d.off_cable()))
        d.add(["diario=1,0,3900,80,0,300,0,0,0,0,0,0,1"])     # the clock was not set: no place in time
        self.assertEqual(d.off_cable(), [])


class PcWifiTest(unittest.TestCase):
    PROFILE = """<?xml version="1.0"?><WLANProfile xmlns="http://www.microsoft.com/networking/WLAN/profile/v1"><name>x</name>
      <MSM><security><authEncryption><authentication>{auth}</authentication><encryption>AES</encryption></authEncryption>
      {key}</security></MSM></WLANProfile>"""

    def profile(self, auth, protected=None, key="a&amp;b"):
        shared = "" if protected is None else ("<sharedKey><keyType>passPhrase</keyType>"
                                               f"<protected>{protected}</protected><keyMaterial>{key}</keyMaterial></sharedKey>")
        import pc_wifi
        return pc_wifi.read_profile(self.PROFILE.format(auth=auth, key=shared))

    def test_reads_only_what_the_watch_can_use(self):
        import pc_wifi
        self.assertEqual(self.profile("WPA2PSK", "false"), "a&b")
        self.assertEqual(self.profile("open"), "")
        for auth, protected, message in (("WPA2", None, "usuário"), ("WPA2PSK", "true", "não liberou"), ("WPA2PSK", None, "não liberou")):
            with self.assertRaisesRegex(pc_wifi.WifiError, message):
                self.profile(auth, protected)


class SoundTest(unittest.TestCase):
    def tone(self, seconds, level=8000):
        return struct.pack(f"<{int(seconds * 16000)}h", *(level if i // 20 % 2 else -level for i in range(int(seconds * 16000))))

    def test_as_the_firmware_reads_it(self):
        data = wf.pack_sound(b"\x01\x02" * 100)
        self.assertEqual(struct.unpack("<8sII", data[:16]), (b"INVISOM1", 200, zlib.crc32(b"\x01\x02" * 100)))
        for bad in (b"", b"123", bytes(16000 * 2 * 10 + 2)):
            with self.assertRaises(wf.FlashError):
                wf.pack_sound(bad)

    def test_only_the_first_sound_and_no_wait_at_the_start(self):
        quiet = bytes(32000)
        def seconds(pcm):
            return len(wf.first_sound(pcm)) / 32000
        self.assertAlmostEqual(seconds(quiet + self.tone(2) + quiet), 2, delta=0.08)
        self.assertAlmostEqual(seconds(quiet + self.tone(1) + quiet[:16000 - 640] + self.tone(1) + quiet), 2.48, delta=0.08)   # short: whole
        many = b"".join(quiet + self.tone(1.5) for _ in range(6))
        self.assertAlmostEqual(seconds(many), 1.5, delta=0.08)
        self.assertEqual(seconds(self.tone(14)), 10)
        with self.assertRaisesRegex(wf.FlashError, "silêncio"):
            wf.first_sound(quiet)

    def test_reads_a_file(self):
        try:
            import miniaudio  # noqa: F401
        except ImportError:
            self.skipTest("no miniaudio here")
        import wave
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "som.wav"
            with wave.open(str(path), "wb") as w:
                w.setparams((2, 2, 44100, 0, "NONE", ""))
                w.writeframes(b"".join(struct.pack("<hh", v, v) for v in (9000 if i // 50 % 2 else -9000 for i in range(44100))))
            self.assertAlmostEqual((len(wf.sound(path)) - 16) / 32000, 1, delta=0.08)
            path.write_bytes(b"isto nao e som")
            with self.assertRaisesRegex(wf.FlashError, "WAV, MP3"):
                wf.sound(path)


class PictureTest(unittest.TestCase):
    def test_pixels_as_the_firmware_reads_them(self):
        w, h = wf.SCREEN
        data = wf.pack_picture(bytes((255, 0, 0)) + bytes((0, 255, 0)) + bytes((0, 0, 255)) + bytes((w * h - 3) * 3))
        magic, width, height, crc = struct.unpack("<8sHHI", data[:16])
        self.assertEqual((magic, width, height), (b"INVIPIC1", 410, 502))
        self.assertEqual(crc, zlib.crc32(data[16:]))
        self.assertEqual(struct.unpack("<4H", data[16:24]), (0xF800, 0x07E0, 0x001F, 0))
        self.assertLessEqual(wf.PICTURE + len(data), wf.PICTURE_LOW)
        self.assertLessEqual(wf.PICTURE_LOW + len(data), wf.ANIMATION)
        with self.assertRaises(wf.FlashError):
            wf.pack_picture(b"123")

    def test_animation_as_the_firmware_reads_it(self):
        w, h = wf.SCREEN
        frames = [((0, 0, w, h), [(0, 0, 0)], bytes(w * h)), ((50, 100, 12, 6), [(0, 0, 0), (255, 0, 0)], b"\1" * 72), ((0, 0, 0, 0), [], b"")]
        data = wf.pack_animation(frames, 40)
        magic, width, height, count, ms, size, crc = struct.unpack("<8s4H2I", data[:24])
        body = data[24:]
        self.assertEqual((magic, width, height, count, ms), (b"INVIANI1", w, h, 3, 40))
        self.assertEqual((size, crc), (len(body), zlib.crc32(body)))
        for i, (box, colors, pixels) in enumerate(frames):
            *place, at, length = struct.unpack("<4H2I", body[i * 16:i * 16 + 16])
            self.assertEqual(tuple(place), box)
            self.assertEqual(struct.unpack("<2H", body[at:at + 4]), (0, 0xF800 if i == 1 else 0))
            self.assertEqual(zlib.decompress(body[at + 512:at + length], -12), pixels)
        for wrong in (((0, 0, 2, 2), [], b"123"), ((1, 0, 2, 2), [], b"1234"), ((w, 0, 2, 2), [], b"1234")):
            with self.assertRaises(wf.FlashError):
                wf.pack_animation([wrong], 40)

    def test_animation_holds_only_what_changed(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("sem Pillow")
        first = Image.new("RGB", wf.SCREEN)
        second = first.copy()
        second.putpixel((51, 101), (255, 0, 0))
        second.putpixel((60, 104), (255, 0, 0))
        body = wf.animation([first, second, second], 40)[24:]
        self.assertEqual([struct.unpack("<4H", body[i * 16:i * 16 + 8]) for i in range(3)], [(0, 0, *wf.SCREEN), (50, 100, 12, 6), (0, 0, 0, 0)])

    def test_the_whole_picture_fits_without_stretching(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("sem Pillow")
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "alta.png"
            Image.new("RGB", (864, 1152), (255, 255, 255)).save(path)
            row = struct.unpack("<410H", wf.picture(path)[16 + 250 * 820:16 + 251 * 820])
            self.assertEqual((row[0], row[205], row[409]), (0, 0xFFFF, 0))
            self.assertIn(row.count(0xFFFF), range(374, 380))
            path.write_bytes(b"nao sou imagem")
            with self.assertRaises(wf.FlashError):
                wf.picture(path)


if __name__ == "__main__":
    unittest.main()
