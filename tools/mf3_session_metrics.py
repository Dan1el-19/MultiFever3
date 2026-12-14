#!/usr/bin/env python3
"""Summarise the counters of a two-instance mf3_auto run from its bridge.log.

Usage: python tools/mf3_session_metrics.py <bridge.log> [--run <prefix>]

Reads the driver heartbeat lines (`ev=HB`: updates, uc = GameTime.updateCount, tc =
GameTime.tickCount) and the `ev=MARK` labels, and prints per instance and per phase
(the interval from one mark to the next): wall seconds and the rates of the three
counters. `upd/s` is the rate of the driver's update callback; that it follows the
frame rate is a hypothesis. For two instances it also prints the difference of
updateCount between them, sampled at the heartbeats of slot 2.
"""

import argparse
import bisect
import datetime
import re
import sys

LINE = re.compile(r"^(\S+Z) pid=(\d+) .*?MF3AUTO run=(\S+) slot=(\d+) t=\S+ ev=(\w+)(.*)$")
FIELD = re.compile(r"(\w+)=(\S+)")


def parse_time(text):
    return datetime.datetime.fromisoformat(text.replace("Z", "+00:00")).timestamp()


def read_events(lines, run_prefix=""):
    """Return {slot: [(wall_seconds, event, fields)]} for the lines of one run."""
    slots = {}
    for line in lines:
        match = LINE.match(line)
        if not match or not match.group(3).startswith(run_prefix):
            continue
        fields = dict(FIELD.findall(match.group(6)))
        slots.setdefault(int(match.group(4)), []).append(
            (parse_time(match.group(1)), match.group(5), fields))
    return slots


def heartbeats(events):
    """Heartbeats that carry the game counters: [(wall, updates, uc, tc)]."""
    out = []
    for wall, name, fields in events:
        if name != "HB" or not fields.get("uc", "").isdigit():
            continue
        out.append((wall, int(fields["updates"]), int(fields["uc"]), int(fields["tc"])))
    return out


def phases(events):
    """Rates between consecutive marks: [(label, seconds, upd/s, uc/s, tc/s)]."""
    marks = [(wall, fields.get("label", "?")) for wall, name, fields in events if name == "MARK"]
    beats = heartbeats(events)
    if events:
        marks.append((events[-1][0], "end"))
    out = []
    for (start, label), (stop, _) in zip(marks, marks[1:]):
        inside = [b for b in beats if start <= b[0] <= stop]
        if len(inside) < 2:
            continue
        first, last = inside[0], inside[-1]
        span = last[0] - first[0]
        if span <= 0:
            continue
        out.append((label, stop - start, (last[1] - first[1]) / span,
                    (last[2] - first[2]) / span, (last[3] - first[3]) / span))
    return out


def update_count_gap(first, second):
    """updateCount(slot 2) - updateCount(slot 1), slot 1 interpolated at slot 2's heartbeats."""
    a, b = heartbeats(first), heartbeats(second)
    times = [row[0] for row in a]
    out = []
    for wall, _, uc, _ in b:
        i = bisect.bisect_left(times, wall)
        if i == 0 or i >= len(a):
            continue
        t0, t1 = times[i - 1], times[i]
        share = (wall - t0) / (t1 - t0) if t1 > t0 else 0.0
        out.append((wall, uc - (a[i - 1][2] + share * (a[i][2] - a[i - 1][2]))))
    return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("log", nargs="+", help="bridge.log files (rotated first)")
    parser.add_argument("--run", default="", help="only driver lines of this run id prefix")
    args = parser.parse_args(argv)
    lines = []
    for path in args.log:
        with open(path, encoding="utf-8", errors="replace") as handle:
            lines.extend(handle.read().splitlines())
    slots = read_events(lines, args.run)
    if not slots:
        print("no driver lines found", file=sys.stderr)
        return 1
    for slot in sorted(slots):
        print(f"slot {slot}")
        print("  phase            seconds   upd/s    uc/s    tc/s")
        for label, seconds, upd, uc, tc in phases(slots[slot]):
            print(f"  {label:<16} {seconds:7.0f} {upd:7.1f} {uc:7.2f} {tc:7.2f}")
    if 1 in slots and 2 in slots:
        gap = update_count_gap(slots[1], slots[2])
        if gap:
            values = [value for _, value in gap]
            print(f"updateCount slot2-slot1: first {values[0]:.0f}, last {values[-1]:.0f}, "
                  f"min {min(values):.0f}, max {max(values):.0f} ({len(values)} samples)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
