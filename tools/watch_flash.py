"""Grava firmware no relógio pelo cabo USB, sem perder o que não dá para refazer. Usado por watch_app.py.

- Guarda uma cópia completa do que veio de fábrica antes da primeira gravação, e sabe voltar a ela.
- Uma versão do GitHub só é gravada se tamanho, SHA-256 e assinatura conferirem com a chave pública de
  firmware/include/release_key.h: as mesmas conferências que o relógio faz ao atualizar sozinho.
- Atualizar não toca na área das configurações: Wi-Fi e token continuam no relógio.

O trabalho na memória do relógio é do esptool, que roda como um programa à parte.
"""

import array
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import urllib.error
import urllib.request
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT), str(ROOT / "tools")]

import release  # noqa: E402
from watchgw.updates import parse_version  # noqa: E402

RELEASES = "https://github.com/brunosiqp/invi-watch/releases/"
KEY_HEADER = ROOT / "firmware" / "include" / "release_key.h"
BUILD = ROOT / "firmware" / ".pio" / "build" / "t-watch-ultra"
FLASH_SIZE = 16 * 1024 * 1024
# firmware/partitions.csv: settings (nvs) 0x9000-0xE000, which slot to start (otadata) 0xE000-0x10000, app0 0x10000.
NVS, OTADATA, APP0, APP_SIZE = 0x9000, 0xE000, 0x10000, 0x400000

# A partição "spare", que uma atualização não toca: a imagem da tela parada e a de pouca bateria.
PICTURE, PICTURE_LOW, SCREEN = 0x810000, 0x880000, (410, 502)
# E a animação de cada uma. A hora fica neste pedaço da tela (x, y, x, y), que o relógio escreve por cima.
ANIMATION, ANIMATION_LOW, ANIMATION_SIZE, HOUR = 0x8F0000, 0xBF0000, 0x300000, (120, 18, 290, 66)

# O som que toca com a animação: s16le, um canal, 16 kHz (firmware/src/sound.cpp). Antes dele fica o diário, em 0xEF0000.
SOUND, SOUND_RATE, SOUND_SECONDS = 0xF00000, 16000, 10


class FlashError(Exception):
    pass


def public_key(header=KEY_HEADER):
    _, _, ec = release._crypto()
    body = Path(header).read_text(encoding="utf-8").split("{", 1)[1]
    raw = bytes(int(x, 16) for x in re.findall(r"0x([0-9A-Fa-f]{2})", body))
    return ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), raw)


def download(url, limit):
    request = urllib.request.Request(url, headers={"User-Agent": "invi-watch"})
    with urllib.request.urlopen(request, timeout=60) as answer:
        data = answer.read(limit + 1)
    if len(data) > limit:
        raise FlashError("o arquivo baixado é maior do que deveria")
    return data


def latest_release(get=download):
    """O manifesto da última versão publicada, ou None se ainda não há nenhuma."""
    try:
        manifest = json.loads(get(RELEASES + "latest/download/manifest.json", 4096))
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            return None
        raise
    name = manifest["file"]
    if parse_version(manifest["version"]) is None or not re.fullmatch(r"[A-Za-z0-9._-]+\.bin", name):
        raise FlashError("o manifesto da versão é inválido")
    return manifest


def fetch_image(manifest, get=download, key=None):
    """Baixa a versão do manifesto e só a devolve se ela for autêntica."""
    from cryptography.exceptions import InvalidSignature
    version, size = manifest["version"], manifest["size"]
    if not 0 < size <= APP_SIZE:
        raise FlashError("a versão não cabe no relógio")
    image = get(f"{RELEASES}download/v{version}/{manifest['file']}", size)
    if len(image) != size or hashlib.sha256(image).hexdigest() != manifest["sha256"]:
        raise FlashError("o arquivo baixado não confere. Nada foi gravado.")
    try:
        release.verify(key or public_key(), version, size, manifest["sha256"], bytes.fromhex(manifest["signature"]))
    except (InvalidSignature, ValueError):
        raise FlashError("a assinatura não confere: esta versão não foi feita com a sua chave. Nada foi gravado.") from None
    return check_image(image)


def check_image(image):
    if len(image) < 1024 or image[0] != 0xE9 or len(image) > APP_SIZE:
        raise FlashError("isto não é um firmware do relógio")
    return image


def local_build(folder=BUILD):
    """Os arquivos que `pio run -d firmware` deixou, ou None."""
    files = {name: Path(folder) / f"{name}.bin" for name in ("bootloader", "partitions", "firmware")}
    return files if all(f.exists() for f in files.values()) else None


def blank(size):
    return b"\xff" * size


def update_plan(image):
    """O que gravar para trocar só o firmware. A otadata em branco faz o relógio iniciar pela app0."""
    return [(OTADATA, blank(APP0 - OTADATA)), (APP0, check_image(image))]


