"""Testy tools/mf3_logdiff na danych syntetycznych i plikach wzorcowych (golden).

Uruchomienie (z katalogu głównego repo): python3 -I -m unittest discover -s tests/tools -v
Bez zależności. Pliki tests/tools/data/golden_v1.* pochodzą z kodu C++ (sync/flight_recorder.cpp)
i są sprawdzane przez mf3_sync_tests, więc zmiana formatu zatrzyma oba światy.
"""

from __future__ import annotations

import contextlib
import io
import json
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
TOOL = ROOT / "tools" / "mf3_logdiff" / "mf3_logdiff.py"
sys.path.insert(0, str(TOOL.parent))

import mf3_logdiff as ld  # noqa: E402

DATA = HERE / "data"


# ---------------------------------------------------------------------------
# Syntetyczne zapisy


def cmd(company=1, client=0, seq=1, kind=1, data=b"\x01\x02\x03"):
    return {"company": company, "client": client, "seq": seq, "kind": kind, "data": data}


def tick(t, paused=False, speed=1, cmds=(), sums=None, granted=None, nonce=7):
    return {"tick": t, "paused": paused, "speed": speed, "cmds": list(cmds),
            "sums": dict(sums or {}), "granted": t if granted is None else granted, "nonce": nonce}


def mf3l_bytes(ticks, nonce=7, desync=None, version=1):
    out = struct.pack("<IIQI", ld.MF3L_MAGIC, version, nonce, len(ticks))
    for t in ticks:
        b = struct.pack("<QQQBBI", t["nonce"], t["tick"], t["granted"], int(t["paused"]), t["speed"], len(t["cmds"]))
        for c in t["cmds"]:
            b += struct.pack("<IIQHI", c["company"], c["client"], c["seq"], c["kind"], len(c["data"])) + c["data"]
        out += struct.pack("<I", len(b)) + b
        out += struct.pack("<I", len(t["sums"]))
        for lane, value in t["sums"].items():
            out += struct.pack("<HQ", lane, value)
    if desync:
        out += struct.pack("<BQH", 1, desync[0], desync[1])
    else:
        out += b"\x00"
    return out


def text_dump(ticks, nonce=7, desync=None):
    lines = [f"mf3 flight record: nonce={nonce} ticks={len(ticks)}"]
    if desync:
        lines.append(f"DESYNC at tick {desync[0]}, first diverging lane {desync[1]} ({ld.lane_name(desync[1])})")
    for t in ticks:
        lines.append(f"tick {t['tick']} paused={int(t['paused'])} speed={t['speed']} cmds={len(t['cmds'])}")
        for c in t["cmds"]:
            lines.append(f"  cmd company={c['company']} client={c['client']} seq={c['seq']} kind={c['kind']} "
                         f"len={len(c['data'])} fnv={ld.fnv1a64(c['data']):016x}")
        for lane, value in t["sums"].items():
            lines.append(f"  sum {lane}({ld.lane_name(lane)})={value:016x}")
    return "\n".join(lines) + "\n"


def session(n=100, sum_every=10, cmd_ticks=(5, 30, 61)):
    """Sesja syntetyczna: ticki 0..n-1, sumy co sum_every ticków."""
    out = []
    for t in range(n):
        cmds = [cmd(seq=t + 1, data=bytes([t % 256, 1, 2, 3]))] if t in cmd_ticks else []
        sums = {1: 1000 + t, 3: t, 0x100: t * 31} if t % sum_every == 0 else {}
        out.append(tick(t, cmds=cmds, sums=sums))
    return out


def mutate(ticks, t, fn):
    out = [dict(x, cmds=[dict(c) for c in x["cmds"]], sums=dict(x["sums"])) for x in ticks]
    fn(out[t])
    return out


# ---------------------------------------------------------------------------
# Syntetyczne logi mostu


def log_line(ts, pid, msg):
    return f"2026-12-01T20:{ts}Z pid={pid} {msg}"


