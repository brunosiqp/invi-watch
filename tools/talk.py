"""Talk to the gateway from your PC, like the watch will: push to talk, hear the answer.

  pip install .[mic]
  set WATCH_TOKEN=...                       (never pass the token on the command line)
  python tools/talk.py --port 8443 --cafile certs/gateway.pem
  python tools/talk.py --port 8443 --wav question.wav     (send a recording instead of the mic)
  python tools/talk.py --list-devices

Press Enter to start speaking, Enter again to stop. The answer is shown and played. Type
"+" or "-" after an answer to send a thumbs up or down. Ctrl+C quits.
"""

import argparse
import asyncio
import os
import ssl
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from watchgw.client import AccessDenied, SimulatedWatch  # noqa: E402
from watchgw.voice import RATE, resample, wav_to_pcm  # noqa: E402


def record(sd, np):
    frames = []
    input("Enter to start speaking... ")
    with sd.InputStream(samplerate=RATE, channels=1, dtype="int16",
                        callback=lambda data, n, t, s: frames.append(data.copy())):
        started = time.perf_counter()
        input("Speaking. Enter to stop... ")
    print(f"({time.perf_counter() - started:.1f} s recorded)")
    return np.concatenate(frames).tobytes() if frames else b""


def play(sd, np, pcm):
    if pcm:
        sd.play(np.frombuffer(pcm, dtype=np.int16), RATE)
        sd.wait()


async def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8443)
    parser.add_argument("--cafile", help="pinned gateway certificate (enables TLS)")
    parser.add_argument("--device-name", default="pc-microphone")
    parser.add_argument("--wav", type=Path, help="send this mono 16-bit WAV instead of the mic")
    parser.add_argument("--list-devices", action="store_true")
    args = parser.parse_args()

    if args.list_devices or not args.wav:
        import numpy as np
        import sounddevice as sd
    if args.list_devices:
        print(sd.query_devices())
        return
    token = os.environ.get("WATCH_TOKEN")
    if not token:
        sys.exit("Set the WATCH_TOKEN environment variable first.")

    context = ssl.create_default_context(cafile=args.cafile) if args.cafile else None
    watch = SimulatedWatch(args.host, args.port, args.device_name, token, context)
    await watch.connect()
    try:
        while True:
            if args.wav:
                pcm, rate = wav_to_pcm(args.wav.read_bytes())
                pcm = resample(pcm, rate)
            else:
                pcm = record(sd, np)
            if not pcm:
                continue
            start = time.perf_counter()
            try:
                answer = await watch.ask(pcm, timeout=300)
            except AccessDenied:
                sys.exit("Access denied: check WATCH_TOKEN.")
            took = time.perf_counter() - start
            print(f"\n[screen] {answer.text}\n[{took:.1f} s to the answer, "
                  f"{len(answer.audio) / 2 / RATE:.1f} s of audio]")
            if not args.wav:
                play(sd, np, answer.audio)
                rating = input("Rate (+ / - / Enter to skip): ").strip()
                if rating in ("+", "-"):
                    await watch.thumbs(rating == "+", answer.run_id)
            else:
                return
    except (KeyboardInterrupt, EOFError):
        pass
    finally:
        await watch.close()


if __name__ == "__main__":
    asyncio.run(main())
