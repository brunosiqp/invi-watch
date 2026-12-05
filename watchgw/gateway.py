"""Voice gateway: watch audio -> text -> your "brain" -> short text -> audio.

The gateway knows nothing about any specific assistant. You plug in four things:
- authenticate(credential) -> person id or None (never keep credentials here);
- brain(question) -> BrainReply (your assistant, RAG, LLM, anything);
- a tracer and a review queue (see trace.py and review.py).

The screen gets the answer in full (up to SCREEN_LIMIT characters); the voice gets only its
first sentences (up to VOICE_LIMIT) and says the rest is on screen. Listening is slow.

Free text (what was said, what was answered) is never written to traces: only sizes,
decisions and metrics.
"""

import re
import time
import unicodedata
from dataclasses import dataclass, field

from watchgw.review import JsonlReviewQueue

SCREEN_LIMIT = 240  # characters that fit comfortably on the watch screen
VOICE_LIMIT = 160   # characters worth listening to (about 10 s of speech)
TEACH_PREFIXES = ("ensina", "aprende", "anota que", "lembra que",  # pt-BR
                  "teach", "remember that", "note that")


REPEAT_PHRASES = ("repete", "repita", "repete isso", "de novo", "fala de novo",  # pt-BR
                  "repeat", "say that again", "again")


@dataclass(frozen=True)
class Command:
    """A spoken command that skips the brain. It only matches when the WHOLE utterance equals
    one of `phrases` (after lowercasing and dropping accents and punctuation), so a real
    question that merely contains the word is never hijacked.
    run(person) -> text to show and speak; it must not keep what was said."""
    name: str
    phrases: tuple
    run: object


def _normalize(text):
    text = unicodedata.normalize("NFKD", text.lower())
    text = "".join(c for c in text if not unicodedata.combining(c))
    return " ".join(re.sub(r"[^\w\s]", " ", text).split())


@dataclass(frozen=True)
class Messages:
    """What the watch says on its own. Replace with your language."""
    denied: str = "Access denied."
    not_understood: str = "I did not catch that. Please repeat."
    teaching_saved: str = "Noted. It will be reviewed."
    brain_down: str = "I cannot reach the assistant right now."
    stt_failed: str = "I could not process the audio. Please try again."
    see_screen: str = "The rest is on the screen."
    nothing_to_repeat: str = "There is nothing to repeat yet."


PT_BR = Messages(
    denied="Acesso negado.",
    not_understood="Não entendi. Pode repetir?",
    teaching_saved="Anotado. Vai para revisão.",
    brain_down="Estou sem conexão com o assistente agora.",
    stt_failed="Não consegui processar o áudio. Tente de novo.",
    see_screen="O resto está na tela.",
    nothing_to_repeat="Ainda não tem nada para repetir.",
)


@dataclass
class BrainReply:
    text: str
    sources: list = field(default_factory=list)
    metrics: dict = field(default_factory=dict)


@dataclass
class Reply:
    ok: bool
    text: str          # what goes on the screen
    audio: bytes       # what is spoken (may be shorter than the text)
    run_id: str | None = None


def _collapse(text):
    return " ".join(text.split())


def for_wrist(text, limit=SCREEN_LIMIT):
    """Short text for a small screen: collapse whitespace, cut at a sentence end if possible."""
    text = _collapse(text)
    if len(text) <= limit:
        return text
    cut = text[:limit]
    end = max(cut.rfind(". "), cut.rfind("? "), cut.rfind("! "))
    return cut[:end + 1] if end > limit // 2 else cut.rstrip() + "..."


def for_voice(text, see_screen, limit=VOICE_LIMIT):
    """What to say out loud: the first whole sentences that fit in `limit`, then a pointer to
    the screen. Short answers are spoken in full."""
    text = _collapse(text)
    if len(text) <= limit:
        return text
    spoken = ""
    for sentence in re.split(r"(?<=[.!?])\s+", text):
        candidate = f"{spoken} {sentence}".strip()
        if len(candidate) > limit:
            break
        spoken = candidate
    if not spoken:  # one very long sentence: cut it
        spoken = text[:limit].rsplit(" ", 1)[0].rstrip(",;:") + "..."
    return f"{spoken} {see_screen}"


