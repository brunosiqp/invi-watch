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

## Latency budget (the main risk)

Measured on a laptop CPU: STT about 2 s (`base`), TTS under 1 s. The brain's time adds to that,
so the brain should answer in seconds, with short answers and a model already loaded.

## Open questions

- Trigger: touch, wake word or hardware button.
- Transport: raw TLS socket or WebSocket.
- Audio return: stream PCM chunks (lower latency) or one WAV.
