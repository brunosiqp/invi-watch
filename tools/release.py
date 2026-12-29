"""Package and sign a firmware release.

  python tools/release.py keygen --out keys/          # once: creates release-key.pem + prints the public key for the firmware
  python tools/release.py pack firmware.bin --version 1.2.0 --key keys/release-key.pem --notes "Novo visual" --out dist/
  python tools/release.py pack ... --github           # also creates the GitHub release with `gh`

`pack` writes dist/manifest.json and dist/<firmware file>. That folder is exactly what the gateway
serves (see docs/UPDATES.md). The signature is ECDSA P-256 / SHA-256 over
watchgw.updates.signed_message(version, size, sha256), which the WATCH verifies with the public key
baked into its firmware. The private key never leaves the machine that releases.

Needs the optional extra:  pip install "invi-watch[release]"  (the `cryptography` package).
The key can also come from the environment (INVI_WATCH_SIGNING_KEY holds the PEM text), which is how
CI signs without a key file.
"""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))  # works from a plain checkout, as CI runs it
from watchgw.updates import parse_version, signed_message  # noqa: E402


def _crypto():
    try:
        from cryptography.hazmat.primitives import hashes, serialization
        from cryptography.hazmat.primitives.asymmetric import ec
    except ImportError:
        sys.exit('This needs the "cryptography" package: pip install "invi-watch[release]"')
    return hashes, serialization, ec


def generate_key(out_dir):
    _, serialization, ec = _crypto()
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    key = ec.generate_private_key(ec.SECP256R1())
    pem = out_dir / "release-key.pem"
    pem.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                      serialization.NoEncryption()))
    try:
        os.chmod(pem, 0o600)
    except OSError:
        pass
    return pem, public_key_c_array(key.public_key())


def public_key_c_array(public_key):
    """The uncompressed point (0x04 || X || Y, 65 bytes) as a C array, ready for firmware/include."""
    _, serialization, _ = _crypto()
    raw = public_key.public_bytes(serialization.Encoding.X962, serialization.PublicFormat.UncompressedPoint)
    body = ", ".join(f"0x{b:02x}" for b in raw)
    return f"static const uint8_t RELEASE_PUBLIC_KEY[65] = {{{body}}};"


def load_key(path=None):
    _, serialization, _ = _crypto()
    pem = os.environ.get("INVI_WATCH_SIGNING_KEY", "").encode() if not path else Path(path).read_bytes()
    if not pem:
        sys.exit("No signing key: pass --key or set INVI_WATCH_SIGNING_KEY")
    return serialization.load_pem_private_key(pem, password=None)


def sign(private_key, version, size, sha256_hex):
    hashes, _, ec = _crypto()
    return private_key.sign(signed_message(version, size, sha256_hex), ec.ECDSA(hashes.SHA256()))


def verify(public_key, version, size, sha256_hex, signature):
    """What the watch does. Raises on a bad signature."""
    hashes, _, ec = _crypto()
    public_key.verify(signature, signed_message(version, size, sha256_hex), ec.ECDSA(hashes.SHA256()))


def check_key(private_key, header):
    """A release signed with a key the watches do not know would be refused by every one of them."""
    if public_key_c_array(private_key.public_key()) not in Path(header).read_text(encoding="utf-8"):
        sys.exit(f"the signing key does not match {header}: every watch would refuse this release")


def pack(firmware, version, private_key, out_dir, notes=""):
    if parse_version(version) is None:
        sys.exit(f"version must look like 1.2.3, got {version!r}")
    version = version.lstrip("v")
    firmware = Path(firmware)
    blob = firmware.read_bytes()
    if not blob:
        sys.exit("empty firmware file")
    sha = hashlib.sha256(blob).hexdigest()
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    name = f"invi-watch-{version}.bin"
    shutil.copyfile(firmware, out_dir / name)
    manifest = {"version": version, "size": len(blob), "sha256": sha,
                "signature": sign(private_key, version, len(blob), sha).hex(), "file": name, "notes": notes}
    verify(private_key.public_key(), version, len(blob), sha, bytes.fromhex(manifest["signature"]))  # self-check
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    return manifest


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    k = sub.add_parser("keygen")
    k.add_argument("--out", default="keys")
    p = sub.add_parser("pack")
    p.add_argument("firmware")
    p.add_argument("--version", required=True)
    p.add_argument("--key")
    p.add_argument("--notes", default="")
    p.add_argument("--out", default="dist")
    p.add_argument("--check-key", metavar="HEADER",
                   help="firmware/include/release_key.h: stop if it is not the public half of the signing key")
    p.add_argument("--github", action="store_true", help="create the GitHub release with the gh CLI")
    args = ap.parse_args(argv)
    if args.cmd == "keygen":
        pem, c_array = generate_key(args.out)
        print(f"private key: {pem}  (keep it secret; never commit it)")
        print("public key for the firmware (put it in firmware/include/release_key.h):")
        print(c_array)
        return
    key = load_key(args.key)
    if args.check_key:
        check_key(key, args.check_key)
    manifest = pack(args.firmware, args.version, key, args.out, args.notes)
    print(f"packed {manifest['file']}  {manifest['size']} bytes  sha256 {manifest['sha256'][:16]}…")
    if args.github:
        out = Path(args.out)
        subprocess.run(["gh", "release", "create", f"v{manifest['version']}", str(out / manifest["file"]),
                        str(out / "manifest.json"), "--title", f"v{manifest['version']}",
                        "--notes", manifest["notes"] or f"Firmware {manifest['version']}"], check=True)


if __name__ == "__main__":
    main()
