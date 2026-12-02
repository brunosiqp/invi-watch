# invi-watch

An open, self-controlled voice system for the **LILYGO T-Watch Ultra** (ESP32-S3): we own the
firmware, the protocol and the gateway end to end, with no vendor cloud in the loop.

> Status: early. The gateway, protocol and voice benchmark work and are tested on a PC with a
> simulated watch. The firmware is a skeleton: the watch arrives in January 2027 and nothing
> in `firmware/` has run on hardware yet.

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

Docs: [architecture](docs/ARCHITECTURE.md) and [wire protocol](docs/PROTOCOL.md).

## Try it (no hardware)

```
python -m unittest discover -s tests -t .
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
