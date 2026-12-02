"""Review queue: what people teach or rate by voice waits here for a human.

Nothing in this queue becomes knowledge on its own. Free text may contain personal or
customer data, so it lives only here, never in traces.
"""

import json
import threading
from datetime import datetime, timezone
from pathlib import Path

KINDS = ("teaching", "thumbs_up", "thumbs_down", "unanswered")


class JsonlReviewQueue:
    def __init__(self, folder):
        self.path = Path(folder) / "review_queue.jsonl"
        self._lock = threading.Lock()

    def add(self, kind, person, run_id, text=None):
        if kind not in KINDS:
            raise ValueError(f"unknown kind: {kind}")
        item = {"when": datetime.now(timezone.utc).isoformat(timespec="seconds"),
                "kind": kind, "person": person, "run_id": run_id,
                "text": text, "review": "pending"}
        with self._lock:
            self.path.parent.mkdir(parents=True, exist_ok=True)
            with self.path.open("a", encoding="utf-8") as f:
                f.write(json.dumps(item, ensure_ascii=False) + "\n")
        return item

    def pending(self):
        if not self.path.exists():
            return []
        lines = self.path.read_text(encoding="utf-8").splitlines()
        return [i for i in map(json.loads, filter(None, lines)) if i["review"] == "pending"]
