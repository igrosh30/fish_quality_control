#!/usr/bin/env python3
"""display_debug.py - Jetson-side pump for the status/debug system.

Every --event-poll seconds (1 s) it checks the event log (data/events.jsonl) for
NEW lines, surviving rotation. It POSTs {"status": {...}|null, "events": [...]}
to the dashboard server:
  - at once when there are new events (real-time transitions on the page)
  - every --interval seconds (5 min) even without events: the heartbeat that
    keeps the page's "pump not reporting" banner off
Every POST carries the current snapshot (/dev/shm/fish_status.json); with
events it waits (max --snapshot-wait s) for a snapshot written AFTER them, so the
cards never show the state from before the transition the events report.

It must never crash, whatever happens to the files or the server:
  - snapshot missing / invalid JSON  -> "status": null, keep going
  - half-written or corrupt event line -> skipped
  - server unreachable -> events buffered (bounded), retried every --retry seconds

Usage:
    display_debug.py http://SERVER:8001/ingest
    display_debug.py http://127.0.0.1:8001/ingest --interval 1 --buffer 1000
"""

import argparse
import json
import os
import sys
import time
import urllib.request
import urllib.error
from collections import deque

STATUS_PATH = "/dev/shm/fish_status.json"
EVENTS_PATH = "/home/ciimar/fish_quality_control/data/events.jsonl"


class EventsReader:
    """Tail-follows a .jsonl file like `tail -f`, remembering how far it got.

    Rotation (file renamed to <path>.1, fresh file created) is detected by the
    inode changing; the tail of the old generation is drained from <path>.1
    before reading the new file, so no event is lost across a rotation.
    """

    def __init__(self, path):
        self.path = path
        self.ino = None     # inode of the generation we are currently reading
        self.offset = 0     # bytes of that generation already consumed

    def start_at_end(self):
        """Begin at the current end of file: old history is not re-sent when
        the pump (re)starts, exactly like `tail -f`."""
        try:
            st = os.stat(self.path)
            self.ino, self.offset = st.st_ino, st.st_size
        except OSError:
            self.ino, self.offset = None, 0

    def poll(self):
        """Return the list of parsed events appended since the last call."""
        raw = []
        try:
            st = os.stat(self.path)
        except OSError:
            return []          # no log file (yet): nothing to do

        if self.ino is not None and st.st_ino != self.ino:
            # rotation happened: our old generation now lives at <path>.1
            raw += self._read_from(self.path + ".1", self.offset)
            self.ino, self.offset = st.st_ino, 0

        if self.ino is None:   # the file appeared after start_at_end() failed
            self.ino, self.offset = st.st_ino, 0

        if st.st_size < self.offset:
            self.offset = 0    # file shrank under us: start over, don't crash

        raw += self._read_from(self.path, self.offset, remember=True)
        return self._parse(raw)

    def _read_from(self, path, start, remember=False):
        """Read complete lines from `start` to EOF. A trailing piece with no
        newline is a line still being written: leave it for the next poll."""
        try:
            with open(path, "rb") as f:
                f.seek(start)
                data = f.read()
        except OSError:
            return []
        end = data.rfind(b"\n")
        if end < 0:
            return []
        if remember:
            self.offset = start + end + 1
        return data[:end].split(b"\n")

    @staticmethod
    def _parse(raw_lines):
        out = []
        for line in raw_lines:
            line = line.strip()
            if not line:
                continue
            try:
                out.append(json.loads(line))
            except json.JSONDecodeError:
                pass           # corrupt line: skip it, never die for it
        return out


def read_status(path):
    """The snapshot, or None if it is missing or unparsable right now."""
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def wait_for_newer_snapshot(path, timeout_s):
    """The supervisor logs an event the moment it happens but rewrites the snapshot
    only once per second, so the snapshot on disk can still be from just BEFORE the
    event (page: event says CAPTURE, card still says WAIT_CYCLE_DONE). Wait until
    sup.seq changes: that snapshot was written after we saw the event, so after the
    event itself. Gives up after timeout_s (supervisor dead) and returns what is there."""
    first = read_status(path)
    seq0 = first.get("sup.seq") if isinstance(first, dict) else None
    if seq0 is None:
        return first                      # no usable snapshot: nothing to wait for
    end = time.monotonic() + timeout_s
    while time.monotonic() < end:
        time.sleep(0.1)
        st = read_status(path)
        if isinstance(st, dict) and st.get("sup.seq") != seq0:
            return st
    return read_status(path)


