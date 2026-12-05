"""Pull the newest firmware release from GitHub into the folder the gateway serves.

  python tools/fetch_release.py OWNER/REPO --dest updates/            # public repo
  GITHUB_TOKEN=... python tools/fetch_release.py OWNER/REPO --dest updates/   # private repo

Run it by hand after a release, or from a scheduler (e.g. every 10 minutes). The gateway notices the
new manifest.json by itself, so nothing needs a restart. Only the standard library is used.

Safety: the sha256 and size in the manifest are checked here, and the gateway checks them again
before offering anything. The signature is checked by the WATCH, not by this script.
"""

import argparse
import hashlib
import json
import os
import sys
import urllib.request
from pathlib import Path

API = "https://api.github.com/repos/{repo}/releases/latest"


def _get(url, token=None, accept=None):
    req = urllib.request.Request(url, headers={"User-Agent": "invi-watch-fetch"})
    if token:
        req.add_header("Authorization", f"Bearer {token}")
    if accept:
        req.add_header("Accept", accept)
    with urllib.request.urlopen(req, timeout=60) as resp:
        return resp.read()


def install(manifest_bytes, fetch_asset, dest):
    """Write a release into `dest` if it is valid and newer than what is there.

    `fetch_asset(name) -> bytes` supplies the firmware file. Returns the version installed, or None
    when the release is already in place. The firmware file lands first and manifest.json last, so a
    gateway never sees a manifest that points at a missing file.
    """
    manifest = json.loads(manifest_bytes)
    blob = fetch_asset(manifest["file"])
    if len(blob) != int(manifest["size"]) or hashlib.sha256(blob).hexdigest() != manifest["sha256"].lower():
        raise ValueError("downloaded file does not match its manifest (size or sha256)")
    dest = Path(dest)
    dest.mkdir(parents=True, exist_ok=True)
    current = dest / "manifest.json"
    if current.exists():
        try:
            if json.loads(current.read_text(encoding="utf-8")) == manifest:
                return None
        except ValueError:
            pass
    tmp_bin = dest / (manifest["file"] + ".part")
    tmp_bin.write_bytes(blob)
    os.replace(tmp_bin, dest / manifest["file"])
    tmp = dest / "manifest.json.part"
    tmp.write_bytes(manifest_bytes)
    os.replace(tmp, current)
    return manifest["version"]


def fetch_latest(repo, dest, token=None):
    release = json.loads(_get(API.format(repo=repo), token, "application/vnd.github+json"))
    assets = {a["name"]: a for a in release.get("assets", [])}
    if "manifest.json" not in assets:
        raise RuntimeError(f"release {release.get('tag_name')} has no manifest.json asset")

    def download(name):
        if name not in assets:
            raise RuntimeError(f"release has no asset named {name}")
        return _get(assets[name]["url"], token, "application/octet-stream")

    return install(download("manifest.json"), download, dest)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("repo", help="OWNER/REPO that publishes the firmware releases")
    ap.add_argument("--dest", default="updates")
    args = ap.parse_args(argv)
    try:
        version = fetch_latest(args.repo, args.dest, os.environ.get("GITHUB_TOKEN"))
    except Exception as exc:  # noqa: BLE001 - a CLI: say what happened, exit non-zero
        sys.exit(f"fetch failed: {exc}")
    print(f"installed {version}" if version else "already up to date")


if __name__ == "__main__":
    main()
