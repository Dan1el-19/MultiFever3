"""Tests of tools/mf3_v1_report.py on synthetic logs (D-159).

Run from the repository root: python3 -I -m unittest discover -s tests/tools -v
No dependencies. The log lines follow game_bridge/src/dllmain.cpp (bridge.log prefix),
game_bridge/src/sync_runtime.cpp (sync lines) and tools/auto/driver/mf3_auto_driver.lua (MF3AUTO).
"""

from __future__ import annotations

import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import mf3_v1_report as rep  # noqa: E402

HOST, JOIN = 4100, 4200


def stamp(sec: float) -> str:
    whole = int(sec)
    ms = int(round((sec - whole) * 1000))
    return f"2026-12-13T10:{whole // 60:02d}:{whole % 60:02d}.{ms:03d}Z"


def entry(sec: float, pid: int, text: str) -> str:
    return f"{stamp(sec)} pid={pid} {text}"


def hb_lines(slot: int, start: float, stop: float, ups: float, sim: float, sp: str = "1",
             uc0: int = 0, upd0: int = 0) -> list[str]:
    out = []
    t = start
    while t <= stop + 1e-9:
        updates = upd0 + int(round(ups * (t - start)))
        uc = uc0 + int(round(sim * (t - start)))
        out.append(f"MF3AUTO run=r slot={slot} t={t:.1f} ev=HB step=3 updates={updates} uc={uc} "
                   f"tc={uc + 5} sp={sp}")
        t += 5.0
    return out


def driver_text(fast: bool) -> list[str]:
    """Two instances: P1_1x from 0 to 60 s, P2_4x from 60 to 120 s."""
    lines = []
    for slot in (1, 2):
        ups = 40.0 if fast else 30.0
        lines.append(f"MF3AUTO run=r slot={slot} t=0.0 ev=MARK label=P1_1x")
        lines += hb_lines(slot, 0.0, 55.0, ups, 5.0 if fast else 4.4)
        lines.append(f"MF3AUTO run=r slot={slot} t=60.0 ev=SPEED speed=4 ok=true err=-")
        lines.append(f"MF3AUTO run=r slot={slot} t=60.0 ev=MARK label=P2_4x")
        lines += hb_lines(slot, 60.0, 120.0, ups / 2, 20.0 if fast else 9.0, sp="4", uc0=300,
                          upd0=int(ups * 60))
        lines.append(f"MF3AUTO run=r slot={slot} t=121.0 ev=END result=ok")
    return lines


def session_bridge() -> list[str]:
    lines = [
        entry(0.0, HOST, "sync: world found, starting host"),
        entry(0.1, HOST, "sync: session running, gate=intercept"),
        entry(0.5, JOIN, "sync: world found, starting join"),
        entry(0.6, JOIN, "sync: session running, gate=intercept"),
        # host builds: sent at 10.0, executed locally at 10.6 (wait 600), joiner replays in Lua at 10.9
        entry(10.6, HOST, "sync: cmd exec tick=50 client=0 seq=1 kind=1 local=1 ok=1 wait_ms=600"),
        entry(10.62, JOIN, "sync: cmd exec tick=50 client=0 seq=1 kind=1 local=0 ok=1"),
        entry(10.9, JOIN, "sync: lua replay done job=7 tick=50 client=0 seq=1 type=52"),
        # joiner builds: sent at 20.0, executed at 20.8 (wait 800); host has no Lua line (native)
        entry(20.8, JOIN, "sync: cmd exec tick=100 client=1 seq=4 kind=1 local=1 ok=1 wait_ms=800"),
        entry(20.75, HOST, "sync: cmd exec tick=100 client=1 seq=4 kind=1 local=0 ok=1"),
        # a SaveNow order is not a player action
        entry(30.0, HOST, "sync: cmd exec tick=150 client=0 seq=2 kind=3 local=1 ok=1 wait_ms=400"),
        entry(30.0, JOIN, "sync: cmd exec tick=150 client=0 seq=2 kind=3 local=0 ok=1"),
        # a host action the joiner never executed
        entry(40.0, HOST, "sync: cmd exec tick=200 client=0 seq=3 kind=1 local=1 ok=1 wait_ms=500"),
        entry(600.0, HOST, "sync: DESYNC tick=3000 lane=finance auto_resync=1"),
        entry(600.1, HOST, "sync: host resync STARTED tid=1 start_tick=3000"),
        entry(600.2, JOIN, "sync: client resync STARTED tid=1"),
        entry(630.0, HOST, "sync: host resync COMPLETED tid=1 nonce=5"),
        entry(1200.0, HOST, "sync: manual resync triggered reason=auto tid=2"),
        entry(1200.1, HOST, "sync: host resync STARTED tid=2 start_tick=6000"),
        entry(1500.0, HOST, "sync: host resync ABORTED tid=2 reason=timeout"),
        entry(1800.1, HOST, "sync: STOPPED: world changed"),
        entry(1800.5, JOIN, "sync: STOPPED: host connection lost"),
    ]
    return lines


