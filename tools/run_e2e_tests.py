"""End to end without a watch: the firmware's C++ code against the real Python gateway.

  python tools/run_e2e_tests.py --mbedtls PATH_TO_MBEDTLS
  python tools/run_e2e_tests.py --mbedtls PATH --cc "python -m ziglang cc" --cxx "python -m ziglang c++"

Checks, over raw TCP and over WebSocket: sign-in, question and answer, feedback, notice, and a whole
update signed by tools/release.py and verified by the firmware's own code (firmware/src/release_verify.h).
Also that a wrong token, another key and a changed version are refused.

PATH_TO_MBEDTLS is a checkout of mbedTLS 3.6 (the library the ESP32 uses):
  git clone --depth 1 --branch v3.6.2 https://github.com/Mbed-TLS/mbedtls
"""

import argparse
import asyncio
import hashlib
import json
import os
import shlex
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT), str(ROOT / "tools")]

import release  # noqa: E402
from cryptography.hazmat.primitives import serialization  # noqa: E402
from cryptography.hazmat.primitives.asymmetric import ec  # noqa: E402
from watchgw.auth import TokenAuth  # noqa: E402
from watchgw.gateway import BrainReply, Gateway  # noqa: E402
from watchgw.notices import WARNING, Notifier  # noqa: E402
from watchgw.review import JsonlReviewQueue  # noqa: E402
from watchgw.server import WatchServer  # noqa: E402
from watchgw.trace import JsonlTracer  # noqa: E402
from watchgw.updates import UpdateStore  # noqa: E402
from watchgw.voice import TextSTT, TextTTS  # noqa: E402

# What ECDSA verification needs, and nothing of TLS.
MBEDTLS = ("asn1parse asn1write bignum bignum_core bignum_mod bignum_mod_raw constant_time ecdsa ecp ecp_curves "
           "ecp_curves_new hmac_drbg md md5 oid platform platform_util ripemd160 sha1 sha256 sha3 sha512").split()


def build(cc, cxx, mbedtls):
    cache = ROOT / "firmware" / ".pio" / "e2e"
    cache.mkdir(parents=True, exist_ok=True)
    config = cache / "mbedtls_minimal.h"
    config.write_text("".join(f"#define {name}\n" for name in (
        "MBEDTLS_BIGNUM_C", "MBEDTLS_ECP_C", "MBEDTLS_ECDSA_C", "MBEDTLS_ECP_DP_SECP256R1_ENABLED", "MBEDTLS_SHA256_C",
        "MBEDTLS_ASN1_PARSE_C", "MBEDTLS_ASN1_WRITE_C", "MBEDTLS_PLATFORM_C")))
    flags = ["-O1", "-w", f"-I{Path(mbedtls) / 'include'}", f'-DMBEDTLS_CONFIG_FILE="{config.as_posix()}"']

    def compile_c(source):
        obj = cache / f"{source.stem}.o"
        if not obj.exists():
            subprocess.run(shlex.split(cc) + flags + ["-c", str(source), "-o", str(obj)], check=True)
        return str(obj)
    with ThreadPoolExecutor(4) as pool:
        objects = list(pool.map(compile_c, (Path(mbedtls) / "library" / f"{name}.c" for name in MBEDTLS)))
    exe = cache / "watch_client.exe"
    subprocess.run(shlex.split(cxx) + ["-std=c++11", "-Wall", "-Wextra", "-Werror"] + [f for f in flags if f != "-w"]
                   + [str(ROOT / "firmware" / "test" / "host" / "watch_client.cpp"), *objects, "-o", str(exe)]
                   + (["-lws2_32"] if os.name == "nt" else []), check=True)
    return exe


def point(key):
    return key.public_key().public_bytes(serialization.Encoding.X962,
                                         serialization.PublicFormat.UncompressedPoint).hex()


async def scenario(exe, folder, transport):
    key, stranger = ec.generate_private_key(ec.SECP256R1()), ec.generate_private_key(ec.SECP256R1())
    image = os.urandom(300_001)
    (folder / "fw.bin").write_bytes(image)
    updates = folder / "updates"
    release.pack(folder / "fw.bin", "0.2.0", key, updates, "Correção da voz")
    auth = TokenAuth(path=folder / "tokens.json")
    token = auth.add("person-1")
    notifier, installs = Notifier(), []

    def brain(question):
        notifier.publish("person-1", "Disco cheio", WARNING)  # arrives right after the answer
        return BrainReply("São 9 horas. " + question, ["d"])
    queue = JsonlReviewQueue(folder)
    server = WatchServer(Gateway(TextSTT(), TextTTS(), brain, auth, JsonlTracer(folder), queue), auth, notifier=notifier,
                         updates=UpdateStore(updates), on_update=lambda *a: installs.append(a))
    port = await (server.start_ws() if transport == "ws" else server.start())

    async def watch(token=token, version="0.1.0", public=point(key)):
        p = await asyncio.create_subprocess_exec(str(exe), "127.0.0.1", str(port), transport, token, version, public,
                                                 stdout=asyncio.subprocess.PIPE)
        out, _ = await asyncio.wait_for(p.communicate(), 40)
        lines = out.decode().replace("\r", "").splitlines()
        alerts = [line for line in lines if line.startswith("notice")]  # may land before or after the answer
        if token != "wrong" and alerts != ["notice 1 Disco cheio"]:
            raise SystemExit(f"{transport}: notice missing or repeated: {lines}")
        return p.returncode, [line for line in lines if line not in alerts]

    def check(name, got, want):
        if got != want:
            raise SystemExit(f"{transport}: {name}\n  expected {want}\n  got      {got}")
        print(f"  {transport}: {name}: ok")

    talk = ["online", "answer São 9 horas. que horas sao", "voice yes", "rated 1"]
    offer = talk + ["offer 0.2.0 Correção da voz", "accepted 1"]
    try:
        check("conversation, notice and signed update", await watch(),
              (0, offer + ["installed " + hashlib.sha256(image).hexdigest()]))
        await asyncio.sleep(.2)
        check("the gateway recorded the install", [(v, ok) for _, v, ok in installs], [("0.2.0", True)])
        check("already up to date: nothing offered", await watch(version="0.2.0"), (0, talk + ["no update"]))
        check("signed by somebody else: refused", await watch(public=point(stranger)), (0, offer + ["refused: bad signature"]))
        manifest = json.loads((updates / "manifest.json").read_text(encoding="utf-8"))
        manifest["version"] = "0.3.0"   # an old image dressed as a new one
        (updates / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
        os.utime(updates / "manifest.json", ns=(1, 1))
        renamed = [line.replace("0.2.0", "0.3.0") for line in offer]
        check("version changed after signing: refused", await watch(), (0, renamed + ["refused: bad signature"]))
        code, lines = await watch(token="wrong")
        check("wrong token: denied", (code, [line.split(":")[0] for line in lines]), (0, ["denied"]))
    finally:
        await server.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--mbedtls", required=True)
    ap.add_argument("--cc", default="gcc")
    ap.add_argument("--cxx", default="g++")
    args = ap.parse_args()
    exe = build(args.cc, args.cxx, args.mbedtls)
    for transport in ("tcp", "ws"):
        with tempfile.TemporaryDirectory() as tmp:
            asyncio.run(scenario(exe, Path(tmp), transport))
    print("end to end: all passed")


if __name__ == "__main__":
    main()
