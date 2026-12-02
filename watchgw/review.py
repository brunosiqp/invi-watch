"""Review queue: what people teach or rate by voice waits here for a human.

Nothing in this queue becomes knowledge on its own. Free text may contain personal or
customer data, so it lives only here, never in traces.

Files are append-only: items go to review_queue.jsonl and human decisions to
review_decisions.jsonl. Nothing is ever rewritten or deleted.

CLI:  python -m watchgw.review FOLDER list
      python -m watchgw.review FOLDER approve|reject ID --reviewer NAME [--note TEXT] [--edit TEXT]
"""

import argparse
import json
import sys
import threading
import uuid
from datetime import datetime, timezone
from pathlib import Path

KINDS = ("teaching", "thumbs_up", "thumbs_down", "unanswered")
DECISIONS = ("approved", "rejected")


def _now():
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


def _read(path):
    if not path.exists():
        return []
    return [json.loads(x) for x in path.read_text(encoding="utf-8").splitlines() if x]


def _append(path, record):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("a", encoding="utf-8") as f:
        f.write(json.dumps(record, ensure_ascii=False) + "\n")


class JsonlReviewQueue:
    def __init__(self, folder):
        self.path = Path(folder) / "review_queue.jsonl"
        self.decisions_path = Path(folder) / "review_decisions.jsonl"
        self._lock = threading.Lock()

    def add(self, kind, person, run_id, text=None):
        if kind not in KINDS:
            raise ValueError(f"unknown kind: {kind}")
        item = {"id": uuid.uuid4().hex[:12], "when": _now(), "kind": kind, "person": person,
                "run_id": run_id, "text": text, "review": "pending"}
        with self._lock:
            _append(self.path, item)
        return item

    def items(self):
        return _read(self.path)

    def decisions(self):
        return {d["item_id"]: d for d in _read(self.decisions_path)}

    def pending(self):
        decided = self.decisions()
        return [i for i in self.items() if i["id"] not in decided]

    def decide(self, item_id, decision, reviewer, note=None, edited_text=None):
        if decision not in DECISIONS:
            raise ValueError(f"unknown decision: {decision}")
        with self._lock:
            if not any(i["id"] == item_id for i in self.items()):
                raise KeyError(item_id)
            if item_id in self.decisions():
                raise ValueError(f"item {item_id} was already decided")
            record = {"item_id": item_id, "decision": decision, "reviewer": reviewer,
                      "when": _now(), "note": note, "edited_text": edited_text}
            _append(self.decisions_path, record)
        return record

    def approved(self):
        """Approved items with the reviewer's text (edited if they edited it)."""
        decisions = self.decisions()
        out = []
        for item in self.items():
            d = decisions.get(item["id"])
            if d and d["decision"] == "approved":
                out.append({**item, "text": d["edited_text"] or item["text"],
                            "reviewer": d["reviewer"], "decided": d["when"]})
        return out


def main(argv=None):
    parser = argparse.ArgumentParser(prog="watchgw.review")
    parser.add_argument("folder")
    sub = parser.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list")
    for name in ("approve", "reject"):
        cmd = sub.add_parser(name)
        cmd.add_argument("id")
        cmd.add_argument("--reviewer", required=True)
        cmd.add_argument("--note")
        cmd.add_argument("--edit")
    args = parser.parse_args(argv)
    queue = JsonlReviewQueue(args.folder)
    if args.cmd == "list":
        for item in queue.pending():
            print(f"{item['id']}  {item['kind']:<14} {item['when']}  {item['text'] or ''}")
        return 0
    decision = "approved" if args.cmd == "approve" else "rejected"
    try:
        queue.decide(args.id, decision, args.reviewer, args.note, args.edit)
    except (KeyError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(f"{decision}: {args.id}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
