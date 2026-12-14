#!/usr/bin/env python3
"""Turn the logs of an mf3_auto measurement run into the four v1 acceptance numbers.

Usage:
  python tools/mf3_v1_report.py --session <run dir> [--session <run dir> ...]
                                [--baseline <run dir>] [--ref-label P1_1x] [--out report.md]

A run dir is the folder that tools/mf3_auto.ps1 writes for one scenario: `driver.txt` (the
driver's MF3AUTO lines of every slot) and `logs/bridge.log` (both instances, one line per entry,
`<UTC time> pid=<n> <text>`). A baseline run (the same save without MF3, D-159) has no bridge.log.

The four numbers of PROGRESS.md section 5:

1. Delay from a player action to its execution on the other instance. Needs `cmd_timing=1` on
   both instances: the sender logs `sync: cmd exec ... local=1 ... wait_ms=W` (W = time from the
   submission to the session until its own execution), the other instance logs the same
   (client, seq, tick) with `local=0`, and for a command replayed in Lua `sync: lua replay done`.
   delay = (time the other instance applied it) - (sender's line time - W). Both instances must
   share one clock (one PC); across two PCs the figure includes the clock offset.
2. Resyncs per hour of session: `host resync STARTED` lines over the time from `session running`
   (or a lobby take-over) to `STOPPED` or the last line of the host.
3. Frame rate and simulation speed per phase (the interval between two `MARK` labels of the
   driver): `upd/s` is the rate of the driver's update callback, a frame-rate proxy
   [HYPOTHESIS]; `sim/s` is the rate of GameTime.updateCount; `x` is sim/s over the sim/s of the
   reference phase (default label P1_1x) of the same instance; `sp` lists the GameSpeed.speedup
   values the heartbeats read (n/a when the component name is wrong).
4. Overhead of the mod: upd/s and sim/s of a session run against the baseline run, per phase
   label present in both, averaged over the instances.
"""

import argparse
import json
import os
import re
import statistics
import sys
from datetime import datetime, timezone

ENTRY = re.compile(r"(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3})Z pid=(\d+) ")
DRIVER = re.compile(r"MF3AUTO run=(\S+) slot=(\d+) t=([0-9.]+) ev=(\w+)(.*)")
FIELD = re.compile(r"(\w+)=(\S+)")
CMD_EXEC = re.compile(
    r"sync: cmd exec tick=(\d+) client=(\d+) seq=(\d+) kind=(\d+) local=([01]) ok=([01])"
    r"(?: wait_ms=(\d+))?")
LUA_DONE = re.compile(
    r"sync: lua replay done job=\d+ tick=(\d+) client=(\d+) seq=(\d+) type=(\d+)")
KIND_SAVE_NOW = 3
HOST_CLIENT = 0
PAIR_WINDOW_SEC = 120.0


def parse_utc(text):
    return datetime.strptime(text, "%Y-%m-%dT%H:%M:%S.%f").replace(tzinfo=timezone.utc).timestamp()


def bridge_entries(lines):
    """[(seconds, pid, text)]: one item per log entry, also when two entries share a line."""
    out = []
    for line in lines:
        starts = list(ENTRY.finditer(line))
        for i, match in enumerate(starts):
            end = starts[i + 1].start() if i + 1 < len(starts) else len(line)
            out.append((parse_utc(match.group(1)), int(match.group(2)),
                        line[match.end():end].rstrip()))
    out.sort(key=lambda e: e[0])
    return out


def driver_events(lines):
    """{slot: [(t, event, fields)]} from MF3AUTO lines (driver.txt or bridge.log)."""
    slots = {}
    seen = set()
    for line in lines:
        for match in DRIVER.finditer(line):
            key = match.group(0)
            if key in seen:
                continue
            seen.add(key)
            fields = dict(FIELD.findall(match.group(5)))
            slots.setdefault(int(match.group(2)), []).append(
                (float(match.group(3)), match.group(4), fields))
    for events in slots.values():
        events.sort(key=lambda e: e[0])
    return slots


def _int(text):
    return int(text) if text is not None and text.isdigit() else None