def bridge_log(pid, tickmaps, *, extra=(), minute=0, reseeds=(), counts=None):
    """tickmaps: lista (stepped, expected, observed, drift)."""
    lines = [log_line(f"{minute:02d}:00.000", pid, "mf3_bridge loaded"),
             log_line(f"{minute:02d}:01.000", pid, "sync: session running, gate=passthrough")]
    for i, (s, e, o, d) in enumerate(tickmaps):
        lines.append(log_line(f"{minute:02d}:{10 + i:02d}.000", pid,
                              f"tickmap stepped_ticks={s} expected_updates={e} observed_updates={o} drift={d}"))
    for i, entry in enumerate(reseeds):
        counter, seed = entry[:2]
        ref = entry[2] if len(entry) > 2 else "math | random"
        lines.append(log_line(f"{minute:02d}:30.{i:03d}", pid,
                              f"reseed pending tid=5 counter={counter} seed=0x{seed:08x} ref={ref}"))
    if counts:
        lines.append(log_line(f"{minute:02d}:40.000", pid, "reseed callbacks=%d applied=%d refused=%d explicit=%d unnamed=0 stale=%d nocounter=0" % counts))
    last = tickmaps[-1] if tickmaps else (0, 0, 0, 0)
    lines.append(log_line(f"{minute:02d}:50.000", pid,
                          "sync status: tick=%d gate intercepted=0 dropped=0 passed_sim=0 other_thread=0 deferred taken=0 "
                          "released=0 pending=0 drift=%d remote_refused=0" % (last[0], last[3])))
    lines += [log_line(f"{minute:02d}:55.000", pid, m) for m in extra]
    return "\n".join(lines) + "\n"


