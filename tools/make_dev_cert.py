"""Make a self-signed certificate for local development (needs the openssl command).

Usage: python tools/make_dev_cert.py certs/ [--host 127.0.0.1]
The watch pins this certificate (it trusts exactly this file), so no public CA is involved.
Never commit the .key file (the .gitignore already blocks it).
"""

import argparse
import subprocess
from pathlib import Path


def make_cert(folder, host="127.0.0.1", days=365):
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    cert, key = folder / "gateway.pem", folder / "gateway.key"
    san = f"IP:{host}" if host.replace(".", "").isdigit() else f"DNS:{host}"
    subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256",
                    "-days", str(days), "-subj", f"/CN={host}", "-addext",
                    f"subjectAltName={san}", "-keyout", str(key), "-out", str(cert)],
                   check=True, capture_output=True)
    return cert, key


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("folder")
    parser.add_argument("--host", default="127.0.0.1")
    args = parser.parse_args()
    cert, key = make_cert(args.folder, args.host)
    print(f"certificate: {cert}\nprivate key: {key}")
