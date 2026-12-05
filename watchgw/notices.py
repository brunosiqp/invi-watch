"""Notices: short alerts the gateway pushes to a watch without being asked (monitoring, etc.).

Anything can publish: a webhook, a poller, a script. The Notifier keeps a small backlog per
person so a watch that was offline gets the latest alerts when it reconnects.

Privacy: a notice is text the SOURCE already chose to show on a wrist. The gateway never writes
notice text to logs or traces, only counts.
"""

import threading
from collections import deque

INFO, WARNING, CRITICAL = 0, 1, 2
BACKLOG = 10  # per person; the oldest is dropped first


class Notifier:
    def __init__(self, backlog=BACKLOG):
        self._lock = threading.Lock()
        self._pending = {}   # person -> deque[(severity, text)]
        self._wakers = {}    # person -> list of callables (called from any thread)
        self._backlog = backlog

    def publish(self, person, text, severity=INFO):
        with self._lock:
            self._pending.setdefault(person, deque(maxlen=self._backlog)).append((severity, text))
            wakers = list(self._wakers.get(person, ()))
        for wake in wakers:
            wake()

    def take(self, person):
        """Next pending notice for `person` or None."""
        with self._lock:
            q = self._pending.get(person)
            return q.popleft() if q else None

    def put_back(self, person, notice):
        with self._lock:
            self._pending.setdefault(person, deque(maxlen=self._backlog)).appendleft(notice)

    def subscribe(self, person, wake):
        with self._lock:
            self._wakers.setdefault(person, []).append(wake)

    def unsubscribe(self, person, wake):
        with self._lock:
            if wake in self._wakers.get(person, []):
                self._wakers[person].remove(wake)
