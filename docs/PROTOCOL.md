# Wire protocol, version 1

A frame is `type (1 byte) | payload length (4 bytes, big endian) | payload`. Maximum payload:
256 KiB. Audio is PCM signed 16-bit little endian, 16 kHz, mono.

| Type | Id | Direction | Payload |
|---|---|---|---|
| HELLO | 1 | watch -> gateway | `device_id` NUL `credential` (utf-8) |
| AUDIO | 2 | watch -> gateway | one chunk of PCM |
| AUDIO_END | 3 | watch -> gateway | empty; the utterance is over |
| FEEDBACK | 4 | watch -> gateway | 1 byte (1 up, 0 down) + run id |
| TEXT | 5 | gateway -> watch | short answer for the screen (utf-8) |
| AUDIO_REPLY | 6 | gateway -> watch | one chunk of PCM |
| DONE | 7 | gateway -> watch | run id (utf-8) |
| ERROR | 8 | gateway -> watch | message (utf-8) |

Flow: `HELLO`, then `AUDIO`* and `AUDIO_END`; the gateway answers `TEXT`, `AUDIO_REPLY`* and
`DONE` (or `ERROR`). After `DONE`, the watch may send `FEEDBACK` with that run id.

Rules: unknown types and oversized payloads are protocol errors and close the connection.
The transport must be encrypted (TLS); the credential travels in `HELLO` only. The reference
implementation is `watchgw/protocol.py`.
