# Security

This project handles voice audio and per-person credentials, so security reports are welcome.

Please report problems privately through GitHub's "Report a vulnerability" button on the
Security tab of this repository, not in a public issue.

What to know about the design (details in `docs/ARCHITECTURE.md`):

- The transport is TLS and the watch pins the gateway certificate.
- Tokens are stored only as SHA-256 hashes and can be revoked.
- Traces never contain what was said or answered.
- The reference server refuses to listen outside localhost without TLS when started through the
  deployment wrappers; the library itself does not enforce it, so keep it in mind when embedding.
- The firmware has not run on hardware yet. Treat `WatchIo` as unverified.