class EntryParsing(unittest.TestCase):
    def test_two_entries_glued_on_one_line_are_split(self):
        glued = entry(1.0, HOST, "sync: cmd exec tick=1 client=0 seq=1 kind=1 local=1 ok=1 "
                                 "wait_ms=5") + entry(1.5, JOIN, "sync: session running, gate=x")
        rows = rep.bridge_entries([glued])
        self.assertEqual([r[1] for r in rows], [HOST, JOIN])
        self.assertTrue(rows[0][2].endswith("wait_ms=5"))

    def test_driver_lines_are_read_once_per_slot(self):
        lines = ["MF3AUTO run=r slot=1 t=1.0 ev=HB step=1 updates=10 uc=1 tc=2",
                 "auto tid=3: MF3AUTO run=r slot=1 t=1.0 ev=HB step=1 updates=10 uc=1 tc=2",
                 "MF3AUTO run=r slot=2 t=1.0 ev=MARK label=x"]
        slots = rep.driver_events(lines)
        self.assertEqual(len(slots[1]), 1)
        self.assertEqual(slots[2][0][1], "MARK")


class Phases(unittest.TestCase):
    def test_rates_speed_factor_and_speed_readings(self):
        slots = rep.driver_events(driver_text(fast=True))
        rows = rep.with_speed_factor(rep.phases(slots[1]), "P1_1x")
        by = {r["label"]: r for r in rows}
        self.assertAlmostEqual(by["P1_1x"]["upd"], 40.0, places=1)
        self.assertAlmostEqual(by["P1_1x"]["sim"], 5.0, places=1)
        self.assertAlmostEqual(by["P2_4x"]["sim"], 20.0, places=1)
        self.assertAlmostEqual(by["P2_4x"]["x"], 4.0, places=1)
        self.assertEqual(by["P2_4x"]["sp"], ["4"])
        self.assertEqual(by["P2_4x"]["req"], ["4"])

    def test_a_lost_mark_line_is_taken_from_the_mark_step(self):
        lines = ["MF3AUTO run=r slot=1 t=0.0 ev=MARK label=P1_1x",
                 "MF3AUTO run=r slot=1 t=60.0 ev=STEP i=10 op=mark label=P2_4x",
                 *hb_lines(1, 0.0, 120.0, 60.0, 5.0)]
        rows = rep.phases(rep.driver_events(lines)[1])
        self.assertEqual([row["label"] for row in rows], ["P1_1x", "P2_4x"])
        self.assertAlmostEqual(rows[0]["sec"], 60.0)

    def test_heartbeats_without_counters_give_no_rate(self):
        lines = ["MF3AUTO run=r slot=1 t=0.0 ev=MARK label=P1_1x",
                 "MF3AUTO run=r slot=1 t=5.0 ev=HB step=1 updates=100 uc=n/a tc=n/a",
                 "MF3AUTO run=r slot=1 t=10.0 ev=HB step=1 updates=200 uc=n/a tc=n/a",
                 "MF3AUTO run=r slot=1 t=11.0 ev=END result=ok"]
        row = rep.phases(rep.driver_events(lines)[1])[0]
        self.assertAlmostEqual(row["upd"], 20.0)
        self.assertIsNone(row["sim"])


class Delays(unittest.TestCase):
    def test_pairs_by_client_seq_tick_and_uses_the_lua_replay_time(self):
        pairs, unpaired = rep.action_delays(rep.bridge_entries(session_bridge()))
        self.assertEqual(unpaired, 1)  # seq 3 never reached the joiner; SaveNow is skipped
        by = {p["direction"]: p for p in pairs}
        self.assertEqual(len(pairs), 2)
        self.assertAlmostEqual(by["host to join"]["delay_ms"], 900.0, delta=1.0)
        self.assertEqual(by["host to join"]["type"], 52)
        self.assertAlmostEqual(by["host to join"]["own_wait_ms"], 600.0)
        self.assertAlmostEqual(by["join to host"]["delay_ms"], 750.0, delta=1.0)
        self.assertIsNone(by["join to host"]["type"])

    def test_a_line_from_an_earlier_session_with_the_same_key_is_not_paired(self):
        lines = [entry(1.0, HOST, "sync: cmd exec tick=5 client=0 seq=1 kind=1 local=1 ok=1 wait_ms=100"),
                 entry(500.0, JOIN, "sync: cmd exec tick=5 client=0 seq=1 kind=1 local=0 ok=1")]
        pairs, unpaired = rep.action_delays(rep.bridge_entries(lines))
        self.assertEqual(pairs, [])
        self.assertEqual(unpaired, 1)


