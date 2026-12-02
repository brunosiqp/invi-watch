"""Measure speech engines on this machine: STT time per utterance and TTS time per sentence.

Usage (needs `pip install .[voice]`):
  python tools/bench_voice.py --models tiny base small --voice vozes/pt_BR-faber-medium.onnx \
      --download-root modelos --phrases tools/phrases_pt.txt

Test audio is made with the Windows SAPI voice (so the STT test is not Piper reading to itself).
Synthetic speech is easier than a real microphone: treat these numbers as a best case.
"""

import argparse
import json
import re
import subprocess
import sys
import tempfile
import time
import unicodedata
import wave
from pathlib import Path


def normalize(text):
    text = unicodedata.normalize("NFKD", text.lower())
    text = "".join(c for c in text if not unicodedata.combining(c))
    return re.findall(r"[a-z0-9]+", text)


def word_error_rate(reference, hypothesis):
    ref, hyp = normalize(reference), normalize(hypothesis)
    prev = list(range(len(hyp) + 1))
    for i, r in enumerate(ref, 1):
        cur = [i]
        for j, h in enumerate(hyp, 1):
            cur.append(min(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (r != h)))
        prev = cur
    return prev[-1] / max(1, len(ref))


SAPI = """Add-Type -AssemblyName System.Speech
$s = New-Object System.Speech.Synthesis.SpeechSynthesizer
$s.SelectVoiceByHints('NotSet', 'NotSet', 0, [Globalization.CultureInfo]'pt-BR')
$f = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(16000, 'Sixteen', 'Mono')
$s.SetOutputToWaveFile('{wav}', $f)
$s.Speak([IO.File]::ReadAllText('{txt}', [Text.Encoding]::UTF8))
$s.Dispose()
"""


def sapi_wav(text, wav, folder):
    txt = folder / "frase.txt"
    txt.write_text(text, encoding="utf-8")
    subprocess.run(["powershell", "-NoProfile", "-Command",
                    SAPI.format(wav=wav, txt=txt)], check=True)


def duration(wav):
    with wave.open(str(wav)) as w:
        return w.getnframes() / w.getframerate()


def pcm_of(wav):
    from watchgw.voice import wav_to_pcm
    return wav_to_pcm(Path(wav).read_bytes())[0]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--models", nargs="+", default=["tiny", "base", "small"])
    parser.add_argument("--voice")
    parser.add_argument("--download-root")
    parser.add_argument("--phrases", type=Path, required=True)
    args = parser.parse_args()
    sys.stdout.reconfigure(encoding="utf-8")
    phrases = [p.strip() for p in args.phrases.read_text(encoding="utf-8").splitlines() if p.strip()]
    result = {"stt": [], "tts": []}

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        wavs = []
        for i, phrase in enumerate(phrases):
            wav = tmp / f"f{i}.wav"
            sapi_wav(phrase, wav, tmp)
            wavs.append((phrase, wav))

        from watchgw.voice import FasterWhisperSTT, PiperTTS
        for model in args.models:
            start = time.perf_counter()
            stt = FasterWhisperSTT(model, "pt", args.download_root)
            load = time.perf_counter() - start
            stt.transcribe(pcm_of(wavs[0][1]))  # warm-up, not counted
            times, wers, audio = [], [], 0.0
            for phrase, wav in wavs:
                start = time.perf_counter()
                text = stt.transcribe(pcm_of(wav))
                times.append(time.perf_counter() - start)
                wers.append(word_error_rate(phrase, text))
                audio += duration(wav)
            result["stt"].append({"model": model, "load_s": round(load, 1),
                                  "avg_s": round(sum(times) / len(times), 2),
                                  "real_time_factor": round(sum(times) / audio, 2),
                                  "wer": round(sum(wers) / len(wers), 3)})
        if args.voice:
            tts = PiperTTS(args.voice)
            tts.speak("aquecimento")
            for phrase in phrases:
                start = time.perf_counter()
                pcm = tts.speak(phrase)
                took = time.perf_counter() - start
                result["tts"].append({"engine": "piper", "chars": len(phrase),
                                      "synth_s": round(took, 2),
                                      "audio_s": round(len(pcm) / 2 / 16000, 2)})
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
