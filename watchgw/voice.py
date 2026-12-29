"""Speech engines. Swapping an engine is swapping one object.

Audio contract everywhere: PCM signed 16-bit little endian, 16 kHz, mono (what the watch sends
and plays). `TextSTT` / `TextTTS` are simulators for tests (no microphone). `FasterWhisperSTT`
and `PiperTTS` are real engines behind optional dependencies (`pip install .[voice]`).
"""

import io
import wave
from typing import Protocol

RATE = 16000


class STT(Protocol):
    name: str

    def transcribe(self, pcm: bytes) -> str: ...


class TTS(Protocol):
    name: str

    def speak(self, text: str) -> bytes: ...


class TextSTT:
    """Simulator: the 'audio' is UTF-8 text."""
    name = "text-stt"

    def transcribe(self, pcm):
        return pcm.decode("utf-8").strip()


class TextTTS:
    """Simulator: the 'audio' is the text itself."""
    name = "text-tts"

    def speak(self, text):
        return text.encode("utf-8")


def pcm_to_wav(pcm, rate=RATE):
    out = io.BytesIO()
    with wave.open(out, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)
    return out.getvalue()


def wav_to_pcm(wav_bytes):
    """Read a mono 16-bit WAV and return (pcm, rate)."""
    with wave.open(io.BytesIO(wav_bytes)) as w:
        if (w.getnchannels(), w.getsampwidth()) != (1, 2):
            raise ValueError("expected mono 16-bit WAV")
        return w.readframes(w.getnframes()), w.getframerate()


def resample(pcm, src_rate, dst_rate=RATE):
    """Linear-interpolation resampling of s16le mono PCM (good enough for speech)."""
    if src_rate == dst_rate or not pcm:
        return pcm
    import numpy as np
    samples = np.frombuffer(pcm, dtype=np.int16).astype(np.float32)
    n = max(1, int(len(samples) * dst_rate / src_rate))
    positions = np.linspace(0, len(samples) - 1, n)
    return np.interp(positions, np.arange(len(samples)), samples).astype(np.int16).tobytes()


class FasterWhisperSTT:
    """Local speech-to-text on CPU."""

    def __init__(self, model="base", language="pt", download_root=None, vocabulary=()):
        """`vocabulary`: names and terms the model should expect (product names, acronyms).
        Without it, unknown names get heard as common words."""
        from faster_whisper import WhisperModel
        name = str(model).replace("\\", "/").rstrip("/").rsplit("/", 1)[-1]  # a local folder is accepted too
        self.name = name if name.startswith("faster-whisper") else f"faster-whisper-{name}"
        self.language = language
        self.hotwords = " ".join(vocabulary) or None
        self._model = WhisperModel(model, device="cpu", compute_type="int8",
                                   download_root=download_root)

    def transcribe(self, pcm):
        import numpy as np
        signal = np.frombuffer(pcm, dtype=np.int16).astype(np.float32) / 32768.0
        segments, _ = self._model.transcribe(signal, language=self.language, beam_size=1,
                                             vad_filter=True, hotwords=self.hotwords)
        return " ".join(s.text.strip() for s in segments).strip()


class PiperTTS:
    """Local text-to-speech. Returns 16 kHz mono PCM."""

    def __init__(self, voice_path):
        from piper import PiperVoice
        self.name = "piper"
        self._voice = PiperVoice.load(voice_path)

    def speak(self, text):
        out = io.BytesIO()
        with wave.open(out, "wb") as w:
            self._voice.synthesize_wav(text, w)
        pcm, rate = wav_to_pcm(out.getvalue())
        return resample(pcm, rate)
