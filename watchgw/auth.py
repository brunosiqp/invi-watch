"""Per-person credentials. Only SHA-256 hashes are stored, never the tokens.

Tokens are long random strings (not passwords chosen by people), so a fast hash is enough.
File format: {"<sha256 hex of token>": "<person id>"}. The file is read again whenever it changes, so a
new token works, and a revoked one stops working, without restarting the gateway.
"""

import hashlib
import json
import os
import secrets
from pathlib import Path


def hash_token(token):
    return hashlib.sha256(token.encode()).hexdigest()


def new_token():
    return secrets.token_urlsafe(32)


class TokenAuth:
    def __init__(self, hashes=None, path=None):
        self.path = Path(path) if path else None
        self.hashes = dict(hashes or {})
        self._seen = None
        self._refresh()

    def _refresh(self):
        if not self.path:
            return
        try:
            stamp = self.path.stat()
            stamp = (stamp.st_mtime_ns, stamp.st_size)
            if stamp != self._seen:
                self.hashes = json.loads(self.path.read_text(encoding="utf-8"))
                self._seen = stamp
        except FileNotFoundError:
            if self._seen:            # it was there and somebody deleted it: nobody has access
                self.hashes, self._seen = {}, None
        except ValueError:
            pass                      # being edited: keep what was valid until it is readable again

    def __call__(self, credential):
        self._refresh()
        return self.hashes.get(hash_token(credential or ""))

    def add(self, person):
        """Create a token for `person`. The token is returned once and never stored."""
        token = new_token()
        self.hashes[hash_token(token)] = person
        self._save()
        return token

    def revoke(self, person):
        self.hashes = {h: p for h, p in self.hashes.items() if p != person}
        self._save()

    def _save(self):
        if self.path:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            draft = self.path.with_suffix(".tmp")
            draft.write_text(json.dumps(self.hashes, indent=1), encoding="utf-8")
            os.replace(draft, self.path)  # a gateway reading right now never sees half a file
            stamp = self.path.stat()
            self._seen = (stamp.st_mtime_ns, stamp.st_size)