class Tmp(unittest.TestCase):
    def setUp(self):
        self._dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._dir.cleanup)
        self.dir = Path(self._dir.name)

    def write(self, name, content):
        p = self.dir / name
        p.write_bytes(content if isinstance(content, bytes) else content.encode())
        return str(p)

    def run_cli(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = ld.run(list(argv))
        return code, out.getvalue(), err.getvalue()


# ---------------------------------------------------------------------------


class GoldenFiles(unittest.TestCase):
    def test_binary_golden(self):
        rec = ld.parse_mf3l("g", (DATA / "golden_v1.mf3l").read_bytes())
        self.assertEqual(rec.nonce, 7)
        self.assertEqual(sorted(rec.ticks), [0, 1, 2, 3, 4])
        self.assertEqual(rec.desync, (4, 1))
        t0 = rec.ticks[0]
        self.assertEqual([(c.company, c.client, c.seq, c.kind, c.length) for c in t0.cmds],
                         [(1, 0, 1, 1, 3), (2, 2, 9, 2, 40)])
        self.assertEqual(t0.cmds[0].data, b"\x01\x02\x03")
        self.assertEqual(rec.ticks[1].paused, True)
        self.assertEqual(rec.ticks[1].speed, 2)
        self.assertEqual(rec.ticks[2].sums, {1: 100, 3: 2, 0x100: 0xDEADBEEFCAFE})
        self.assertEqual(rec.ticks[4].cmds[0].length, 0)

    def test_text_golden_equals_binary(self):
        b = ld.parse_mf3l("b", (DATA / "golden_v1.mf3l").read_bytes())
        t = ld.parse_text_record("t", (DATA / "golden_v1.txt").read_text())
        self.assertEqual(t.nonce, b.nonce)
        self.assertEqual(t.desync, b.desync)
        self.assertEqual(sorted(t.ticks), sorted(b.ticks))
        for k in b.ticks:
            self.assertEqual((t.ticks[k].paused, t.ticks[k].speed, t.ticks[k].sums),
                             (b.ticks[k].paused, b.ticks[k].speed, b.ticks[k].sums))
            self.assertEqual([c.key() for c in t.ticks[k].cmds], [c.key() for c in b.ticks[k].cmds])

    def test_fnv_matches_cpp(self):
        # wartości z golden_v1.txt (liczone przez fnv1a64 z C++)
        self.assertEqual(ld.fnv1a64(b"\x01\x02\x03"), 0xD0AA6218672CF5AB)
        self.assertEqual(ld.fnv1a64(b""), 0xCBF29CE484222325)


class Parsing(Tmp):
    def test_truncated_binary_rejected(self):
        data = mf3l_bytes(session(10))
        with self.assertRaises(ld.FormatError):
            ld.parse_mf3l("x", data[:-5])

    def test_unknown_version_rejected(self):
        with self.assertRaisesRegex(ld.FormatError, "wersja"):
            ld.parse_mf3l("x", mf3l_bytes(session(3), version=2))

    def test_trailing_garbage_rejected(self):
        with self.assertRaises(ld.FormatError):
            ld.parse_mf3l("x", mf3l_bytes(session(3)) + b"\x00")

    def test_invalid_speed_rejected(self):
        with self.assertRaises(ld.FormatError):
            ld.parse_mf3l("x", mf3l_bytes([tick(0, speed=3)]))

    def test_huge_count_rejected_without_allocation(self):
        data = struct.pack("<IIQI", ld.MF3L_MAGIC, 1, 7, 0xFFFFFFFF)
        with self.assertRaises(ld.FormatError):
            ld.parse_mf3l("x", data)

    def test_garbage_file_is_input_error(self):
        code, _, err = self.run_cli(self.write("junk.bin", b"hello world\n"), self.write("j2", b"x"))
        self.assertEqual(code, ld.EXIT_ERROR)
        self.assertIn("nie rozpoznano", err)

    def test_missing_file(self):
        code, _, err = self.run_cli(str(self.dir / "nope.mf3l"))
        self.assertEqual(code, ld.EXIT_ERROR)

    def test_text_unknown_line_rejected(self):
        with self.assertRaises(ld.FormatError):
            ld.parse_text_record("x", "mf3 flight record: nonce=1 ticks=0\nwhat is this\n")


class RecordCompare(Tmp):
    def compare(self, a, b, **kw):
        pa, pb = self.write("a.mf3l", mf3l_bytes(a)), self.write("b.mf3l", mf3l_bytes(b))
        return self.run_cli(pa, pb, *kw.get("extra", ()))

    def test_identical_is_ok(self):
        code, out, _ = self.compare(session(), session())
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertTrue(out.startswith("WYNIK: OK"))
        self.assertIn("identyczna", out)

    def test_sum_divergence_first_tick_and_lane(self):
        a = session()
        b = mutate(a, 40, lambda t: t["sums"].__setitem__(2, 5) or t["sums"].__setitem__(1, 7))
        a = mutate(a, 40, lambda t: t["sums"].__setitem__(2, 6))
        b = mutate(b, 50, lambda t: t["sums"].__setitem__(1, 1))
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("WYNIK: DESYNC", out)
        self.assertIn("pierwszy tick z różnicą sum: 40", out)
        self.assertIn("lane 1 finance", out)
        self.assertIn("lane 2 entities", out)
        self.assertIn("ticków z różnymi sumami: 2 z 10", out)

    def test_command_difference_reports_byte_offset(self):
        a = session()
        b = mutate(a, 30, lambda t: t["cmds"][0].__setitem__("data", bytes([30, 1, 9, 3])))
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("pierwszy: 30", out)
        self.assertIn("pierwszy różny bajt danych: 2", out)

    def test_missing_and_extra_command(self):
        a = session()
        b = mutate(a, 5, lambda t: t["cmds"].clear())
        b = mutate(b, 7, lambda t: t["cmds"].append(cmd(seq=99)))
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("(brak)", out)
        j = json.loads(self.run_cli(str(self.dir / "a.mf3l"), str(self.dir / "b.mf3l"), "--json")[1])
        self.assertEqual(j["records"]["command_diff_ticks"], [5, 7])

    def test_command_order_matters(self):
        a = mutate(session(), 5, lambda t: t["cmds"].append(cmd(seq=500)))
        b = mutate(a, 5, lambda t: t["cmds"].reverse())
        self.assertEqual(self.compare(a, b)[0], ld.EXIT_DESYNC)

    def test_pause_and_speed_difference(self):
        a = session()
        b = mutate(a, 12, lambda t: t.update(paused=True))
        b = mutate(b, 13, lambda t: t.update(speed=4))
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("paused: A=False B=True", out)
        self.assertIn("speed: A=1 B=4", out)

    def test_ring_truncation_compares_overlap_only(self):
        full = session(150)
        a, b = full[:100], full[50:]
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("wspólny 50..99", out)

    def test_divergence_outside_overlap_is_not_seen(self):
        full = session(150)
        b = mutate(full, 10, lambda t: t["sums"].__setitem__(1, 0))[50:]
        self.assertEqual(self.compare(full[:100], b)[0], ld.EXIT_OK)

    def test_gap_is_a_warning(self):
        a = session()
        b = a[:40] + a[43:]
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_OK)
        self.assertIn("brak u B 40-42", out)
        self.assertIn("luki w zakresie wspólnym", out)

    def test_disjoint_ranges_inconclusive(self):
        full = session(100)
        code, out, _ = self.compare(full[:40], full[60:])
        self.assertEqual(code, ld.EXIT_INCONCLUSIVE)
        self.assertIn("INCONCLUSIVE", out)

    def test_recorded_desync_note_is_desync(self):
        a = session()
        pa = self.write("a.mf3l", mf3l_bytes(a, desync=(40, 2)))
        pb = self.write("b.mf3l", mf3l_bytes(a))
        code, out, _ = self.run_cli(pa, pb)
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("notatkę DESYNC: tick 40, lane entities(2)", out)

    def test_nonce_mismatch_warns(self):
        pa = self.write("a.mf3l", mf3l_bytes(session(), nonce=1))
        pb = self.write("b.mf3l", mf3l_bytes(session(), nonce=2))
        code, out, _ = self.run_cli(pa, pb)
        self.assertEqual(code, ld.EXIT_OK)
        self.assertIn("różny nonce", out)

    def test_text_dump_against_binary(self):
        a = session()
        pa = self.write("a.mf3l", mf3l_bytes(a))
        pb = self.write("b.txt", text_dump(a))
        self.assertEqual(self.run_cli(pa, pb)[0], ld.EXIT_OK)
        b = mutate(a, 61, lambda t: t["cmds"][0].__setitem__("data", b"\x00\x00"))
        pb = self.write("b2.txt", text_dump(b))
        code, out, _ = self.run_cli(pa, pb)
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("pierwszy: 61", out)

    def test_sums_only_one_side_is_warning(self):
        a = session()
        b = mutate(a, 20, lambda t: t["sums"].clear())
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_OK)
        self.assertIn("sumy tylko po jednej stronie", out)

    def test_unsampled_world_lane_is_skipped(self):
        # world_sums=1 (D-112): a lane read only while paused carries kSumUnsampled on the side
        # that could not read it; DesyncDetector skips it, so the tool must not report a desync.
        u = ld.SUM_UNSAMPLED
        a = mutate(session(), 40, lambda t: t["sums"].update({1: 123, 8: 457, 9: 450}))
        b = mutate(session(), 40, lambda t: t["sums"].update({1: u, 8: 457, 9: u}))
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("pominięte nieodczytane sumy: 2", out)
        self.assertIn("pominięto 2 par", out)

    def test_different_world_clocks_skip_world_lanes(self):
        # D-157: lane 10 differs on both sides, so lanes 1, 8, 9 and 10 are not compared.
        a = mutate(session(), 40, lambda t: t["sums"].update({1: 123, 8: 457, 9: 450, 10: 5000}))
        b = mutate(session(), 40, lambda t: t["sums"].update({1: 124, 8: 458, 9: 451, 10: 5868}))
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("różnym zegarze świata: 4", out)

    def test_equal_world_clocks_compare_world_lanes(self):
        a = mutate(session(), 40, lambda t: t["sums"].update({8: 457, 10: 5000}))
        b = mutate(session(), 40, lambda t: t["sums"].update({8: 458, 10: 5000}))
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_DESYNC, out)
        self.assertIn("lane 8 road_edges", out)

    def test_unsampled_on_both_sides_is_skipped(self):
        u = ld.SUM_UNSAMPLED
        a = mutate(session(), 40, lambda t: t["sums"].update({8: u}))
        code, out, _ = self.compare(a, a)
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("pominięte nieodczytane sumy: 1", out)

    def test_sampled_world_lane_difference_is_desync_with_name(self):
        a = mutate(session(), 40, lambda t: t["sums"].update({8: 457, 9: 450}))
        b = mutate(session(), 40, lambda t: t["sums"].update({8: 458, 9: 450}))
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_DESYNC, out)
        self.assertIn("lane 8 road_edges", out)
        self.assertNotIn("lane 9", out)

    def test_lane_present_on_one_side_still_differs(self):
        # Matches core first_mismatch(): a lane missing on one side is a mismatch.
        a = mutate(session(), 40, lambda t: t["sums"].update({9: 450}))
        code, out, _ = self.compare(a, session())
        self.assertEqual(code, ld.EXIT_DESYNC, out)
        self.assertIn("lane 9 road_nodes", out)

    def test_only_unsampled_sums_warns(self):
        u = ld.SUM_UNSAMPLED
        a = [dict(t, sums={8: u} if t["sums"] else {}) for t in session()]
        b = [dict(t, sums={8: 457} if t["sums"] else {}) for t in session()]
        code, out, _ = self.compare(a, b)
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("wszystkie wspólne sumy nieodczytane", out)

    def test_json_counts_unsampled(self):
        u = ld.SUM_UNSAMPLED
        a = mutate(session(), 40, lambda t: t["sums"].update({8: u}))
        b = mutate(session(), 40, lambda t: t["sums"].update({8: 457}))
        pa, pb = self.write("a.mf3l", mf3l_bytes(a)), self.write("b.mf3l", mf3l_bytes(b))
        code, out, _ = self.run_cli(pa, pb, "--json")
        j = json.loads(out)
        self.assertEqual(code, ld.EXIT_OK)
        self.assertEqual(j["records"]["sums_unsampled"], 1)

    def test_world_lane_names_match_sync_ports(self):
        self.assertEqual(ld.lane_name(8), "road_edges")
        self.assertEqual(ld.lane_name(9), "road_nodes")

    def test_no_sums_at_all_warns(self):
        a = session(sum_every=1000)
        a = mutate(a, 0, lambda t: t["sums"].clear())
        a = [dict(t, sums={}) for t in a]
        code, out, _ = self.compare(a, a)
        self.assertEqual(code, ld.EXIT_OK)
        self.assertIn("bez sum stanu", out)

    def test_json_report(self):
        a = session()
        b = mutate(a, 40, lambda t: t["sums"].__setitem__(3, 99))
        pa, pb = self.write("a.mf3l", mf3l_bytes(a)), self.write("b.mf3l", mf3l_bytes(b))
        code, out, _ = self.run_cli(pa, pb, "--json")
        j = json.loads(out)
        self.assertEqual(code, 1)
        self.assertEqual(j["result"], "DESYNC")
        self.assertEqual(j["records"]["first_sum_diff"]["tick"], 40)
        self.assertEqual(j["records"]["first_sum_diff"]["lanes"][0]["name"], "sim_tick")

    def test_single_recording_with_note(self):
        pa = self.write("a.mf3l", mf3l_bytes(session(), desync=(40, 1)))
        code, out, _ = self.run_cli(pa)
        self.assertEqual(code, ld.EXIT_DESYNC)

    def test_single_clean_recording_inconclusive(self):
        code, out, _ = self.run_cli(self.write("a.mf3l", mf3l_bytes(session())))
        self.assertEqual(code, ld.EXIT_INCONCLUSIVE)