class Resyncs(unittest.TestCase):
    def test_rate_counts_the_host_over_its_session_time(self):
        r = rep.resync_rate(rep.bridge_entries(session_bridge()))
        self.assertEqual(r["pid"], HOST)
        self.assertTrue(r["host"])
        self.assertEqual(r["started"], 2)
        self.assertEqual(r["completed"], 1)
        self.assertEqual(r["aborted"], 1)
        self.assertEqual(r["manual"], 1)
        self.assertEqual(r["desync"], 1)
        self.assertAlmostEqual(r["session_sec"], 1800.0, delta=0.1)
        self.assertEqual(r["unplanned"], 1)
        self.assertAlmostEqual(r["per_hour"], 2.0, delta=0.01)

    def test_no_bridge_log_gives_none(self):
        self.assertIsNone(rep.resync_rate([]))


class EndToEnd(unittest.TestCase):
    def write_run(self, root: Path, name: str, driver: list[str], bridge: list[str] | None) -> Path:
        run = root / name
        (run / "logs").mkdir(parents=True)
        (run / "driver.txt").write_text("\r\n".join(driver) + "\r\n", encoding="utf-8")
        if bridge is not None:
            (run / "logs" / "bridge.log").write_text("\r\n".join(bridge) + "\r\n", encoding="utf-8")
        return run

    def test_report_with_baseline_gives_all_four_numbers(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = self.write_run(root, "V1_bare", driver_text(fast=True), None)
            (base / "mode.txt").write_text("native=off\r\nparked=2\r\nsave=Big_base\r\nbase_save=yes\r\n",
                                           encoding="utf-8")
            sess = self.write_run(root, "V1_session", driver_text(fast=False), session_bridge())
            out = root / "report.md"
            data = root / "report.json"
            with contextlib.redirect_stdout(io.StringIO()):
                code = rep.main(["--session", str(sess), "--baseline", str(base), "--out", str(out),
                                 "--json", str(data)])
            self.assertEqual(code, 0)
            text = out.read_text(encoding="utf-8")
            self.assertIn("### Session run `V1_session`", text)
            self.assertIn("| host to join | 1 | 900 |", text)
            self.assertIn("**2.00 per hour**", text)
            self.assertIn("### Baseline run without MF3 `V1_bare`", text)
            self.assertIn("Native files taken out of the game folder: 2; save `Big_base`.", text)
            self.assertIn("| P1_1x | 40.0 | 30.0 | 0.75 | 5.00 | 4.40 | 0.88 |", text)
            self.assertIn("| slot 1 | P2_4x | 61 | 15.0 | 9.00 | 2.05 | 4 | 4 |", text)
            numbers = json.loads(data.read_text(encoding="utf-8"))
            overhead = {r["label"]: r for r in numbers["overhead"][0]["rows"]}
            self.assertAlmostEqual(overhead["P2_4x"]["sim_ratio"], 0.45, places=2)

    def test_baseline_on_the_session_save_says_the_lua_mods_ran(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base = self.write_run(root, "B", driver_text(fast=True), None)
            (base / "mode.txt").write_text("native=off\nparked=1\nsave=Big\nbase_save=no\n", encoding="utf-8")
            sess = self.write_run(root, "S", driver_text(fast=False), session_bridge())
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rep.main(["--session", str(sess), "--baseline", str(base)])
            self.assertIn("(no -BaseSave: the MF3 Lua mods of the save still ran", buf.getvalue())

    def test_report_without_baseline_says_the_overhead_is_not_measured(self):
        with tempfile.TemporaryDirectory() as tmp:
            sess = self.write_run(Path(tmp), "S", driver_text(fast=False), session_bridge())
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rep.main(["--session", str(sess)])
            self.assertIn("not measured (no baseline run without MF3)", buf.getvalue())
            self.assertNotIn("Steps that did not pass", buf.getvalue())

    def test_failed_steps_are_listed_under_their_run(self):
        driver = driver_text(fast=False) + [
            "MF3AUTO run=r slot=1 t=130.0 ev=STEP_DONE i=36 op=job status=fail info=job_failed_wait_edge",
            "MF3AUTO run=r slot=2 t=131.0 ev=STEP_DONE i=12 op=wait_sec status=ok info=-",
        ]
        with tempfile.TemporaryDirectory() as tmp:
            sess = self.write_run(Path(tmp), "S", driver, session_bridge())
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rep.main(["--session", str(sess)])
            text = buf.getvalue()
            self.assertIn("Steps that did not pass", text)
            self.assertIn("- slot 1, step 36 (`job`, t=130 s): fail, `job_failed_wait_edge`", text)
            self.assertNotIn("step 12", text)


if __name__ == "__main__":
    unittest.main()
