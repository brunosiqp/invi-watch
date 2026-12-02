"""Tracing hook: one record per gateway run. Plug in your own sink.

The default writes JSON lines. A deployment can supply any object with the same shape
(a context manager yielding a Trace) to send runs to its own system.
"""

import json
import time
import uuid
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path


class Trace:
    def __init__(self, name, trigger, detail):
        self.id = uuid.uuid4().hex[:16]
        self.name, self.trigger, self.detail = name, trigger, detail
        self.started = datetime.now(timezone.utc).isoformat(timespec="seconds")
        self._t0 = time.perf_counter()
        self.inputs, self.steps, self.metrics, self.errors = {}, [], {}, []
        self.status, self.summary = None, None

    def input(self, name, value):
        self.inputs[name] = value

    def step(self, description, duration_ms=None, **data):
        self.steps.append({"description": description, "duration_ms": duration_ms, "data": data})

    def decision(self, description, rule):
        self.steps.append({"decision": description, "rule": rule})

    def metric(self, name, value):
        if isinstance(value, (int, float)) and not isinstance(value, bool):
            self.metrics[name] = value

    def error(self, exc, recoverable=True):
        self.errors.append({"type": type(exc).__name__, "message": str(exc),
                            "recoverable": recoverable})

    def finish(self, status, summary=None):
        self.status, self.summary = status, summary

    def as_dict(self):
        return {"id": self.id, "name": self.name, "trigger": self.trigger, "detail": self.detail,
                "started": self.started,
                "duration_s": round(time.perf_counter() - self._t0, 3),
                "inputs": self.inputs, "steps": self.steps, "metrics": self.metrics,
                "errors": self.errors, "status": self.status or "success", "summary": self.summary}


class JsonlTracer:
    def __init__(self, folder):
        self.path = Path(folder) / "traces.jsonl"

    @contextmanager
    def run(self, name, trigger="event", detail=None):
        trace = Trace(name, trigger, detail)
        try:
            yield trace
        except BaseException as exc:
            trace.error(exc, recoverable=False)
            trace.finish("failure", "uncaught exception")
            raise
        finally:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            with self.path.open("a", encoding="utf-8") as f:
                f.write(json.dumps(trace.as_dict(), ensure_ascii=False) + "\n")
