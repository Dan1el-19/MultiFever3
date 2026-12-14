"""Tests of tools/mf3_session_metrics.py on synthetic driver lines."""

from __future__ import annotations

import datetime
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))

import mf3_session_metrics as metrics  # noqa: E402


def line(second, slot, event, rest="", run="V_x-1"):
    stamp = datetime.datetime(2026, 1, 1, 0, 0, 0) + datetime.timedelta(seconds=second)
    return (f"{stamp.isoformat()}.000Z pid={slot} auto tid=1: MF3AUTO run={run} slot={slot} "
            f"t={second}.0 ev={event} {rest}")


class SessionMetricsTest(unittest.TestCase):
    def setUp(self):
        lines = [line(0, 1, "MARK", "label=A"), line(0, 2, "MARK", "label=A")]
        for second in range(0, 21, 5):
            lines.append(line(second, 1, "HB", f"step=1 updates={second * 30} uc={100 + second * 5} tc={second}"))
            lines.append(line(second, 2, "HB", f"step=1 updates={second * 40} uc={100 + second * 6} tc={second}"))
        lines.append(line(21, 1, "HB", "step=1 updates=900 uc=n/a tc=n/a"))
        lines.append(line(0, 1, "HB", "step=1 updates=1 uc=1 tc=1", run="other-1"))
        self.slots = metrics.read_events(lines, "V_x")

    def test_rates_per_phase(self):
        [(label, _, upd, uc, tc)] = metrics.phases(self.slots[1])
        self.assertEqual(label, "A")
        self.assertAlmostEqual(upd, 30.0)
        self.assertAlmostEqual(uc, 5.0)
        self.assertAlmostEqual(tc, 1.0)

    def test_update_count_gap_grows_with_the_faster_instance(self):
        values = [value for _, value in metrics.update_count_gap(self.slots[1], self.slots[2])]
        self.assertEqual(values, sorted(values))
        self.assertAlmostEqual(values[-1], 20.0)


if __name__ == "__main__":
    unittest.main()