def phases(events):
    """[{label, sec, upd, sim, sp, req}] between consecutive MARK labels of one instance."""
    marks = [(t, f.get("label", "?")) for t, name, f in events if name == "MARK"]
    # A MARK line can be lost from the game's stdout; the start of the mark step stands in for it.
    seen = {label for _, label in marks}
    marks += [(t, f["label"]) for t, name, f in events
              if name == "STEP" and f.get("op") == "mark" and f.get("label", "?") not in seen]
    marks.sort(key=lambda m: m[0])
    if not marks:
        return []
    marks.append((events[-1][0], "end"))
    beats = [(t, _int(f.get("updates")), _int(f.get("uc")), f.get("sp", "n/a"))
             for t, name, f in events if name == "HB"]
    out = []
    last = len(marks) - 2
    for i, ((start, label), (stop, _)) in enumerate(zip(marks, marks[1:])):
        # half-open [start, stop): an event at a mark belongs to the phase the mark opens
        def within(t, start=start, stop=stop, closed=i == last):
            return start <= t < stop or (closed and t == stop)

        inside = [b for b in beats if within(b[0])]
        row = {"label": label, "sec": stop - start, "upd": None, "sim": None,
               "sp": sorted({b[3] for b in inside}),
               "req": sorted({f.get("speed", "?") for t, name, f in events
                              if name == "SPEED" and within(t)})}
        with_updates = [b for b in inside if b[1] is not None]
        if len(with_updates) >= 2 and with_updates[-1][0] > with_updates[0][0]:
            span = with_updates[-1][0] - with_updates[0][0]
            row["upd"] = (with_updates[-1][1] - with_updates[0][1]) / span
        with_uc = [b for b in inside if b[2] is not None]
        if len(with_uc) >= 2 and with_uc[-1][0] > with_uc[0][0]:
            span = with_uc[-1][0] - with_uc[0][0]
            row["sim"] = (with_uc[-1][2] - with_uc[0][2]) / span
        out.append(row)
    return out


def with_speed_factor(rows, ref_label):
    ref = next((r["sim"] for r in rows if r["label"] == ref_label and r["sim"]), None)
    for r in rows:
        r["x"] = r["sim"] / ref if ref and r["sim"] is not None else None
    return rows


def _pct(values, q):
    ordered = sorted(values)
    if not ordered:
        return None
    index = min(len(ordered) - 1, max(0, int(round(q * (len(ordered) - 1)))))
    return ordered[index]


def _stats(values):
    if not values:
        return {"n": 0}
    return {"n": len(values), "median": statistics.median(values), "p95": _pct(values, 0.95),
            "max": max(values)}


def action_delays(entries):
    """Pairs each command's execution on its sender with its execution on the other instance."""
    execs = []
    dones = []
    for ts, pid, text in entries:
        m = CMD_EXEC.search(text)
        if m:
            execs.append({"ts": ts, "pid": pid, "key": (int(m.group(1)), int(m.group(2)),
                                                        int(m.group(3))),
                          "kind": int(m.group(4)), "local": m.group(5) == "1",
                          "ok": m.group(6) == "1", "wait": _int(m.group(7))})
            continue
        m = LUA_DONE.search(text)
        if m:
            dones.append({"ts": ts, "pid": pid, "key": (int(m.group(1)), int(m.group(2)),
                                                        int(m.group(3))),
                          "type": int(m.group(4))})
    pairs = []
    unpaired = 0
    for sent in execs:
        if not sent["local"] or sent["wait"] is None or sent["kind"] == KIND_SAVE_NOW:
            continue
        origin = sent["ts"] - sent["wait"] / 1000.0
        others = [e for e in execs if e["key"] == sent["key"] and e["pid"] != sent["pid"]
                  and not e["local"] and abs(e["ts"] - sent["ts"]) <= PAIR_WINDOW_SEC]
        if not others:
            unpaired += 1
            continue
        other = min(others, key=lambda e: abs(e["ts"] - sent["ts"]))
        applied = [d for d in dones if d["key"] == sent["key"] and d["pid"] == other["pid"]
                   and other["ts"] - 1.0 <= d["ts"] <= other["ts"] + PAIR_WINDOW_SEC]
        done = min(applied, key=lambda d: d["ts"]) if applied else None
        remote_ts = done["ts"] if done else other["ts"]
        pairs.append({"direction": "host to join" if sent["key"][1] == HOST_CLIENT
                      else "join to host",
                      "delay_ms": (remote_ts - origin) * 1000.0,
                      "own_wait_ms": float(sent["wait"]),
                      "type": done["type"] if done else None,
                      "ok": sent["ok"] and other["ok"]})
    return pairs, unpaired