def install_plan(files):
    """O que gravar num relógio que ainda tem o firmware de fábrica."""
    boot, table, app = (files[name].read_bytes() for name in ("bootloader", "partitions", "firmware"))
    if boot[:1] != b"\xe9" or table[:2] != b"\xaa\x50" or len(boot) > 0x8000 or len(table) > NVS - 0x8000:
        raise FlashError("a compilação está incompleta: rode pio run -d firmware")
    return [(0, boot), (0x8000, table), (NVS, blank(APP0 - NVS)), (APP0, check_image(app))]


def pack_picture(rgb):
    """Os pixels da tela inteira no formato que firmware/src/picture.cpp lê."""
    if len(rgb) != SCREEN[0] * SCREEN[1] * 3:
        raise FlashError("a imagem não tem o tamanho da tela")
    pixels = struct.pack(f"<{len(rgb) // 3}H", *((r >> 3) << 11 | (g >> 2) << 5 | b >> 3
                                                for r, g, b in zip(rgb[::3], rgb[1::3], rgb[2::3])))
    return struct.pack("<8sHHI", b"INVIPIC1", *SCREEN, zlib.crc32(pixels)) + pixels


def fit(image):
    """A imagem inteira, sem deformar, no meio de uma tela preta."""
    from PIL import Image, ImageOps
    image = ImageOps.contain(image, SCREEN, Image.Resampling.LANCZOS)
    sheet = Image.new("RGB", SCREEN)
    sheet.paste(image, ((SCREEN[0] - image.width) // 2, (SCREEN[1] - image.height) // 2))
    return sheet


def pack_animation(frames, ms):
    """O formato que firmware/lib/watchproto/frames.h lê. Cada quadro: (x, y, largura, altura), cores, um byte por ponto."""
    table, data, start = b"", b"", 16 * len(frames)
    for (x, y, w, h), colors, pixels in frames:
        if len(pixels) != w * h or len(colors) > 256 or (x | y | w | h) & 1 or x + w > SCREEN[0] or y + h > SCREEN[1]:
            raise FlashError("um quadro da animação não cabe na tela")
        squeeze = zlib.compressobj(9, zlib.DEFLATED, -12, 9)       # 4 KB de janela: cabe na memória rápida do relógio
        packed = struct.pack("<256H", *[(r >> 3) << 11 | (g >> 2) << 5 | b >> 3 for r, g, b in colors], *[0] * (256 - len(colors)))
        packed += squeeze.compress(pixels) + squeeze.flush()
        table += struct.pack("<4H2I", x, y, w, h, start + len(data), len(packed))
        data += packed
    body = table + data
    whole = struct.pack("<8s4H2I", b"INVIANI1", *SCREEN, len(frames), ms, len(body), zlib.crc32(body)) + body
    if len(whole) > ANIMATION_SIZE:
        raise FlashError("a animação é grande demais: use menos quadros")
    return whole


def animation(images, ms):
    """Imagens do tamanho da tela, uma por quadro. De cada uma vai só o que mudou, nas 256 cores que melhor servem a ela."""
    from PIL import Image, ImageChops
    frames, before = [], None
    for image in images:
        box = ImageChops.difference(before, image).getbbox() if before else (0, 0, *SCREEN)   # a primeira cobre tudo
        x, y, right, bottom = box or (0, 0, 0, 0)
        x, y, right, bottom = x & ~1, y & ~1, right + 1 & ~1, bottom + 1 & ~1                  # a tela só aceita pares
        colors, pixels = [], b""
        if box:
            part = image.crop((x, y, right, bottom)).quantize(256, method=Image.Quantize.MEDIANCUT, kmeans=2, dither=Image.Dither.NONE)
            flat, pixels = part.getpalette(), part.tobytes()
            colors = [tuple(flat[i:i + 3]) for i in range(0, len(flat), 3)][:256]
        frames.append(((x, y, right - x, bottom - y), colors, pixels))
        before = image
    return pack_animation(frames, ms)


def picture(path):
    """Uma imagem da pessoa, inteira e sem deformar, no meio da tela preta."""
    try:
        from PIL import Image, ImageOps
    except ImportError:
        raise FlashError("falta o Pillow: pip install pillow") from None
    try:
        with Image.open(path) as image:
            sheet = fit(ImageOps.exif_transpose(image).convert("RGB"))
    except (OSError, Image.DecompressionBombError):
        raise FlashError("não consegui abrir essa imagem") from None
    return pack_picture(sheet.tobytes())


def pack_sound(pcm):
    """O som no formato que firmware/src/sound.cpp lê."""
    if not pcm or len(pcm) % 2 or len(pcm) > SOUND_RATE * 2 * SOUND_SECONDS:
        raise FlashError(f"o som precisa ter até {SOUND_SECONDS} segundos")
    return struct.pack("<8sII", b"INVISOM1", len(pcm), zlib.crc32(pcm)) + pcm


def first_sound(pcm):
    """Tira o silêncio do começo, para o som entrar junto com a animação. De um arquivo longo, com vários sons
    seguidos, fica só o primeiro: até o primeiro silêncio de meio segundo."""
    step = SOUND_RATE // 100 * 2                                       # 10 ms
    parts = [array.array("h", pcm[i:i + step]) for i in range(0, len(pcm) - step + 1, step)]
    peaks = [max(max(p), -min(p)) for p in parts]
    floor = max(peaks, default=0) / 50
    loud = [i for i, peak in enumerate(peaks) if peak > floor]
    if not loud or max(peaks) < 100:
        raise FlashError("esse arquivo está em silêncio")
    end = loud[-1]
    if len(peaks) > SOUND_SECONDS * 100:
        end = next((a for a, b in zip(loud, loud[1:]) if b - a >= 50), end)
    return pcm[max(loud[0] - 1, 0) * step:(end + 6) * step][:SOUND_RATE * 2 * SOUND_SECONDS]


def sound(path):
    """Um arquivo de som da pessoa (WAV, MP3, FLAC ou OGG)."""
    try:
        import miniaudio
    except ImportError:
        raise FlashError("falta o miniaudio: pip install miniaudio") from None
    try:
        found = miniaudio.decode_file(str(path), miniaudio.SampleFormat.SIGNED16, 1, SOUND_RATE)
    except (miniaudio.MiniaudioError, OSError):
        raise FlashError("não consegui abrir esse som. Use WAV, MP3, FLAC ou OGG.") from None
    return pack_sound(first_sound(found.samples.tobytes()))


def check_backup(path):
    """Uma cópia inteira da memória, com um programa dentro. Senão não serve para voltar."""
    path = Path(path)
    if not path.exists() or path.stat().st_size != FLASH_SIZE:
        return False
    with path.open("rb") as f:
        return f.read(1) == b"\xe9"


class Flasher:
    """Uma operação por vez, com o andamento em `progress(fração)`."""

    def __init__(self, port, progress=lambda fraction: None, command=None):
        python = Path(sys.executable)
        if python.name.lower() == "pythonw.exe":  # sem console não haveria saída para ler
            python = python.with_name("python.exe")
        self.port, self.progress = port, progress
        self.command = command or [str(python), "-m", "esptool"]

    def run(self, *args):
        full = [*self.command, "--chip", "esp32s3", "--port", self.port, *map(str, args)]
        env = dict(os.environ, PYTHONUTF8="1", NO_COLOR="1")
        flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
        process = subprocess.Popen(full, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, creationflags=flags)
        text, tail = "", ""
        while chunk := process.stdout.read1(4096):
            text = (text + chunk.decode("utf-8", "replace"))[-6000:]
            tail = (tail + chunk.decode("utf-8", "replace"))[-200:]
            found = re.findall(r"(\d+(?:\.\d+)?)\s*%", tail)
            if found:
                self.progress(min(float(found[-1]) / 100, 1.0))
        if process.wait():
            raise FlashError(explain(text))

    def write(self, plan):
        with tempfile.TemporaryDirectory() as folder:
            args = []
            for address, data in plan:
                file = Path(folder) / f"{address:x}.bin"
                file.write_bytes(data)
                args += [hex(address), file]
            self.run("write-flash", *args)  # o esptool relê e confere o que gravou

    def backup(self, path):
        path = Path(path)
        if path.exists():
            raise FlashError(f"{path.name} já existe e não vou escrever por cima")
        path.parent.mkdir(parents=True, exist_ok=True)
        draft = path.with_suffix(".incompleto.bin")
        self.run("read-flash", 0, hex(FLASH_SIZE), draft)
        if not check_backup(draft):
            raise FlashError("a cópia saiu incompleta. Tente de novo antes de gravar qualquer coisa.")
        os.replace(draft, path)

    def install(self, files, backup):
        """Primeira vez: sem uma cópia boa do que veio de fábrica, nada é gravado."""
        plan = install_plan(files)
        if not check_backup(backup):
            self.backup(backup)
        self.write(plan)

    def restore(self, backup):
        if not check_backup(backup):
            raise FlashError("a cópia de fábrica não existe ou está incompleta")
        self.run("write-flash", 0, Path(backup))


def explain(output):
    """A última linha útil do esptool, com o que fazer nos casos comuns."""
    low = output.lower()
    if "no serial data" in low or "failed to connect" in low or "wrong boot mode" in low:
        return ("o relógio não entrou no modo de gravação. Segure BOOT, aperte e solte RST, solte BOOT e tente de novo.")
    if "permission" in low or "access is denied" in low or "acesso negado" in low or "could not open" in low:
        return "a porta está em uso por outro programa, ou o cabo saiu. Feche o outro programa e tente de novo."
    lines = [line.strip() for line in output.splitlines() if line.strip()]
    return "a gravação falhou: " + (lines[-1][:200] if lines else "o esptool não respondeu")