class LogCompare(Tmp):
    def maps(self, drifts, step=25, base_obs=0):
        return [(1 + i * step, i * step, i * step + d + base_obs, d) for i, d in enumerate(drifts)]

    def test_two_pids_in_one_log_are_split(self):
        text = bridge_log(111, self.maps([0, 0, 1, 2, 4]), minute=1) + bridge_log(222, self.maps([0, 0, 0, 0, 0]), minute=2)
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("A: log pid 111", out)
        self.assertIn("B: log pid 222", out)
        self.assertIn("pid przypisane do A/B", out)
        self.assertIn("A: 5 próbek, dryf 0→4 (min 0, max 4)", out)
        self.assertIn("B: 5 próbek, dryf 0→0", out)
        self.assertIn("zawsze 0", out)
        self.assertIn("max |Δ observed_updates| = 4", out)
        self.assertIn("pierwsza różnica przy stepped_ticks=51 (Δ=+1)", out)
        self.assertIn("tylko logi", out)

    def world(self, *rows):
        """rows: (tick, accounts, edges, nodes) albo (tick, None) dla linii unsampled."""
        out = []
        for r in rows:
            if r[1] is None:
                out.append(f"sync: world sums tick={r[0]} unsampled (game not paused and settled)")
            else:
                out.append("sync: world sums tick=%d accounts=%d edges=%d nodes=%d" % r)
        return out

    def test_world_sums_equal_are_reported(self):
        wa = self.world((100, None), (140, 1, 457, 450), (200, 1, 459, 452))
        wb = self.world((140, 1, 457, 450), (200, 1, 459, 452), (260, None))
        text = (bridge_log(111, self.maps([0, 0]), minute=1, extra=wa)
                + bridge_log(222, self.maps([0, 0]), minute=2, extra=wb))
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("sumy świata: 2 wspólnych odczytów", out)
        self.assertIn("A: ostatni tick 200: konta=1 krawędzie=459 węzły=452", out)
        self.assertIn("zgodne na 2 wspólnych tickach", out)

    def test_world_sums_difference_is_desync(self):
        # B3 on PR 66 340c2d4: the road was not built on the join; the counts show which side lacks it.
        wa = self.world((140, 1, 457, 450), (200, 1, 459, 452))
        wb = self.world((140, 1, 457, 450), (200, 1, 457, 450))
        text = (bridge_log(111, self.maps([0, 0]), minute=1, extra=wa)
                + bridge_log(222, self.maps([0, 0]), minute=2, extra=wb))
        code, out, _ = self.run_cli(self.write("bridge.log", text), "--json")
        j = json.loads(out)
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertEqual(j["logs"]["world_sums"]["first_diff"]["tick"], 200)
        self.assertEqual(j["logs"]["world_sums"]["first_diff"]["a"]["edges"], 459)
        self.assertEqual(j["logs"]["world_sums"]["first_diff"]["b"]["edges"], 457)
        code, out, _ = self.run_cli(self.write("bridge2.log", text))
        self.assertIn("sumy świata różne od ticku 200: A konta/krawędzie/węzły=1/459/452, B=1/457/450", out)

    def test_world_sums_on_different_ticks_are_not_compared(self):
        wa = self.world((140, 1, 457, 450))
        wb = self.world((141, 1, 458, 450))
        text = (bridge_log(111, self.maps([0, 0]), minute=1, extra=wa)
                + bridge_log(222, self.maps([0, 0]), minute=2, extra=wb))
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("brak ticku odczytanego po obu stronach", out)

    def test_max_drift_makes_desync(self):
        text = bridge_log(111, self.maps([0, 3, 9]), minute=1) + bridge_log(222, self.maps([0, 0, 0]), minute=2)
        p = self.write("bridge.log", text)
        self.assertEqual(self.run_cli(p, "--max-drift", "20")[0], ld.EXIT_OK)
        code, out, _ = self.run_cli(p, "--max-drift", "5")
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("dryf tick↔updateCount 9 > limit 5", out)

    def test_desync_line_in_log(self):
        text = (bridge_log(111, self.maps([0, 0]), minute=1, extra=["sync: DESYNC tick=480 lane=finance"])
                + bridge_log(222, self.maps([0, 0]), minute=2))
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("DESYNC tick 480, lane finance", out)

    def test_halted_stop_counts_as_desync(self):
        text = (bridge_log(111, self.maps([0]), minute=1, extra=["sync: STOPPED: session halted at tick 77 lane lua; pending commands released: 0"])
                + bridge_log(222, self.maps([0]), minute=2))
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("tick 77, lane lua", out)

    def test_abnormal_stop_only_logs_is_inconclusive(self):
        text = (bridge_log(111, self.maps([0]), minute=1, extra=["sync: STOPPED: host connection lost; pending commands released: 2"])
                + bridge_log(222, self.maps([0]), minute=2))
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_INCONCLUSIVE)
        self.assertIn("sesja zakończona: host connection lost", out)

    def test_reseed_sequences_compared(self):
        a = bridge_log(111, self.maps([0]), minute=1, reseeds=[(10, 0xAAAA), (20, 0xBBBB), (30, 0xCCCC)])
        b = bridge_log(222, self.maps([0]), minute=2, reseeds=[(10, 0xAAAA), (20, 0xBBBB), (30, 0xDDDD)])
        code, out, _ = self.run_cli(self.write("bridge.log", a + b))
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("reseed: sekwencja różni się od zdarzenia #3", out)
        self.assertIn("A counter=30", out)

    def test_reseed_matching(self):
        r = [(10, 1), (20, 2)]
        text = bridge_log(111, self.maps([0]), minute=1, reseeds=r) + bridge_log(222, self.maps([0]), minute=2, reseeds=r)
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_OK)
        self.assertIn("sekwencje zgodne (2 zdarzeń)", out)

    def test_reseed_gui_callbacks_are_not_compared(self):
        ra = [(10, 1), (21, 0x77, "gs_guiUpdate | x"), (30, 2)]
        rb = [(10, 1), (22, 0x88, "gs_guiUpdate | x"), (30, 2)]
        text = bridge_log(111, self.maps([0]), minute=1, reseeds=ra) + bridge_log(222, self.maps([0]), minute=2, reseeds=rb)
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_OK)
        self.assertIn("sekwencje zgodne (2 zdarzeń)", out)
        self.assertIn("pominięto zdarzenia gs_guiUpdate (A=1, B=1)", out)

    def test_reseed_non_gui_difference_still_detected_next_to_gui(self):
        ra = [(10, 1), (21, 0x77, "gs_guiUpdate | x"), (30, 2)]
        rb = [(10, 1), (22, 0x88, "gs_guiUpdate | x"), (30, 9)]
        text = bridge_log(111, self.maps([0]), minute=1, reseeds=ra) + bridge_log(222, self.maps([0]), minute=2, reseeds=rb)
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_DESYNC)
        self.assertIn("reseed: sekwencja różni się od zdarzenia #2", out)

    def test_rejected_reasons_are_counted(self):
        extra = ["sync: command rejected token=4 by host host_reason=out_of_order_seq, tool told",
                 "sync: command rejected token=5 by host host_reason=out_of_order_seq",
                 "sync: command rejected token=6 locally error=too large, tool told"]
        text = bridge_log(111, self.maps([0]), minute=1, extra=extra)
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertIn("powody odrzucenia: out_of_order_seq=2 too large=1", out)

    def test_stats_rejected_events_and_reseed_counters(self):
        extra = ["sync: command rejected token=4 by host", "sync: command suppressed and not sent: encode type=9",
                 "sync: exec failed tick=12 client=1 seq=3", "sync: exec failed tick=13 client=1 seq=4"]
        text = (bridge_log(111, self.maps([0]), minute=1, extra=extra, counts=(12, 10, 1, 1, 0))
                + bridge_log(222, self.maps([0]), minute=2, counts=(12, 12, 0, 0, 0)))
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_OK)
        self.assertIn("rejected=1 suppressed=1 exec_failed=2", out)
        self.assertIn("reseed callbacks=12 applied=10 refused=1 explicit=1", out)

    def test_three_pids_need_selection(self):
        text = "".join(bridge_log(p, self.maps([0]), minute=m) for m, p in enumerate((1, 2, 3)))
        p = self.write("bridge.log", text)
        code, _, err = self.run_cli(p)
        self.assertEqual(code, ld.EXIT_ERROR)
        self.assertIn("3 procesów", err)
        code, out, _ = self.run_cli("-a", p, "--pid-a", "1", "-b", p, "--pid-b", "3")
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("A: log pid 1", out)
        self.assertIn("B: log pid 3", out)

    def test_two_log_files_and_rotated_part(self):
        old = bridge_log(111, self.maps([0, 1]), minute=1)
        new = bridge_log(111, self.maps([0, 1]), minute=3)
        other = bridge_log(222, self.maps([0, 1]), minute=2)
        code, out, _ = self.run_cli("-a", self.write("bridge.log.1", old), self.write("bridge.log", new),
                                    "-b", self.write("other.log", other))
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("A: 4 próbek", out)

    def test_commands_log_type_counts_differ(self):
        def cl(pid, minute, n):
            return "\n".join([
                log_line(f"{minute:02d}:00.000", pid, "counts total=10 keys=2 dropped=0 events_dropped=0"),
                log_line(f"{minute:02d}:00.001", pid, "count caller=0x1a2b type=17 n=%d" % n),
                log_line(f"{minute:02d}:00.002", pid, "count caller=0x1a2b type=3 n=4"),
            ]) + "\n"
        text = bridge_log(111, self.maps([0]), minute=1) + cl(111, 1, 5) + bridge_log(222, self.maps([0]), minute=2) + cl(222, 2, 6)
        code, out, _ = self.run_cli(self.write("c.log", text))
        self.assertIn("caller=0x1a2b type=17: A=5 B=6", out)

    def test_events_dropped_warning(self):
        text = (bridge_log(111, self.maps([0]), minute=1)
                + log_line("01:59.000", 111, "counts total=1 keys=1 dropped=0 events_dropped=7") + "\n"
                + bridge_log(222, self.maps([0]), minute=2))
        code, out, _ = self.run_cli(self.write("c.log", text))
        self.assertIn("zgubił 7 zdarzeń", out)

    def test_gametime_samples_aligned(self):
        def g(pid, minute, rows):
            return "\n".join(log_line(f"{minute:02d}:2{i}.000", pid, f"gametime sample n={n} known=1 tickCount={t} updateCount={u}")
                             for i, (n, t, u) in enumerate(rows)) + "\n"
        text = (bridge_log(111, self.maps([0]), minute=1) + g(111, 1, [(25, 100, 5000), (50, 200, 5100)])
                + bridge_log(222, self.maps([0]), minute=2) + g(222, 2, [(25, 90, 700), (50, 190, 803)]))
        code, out, _ = self.run_cli(self.write("c.log", text))
        self.assertIn("max |Δ updateCount względem pierwszej próbki| = 3", out)

    def test_log_without_session_is_inconclusive(self):
        text = log_line("00:00.000", 1, "mf3_bridge loaded") + "\n" + log_line("00:00.000", 2, "mf3_bridge loaded") + "\n"
        code, out, _ = self.run_cli(self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_INCONCLUSIVE)


