"""Leva para o relógio a animação de uma página HTML da pessoa, sem redesenhar nada.

    python tools/watch_animation.py desenho.html --size 396x484 --hide ".hora,.dica" [--low] [--end imagem.png] [--port COM3]

A página é aberta no Chrome sem janela, com as animações CSS paradas em cada instante, e cada instante vira um quadro.
Ela toca sozinha ao abrir? Então serve. O que o relógio escreve por conta própria (a hora) sai com --hide.
Ela toca sobre a imagem da tela parada ou, com --low, sobre a de pouca bateria. Se a imagem parada não é igual ao fim
da animação, --end passa de uma para a outra aos poucos, em vez de um pulo. Feche o programa do relógio antes: os dois usam a mesma porta.
"""

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import setup_watch as sw  # noqa: E402
import watch_app  # noqa: E402
import watch_flash as wf  # noqa: E402

COLS, ROWS = 5, 3   # quadros por foto: abrir o Chrome uma vez por quadro levaria minutos


def find_chrome():
    for base in ("ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"):
        for name in (r"Google\Chrome\Application\chrome.exe", r"Microsoft\Edge\Application\msedge.exe"):
            path = Path(os.environ.get(base, "."), name)
            if path.exists():
                return str(path)
    raise wf.FlashError("não achei o Chrome nem o Edge: diga onde está com --chrome")


def capture(source, size, hide, fps, seconds, chrome):
    """Os quadros da página, já do tamanho da tela do relógio."""
    from PIL import Image
    w, h = size
    times = [i * 1000 / fps for i in range(int(seconds * fps) + 1)]
    stop = (f"<style>{hide or 'x-nada'}{{display:none!important}}</style><script>addEventListener('load',()=>{{"
            "for(const a of document.getAnimations()){a.pause();a.currentTime=+location.hash.slice(1)}})</script>")
    page = Path(source).read_text(encoding="utf-8")
    if "</head>" not in page:
        raise wf.FlashError("isto não parece uma página HTML completa")
    frames = []
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        folder = Path(folder)
        (folder / "quadro.html").write_text(page.replace("</head>", stop + "</head>", 1), encoding="utf-8")
        jobs = []
        for n in range(0, len(times), COLS * ROWS):
            some = times[n:n + COLS * ROWS]
            sheet = folder / f"{n}.html"
            sheet.write_text(f"<style>*{{margin:0}}body{{width:{COLS * w}px;font-size:0;background:#000}}iframe{{border:0;width:{w}px;"
                             f"height:{h}px}}</style>" + "".join(f'<iframe src="quadro.html#{t:.3f}"></iframe>' for t in some), encoding="utf-8")
            jobs.append((n, len(some), subprocess.Popen(
                [chrome, "--headless=new", "--disable-gpu", "--hide-scrollbars", f"--user-data-dir={folder / f'perfil{n}'}",
                 f"--window-size={COLS * w},{ROWS * h + 200}", "--force-device-scale-factor=2", "--virtual-time-budget=4000",
                 f"--screenshot={folder / f'{n}.png'}", sheet.as_uri()], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)))
        for n, count, process in jobs:
            process.wait(90)
            with Image.open(folder / f"{n}.png") as big:
                big = big.convert("RGB")
            for k in range(count):
                x, y = k % COLS * w * 2, k // COLS * h * 2
                frames.append(wf.fit(big.crop((x, y, x + w * 2, y + h * 2))))
    return frames


def fade(frame, image, steps=6):
    """Do último quadro para a imagem parada, sem a hora: quem a escreve é o relógio."""
    from PIL import Image, ImageOps
    with Image.open(image) as still:
        still = wf.fit(ImageOps.exif_transpose(still).convert("RGB"))
    still.paste((0, 0, 0), wf.HOUR)
    return [Image.blend(frame, still, i / steps) for i in range(1, steps + 1)]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("page")
    ap.add_argument("--size", default="410x502", help="tamanho da página em pontos")
    ap.add_argument("--hide", default="", help="seletor CSS do que não vai para o relógio")
    ap.add_argument("--fps", type=int, default=25)
    ap.add_argument("--seconds", type=float, default=2.0)
    ap.add_argument("--low", action="store_true", help="é a de pouca bateria")
    ap.add_argument("--end", help="a imagem parada em que ela termina")
    ap.add_argument("--chrome")
    ap.add_argument("--port")
    ap.add_argument("--save", help="guarda o pacote neste arquivo em vez de gravar no relógio")
    args = ap.parse_args(argv)
    try:
        size = tuple(int(n) for n in args.size.split("x"))
        frames = capture(args.page, size, args.hide, args.fps, args.seconds, args.chrome or find_chrome())
        if args.end:
            frames += fade(frames[-1], args.end)
        data = wf.animation(frames, round(1000 / args.fps))
        print(f"{len(frames)} quadros, {len(data) // 1024} KB")
        if args.save:
            Path(args.save).write_bytes(data)
        else:
            link = watch_app.Link(args.port)
            name = link.find()
            if not name:
                raise sw.WatchError("conecte o relógio no USB")
            wf.Flasher(name).write([(wf.ANIMATION_LOW if args.low else wf.ANIMATION, data)])
            if link.wait_back().get("animacao_fraca" if args.low else "animacao") != "sim":
                raise sw.WatchError("o relógio voltou sem a animação. Tente de novo.")
            link.close()
            print("gravado: aparece ao tocar na tela parada" + (" com pouca bateria" if args.low else ""))
    except (wf.FlashError, sw.WatchError, ValueError) as exc:
        sys.exit(f"erro: {exc}")


if __name__ == "__main__":
    main()