def resync_rate(entries):
    """Session time of the host and its resync counts."""
    by_pid = {}
    for ts, pid, text in entries:
        by_pid.setdefault(pid, []).append((ts, text))
    host = None
    for pid, rows in by_pid.items():
        if any("starting host" in t or "taken over as host" in t for _, t in rows):
            host = pid
    candidates = [host] if host is not None else list(by_pid)
    best = None
    for pid in candidates:
        rows = by_pid.get(pid, [])
        seconds = 0.0
        start = None
        for ts, text in rows:
            if start is None and ("sync: session running" in text or "lobby session taken over" in text):
                start = ts
            elif start is not None and "sync: STOPPED" in text:
                seconds += ts - start
                start = None
        if start is not None and rows:
            seconds += rows[-1][0] - start
        counts = {
            "started": sum("resync STARTED" in t and "host resync" in t for _, t in rows),
            "completed": sum("host resync COMPLETED" in t for _, t in rows),
            "aborted": sum("host resync ABORTED" in t for _, t in rows),
            "manual": sum("sync: manual resync triggered" in t for _, t in rows),
            "desync": sum("sync: DESYNC" in t for _, t in rows),
        }
        if host is None:
            counts["started"] = sum("resync STARTED" in t for _, t in rows)
        item = {"pid": pid, "host": pid == host, "session_sec": seconds, **counts}
        if best is None or item["session_sec"] > best["session_sec"]:
            best = item
    if best is None:
        return None
    hours = best["session_sec"] / 3600.0
    # a resync the scenario triggers by hand is not a drift: the rate counts the others
    best["unplanned"] = max(0, best["started"] - best["manual"])
    best["per_hour"] = best["unplanned"] / hours if hours > 0 else None
    return best


def read_run(path):
    def lines(name):
        full = os.path.join(path, *name.split("/"))
        if not os.path.isfile(full):
            return []
        with open(full, encoding="utf-8", errors="replace") as handle:
            return handle.read().splitlines()

    bridge = lines("logs/bridge.log")
    driver = lines("driver.txt") or bridge
    # mode.txt: key=value lines that tools/mf3_auto.ps1 writes for a scenario with "native": "off"
    mode = {}
    for line in lines("mode.txt"):
        key, sep, value = line.strip().partition("=")
        if sep and key:
            mode[key] = value
    return {"id": os.path.basename(os.path.normpath(path)), "driver": driver_events(driver),
            "bridge": bridge_entries(bridge), "mode": mode}


def failed_steps(run):
    """[{slot, t, i, op, status, info}]: driver steps that ended `fail` or `unsupported`."""
    out = []
    for slot, events in sorted(run["driver"].items()):
        for t, name, f in events:
            if name == "STEP_DONE" and f.get("status") in ("fail", "unsupported"):
                out.append({"slot": slot, "t": t, "i": f.get("i", "?"), "op": f.get("op", "?"),
                            "status": f["status"], "info": f.get("info", "-")})
    return out