def post(url, payload, timeout_s,token):
    """True if the server accepted the payload."""
    body = json.dumps(payload).encode()
    req = urllib.request.Request(
        url, data=body, headers={"Content-Type": "application/json","Authorization": "Bearer " + token})
    try:
        with urllib.request.urlopen(req, timeout=timeout_s) as resp:
            return 200 <= resp.status < 300
    except urllib.error.HTTPError as e:          # server ANSWERED with 4xx/5xx: must come first (subclass of URLError)
        print("rejected: HTTP ", e.code, file=sys.stderr, flush=True)
        return False
    except (urllib.error.URLError, OSError, ValueError):   # no answer at all: DNS, refused, timeout, TLS
        return False    
    


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("url", help="ingest endpoint, e.g. https://debug.cliraquapilot.com/ingest")#change for /debug - add on the admin page!
    ap.add_argument("--status-file", default=STATUS_PATH)
    ap.add_argument("--events-file", default=EVENTS_PATH)
    ap.add_argument("--interval", type=float, default=300.0,
                    help="heartbeat: seconds between POSTs when no event happens")#sends each 5m
    ap.add_argument("--event-poll", type=float, default=1.0,
                    help="seconds between checks of the event log (new events are sent at once)")
    ap.add_argument("--retry", type=float, default=30.0,
                    help="seconds between attempts while the server is unreachable")
    ap.add_argument("--snapshot-wait", type=float, default=2.5,
                    help="max seconds to wait for a snapshot newer than a new event")
    ap.add_argument("--buffer", type=int, default=1000,
                    help="max events held while the server is unreachable (oldest dropped)")
    ap.add_argument("--timeout", type=float, default=3.0, help="POST timeout seconds")
    args = ap.parse_args()

    jetson_token = os.environ['JETSON_TOKEN']
    reader = EventsReader(args.events_file)
    reader.start_at_end()
    pending = deque(maxlen=args.buffer)
    server_ok = None   # tri-state so we only log when reachability CHANGES

    print("pumping", args.status_file, "+", args.events_file, "->", args.url, flush=True)

    next_heartbeat = time.monotonic()   # first POST right away
    next_retry = 0.0                    # while the server is down: earliest next attempt for events

    while True:
        try:
            fresh = reader.poll()
            pending.extend(fresh)

            now = time.monotonic()
            # Send when the heartbeat is due, or at once when events are waiting.
            # While the server is down, events wait for next_retry instead, so the
            # pump does not hammer a dead server (3 s timeout) every second.
            if now >= next_heartbeat or (pending and now >= next_retry):
                if fresh:      # a state just changed: send a snapshot that already shows it
                    status = wait_for_newer_snapshot(args.status_file, args.snapshot_wait)
                else:          # heartbeat or retry: the snapshot on disk is fine
                    status = read_status(args.status_file)
                batch = list(pending)
                ok = post(args.url, {"status": status, "events": batch}, args.timeout, jetson_token)
                if ok:
                    # drop exactly what was sent (single-threaded: nothing was
                    # appended between building the batch and here)
                    for _ in range(len(batch)):
                        pending.popleft()
                    next_heartbeat = now + args.interval   # any POST carries a snapshot: it IS a heartbeat
                    next_retry = 0.0
                else:
                    next_retry = now + args.retry
                    next_heartbeat = now + min(args.retry, args.interval)

                if ok != server_ok:   # log state changes only, not every failure
                    print("server reachable" if ok
                          else "server unreachable, buffering events", flush=True)
                    server_ok = ok
        except Exception as e:
            # belt and braces: one broken tick must never kill the pump
            print("tick failed:", repr(e), file=sys.stderr, flush=True)

        time.sleep(args.event_poll)


if __name__ == "__main__":
    main()
