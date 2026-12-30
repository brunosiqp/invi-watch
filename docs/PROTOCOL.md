# Wire protocol, version 1

A frame is `type (1 byte) | payload length (4 bytes, big endian) | payload`. Maximum payload:
256 KiB. Audio is PCM signed 16-bit little endian, 16 kHz, mono.

| Type | Id | Direction | Payload |
|---|---|---|---|
| HELLO | 1 | watch -> gateway | `device_id` NUL `credential` [NUL `firmware version`] (utf-8). The version is optional; with it the gateway can offer an update |
| AUDIO | 2 | watch -> gateway | one chunk of PCM |
| AUDIO_END | 3 | watch -> gateway | empty; the utterance is over |
| FEEDBACK | 4 | watch -> gateway | 1 byte (1 up, 0 down) + run id |
| TEXT | 5 | gateway -> watch | short answer for the screen (utf-8) |
| AUDIO_REPLY | 6 | gateway -> watch | one chunk of PCM |
| DONE | 7 | gateway -> watch | run id (utf-8) |
| ERROR | 8 | gateway -> watch | message (utf-8) |
| NOTICE | 9 | gateway -> watch | 1 byte severity (0 info, 1 warning, 2 critical) + text. Valid in any state; never changes the conversation |
| UPDATE_OFFER | 10 | gateway -> watch | `version` NUL `size` NUL `sha256 hex` NUL `notes` (utf-8). Only to a watch that reported an older version |
| UPDATE_ACCEPT | 11 | watch -> gateway | the version the person agreed to install |
| UPDATE_CHUNK | 12 | gateway -> watch | firmware bytes, at most 8,192 per frame |
| UPDATE_END | 13 | gateway -> watch | the release signature (ECDSA P-256, DER) |
| UPDATE_RESULT | 14 | watch -> gateway | 1 byte (1 installed, 0 failed) + version or reason |
| PING | 15 | watch -> gateway, echoed back | empty. Proves the link is alive and resets the idle timeout |

Updates (`docs/UPDATES.md`): `UPDATE_OFFER`, the person taps, `UPDATE_ACCEPT`, `UPDATE_CHUNK`*,
`UPDATE_END`, then the watch checks size, SHA-256 and the signature itself, installs, sends
`UPDATE_RESULT` and reboots. The gateway only serves files.

Flow: `HELLO`, then `AUDIO`* and `AUDIO_END`; the gateway answers `TEXT`, `AUDIO_REPLY`* and
`DONE` (or `ERROR`). After `DONE`, the watch may send `FEEDBACK` with that run id.

Keeping the link: the watch sends `PING` right after `HELLO` (the echo tells it the credential was
accepted) and then every 45 s while idle. If nothing at all arrives for 100 s it drops the connection and
connects again. After an `ERROR` before that first echo it waits 2 minutes, so it never locks itself out.

Limits the reference server enforces (and the firmware relies on): `HELLO` within 5 s of
connecting, an utterance of at most 30 s of audio (960,000 bytes), idle connections closed after
120 s, and answer audio sent in `AUDIO_REPLY` chunks of at most 8,192 bytes (so the watch needs
only a small receive buffer). The firmware records at most 15 s per utterance.

Rules: unknown types and oversized payloads are protocol errors and close the connection.
The transport must be encrypted (TLS); the credential travels in `HELLO` only. The reference
implementation is `watchgw/protocol.py`.
