# invi-watch

An open, self-controlled voice system for the **LILYGO T-Watch Ultra** (ESP32-S3): we own the
firmware, the protocol and the gateway end to end, with no vendor cloud in the loop.

> Status: the firmware is written, builds for the T-Watch Ultra and passes every test that can run
> without the watch, including its own code talking to the real gateway and installing a signed update.
> It has **not** run on the device yet: [first day with the watch](docs/BRING-UP.md) lists what only
> the hardware can prove.

| Part | State |
|---|---|
| Protocol, Python and C++ (byte-identical, checked against golden vectors) | Done, tested |
| TLS server, per-person tokens (hashed), limits and timeouts | Done, tested |
| Simulated watch client, real STT/TTS end to end | Done: about 1.9 s per question with speech only; 8 to 19 s with the real local assistant (the brain dominates) |
| Review queue with append-only decisions and CLI | Done, tested |
| Firmware protocol, conversation, navigation and update logic | Done, host tests |
| Firmware against the real gateway (TCP and WebSocket, signed update) | Done, `tools/run_e2e_tests.py` |
| Screens (LVGL) | Done, rendered on a PC with `tools/render_screens.py` |
| Hardware layer (screen, touch, mic, speaker, Wi-Fi, TLS, updates) | Screen, touch, mic, speaker, Wi-Fi and TLS to a public site work on the device; gateway and updates pending |
| iPhone notifications over Bluetooth, paired with a six-digit code | Paired with an iPhone 16e on the device |
| Desktop program: status, settings, tests and updates over USB (`tools/watch_app.py`) | Done, used with the real watch |
| Step counter, a picture of your own on the idle screen, red clock on low battery | Work on the device; step accuracy still to be measured |
| A sound of your own, played with the animation (WAV, MP3, FLAC or OGG) | Works on the device |
| Steps, distance, calories and workout minutes from the iPhone's Health app, through a shortcut ([docs/SAUDE-IPHONE.md](docs/SAUDE-IPHONE.md)) | Tested over the cable; with the iPhone pending |
| HTML animations of your own on the idle and low battery screens (`tools/watch_animation.py`) | Works on the device at about 24 frames per second |
| Battery and use diary, every 5 minutes for a week, drawn by the desktop program | Works on the device; a full day off the cable still to be read |
| Updates from GitHub Releases, asked on the watch | Written; signing and checks tested, install on the device pending |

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
python tools/run_e2e_tests.py --mbedtls ../mbedtls   # the firmware's code against the real gateway
pio run -d firmware                              # build for the watch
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
