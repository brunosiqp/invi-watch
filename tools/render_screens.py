"""Draw every screen of the watch on the PC, with the firmware's own drawing code, and save PNGs.

  python tools/render_screens.py --lvgl PATH_TO_LVGL --out screens/
  python tools/render_screens.py --lvgl PATH_TO_LVGL --out screens/ --cc "python -m ziglang cc" --cxx "python -m ziglang c++"

Add --picture IMAGE to see your own picture on the idle screen, exactly as the watch will show it.

PATH_TO_LVGL is a checkout of LVGL 9.6.0; after a firmware build there is one in
firmware/.pio/libdeps/t-watch-ultra/lvgl. Compiled objects are cached in firmware/.pio/host.
"""

import argparse
import os
import shlex
import struct
import subprocess
import sys
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FW = ROOT / "firmware"
W, H = 410, 502
FLAGS = ["-O1", "-DLV_CONF_SKIP", "-DLV_COLOR_DEPTH=16", "-DLV_USE_STDLIB_MALLOC=1", "-DLV_USE_LOG=0",
         "-DLV_BUILD_EXAMPLES=0", "-w"]


def png(path, rgb565):
    rows = bytearray()
    for y in range(H):
        rows.append(0)
        for (v,) in struct.iter_unpack("<H", rgb565[y * W * 2:(y + 1) * W * 2]):
            r, g, b = v >> 11, v >> 5 & 63, v & 31
            rows += bytes((r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--lvgl", required=True)
    ap.add_argument("--out", default="screens")
    ap.add_argument("--cc", default="gcc")
    ap.add_argument("--cxx", default="g++")
    ap.add_argument("--picture", help="an image file for the idle screen")
    ap.add_argument("--picture-low", help="and another one for low battery")
    args = ap.parse_args()
    if args.picture_low and not args.picture:
        ap.error("--picture-low needs --picture")
    lvgl, out, cache = Path(args.lvgl).resolve(), Path(args.out), FW / ".pio" / "host"
    out.mkdir(parents=True, exist_ok=True)
    cache.mkdir(parents=True, exist_ok=True)
    include = [f"-I{lvgl}", f"-I{FW / 'lib' / 'watchproto'}"]

    sources = [p for p in sorted((lvgl / "src").rglob("*.c"))]
    sources += sorted((FW / "lib" / "watchui" / "fonts").glob("*.c"))

    def compile_c(src):
        obj = cache / (str(src.relative_to(lvgl) if lvgl in src.parents else src.name).replace(os.sep, "_") + ".o")
        if not obj.exists() or obj.stat().st_mtime < src.stat().st_mtime:
            subprocess.run(shlex.split(args.cc) + FLAGS + include + ["-c", str(src), "-o", str(obj)], check=True)
        return obj

    with ThreadPoolExecutor(max(1, (os.cpu_count() or 4) // 2)) as pool:   # leave the computer usable
        objects = list(pool.map(compile_c, sources))
    response = cache / "objects.rsp"
    response.write_text("\n".join(f'"{o.as_posix()}"' for o in objects))
    exe = cache / "render_screens.exe"
    subprocess.run(shlex.split(args.cxx) + ["-std=c++17"] + FLAGS + include + [
        str(FW / "test" / "host" / "render_screens.cpp"), str(FW / "lib" / "watchui" / "watchui.cpp"),
        f"@{response.as_posix()}", "-lm", "-o", str(exe)], check=True)
    command = [str(exe), str(out)]
    for i, image in enumerate(filter(None, (args.picture, args.picture_low))):
        import watch_flash
        packed = cache / f"picture{i}.raw"
        packed.write_bytes(watch_flash.picture(image))
        command.append(str(packed))
    subprocess.run(command, check=True)
    for raw in sorted(out.glob("*.rgb565")):
        png(raw.with_suffix(".png"), raw.read_bytes())
        raw.unlink()
    print(f"wrote {len(list(out.glob('*.png')))} screens to {out}")


if __name__ == "__main__":
    sys.exit(main())
