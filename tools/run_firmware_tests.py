"""Regenerate the golden vectors, then build and run the firmware host tests.

Compiler: any C++11 compiler named by --cxx (default: g++). Without one installed, you can use
the Zig toolchain from PyPI:  pip install ziglang  and  --cxx "python -m ziglang c++"
"""

import argparse
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    subprocess.run([sys.executable, str(ROOT / "tools" / "gen_golden.py")], check=True,
                   env={"PYTHONPATH": str(ROOT), **__import__("os").environ})
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_firmware.exe"
        cmd = shlex.split(args.cxx) + ["-std=c++11", "-Wall", "-Wextra", "-Werror",
                                       str(ROOT / "firmware" / "test" / "host" / "test_firmware.cpp"),
                                       "-o", str(exe)]
        subprocess.run(cmd, check=True)
        sys.exit(subprocess.run([str(exe)]).returncode)


if __name__ == "__main__":
    main()
