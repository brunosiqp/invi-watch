# invi-watch

An open, self-controlled voice system for the **LILYGO T-Watch Ultra** (ESP32-S3): we own the
firmware, the protocol and the gateway end to end, with no vendor cloud in the loop.

> Status: everything that does not need the watch works and is tested on a PC: protocol,
> TLS server, per-person auth, real speech engines, review queue, and the firmware's protocol
> and conversation logic (built and tested on the host). What has **not** run yet is anything
> that touches the watch hardware (`WatchIo` in `firmware/src/main.cpp`): the T-Watch Ultra
> arrives in January 2027.

| Part | State |
|---|---|
| Protocol, Python and C++ (byte-identical, checked against golden vectors) | Done, tested |
| TLS server, per-person tokens (hashed), limits and timeouts | Done, tested |
| Simulated watch client, real STT/TTS end to end | Done: about 1.9 s per question with speech only; 8 to 19 s with the real local assistant (the brain dominates) |
| Review queue with append-only decisions and CLI | Done, tested |
| Firmware protocol and conversation state machine | Done, host tests only |
| Firmware hardware layer (mic, speaker, display, Wi-Fi/TLS) | Not started: needs the device |

## How it works

```
Watch (ESP32-S3)            Gateway (your PC / server)               Your "brain"
 mic -> PCM audio  --Wi-Fi-->  authenticate -> STT -> intent -> brain(question)
 screen + speaker  <-------  short text + spoken audio (TTS) <--- any assistant / LLM / RAG
```

- **The watch is dumb on purpose.** It records, sends, shows text, plays audio and sends a
  thumbs up or down. No model, no secrets beyond its own per-person credential.
- **The gateway (`watchgw/`) is assistant-agnostic.** You plug in `authenticate`, `brain`, a
  tracer and a review queue. Speech engines are swappable (faster-whisper, Piper, or your own).
- **Learning is reviewed by humans.** What a person teaches by voice, thumbs and unanswered
  questions go to a review queue. Nothing becomes knowledge on its own.
- **Privacy by default.** Traces hold sizes, decisions and metrics, never what was said.

Docs: [install](docs/INSTALL.md), [updates over the air](docs/UPDATES.md), [with an iPhone](docs/IPHONE.md), [through Cloudflare](docs/CLOUDFLARE.md), [architecture](docs/ARCHITECTURE.md), [wire protocol](docs/PROTOCOL.md), the [screen design](design/watch-ui.html) and the
[first day with the watch](docs/BRING-UP.md).

## Try it (no hardware)

```
python -m unittest discover -s tests -t .
python tools/run_firmware_tests.py --cxx g++     # C++ host tests (any C++11 compiler)
python tools/make_dev_cert.py certs/             # self-signed certificate the watch will pin
python -m watchgw.review DATA_DIR list           # review what people taught by voice
```

Talk to the gateway with your own voice from the PC (push to talk, `pip install .[mic]`):

```
python tools/talk.py --port 8443 --cafile certs/gateway.pem
```

End to end with real engines (watch simulator -> TLS -> faster-whisper -> Piper):

```
python tools/demo_e2e.py --voice voice.onnx --download-root models/
```

Measure speech engines on your machine (needs `pip install .[voice]`):

```
python tools/bench_voice.py --models tiny base small --voice path/to/voice.onnx --phrases tools/phrases_pt.txt
```

Measured on a 2024 laptop CPU (no GPU), Brazilian Portuguese, 5 synthetic phrases (a best
case, real microphones are harder): `base` transcribed in about 2 s with 9% word error;
`tiny` was faster (1 s) but worse (15%); `small` was too slow for conversation
(real-time factor 1.08). Piper synthesized about 3 s of speech in 0.3 to 0.8 s.

## Portugues

Sistema aberto e controlado por nos para o smartwatch LILYGO T-Watch Ultra: firmware,
protocolo e gateway proprios, sem nuvem do fabricante. O relogio so grava audio e mostra e toca
a resposta; fala e entendimento rodam no gateway, que aceita qualquer "cerebro" (assistente,
LLM, RAG). O que a pessoa ensina por voz vai para uma fila de revisao humana. A integracao
com o assistente da empresa fica em um repositorio privado separado.

## License

MIT, see [LICENSE](LICENSE).
