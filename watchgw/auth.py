"""Per-person credentials. Only SHA-256 hashes are stored, never the tokens.

Tokens are long random strings (not passwords chosen by people), so a fast hash is enough.
File format: {"<sha256 hex of token>": "<person id>"}.
"""

import hashlib
import json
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
        if self.path and self.path.exists():
            self.hashes.update(json.loads(self.path.read_text(encoding="utf-8")))

    def __call__(self, credential):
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
            self.path.write_text(json.dumps(self.hashes, indent=1), encoding="utf-8")
