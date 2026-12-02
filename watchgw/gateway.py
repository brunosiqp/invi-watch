"""Voice gateway: watch audio -> text -> your "brain" -> short text -> audio.

The gateway knows nothing about any specific assistant. You plug in four things:
- authenticate(credential) -> person id or None (never keep credentials here);
- brain(question) -> BrainReply (your assistant, RAG, LLM, anything);
- a tracer (see trace.py) and a review queue (see review.py).

Free text (what was said, what was answered) is never written to traces: only sizes,
decisions and metrics.
"""

import time
from dataclasses import dataclass, field

from watchgw.review import JsonlReviewQueue

SCREEN_LIMIT = 240  # characters that fit comfortably on the watch screen
TEACH_PREFIXES = ("ensina", "aprende", "anota que", "lembra que",  # pt-BR
                  "teach", "remember that", "note that")
MSG_DENIED = "Access denied."
MSG_NOT_UNDERSTOOD = "I did not catch that. Please repeat."
MSG_TEACHING_SAVED = "Noted. It will be reviewed."
MSG_BRAIN_DOWN = "I cannot reach the assistant right now."
MSG_STT_FAILED = "I could not process the audio. Please try again."


@dataclass
class BrainReply:
    text: str
    sources: list = field(default_factory=list)
    metrics: dict = field(default_factory=dict)


@dataclass
class Reply:
    ok: bool
    text: str
    audio: bytes
    run_id: str | None = None


def for_wrist(text, limit=SCREEN_LIMIT):
    """Short text for a small screen: collapse whitespace, cut at a sentence end if possible."""
    text = " ".join(text.split())
    if len(text) <= limit:
        return text
    cut = text[:limit]
    end = max(cut.rfind(". "), cut.rfind("? "), cut.rfind("! "))
    return cut[:end + 1] if end > limit // 2 else cut.rstrip() + "..."


class Gateway:
    def __init__(self, stt, tts, brain, authenticate, tracer, queue=None, queue_folder=None,
                 teach_prefixes=TEACH_PREFIXES):
        self.stt, self.tts, self.brain = stt, tts, brain
        self.authenticate, self.tracer = authenticate, tracer
        self.queue = queue or JsonlReviewQueue(queue_folder or ".")
        self.teach_prefixes = tuple(teach_prefixes)

    def _say(self, text, ok, trace):
        try:
            audio = self._timed(trace, "Reply synthesized", lambda: self.tts.speak(text),
                                lambda a: {"audio_bytes": len(a)})
        except Exception as exc:  # the text still reaches the screen without sound
            trace.error(exc)
            trace.finish("partial", "speech synthesis failed")
            return Reply(False, text, b"", trace.id)
        return Reply(ok, text, audio, trace.id)

    def handle(self, credential, audio, device="watch"):
        with self.tracer.run("handle_voice", "event", device) as trace:
            trace.input("stt", self.stt.name)
            trace.input("tts", self.tts.name)
            trace.input("audio_bytes", len(audio))
            person = self.authenticate(credential)
            if not person:
                trace.decision("Credential refused", "per_person_authentication")
                trace.finish("ignored", "access denied")
                return self._say(MSG_DENIED, False, trace)
            trace.input("person", person)

            try:
                question = self._timed(trace, "Speech transcribed",
                                       lambda: self.stt.transcribe(audio),
                                       lambda t: {"chars": len(t)})
            except Exception as exc:
                trace.error(exc)
                trace.finish("failure", "transcription failed")
                return self._say(MSG_STT_FAILED, False, trace)
            if not question:
                trace.decision("Empty speech", "ask_to_repeat")
                trace.finish("partial", "no text")
                return self._say(MSG_NOT_UNDERSTOOD, False, trace)

            if question.lower().startswith(self.teach_prefixes):
                self.queue.add("teaching", person, trace.id, question)
                trace.decision("Speech treated as teaching", "teaching_goes_to_review")
                return self._say(MSG_TEACHING_SAVED, True, trace)

            try:
                answer = self._timed(trace, "Brain answered", lambda: self.brain(question),
                                     lambda r: {"chars": len(r.text), "sources": len(r.sources)})
            except Exception as exc:
                trace.error(exc)
                trace.finish("failure", "brain unavailable")
                return self._say(MSG_BRAIN_DOWN, False, trace)
            for name, value in answer.metrics.items():
                trace.metric(name, value)
            if not answer.sources:
                self.queue.add("unanswered", person, trace.id, question)
                trace.decision("Answer without sources: question queued for review",
                               "no_source_becomes_pending")
            return self._say(for_wrist(answer.text), True, trace)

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
