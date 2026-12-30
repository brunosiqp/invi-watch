# Architecture

## Parts

| Part | Where | Job |
|---|---|---|
| Firmware | `firmware/` | Record audio, send frames, show text, play audio, send thumbs. |
| Protocol | `watchgw/protocol.py`, [PROTOCOL.md](PROTOCOL.md) | Small binary frames over a stream (TCP/TLS or WebSocket). |
| Gateway | `watchgw/gateway.py` | Authenticate, transcribe, call the brain, shorten, synthesize. |
| Voice engines | `watchgw/voice.py` | Swappable STT/TTS. Simulators for tests. |
| Review queue | `watchgw/review.py` | Teachings, thumbs and unanswered questions wait for a human. |
| Tracer | `watchgw/trace.py` | One record per run, no free text. Replaceable. |

## Decisions

1. **The watch runs no model.** Speech recognition and language models do not fit the device.
2. **We control the whole stack.** Own firmware (no vendor app or cloud), own protocol, own gateway.
3. **Assistant-agnostic gateway.** The brain is a function `question -> BrainReply`. A private
   deployment can wire in its own assistant without changing this repository.
4. **Per-person credentials.** The gateway asks `authenticate(credential)` for a person id and
   never stores credentials. Unknown credentials never reach the brain.
5. **Short answers.** The screen fits about 240 characters; the gateway cuts at a sentence end.
6. **Human review before learning.** The queue only holds pending items.
7. **No free text in traces.** Spoken text may contain personal or customer data.

## Security model

- Transport: always TLS. On the local network the watch pins the gateway certificate; through Cloudflare and
  for GitHub it checks the public certificate authorities.
- Nothing secret is compiled in: the firmware is public. Wi-Fi passwords and the token live only in the
  watch's flash, written over USB. Someone holding the watch could read them, so revoke the token if it is lost.
- Identity: one token per person, stored only as a SHA-256 hash (`watchgw/auth.py`); revocable.
- Unauthenticated connections get one `ERROR` and are closed before any audio is accepted.
- Limits: 5 s to say HELLO, 30 s of audio per utterance, idle timeout. See PROTOCOL.md.
- Learning: human decisions are append-only; nothing is rewritten or deleted.

## Firmware layout

| Folder | What | Checked by |
|---|---|---|
| `lib/watchproto` | frames, WebSocket, conversation (`session.h`), updates (`update.h`), navigation (`app.h`) | `tools/run_firmware_tests.py`, `tools/run_e2e_tests.py` |
| `lib/watchui` | drawing with LVGL | `tools/render_screens.py` writes a PNG of every screen |
| `src` | hardware: `main.cpp` (screen, touch, battery), `net.cpp` (Wi-Fi, gateway, GitHub), `audio.cpp`, `settings.cpp` (stored settings, USB console) | builds in CI; behaviour only on the device |

The libraries know nothing of Arduino, so the code tested on the PC is the code that runs on the watch.
Three tasks: the Arduino loop owns the screen and the I2C bus, `net` owns every connection, `player`
owns the speaker. They exchange a snapshot (network to screen) and commands (screen to network).

## Latency budget (the main risk)

Measured on a laptop CPU, end to end through TLS with real engines: about 1.9 s for a 4 to 5 s
question (transcription about 1.35 s with `base`, synthesis the rest), before the brain answers.
The brain's time adds to that, so the brain should answer in seconds, with short answers and a
model already loaded.

## Spoken commands

Some utterances should not reach the brain. A Command(name, phrases, run) matches only when the whole utterance equals one of its phrases (lowercase, no accents or punctuation), so real questions are never hijacked. Built in: `repeat` (says the last answer again, kept in memory only). Plug your own through Gateway(commands=[...]), for example a status report. Commands are traced by name, never by what was said.

