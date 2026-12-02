"""Speech engines. Swapping an engine is swapping one object.

`TextSTT` / `TextTTS` are simulators for tests (no microphone). `FasterWhisperSTT` and
`PiperTTS` are real engines behind optional dependencies (`pip install .[voice]`).
"""

import io
import wave
from typing import Protocol


class STT(Protocol):
    name: str

    def transcribe(self, audio: bytes) -> str: ...


class TTS(Protocol):
    name: str

    def speak(self, text: str) -> bytes: ...


class TextSTT:
    """Simulator: treats the bytes as UTF-8 text."""
    name = "text-stt"

    def transcribe(self, audio):
        return audio.decode("utf-8").strip()


class TextTTS:
    """Simulator: the 'audio' is the text itself."""
    name = "text-tts"

    def speak(self, text):
        return text.encode("utf-8")


def pcm_to_wav(pcm, rate=16000):
    out = io.BytesIO()
    with wave.open(out, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)
    return out.getvalue()


class FasterWhisperSTT:
    """Local speech-to-text on CPU. Input is WAV bytes (use pcm_to_wav for watch audio)."""

    def __init__(self, model="small", language="pt", download_root=None):
        from faster_whisper import WhisperModel
        self.name = f"faster-whisper-{model}"
        self.language = language
        self._model = WhisperModel(model, device="cpu", compute_type="int8",
                                   download_root=download_root)

    def transcribe(self, audio):
        import numpy as np
        with wave.open(io.BytesIO(audio)) as w:
            if (w.getnchannels(), w.getsampwidth(), w.getframerate()) != (1, 2, 16000):
                raise ValueError("expected WAV mono, 16-bit, 16 kHz")
            samples = np.frombuffer(w.readframes(w.getnframes()), dtype=np.int16)
        signal = samples.astype(np.float32) / 32768.0
        segments, _ = self._model.transcribe(signal, language=self.language,
                                             beam_size=1, vad_filter=True)
        return " ".join(s.text.strip() for s in segments).strip()


class PiperTTS:
    """Local text-to-speech. Returns WAV bytes."""

    def __init__(self, voice_path):
        from piper import PiperVoice
        self.name = "piper"
        self._voice = PiperVoice.load(voice_path)

    def speak(self, text):
        out = io.BytesIO()
        with wave.open(out, "wb") as w:
            self._voice.synthesize_wav(text, w)
        return out.getvalue()
