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

- Transport: TLS, with the watch pinning the gateway certificate (no public CA involved).
- Identity: one token per person, stored only as a SHA-256 hash (`watchgw/auth.py`); revocable.
- Unauthenticated connections get one `ERROR` and are closed before any audio is accepted.
- Limits: 5 s to say HELLO, 30 s of audio per utterance, idle timeout. See PROTOCOL.md.
- Learning: human decisions are append-only; nothing is rewritten or deleted.

## Firmware layout

`firmware/lib/watchproto/` has no hardware or Arduino dependency: the frame codec and parser
(`protocol.h`) and the conversation state machine (`session.h`), which talks to hardware only
through the `Io` interface. `firmware/test/host/` tests them on a PC against golden bytes
generated from the Python protocol. Only `firmware/src/main.cpp` (the `WatchIo` class) is left
for the device.

## Latency budget (the main risk)

Measured on a laptop CPU, end to end through TLS with real engines: about 1.9 s for a 4 to 5 s
question (transcription about 1.35 s with `base`, synthesis the rest), before the brain answers.
The brain's time adds to that, so the brain should answer in seconds, with short answers and a
model already loaded.

## Open questions

- Trigger: touch, wake word or hardware button.
- Transport: raw TLS socket or WebSocket.
- Audio return: stream PCM chunks (lower latency) or one WAV.

## Spoken commands

Some utterances should not reach the brain. A Command(name, phrases, run) matches only when the whole utterance equals one of its phrases (lowercase, no accents or punctuation), so real questions are never hijacked. Built in: epeat (says the last answer again, kept in memory only). Plug your own through Gateway(commands=[...]), for example a status report. Commands are traced by name, never by what was said.