class Combined(Tmp):
    def test_record_plus_logs_each_side(self):
        a, b = session(), session()
        text = bridge_log(111, [(1, 0, 0, 0), (26, 25, 25, 0)], minute=1) + bridge_log(222, [(1, 0, 0, 0), (26, 25, 25, 0)], minute=2)
        code, out, _ = self.run_cli(self.write("a.mf3l", mf3l_bytes(a)), self.write("b.mf3l", mf3l_bytes(b)), self.write("bridge.log", text))
        self.assertEqual(code, ld.EXIT_OK, out)
        self.assertIn("A: zapis mf3l a.mf3l", out)
        self.assertIn("log pid 111", out)
        self.assertIn("sumy:", out)

    def test_sum_desync_overrides_clean_logs(self):
        a = session()
        b = mutate(a, 20, lambda t: t["sums"].__setitem__(1, 0))
        text = bridge_log(111, [(1, 0, 0, 0)], minute=1) + bridge_log(222, [(1, 0, 0, 0)], minute=2)
        code, out, _ = self.run_cli("-a", self.write("a.mf3l", mf3l_bytes(a)), "-b", self.write("b.mf3l", mf3l_bytes(b)))
        self.assertEqual(code, ld.EXIT_DESYNC)


class Cli(Tmp):
    def test_subprocess_exit_codes(self):
        a = session()
        pa = self.write("a.mf3l", mf3l_bytes(a))
        pb = self.write("b.mf3l", mf3l_bytes(mutate(a, 20, lambda t: t["sums"].__setitem__(1, 0))))
        ok = subprocess.run([sys.executable, "-I", str(TOOL), pa, pa], capture_output=True, text=True)
        bad = subprocess.run([sys.executable, "-I", str(TOOL), pa, pb], capture_output=True, text=True)
        err = subprocess.run([sys.executable, "-I", str(TOOL), str(self.dir / "none")], capture_output=True, text=True)
        self.assertEqual((ok.returncode, bad.returncode, err.returncode), (0, 1, 2))
        self.assertIn("WYNIK: DESYNC", bad.stdout)
        self.assertIn("błąd", err.stderr)

    def test_mixing_positional_and_flags_rejected(self):
        p = self.write("a.mf3l", mf3l_bytes(session()))
        self.assertEqual(self.run_cli(p, "-a", p, "-b", p)[0], ld.EXIT_ERROR)

    def test_no_args(self):
        self.assertEqual(self.run_cli()[0], ld.EXIT_ERROR)


if __name__ == "__main__":
    unittest.main()
