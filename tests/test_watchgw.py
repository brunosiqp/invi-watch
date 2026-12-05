import json
import tempfile
import unittest
from pathlib import Path

from watchgw.gateway import BrainReply, Command, Gateway, SCREEN_LIMIT, for_wrist
from watchgw.protocol import (Frame, FrameType, ProtocolError, decode, encode, feedback, hello,
                              parse_feedback, parse_hello)
from watchgw.review import JsonlReviewQueue
from watchgw.trace import JsonlTracer
from watchgw.voice import TextSTT, TextTTS

SECRET = "Some Customer Ltd"


def authenticate(credential):
    return {"ok-token": "person-1"}.get(credential)


class GatewayTest(unittest.TestCase):
    def build(self, brain):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.queue = JsonlReviewQueue(self.folder)
        return Gateway(TextSTT(), TextTTS(), brain, authenticate, JsonlTracer(self.folder), self.queue)

    def traces(self):
        lines = (self.folder / "traces.jsonl").read_text(encoding="utf-8").splitlines()
        return [json.loads(x) for x in lines]

    def test_answer_with_source_and_no_free_text_in_trace(self):
        gw = self.build(lambda q: BrainReply(f"About {SECRET}.", ["doc"], {"total_s": 1.0}))
        reply = gw.handle("ok-token", f"what is it? {SECRET}".encode())
        self.assertTrue(reply.ok)
        self.assertEqual(self.queue.pending(), [])
        (trace,) = self.traces()
        self.assertEqual(trace["status"], "success")
        self.assertNotIn("Customer", json.dumps(trace))

    def test_bad_credential_never_calls_brain(self):
        calls = []
        gw = self.build(lambda q: calls.append(q))
        self.assertFalse(gw.handle("nope", b"hi").ok)
        self.assertEqual(calls, [])
        self.assertEqual(self.traces()[0]["status"], "ignored")

    def test_repeat_command_skips_brain_and_repeats_last_answer(self):
        calls = []

        def brain(q):
            calls.append(q)
            return BrainReply("First answer.", ["doc"], {})
        gw = self.build(brain)
        self.assertEqual(gw.handle("ok-token", b"Nothing before").text, "First answer.")
        again = gw.handle("ok-token", "Repete, por favor?".encode())
        self.assertEqual(again.text, "First answer.")  # not exact: falls to the brain
        self.assertEqual(len(calls), 2)
        again = gw.handle("ok-token", "Repete!".encode())
        self.assertEqual((again.text, len(calls)), ("First answer.", 2))

    def test_repeat_with_nothing_said_yet(self):
        gw = self.build(lambda q: self.fail("brain must not be called"))
        self.assertIn("nothing to repeat", gw.handle("ok-token", b"again").text.lower())

    def test_custom_command_runs_and_trace_has_no_text(self):
        gw = Gateway(TextSTT(), TextTTS(), lambda q: self.fail("brain"), authenticate,
                     JsonlTracer(self._folder()), JsonlReviewQueue(self.folder),
                     commands=[Command("status", ("qual o status", "status"), lambda person: "All green.")])
        self.assertEqual(gw.handle("ok-token", "Qual o status?".encode()).text, "All green.")
        self.assertNotIn("status?", json.dumps(self.traces()))

    def test_failing_command_does_not_crash(self):
        def boom(person):
            raise RuntimeError("x")
        gw = Gateway(TextSTT(), TextTTS(), lambda q: self.fail("brain"), authenticate,
                     JsonlTracer(self._folder()), JsonlReviewQueue(self.folder),
                     commands=[Command("status", ("status",), boom)])
        self.assertFalse(gw.handle("ok-token", b"status").ok)

    def _folder(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        return self.folder

    def test_teaching_is_queued_as_pending(self):
        calls = []
        gw = self.build(lambda q: calls.append(q))
        self.assertTrue(gw.handle("ok-token", b"teach that the deadline is 24h").ok)
        self.assertEqual(calls, [])
        (item,) = self.queue.pending()
        self.assertEqual((item["kind"], item["review"]), ("teaching", "pending"))

    def test_answer_without_source_is_queued(self):
        gw = self.build(lambda q: BrainReply("I do not know."))
        gw.handle("ok-token", b"new question")
        self.assertEqual(self.queue.pending()[0]["kind"], "unanswered")

    def test_brain_failure_is_handled_and_traced(self):
        def broken(_):
            raise ConnectionError("down")
        gw = self.build(broken)
        self.assertFalse(gw.handle("ok-token", b"question").ok)
        (trace,) = self.traces()
        self.assertEqual(trace["status"], "failure")
        self.assertEqual(trace["errors"][0]["type"], "ConnectionError")

    def test_engine_failures_never_escape(self):
        class BrokenSTT(TextSTT):
            def transcribe(self, pcm):
                raise RuntimeError("out of memory")

        class BrokenTTS(TextTTS):
            def speak(self, text):
                raise RuntimeError("voice failed")

        gw = self.build(lambda q: BrainReply("fine", ["d"]))
        gw.stt = BrokenSTT()
        reply = gw.handle("ok-token", b"question")
        self.assertFalse(reply.ok)
        self.assertEqual(self.traces()[-1]["errors"][0]["message"], "out of memory")
        gw.stt, gw.tts = TextSTT(), BrokenTTS()
        reply = gw.handle("ok-token", b"question")
        self.assertEqual((reply.text, reply.audio), ("fine", b""))  # text survives without sound
        self.assertEqual(self.traces()[-1]["status"], "partial")

    def test_empty_speech(self):
        gw = self.build(lambda q: BrainReply("x", ["d"]))
        self.assertFalse(gw.handle("ok-token", b"   ").ok)

    def test_thumbs(self):
        gw = self.build(lambda q: BrainReply("ok", ["d"]))
        reply = gw.handle("ok-token", b"question")
        self.assertTrue(gw.thumbs("ok-token", reply.run_id, False))
        self.assertFalse(gw.thumbs("nope", reply.run_id, True))
        self.assertEqual([i["kind"] for i in self.queue.pending()], ["thumbs_down"])

    def test_voice_speaks_the_start_and_points_to_the_screen(self):
        from watchgw.gateway import for_voice
        see = "The rest is on the screen."
        self.assertEqual(for_voice("Short answer.", see), "Short answer.")  # spoken whole
        long = "First sentence here. Second sentence here. " + "More words in a long tail. " * 10
        spoken = for_voice(long, see, limit=60)
        self.assertEqual(spoken, "First sentence here. Second sentence here. " + see)
        one_long = "word " * 80
        cut = for_voice(one_long, see, limit=40)
        self.assertTrue(cut.endswith("... " + see) and len(cut) < 40 + len(see) + 5)

    def test_gateway_speaks_less_than_it_shows(self):
        spoken = []

        class RecordingTTS(TextTTS):
            def speak(self, text):
                spoken.append(text)
                return super().speak(text)

        answer = "Sentence one is here. " * 8
        gw = self.build(lambda q: BrainReply(answer, ["d"]))
        gw.tts, gw.voice_limit = RecordingTTS(), 50
        reply = gw.handle("ok-token", b"question")
        self.assertGreater(len(reply.text), 100)           # screen has it all
        self.assertLess(len(spoken[0]), 80)                # voice does not
        self.assertTrue(spoken[0].endswith("The rest is on the screen."))
        self.assertTrue(any("shortened" in str(s.get("decision", "")) for s in self.traces()[-1]["steps"]))

    def test_for_wrist(self):
        short = for_wrist("A full sentence. " * 30)
        self.assertLessEqual(len(short), SCREEN_LIMIT)
        self.assertTrue(short.endswith("."))
        self.assertEqual(for_wrist("a\n\nb"), "a b")


class ProtocolTest(unittest.TestCase):
    def test_roundtrip_and_streaming(self):
        data = encode(hello("w1", "tok")) + encode(Frame(FrameType.AUDIO, b"\x01\x02")) + b"\x03"
        frame, rest = decode(data)
        self.assertEqual(parse_hello(frame), ("w1", "tok"))
        frame, rest = decode(rest)
        self.assertEqual(frame.payload, b"\x01\x02")
        self.assertEqual(decode(rest), (None, rest))  # incomplete header

    def test_incomplete_payload_waits(self):
        data = encode(Frame(FrameType.TEXT, b"hello"))
        self.assertEqual(decode(data[:-1]), (None, data[:-1]))

    def test_feedback(self):
        self.assertEqual(parse_feedback(feedback(True, "abc")), (True, "abc"))

    def test_rejects_unknown_type_and_huge_payload(self):
        with self.assertRaises(ProtocolError):
            decode(b"\x63\x00\x00\x00\x00")
        with self.assertRaises(ProtocolError):
            decode(b"\x02\xff\xff\xff\xff")
        with self.assertRaises(ProtocolError):
            parse_hello(Frame(FrameType.HELLO, b"no-separator"))


if __name__ == "__main__":
    unittest.main()