def summarise(sessions, baseline, ref_label):
    report = {"ref_label": ref_label, "sessions": [], "baseline": None, "overhead": []}

    def phase_table(run):
        return {slot: with_speed_factor(phases(events), ref_label)
                for slot, events in sorted(run["driver"].items())}

    if baseline is not None:
        report["baseline"] = {"id": baseline["id"], "phases": phase_table(baseline),
                              "mode": baseline.get("mode", {}), "failed": failed_steps(baseline)}
    for run in sessions:
        pairs, unpaired = action_delays(run["bridge"])
        item = {"id": run["id"], "phases": phase_table(run), "resync": resync_rate(run["bridge"]),
                "delays": {}, "unpaired": unpaired, "failed": failed_steps(run)}
        for direction in ("host to join", "join to host"):
            chosen = [p for p in pairs if p["direction"] == direction]
            item["delays"][direction] = {"delay": _stats([p["delay_ms"] for p in chosen]),
                                         "own_wait": _stats([p["own_wait_ms"] for p in chosen]),
                                         "types": sorted({p["type"] for p in chosen
                                                          if p["type"] is not None})}
        report["sessions"].append(item)
        if report["baseline"] is not None:
            report["overhead"].append(overhead(report["baseline"]["phases"], item["phases"],
                                               run["id"]))
    return report


def _mean(values):
    values = [v for v in values if v is not None]
    return sum(values) / len(values) if values else None


def overhead(base_phases, run_phases, run_id):
    def by_label(table):
        out = {}
        for rows in table.values():
            for r in rows:
                out.setdefault(r["label"], []).append(r)
        return out

    base, run = by_label(base_phases), by_label(run_phases)
    rows = []
    for label in [lbl for lbl in base if lbl in run and lbl != "end"]:
        b_upd, r_upd = _mean([r["upd"] for r in base[label]]), _mean([r["upd"] for r in run[label]])
        b_sim, r_sim = _mean([r["sim"] for r in base[label]]), _mean([r["sim"] for r in run[label]])
        rows.append({"label": label, "base_upd": b_upd, "run_upd": r_upd,
                     "upd_ratio": r_upd / b_upd if b_upd and r_upd is not None else None,
                     "base_sim": b_sim, "run_sim": r_sim,
                     "sim_ratio": r_sim / b_sim if b_sim and r_sim is not None else None})
    return {"id": run_id, "rows": rows}


def _f(value, digits=1):
    return "n/a" if value is None else f"{value:.{digits}f}"


def _ms(stats, key):
    return "n/a" if stats.get(key) is None else f"{stats[key]:.0f}"