class Gateway:
    def __init__(self, stt, tts, brain, authenticate, tracer, queue=None, queue_folder=None,
                 teach_prefixes=TEACH_PREFIXES, messages=Messages(), voice_limit=VOICE_LIMIT,
                 commands=()):
        self.stt, self.tts, self.brain = stt, tts, brain
        self.authenticate, self.tracer = authenticate, tracer
        self.queue = queue or JsonlReviewQueue(queue_folder or ".")
        self.teach_prefixes = tuple(teach_prefixes)
        self.messages, self.voice_limit = messages, voice_limit
        self._last = {}  # person -> last text shown (memory only, never written down)
        self._commands = [Command("repeat", REPEAT_PHRASES, self._repeat)] + list(commands)
        self._phrases = {_normalize(ph): c for c in self._commands for ph in c.phrases}

    def _repeat(self, person):
        return self._last.get(person) or self.messages.nothing_to_repeat

    def _say(self, text, ok, trace, spoken=None):
        spoken = spoken if spoken is not None else text
        try:
            audio = self._timed(trace, "Reply synthesized", lambda: self.tts.speak(spoken),
                                lambda a: {"audio_bytes": len(a), "spoken_chars": len(spoken)})
        except Exception as exc:  # the text still reaches the screen without sound
            trace.error(exc)
            trace.finish("partial", "speech synthesis failed")
            return Reply(False, text, b"", trace.id)
        return Reply(ok, text, audio, trace.id)

    def handle(self, credential, audio, device="watch"):
        m = self.messages
        with self.tracer.run("handle_voice", "event", device) as trace:
            trace.input("stt", self.stt.name)
            trace.input("tts", self.tts.name)
            trace.input("audio_bytes", len(audio))
            person = self.authenticate(credential)
            if not person:
                trace.decision("Credential refused", "per_person_authentication")
                trace.finish("ignored", "access denied")
                return self._say(m.denied, False, trace)
            trace.input("person", person)

            try:
                question = self._timed(trace, "Speech transcribed",
                                       lambda: self.stt.transcribe(audio),
                                       lambda t: {"chars": len(t)})
            except Exception as exc:
                trace.error(exc)
                trace.finish("failure", "transcription failed")
                return self._say(m.stt_failed, False, trace)
            if not question:
                trace.decision("Empty speech", "ask_to_repeat")
                trace.finish("partial", "no text")
                return self._say(m.not_understood, False, trace)

            command = self._phrases.get(_normalize(question))
            if command:
                trace.decision("Spoken command: " + command.name, "command_skips_brain")
                try:
                    text = for_wrist(command.run(person))
                except Exception as exc:
                    trace.error(exc)
                    trace.finish("failure", "command failed")
                    return self._say(m.brain_down, False, trace)
                if command.name != "repeat":
                    self._last[person] = text
                return self._say(text, True, trace, for_voice(text, m.see_screen, self.voice_limit))

            if question.lower().startswith(self.teach_prefixes):
                self.queue.add("teaching", person, trace.id, question)
                trace.decision("Speech treated as teaching", "teaching_goes_to_review")
                return self._say(m.teaching_saved, True, trace)

            try:
                answer = self._timed(trace, "Brain answered", lambda: self.brain(question),
                                     lambda r: {"chars": len(r.text), "sources": len(r.sources)})
            except Exception as exc:
                trace.error(exc)
                trace.finish("failure", "brain unavailable")
                return self._say(m.brain_down, False, trace)
            for name, value in answer.metrics.items():
                trace.metric(name, value)
            if not answer.sources:
                self.queue.add("unanswered", person, trace.id, question)
                trace.decision("Answer without sources: question queued for review",
                               "no_source_becomes_pending")
            screen = for_wrist(answer.text)
            self._last[person] = screen
            spoken = for_voice(screen, m.see_screen, self.voice_limit)
            if spoken != screen:
                trace.decision("Spoken answer shortened", "voice_speaks_first_sentences")
            return self._say(screen, True, trace, spoken)

    @staticmethod
    def _timed(trace, description, call, data):
        start = time.perf_counter()
        result = call()
        trace.step(description, int((time.perf_counter() - start) * 1000), **data(result))
        return result

    def thumbs(self, credential, run_id, positive):
        person = self.authenticate(credential)
        if not person:
            return False
        self.queue.add("thumbs_up" if positive else "thumbs_down", person, run_id)
        return True
