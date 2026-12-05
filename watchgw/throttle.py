"""Brute-force brake for the gateway: too many failed sign-ins from one address and that address is
locked out for a while. Tokens are long random strings, so guessing is hopeless anyway; this keeps
the noise (and the log, and the CPU) down once the gateway has a public address.

Per source address, in memory only: after `max_failures` failures inside `window` seconds the source
is refused for `lockout` seconds. A successful sign-in clears its record.
"""

import time


class FailureThrottle:
    def __init__(self, max_failures=5, window=60.0, lockout=300.0, max_sources=10000, clock=time.monotonic):
        self.max_failures, self.window, self.lockout = max_failures, window, lockout
        self.max_sources, self._clock = max_sources, clock
        self._failures = {}      # source -> [timestamps of recent failures]
        self._locked = {}        # source -> time the lockout ends

    def blocked(self, source):
        until = self._locked.get(source)
        if until is None:
            return False
        if self._clock() >= until:
            del self._locked[source]
            self._failures.pop(source, None)
            return False
        return True

    def failed(self, source):
        """Record a failure. Returns True when this one locks the source out."""
        now = self._clock()
        recent = [t for t in self._failures.get(source, ()) if now - t < self.window] + [now]
        self._failures[source] = recent
        if len(self._failures) > self.max_sources:
            self._prune(now)
        if len(recent) >= self.max_failures:
            self._locked[source] = now + self.lockout
            return True
        return False

    def ok(self, source):
        self._failures.pop(source, None)
        self._locked.pop(source, None)

    def _prune(self, now):
        for source in [s for s, ts in self._failures.items() if not ts or now - ts[-1] >= self.window]:
            if source not in self._locked:
                del self._failures[source]
        for source in list(self._failures):          # still too many (a flood): forget the oldest
            if len(self._failures) <= self.max_sources:
                break
            if source not in self._locked:
                del self._failures[source]