def to_markdown(report):
    out = ["## v1 acceptance measurement", ""]
    out.append("Criterion: `PROGRESS.md` section 5. Generated by `tools/mf3_v1_report.py` (D-159).")
    for item in report["sessions"]:
        out += ["", f"### Session run `{item['id']}`", "", "**1. Delay from an action to its execution "
                "on the other instance** (ms; `own wait` is the sender's wait for its own execution)", "",
                "| Direction | Actions | Median | 95th pct | Max | Own wait median | Lua types |",
                "| :--- | ---: | ---: | ---: | ---: | ---: | :--- |"]
        for direction, d in item["delays"].items():
            out.append(f"| {direction} | {d['delay']['n']} | {_ms(d['delay'], 'median')} | "
                       f"{_ms(d['delay'], 'p95')} | {_ms(d['delay'], 'max')} | "
                       f"{_ms(d['own_wait'], 'median')} | "
                       f"{', '.join(str(t) for t in d['types']) or '-'} |")
        if item["unpaired"]:
            out.append("")
            out.append(f"{item['unpaired']} sent actions had no execution on the other instance in "
                       f"the log (lost, refused, or the run ended first).")
        r = item["resync"]
        out += ["", "**2. Resyncs per hour of session**", ""]
        if r is None:
            out.append("No bridge.log in the run.")
        else:
            out.append(f"{r['unplanned']} resyncs not triggered by hand in {_f(r['session_sec'] / 60.0)} "
                       f"min of session ({'host' if r['host'] else 'longest session, no host found'}, pid "
                       f"{r['pid']}): **{_f(r['per_hour'], 2)} per hour**; all started {r['started']}, "
                       f"completed {r['completed']}, aborted {r['aborted']}, manual {r['manual']}, "
                       f"DESYNC lines {r['desync']}.")
        out += ["", "**3. Frame rate and simulation speed per phase**", ""]
        out += phase_markdown(item["phases"], report["ref_label"])
        out += failed_markdown(item["failed"])
    if report["baseline"] is not None:
        out += ["", f"### Baseline run without MF3 `{report['baseline']['id']}`", ""]
        mode = report["baseline"].get("mode") or {}
        if mode:
            own_save = mode.get("base_save") == "yes"
            out += [f"Native files taken out of the game folder: {mode.get('parked', '?')}; save "
                    f"`{mode.get('save', '?')}`" + ("" if own_save else
                    " (no -BaseSave: the MF3 Lua mods of the save still ran, only the native part was off)")
                    + ".", ""]
        out += phase_markdown(report["baseline"]["phases"], report["ref_label"])
        out += failed_markdown(report["baseline"].get("failed", []))
        for item in report["overhead"]:
            out += ["", f"**4. Overhead of the mod: `{item['id']}` against the baseline** "
                    "(mean of the instances; ratio < 1 means slower with the mod)", "",
                    "| Phase | upd/s without | upd/s with | Ratio | sim/s without | sim/s with | Ratio |",
                    "| :--- | ---: | ---: | ---: | ---: | ---: | ---: |"]
            for row in item["rows"]:
                out.append(f"| {row['label']} | {_f(row['base_upd'])} | {_f(row['run_upd'])} | "
                           f"{_f(row['upd_ratio'], 2)} | {_f(row['base_sim'], 2)} | "
                           f"{_f(row['run_sim'], 2)} | {_f(row['sim_ratio'], 2)} |")
            if not item["rows"]:
                out.append("| (no phase label in both runs) | | | | | | |")
    else:
        out += ["", "**4. Overhead of the mod:** not measured (no baseline run without MF3)."]
    out += ["", "`upd/s` follows the frame rate [HYPOTHESIS]; `x` = sim/s over the reference phase "
            f"`{report['ref_label']}` of the same instance; `sp` = GameSpeed.speedup read by the "
            "heartbeats; `req` = speeds the scenario asked for in the phase."]
    return "\n".join(out) + "\n"


def failed_markdown(failed):
    if not failed:
        return []
    out = ["", "Steps that did not pass (the phases after them may not be what the scenario meant):", ""]
    for f in failed:
        out.append(f"- slot {f['slot']}, step {f['i']} (`{f['op']}`, t={_f(f['t'], 0)} s): "
                   f"{f['status']}, `{f['info']}`")
    return out


def phase_markdown(table, ref_label):
    out = ["| Instance | Phase | Seconds | upd/s | sim/s | x | sp | req |",
           "| :--- | :--- | ---: | ---: | ---: | ---: | :--- | :--- |"]
    any_row = False
    for slot, rows in table.items():
        for r in rows:
            any_row = True
            out.append(f"| slot {slot} | {r['label']} | {_f(r['sec'], 0)} | {_f(r['upd'])} | "
                       f"{_f(r['sim'], 2)} | {_f(r['x'], 2)} | {', '.join(r['sp']) or '-'} | "
                       f"{', '.join(r['req']) or '-'} |")
    if not any_row:
        out.append(f"| - | no MARK labels (reference {ref_label}) | | | | | | |")
    return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--session", action="append", default=[], help="run dir of a session run")
    parser.add_argument("--baseline", help="run dir of the run without MF3")
    parser.add_argument("--ref-label", default="P1_1x", help="phase that counts as 1x")
    parser.add_argument("--out", help="write the Markdown here instead of stdout")
    parser.add_argument("--json", help="also write the numbers as JSON here")
    args = parser.parse_args(argv)
    if not args.session and not args.baseline:
        parser.error("give at least one --session or --baseline run dir")
    sessions = [read_run(p) for p in args.session]
    baseline = read_run(args.baseline) if args.baseline else None
    report = summarise(sessions, baseline, args.ref_label)
    text = to_markdown(report)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as handle:
            handle.write(text)
    else:
        sys.stdout.write(text)
    if args.json:
        with open(args.json, "w", encoding="utf-8") as handle:
            json.dump(report, handle, indent=2, default=str)
    return 0


if __name__ == "__main__":
    sys.exit(main())
