"""End to end demo with real engines: simulated watch -> TLS server -> faster-whisper -> brain
-> Piper -> back to the watch. Prints where the time goes.

Usage: python tools/demo_e2e.py --voice voice.onnx --download-root models/ [--model base]
The "brain" here is a canned answer; plug your own assistant in real deployments.
"""

import argparse
import asyncio
import json
import ssl
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from bench_voice import sapi_wav  # noqa: E402
from make_dev_cert import make_cert  # noqa: E402
from watchgw.auth import TokenAuth  # noqa: E402
from watchgw.client import SimulatedWatch  # noqa: E402
from watchgw.gateway import BrainReply, Gateway  # noqa: E402
from watchgw.review import JsonlReviewQueue  # noqa: E402
from watchgw.server import WatchServer  # noqa: E402
from watchgw.trace import JsonlTracer  # noqa: E402
from watchgw.voice import FasterWhisperSTT, PiperTTS, wav_to_pcm  # noqa: E402

QUESTIONS = ["Qual é o prazo para cancelar uma nota fiscal eletrônica?",
             "A chave de acesso tem quantos dígitos?"]
ANSWER = "O prazo de cancelamento é de vinte e quatro horas após a autorização. Depois disso, use o evento de cancelamento."


async def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--voice", required=True)
    parser.add_argument("--download-root")
    parser.add_argument("--model", default="base")
    args = parser.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        stt = FasterWhisperSTT(args.model, "pt", args.download_root)
        tts = PiperTTS(args.voice)
        stt.transcribe(b"\x00\x00" * 16000)  # warm-up
        tts.speak("aquecimento")
        auth = TokenAuth()
        token = auth.add("person-demo")
        gateway = Gateway(stt, tts, lambda q: BrainReply(ANSWER, ["demo"]), auth,
                          JsonlTracer(tmp), JsonlReviewQueue(tmp))
        cert, key = make_cert(tmp / "certs")
        server_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        server_ctx.load_cert_chain(cert, key)
        server = WatchServer(gateway, auth)
        port = await server.start(ssl_context=server_ctx)

        watch = SimulatedWatch("127.0.0.1", port, "demo-watch", token,
                               ssl.create_default_context(cafile=str(cert)))
        await watch.connect()
        for question in QUESTIONS:
            wav = tmp / "q.wav"
            sapi_wav(question, wav, tmp)
            pcm, _ = wav_to_pcm(wav.read_bytes())
            start = time.perf_counter()
            answer = await watch.ask(pcm)
            total = time.perf_counter() - start
            print(f"\npergunta (áudio de {len(pcm) / 32000:.1f} s): {question}")
            print(f"resposta na tela: {answer.text}")
            print(f"áudio da resposta: {len(answer.audio) / 32000:.1f} s | tempo total: {total:.2f} s")
        await watch.close()
        await server.close()
        traces = [json.loads(x) for x in (tmp / "traces.jsonl").read_text(encoding="utf-8").splitlines()]
        print("\ntempos por etapa (ms):")
        for trace in traces:
            print("  ", {s["description"]: s["duration_ms"] for s in trace["steps"]},
                  f"status={trace['status']}")


asyncio.run(main())
