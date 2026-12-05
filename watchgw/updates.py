"""Over-the-air updates: the gateway offers the newest firmware to a watch that reports an older
version; the person taps on the watch, it downloads over the same authenticated TLS channel,
checks the hash and the signature, installs and reboots.

The gateway only serves files. The WATCH is the one that verifies the signature (with a public key
baked into its firmware), so a compromised gateway cannot push unsigned code.

Folder layout (written by tools/release.py or tools/fetch_release.py):
  manifest.json  {"version", "size", "sha256", "signature" (hex), "file", "notes"}
  <file>         the firmware image
"""

import hashlib
import json
import logging
import re
from dataclasses import dataclass
from pathlib import Path

log = logging.getLogger("watchgw")


def parse_version(text):
    """'v1.2.3' -> (1, 2, 3); anything else -> None."""
    m = re.fullmatch(r"v?(\d+)\.(\d+)\.(\d+)", (text or "").strip())
    return tuple(int(x) for x in m.groups()) if m else None


def signed_message(version, size, sha256_hex):
    """The exact bytes the release signature covers. The watch rebuilds this and verifies it."""
    return f"invi-watch-fw\n{version}\n{size}\n{sha256_hex}".encode()


@dataclass(frozen=True)
class Release:
    version: str
    size: int
    sha256: str
    signature: bytes
    notes: str
    path: Path


class UpdateStore:
    def __init__(self, folder):
        self.folder = Path(folder)
        self._cache = (None, None)  # (manifest mtime, Release or None)

    def latest(self):
        """The newest valid release, or None. Re-read when manifest.json changes, so a new release
        is picked up without restarting the gateway. A damaged release is never offered."""
        manifest = self.folder / "manifest.json"
        try:
            mtime = manifest.stat().st_mtime_ns
        except OSError:
            return None
        if self._cache[0] == mtime:
            return self._cache[1]
        release = self._load(manifest)
        self._cache = (mtime, release)
        return release

    def _load(self, manifest):
        try:
            data = json.loads(manifest.read_text(encoding="utf-8"))
            path = self.folder / data["file"]
            blob = path.read_bytes()
            release = Release(data["version"], int(data["size"]), data["sha256"].lower(),
                              bytes.fromhex(data["signature"]), data.get("notes", ""), path)
        except (OSError, KeyError, ValueError) as exc:
            log.warning("update manifest ignored: %s", exc)
            return None
        if parse_version(release.version) is None:
            log.warning("update manifest ignored: bad version %r", release.version)
            return None
        if len(blob) != release.size or hashlib.sha256(blob).hexdigest() != release.sha256:
            log.warning("update ignored: file does not match its manifest (size or sha256)")
            return None
        return release

    def offer_for(self, current_version):
        """The release to offer to a watch running `current_version`, or None."""
        release, have = self.latest(), parse_version(current_version)
        if release and have and parse_version(release.version) > have:
            return release
        return None

    @staticmethod
    def chunks(release, size):
        with release.path.open("rb") as f:
            while block := f.read(size):
                yield block
