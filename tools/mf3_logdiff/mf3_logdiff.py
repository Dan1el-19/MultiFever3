#!/usr/bin/env python3
"""mf3_logdiff: porównanie logów i zapisów dwóch instancji MultiFever3 (lub nagrania i replayu).

Bez zależności (tylko biblioteka standardowa). Formaty wejścia i kody wyjścia:
docs/LOGDIFF.md. Przykład:

    python3 tools/mf3_logdiff/mf3_logdiff.py bridge.log commands.log
    python3 tools/mf3_logdiff/mf3_logdiff.py a.mf3l b.mf3l --json

Kody wyjścia: 0 = OK, 1 = DESYNC, 2 = błąd wejścia, 3 = INCONCLUSIVE (za mało danych).
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

# ---------------------------------------------------------------------------
# Stałe zgodne z kodem C++ (sync/include/mf3/sync/ports.hpp, flight_recorder.cpp)

MF3L_MAGIC = 0x4C46334D  # "M3FL" w bajtach little-endian
MF3L_VERSION = 1
TEXT_HEADER = "mf3 flight record:"
VALID_SPEEDS = (0, 1, 2, 4)
LANE_NAMES = {
    1: "finance",
    2: "entities",
    3: "sim_tick",
    4: "vehicles",
    5: "lines",
    6: "construction",
    7: "lua",
    8: "road_edges",
    9: "road_nodes",
    10: "world_clock",
    0x100: "exec_digest",
}
# mf3::core::kSumWorldClock i kClockGuardedSums (D-157): gdy obie strony odczytały lane 10, a liczniki
# aktualizacji symulacji są różne, DesyncDetector pomija w tym ticku lane 1, 8, 9 i 10 (strony stanęły
# w pauzie w różnych chwilach gry); narzędzie robi to samo.
WORLD_CLOCK_LANE = 10
CLOCK_GUARDED_LANES = (1, 8, 9, 10)
# mf3::core::kSumUnsampled (core/include/mf3/core/sync/state_sum.hpp): lane, którego strona nie
# odczytała (sumy świata poza pauzą, D-112). DesyncDetector pomija lane z tą wartością po którejkolwiek
# stronie; narzędzie robi to samo, inaczej każdy tick odczytany tylko po jednej stronie byłby różnicą.
SUM_UNSAMPLED = 0xFFFFFFFFFFFFFFFF
FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211
MASK64 = 0xFFFFFFFFFFFFFFFF

GUI_REF = "gs_guiUpdate"  # ref zdarzenia reseed z callbacku GUI (poza zakresem determinizmu)

EXIT_OK, EXIT_DESYNC, EXIT_ERROR, EXIT_INCONCLUSIVE = 0, 1, 2, 3


class FormatError(Exception):
    """Plik nie jest poprawnym wejściem (zła zawartość, obcięty, nieznana wersja)."""


def lane_name(lane: int) -> str:
    return LANE_NAMES.get(lane, "unknown")


def fnv1a64(data: bytes, seed: int = FNV_OFFSET) -> int:
    h = seed
    for b in data:
        h ^= b
        h = (h * FNV_PRIME) & MASK64
    return h


# ---------------------------------------------------------------------------
# Model zapisu (czarna skrzynka / log pełny)


@dataclass
class Cmd:
    company: int
    client: int
    seq: int
    kind: int
    length: int
    fnv: int
    data: bytes | None = None  # brak w zrzucie tekstowym

    def key(self) -> tuple[int, int, int, int, int, int]:
        return (self.company, self.client, self.seq, self.kind, self.length, self.fnv)

    def describe(self) -> str:
        return (
            f"company={self.company} client={self.client} seq={self.seq} kind={self.kind} "
            f"len={self.length} fnv={self.fnv:016x}"
        )


@dataclass
class Tick:
    tick: int
    paused: bool
    speed: int
    cmds: list[Cmd] = field(default_factory=list)
    granted: int | None = None  # tylko MF3L
    bundle_nonce: int | None = None  # tylko MF3L
    sums: dict[int, int] = field(default_factory=dict)


@dataclass
class Recording:
    path: str
    fmt: str  # "mf3l" | "text"
    nonce: int | None
    ticks: dict[int, Tick]
    desync: tuple[int, int] | None  # (tick, lane)
    duplicates: int = 0  # ticki zapisane więcej niż raz (ostatni wygrywa)

    def span(self) -> tuple[int, int] | None:
        if not self.ticks:
            return None
        return min(self.ticks), max(self.ticks)


class _Reader:
    def __init__(self, data: bytes) -> None:
        self.data = data
        self.pos = 0

    def take(self, n: int) -> bytes:
        if n < 0 or self.pos + n > len(self.data):
            raise FormatError("plik obcięty lub uszkodzony (czytanie poza końcem)")
        out = self.data[self.pos : self.pos + n]
        self.pos += n
        return out

    def u8(self) -> int:
        return self.take(1)[0]

    def u16(self) -> int:
        return struct.unpack("<H", self.take(2))[0]

    def u32(self) -> int:
        return struct.unpack("<I", self.take(4))[0]

    def u64(self) -> int:
        return struct.unpack("<Q", self.take(8))[0]

    def blob(self) -> bytes:
        return self.take(self.u32())

    def done(self) -> bool:
        return self.pos == len(self.data)


def _decode_bundle(blob: bytes) -> Tick:
    r = _Reader(blob)
    nonce = r.u64()
    target = r.u64()
    granted = r.u64()
    paused_raw = r.u8()
    speed = r.u8()
    count = r.u32()
    if paused_raw > 1 or granted < target or speed not in VALID_SPEEDS:
        raise FormatError(f"niepoprawny bundle ticku {target}")
    if count * 22 > len(blob):
        raise FormatError(f"bundle ticku {target}: liczba komend większa niż dane")
    cmds = []
    for _ in range(count):
        company, client, seq, kind = r.u32(), r.u32(), r.u64(), r.u16()
        data = r.blob()
        cmds.append(Cmd(company, client, seq, kind, len(data), fnv1a64(data), data))
    if not r.done():
        raise FormatError(f"bundle ticku {target}: dane po końcu")
    return Tick(target, bool(paused_raw), speed, cmds, granted, nonce)


def parse_mf3l(path: str, data: bytes) -> Recording:
    r = _Reader(data)
    if r.u32() != MF3L_MAGIC:
        raise FormatError("zła sygnatura MF3L")
    version = r.u32()
    if version != MF3L_VERSION:
        raise FormatError(f"nieobsługiwana wersja MF3L: {version} (narzędzie zna {MF3L_VERSION})")
    nonce = r.u64()
    count = r.u32()
    if count * 38 > len(data):
        raise FormatError("liczba rekordów większa niż rozmiar pliku")
    ticks: dict[int, Tick] = {}
    duplicates = 0
    for _ in range(count):
        tick = _decode_bundle(r.blob())
        for _ in range(r.u32()):
            lane = r.u16()
            tick.sums[lane] = r.u64()
        if tick.tick in ticks:
            duplicates += 1
        ticks[tick.tick] = tick
    desync = None
    if r.u8() == 1:
        t = r.u64()
        desync = (t, r.u16())
    if not r.done():
        raise FormatError("dane po końcu pliku MF3L")
    return Recording(path, "mf3l", nonce, ticks, desync, duplicates)


_RE_TEXT_HEAD = re.compile(r"^mf3 flight record: nonce=(\d+) ticks=(\d+)$")
_RE_TEXT_DESYNC = re.compile(r"^DESYNC at tick (\d+), first diverging lane (\d+)")
_RE_TEXT_TICK = re.compile(r"^tick (\d+) paused=([01]) speed=(\d+) cmds=(\d+)$")
_RE_TEXT_CMD = re.compile(
    r"^\s+cmd company=(\d+) client=(\d+) seq=(\d+) kind=(\d+) len=(\d+) fnv=([0-9a-f]{16})$"
)
_RE_TEXT_SUM = re.compile(r"^\s+sum (\d+)\([^)]*\)=([0-9a-f]{16})$")


def parse_text_record(path: str, text: str) -> Recording:
    lines = text.splitlines()
    head = _RE_TEXT_HEAD.match(lines[0]) if lines else None
    if not head:
        raise FormatError("brak nagłówka 'mf3 flight record:'")
    ticks: dict[int, Tick] = {}
    desync = None
    current: Tick | None = None
    duplicates = 0
    for number, line in enumerate(lines[1:], start=2):
        if not line.strip():
            continue
        if m := _RE_TEXT_DESYNC.match(line):
            desync = (int(m[1]), int(m[2]))
        elif m := _RE_TEXT_TICK.match(line):
            current = Tick(int(m[1]), m[2] == "1", int(m[3]))
            if current.tick in ticks:
                duplicates += 1
            ticks[current.tick] = current
        elif m := _RE_TEXT_CMD.match(line):
            if current is None:
                raise FormatError(f"linia {number}: komenda przed tickiem")
            current.cmds.append(
                Cmd(int(m[1]), int(m[2]), int(m[3]), int(m[4]), int(m[5]), int(m[6], 16))
            )
        elif m := _RE_TEXT_SUM.match(line):
            if current is None:
                raise FormatError(f"linia {number}: suma przed tickiem")
            current.sums[int(m[1])] = int(m[2], 16)
        else:
            raise FormatError(f"linia {number}: nieznany format: {line[:60]!r}")
    return Recording(path, "text", int(head[1]), ticks, desync, duplicates)


# ---------------------------------------------------------------------------
# Logi mostu (bridge.log, commands.log): "<ISO>Z pid=<N> <wiadomość>"

_RE_LOG_LINE = re.compile(r"^(\d{4}-\d\d-\d\dT[\d:.]+Z) pid=(\d+) (.*)$")
_RE_KV = re.compile(r"(\w+)=([^\s;,|]+)")


def _kv(text: str) -> dict[str, str]:
    return {k: v for k, v in _RE_KV.findall(text)}


def _int(value: str | None) -> int | None:
    if value is None:
        return None
    try:
        return int(value, 0)
    except ValueError:
        return None


@dataclass
class LogInfo:
    pid: int
    first_ts: str = ""
    last_ts: str = ""
    lines: int = 0
    tickmaps: list[tuple[int, int, int, int]] = field(default_factory=list)  # stepped, exp, obs, drift
    status: list[dict[str, Any]] = field(default_factory=list)
    samples: list[tuple[int, int, int, int]] = field(default_factory=list)  # n, known, tick, updates
    reseed_events: list[tuple[int, str, str]] = field(default_factory=list)  # counter, seed, ref
    reseed_nonces: list[int] = field(default_factory=list)
    reseed_counts: dict[str, int] = field(default_factory=dict)
    events: list[tuple[str, str, str]] = field(default_factory=list)  # ts, kind, text
    type_counts: dict[tuple[str, int], int] = field(default_factory=dict)
    counts_total: dict[str, int] = field(default_factory=dict)
    session_running: bool = False
    desyncs: list[tuple[int, str]] = field(default_factory=list)  # (tick, lane name)
    stopped: list[str] = field(default_factory=list)
    counters: dict[str, int] = field(default_factory=lambda: {"rejected": 0, "suppressed": 0, "exec_failed": 0})
    unparsed: int = 0
    # "sync: world sums tick=N accounts= edges= nodes=" (sync/src/world_sums.cpp, D-112): liczniki
    # odczytu sum świata w pauzie; linia "unsampled" tylko liczy przejścia w stan nieodczytany.
    world_sums: dict[int, tuple[int, int, int]] = field(default_factory=dict)  # tick -> (accounts, edges, nodes)
    world_unsampled: int = 0


def parse_log_text(text: str) -> dict[int, LogInfo]:
    """Zwraca LogInfo per pid. Wiersze spoza formatu (kontynuacje) są liczone w `unparsed`."""
    infos: dict[int, LogInfo] = {}
    building_counts: dict[int, bool] = {}
    for raw in text.splitlines():
        m = _RE_LOG_LINE.match(raw.rstrip("\r"))
        if not m:
            continue
        ts, pid, msg = m[1], int(m[2]), m[3]
        info = infos.setdefault(pid, LogInfo(pid, first_ts=ts))
        info.last_ts = ts
        info.lines += 1
        kv = _kv(msg)
        if msg.startswith("tickmap "):
            vals = [_int(kv.get(k)) for k in ("stepped_ticks", "expected_updates", "observed_updates", "drift")]
            if None not in vals:
                info.tickmaps.append(tuple(vals))  # type: ignore[arg-type]
        elif msg.startswith("sync status:"):
            row: dict[str, Any] = {"ts": ts}
            for key, value in kv.items():
                row[key] = None if value == "-" else _int(value)
            info.status.append(row)
        elif msg.startswith("gametime sample"):
            vals = [_int(kv.get(k)) for k in ("n", "known", "tickCount", "updateCount")]
            if None not in vals:
                info.samples.append(tuple(vals))  # type: ignore[arg-type]
        elif msg.startswith("reseed pending"):
            counter = _int(kv.get("counter"))
            if counter is not None:
                ref = msg.split("ref=", 1)[1].strip() if "ref=" in msg else ""
                info.reseed_events.append((counter, kv.get("seed", ""), ref))
        elif msg.startswith("reseed nonce="):
            nonce = _int(kv.get("nonce"))
            if nonce is not None:
                info.reseed_nonces.append(nonce)
        elif msg.startswith("reseed callbacks="):
            info.reseed_counts = {k: v for k, val in kv.items() if (v := _int(val)) is not None}
        elif msg.startswith("counts total="):
            building_counts[pid] = True
            info.type_counts = {}
            info.counts_total = {k: v for k, val in kv.items() if (v := _int(val)) is not None}
        elif msg.startswith("count caller="):
            caller, typ, n = kv.get("caller"), _int(kv.get("type")), _int(kv.get("n"))
            if caller is not None and typ is not None and n is not None:
                info.type_counts[(caller, typ)] = n
        elif msg.startswith("sync: world sums"):
            tick = _int(kv.get("tick"))
            vals = [_int(kv.get(k)) for k in ("accounts", "edges", "nodes")]
            if " unsampled" in msg:
                info.world_unsampled += 1
            elif tick is not None and None not in vals:
                info.world_sums[tick] = tuple(vals)  # type: ignore[assignment]
        elif msg.startswith("sync: session running"):
            info.session_running = True
            info.events.append((ts, "start", msg))
        elif msg.startswith("sync: DESYNC"):
            tick = _int(kv.get("tick"))
            info.desyncs.append((tick if tick is not None else -1, kv.get("lane", "?")))
            info.events.append((ts, "desync", msg))
        elif msg.startswith("sync: STOPPED"):
            reason = msg.split(":", 2)[2].strip() if msg.count(":") >= 2 else msg
            info.stopped.append(reason)
            info.events.append((ts, "stopped", msg))
            halted = re.search(r"session halted at tick (\d+) lane (\S+)", reason)
            if halted:
                info.desyncs.append((int(halted[1]), halted[2]))
        elif msg.startswith("sync: command rejected"):
            info.counters["rejected"] += 1
            why = re.search(r"\b(?:host_reason|error)=([^,]+?)\s*(?:,|$)", msg)
            key = "rejected:" + (why[1] if why else "?")
            info.counters[key] = info.counters.get(key, 0) + 1
            info.events.append((ts, "rejected", msg))
        elif msg.startswith("sync: command suppressed"):
            info.counters["suppressed"] += 1
            info.events.append((ts, "suppressed", msg))
        elif msg.startswith("sync: exec failed"):
            info.counters["exec_failed"] += 1
            info.events.append((ts, "exec_failed", msg))
        elif msg.startswith("sync WARNING") or msg.startswith("sync DISABLED") or "DISABLED:" in msg:
            info.events.append((ts, "warning", msg))
    return infos


# ---------------------------------------------------------------------------
# Wejście: wykrywanie formatu i przypisanie do instancji (A/B)


@dataclass
class Instance:
    label: str
    recording: Recording | None = None
    log: LogInfo | None = None
    sources: list[str] = field(default_factory=list)


def read_input(path: str) -> tuple[str, Any]:
    """Zwraca ("record", Recording) albo ("log", dict[pid, LogInfo])."""
    try:
        raw = Path(path).read_bytes()
    except OSError as exc:
        raise FormatError(f"{path}: nie można odczytać ({exc.strerror})") from exc
    try:
        if raw[:4] == struct.pack("<I", MF3L_MAGIC):
            return "record", parse_mf3l(path, raw)
        text = raw.decode("utf-8", errors="replace")
        if text.lstrip("﻿").startswith(TEXT_HEADER):
            return "record", parse_text_record(path, text.lstrip("﻿"))
        infos = parse_log_text(text)
        if infos:
            return "log", infos
    except FormatError as exc:
        raise FormatError(f"{path}: {exc}") from exc
    raise FormatError(f"{path}: nie rozpoznano formatu (ani MF3L, ani zrzut tekstowy, ani log mostu)")


def _merge_logs(parts: list[dict[int, LogInfo]]) -> dict[int, LogInfo]:
    """Skleja pliki (np. bridge.log + commands.log + .1) w jeden LogInfo na pid."""
    merged: dict[int, LogInfo] = {}
    for part in parts:
        for pid, info in part.items():
            if pid not in merged:
                merged[pid] = info
                continue
            into = merged[pid]
            for name in (
                "tickmaps", "status", "samples", "reseed_events", "reseed_nonces", "events", "desyncs", "stopped",
            ):
                getattr(into, name).extend(getattr(info, name))
            for name in ("reseed_counts", "type_counts", "counts_total"):
                if getattr(info, name):
                    setattr(into, name, getattr(info, name))
            for key, value in info.counters.items():
                into.counters[key] += value
            into.session_running |= info.session_running
            into.lines += info.lines
            into.unparsed += info.unparsed
            into.first_ts = min(into.first_ts, info.first_ts) if into.first_ts else info.first_ts
            into.last_ts = max(into.last_ts, info.last_ts)
    return merged


def build_instances(
    files_a: list[str], files_b: list[str], pid_a: int | None, pid_b: int | None
) -> tuple[list[Instance], list[str]]:
    """Dwie instancje (A, B) z plików. Tryb jawny (-a/-b) lub automatyczny (same ścieżki)."""
    notes: list[str] = []
    explicit = bool(files_b) or pid_a is not None or pid_b is not None
    if explicit:
        sides = [(files_a, pid_a, "A"), (files_b, pid_b, "B")]
        out = []
        for files, pid, label in sides:
            inst = Instance(label, sources=list(files))
            logs: list[dict[int, LogInfo]] = []
            for f in files:
                kind, payload = read_input(f)
                if kind == "record":
                    if inst.recording is not None:
                        raise FormatError(f"strona {label}: więcej niż jeden zapis")
                    inst.recording = payload
                else:
                    logs.append(payload)
            if logs:
                merged = _merge_logs(logs)
                inst.log = _pick_pid(merged, pid, label)
            out.append(inst)
        return out, notes

    records: list[Recording] = []
    logs = []
    for f in files_a:
        kind, payload = read_input(f)
        (records if kind == "record" else logs).append(payload)
    merged = _merge_logs(logs)
    pids = sorted(merged, key=lambda p: (merged[p].first_ts, p))
    if len(records) > 2:
        raise FormatError("za dużo zapisów (maks. 2: A i B)")
    if len(pids) > 2:
        raise FormatError(
            f"w logach jest {len(pids)} procesów (pid: {', '.join(map(str, pids))}); "
            "wskaż dwa przez --pid-a/--pid-b z -a/-b"
        )
    a, b = Instance("A"), Instance("B")
    for inst, rec in zip((a, b), records):
        inst.recording = rec
        inst.sources.append(rec.path)
    for inst, pid in zip((a, b), pids):
        inst.log = merged[pid]
    if pids and len(pids) == 2:
        notes.append("pid przypisane do A/B wg czasu pierwszego wpisu (nadpisz: -a/-b, --pid-a/--pid-b)")
    if records and pids and len(records) == 2 and len(pids) == 2:
        notes.append("zapisy i pid łączone kolejnością: sprawdź, czy A=zapis 1=pid 1")
    return [a, b], notes


def _pick_pid(merged: dict[int, LogInfo], pid: int | None, label: str) -> LogInfo:
    if pid is not None:
        if pid not in merged:
            raise FormatError(f"strona {label}: brak pid {pid} w logach (są: {', '.join(map(str, merged))})")
        return merged[pid]
    if len(merged) != 1:
        raise FormatError(
            f"strona {label}: w logach jest {len(merged)} procesów ({', '.join(map(str, merged))}); podaj --pid-{label.lower()}"
        )
    return next(iter(merged.values()))


# ---------------------------------------------------------------------------
# Porównanie zapisów


@dataclass
class CmdDiff:
    tick: int
    index: int
    a: Cmd | None
    b: Cmd | None
    first_byte: int | None = None  # pierwszy różny bajt danych (gdy oba mają dane)


@dataclass
class TickDiff:
    tick: int
    fields: list[tuple[str, Any, Any]] = field(default_factory=list)  # (pole, A, B)
    cmds: list[CmdDiff] = field(default_factory=list)


@dataclass
class SumDiff:
    tick: int
    lanes: list[tuple[int, int | None, int | None]]  # (lane, A, B) tylko różne


@dataclass
class RecordComparison:
    common: int = 0
    only_a: list[int] = field(default_factory=list)  # w zakresie wspólnym, brak u B
    only_b: list[int] = field(default_factory=list)
    range_a: tuple[int, int] | None = None
    range_b: tuple[int, int] | None = None
    overlap: tuple[int, int] | None = None
    tick_diffs: list[TickDiff] = field(default_factory=list)
    sum_diffs: list[SumDiff] = field(default_factory=list)
    sums_compared: int = 0  # liczba (tick, lane) porównanych
    ticks_with_sums: int = 0
    one_sided_sums: int = 0  # tick ma sumy tylko z jednej strony
    sums_unsampled: int = 0  # (tick, lane) pominięte: SUM_UNSAMPLED po którejś stronie
    sums_clock_skipped: int = 0  # (tick, lane) pominięte: różne zegary świata (lane 10, D-157)
    cmds_a: int = 0
    cmds_b: int = 0
    nonce_mismatch: bool = False
    desync_notes: list[tuple[str, int, int]] = field(default_factory=list)  # (A/B, tick, lane)
    mixed_formats: bool = False


def _diff_cmds(tick: int, a: list[Cmd], b: list[Cmd]) -> list[CmdDiff]:
    out = []
    for i in range(max(len(a), len(b))):
        ca = a[i] if i < len(a) else None
        cb = b[i] if i < len(b) else None
        if ca is not None and cb is not None and ca.key() == cb.key():
            continue
        first = None
        if ca is not None and cb is not None and ca.data is not None and cb.data is not None:
            for k, (x, y) in enumerate(zip(ca.data, cb.data)):
                if x != y:
                    first = k
                    break
            else:
                first = min(len(ca.data), len(cb.data)) if len(ca.data) != len(cb.data) else None
        out.append(CmdDiff(tick, i, ca, cb, first))
    return out


def compare_recordings(a: Recording, b: Recording) -> RecordComparison:
    res = RecordComparison(range_a=a.span(), range_b=b.span())
    res.mixed_formats = a.fmt != b.fmt
    res.nonce_mismatch = a.nonce != b.nonce
    for label, rec in (("A", a), ("B", b)):
        if rec.desync is not None:
            res.desync_notes.append((label, rec.desync[0], rec.desync[1]))
    if res.range_a and res.range_b:
        lo = max(res.range_a[0], res.range_b[0])
        hi = min(res.range_a[1], res.range_b[1])
        if lo <= hi:
            res.overlap = (lo, hi)
    if res.overlap is None:
        return res
    lo, hi = res.overlap
    for t in range(lo, hi + 1):
        ta, tb = a.ticks.get(t), b.ticks.get(t)
        if ta is None and tb is None:
            continue
        if ta is None:
            res.only_b.append(t)
            continue
        if tb is None:
            res.only_a.append(t)
            continue
        res.common += 1
        res.cmds_a += len(ta.cmds)
        res.cmds_b += len(tb.cmds)
        diff = TickDiff(t)
        if ta.paused != tb.paused:
            diff.fields.append(("paused", ta.paused, tb.paused))
        if ta.speed != tb.speed:
            diff.fields.append(("speed", ta.speed, tb.speed))
        if ta.granted is not None and tb.granted is not None and ta.granted != tb.granted:
            diff.fields.append(("granted_tick", ta.granted, tb.granted))
        if ta.bundle_nonce is not None and tb.bundle_nonce is not None and ta.bundle_nonce != tb.bundle_nonce:
            diff.fields.append(("world_nonce", ta.bundle_nonce, tb.bundle_nonce))
        diff.cmds = _diff_cmds(t, ta.cmds, tb.cmds)
        if diff.fields or diff.cmds:
            res.tick_diffs.append(diff)
        if ta.sums and tb.sums:
            res.ticks_with_sums += 1
            lanes = sorted(set(ta.sums) | set(tb.sums))
            different = []
            ca, cb = ta.sums.get(WORLD_CLOCK_LANE), tb.sums.get(WORLD_CLOCK_LANE)
            clocks_differ = (ca is not None and cb is not None and SUM_UNSAMPLED not in (ca, cb)
                             and ca != cb)
            for lane in lanes:
                va, vb = ta.sums.get(lane), tb.sums.get(lane)
                if va == SUM_UNSAMPLED or vb == SUM_UNSAMPLED:
                    res.sums_unsampled += 1
                    continue
                if clocks_differ and lane in CLOCK_GUARDED_LANES and va is not None and vb is not None:
                    res.sums_clock_skipped += 1
                    continue
                res.sums_compared += 1
                if va != vb:
                    different.append((lane, va, vb))
            if different:
                res.sum_diffs.append(SumDiff(t, different))
        elif ta.sums or tb.sums:
            res.one_sided_sums += 1
    return res


# ---------------------------------------------------------------------------
# Porównanie logów mostu: dryf, reseed, zdarzenia odrzucone


@dataclass
class DriftStats:
    samples: int = 0
    first: int | None = None
    last: int | None = None
    min: int | None = None
    max: int | None = None
    first_nonzero_stepped: int | None = None
    per_1000_ticks: float | None = None  # nachylenie: zmiana dryfu na 1000 ticków z krokami
    last_stepped: int | None = None


def drift_stats(log: LogInfo) -> DriftStats:
    st = DriftStats()
    rows = log.tickmaps
    if not rows:
        # zapasowo: dryf z linii "sync status"
        drifts = [r["drift"] for r in log.status if r.get("drift") is not None]
        if drifts:
            st.samples, st.first, st.last = len(drifts), drifts[0], drifts[-1]
            st.min, st.max = min(drifts), max(drifts)
        return st
    st.samples = len(rows)
    st.first, st.last = rows[0][3], rows[-1][3]
    st.min, st.max = min(r[3] for r in rows), max(r[3] for r in rows)
    st.last_stepped = rows[-1][0]
    for stepped, _exp, _obs, drift in rows:
        if drift != 0:
            st.first_nonzero_stepped = stepped
            break
    span = rows[-1][0] - rows[0][0]
    if span > 0:
        st.per_1000_ticks = (rows[-1][3] - rows[0][3]) * 1000.0 / span
    return st


@dataclass
class LogComparison:
    drift_a: DriftStats
    drift_b: DriftStats
    observed_delta_max: int | None = None  # max |obs_a - obs_b| przy równym stepped_ticks
    observed_delta_first: tuple[int, int] | None = None  # (stepped_ticks, delta) pierwszy ≠ 0
    observed_aligned: int = 0
    sample_delta_max: int | None = None
    sample_aligned: int = 0
    reseed_a: int = 0
    reseed_b: int = 0
    reseed_first_diff: tuple[int, Any, Any] | None = None  # (indeks, A, B)
    reseed_nonce_diff: bool = False
    reseed_gui_skipped: tuple[int, int] = (0, 0)  # (A, B) zdarzeń gs_guiUpdate pominiętych
    type_count_diffs: list[tuple[tuple[str, int], int | None, int | None]] = field(default_factory=list)
    last_tick_a: int | None = None
    last_tick_b: int | None = None
    world_aligned: int = 0  # ticki odczytane po obu stronach
    world_first_diff: tuple[int, tuple[int, int, int], tuple[int, int, int]] | None = None  # (tick, A, B)
    world_last: tuple[tuple[int, tuple[int, int, int]] | None, tuple[int, tuple[int, int, int]] | None] = (None, None)


def _last_status_value(log: LogInfo, key: str) -> int | None:
    for row in reversed(log.status):
        if row.get(key) is not None:
            return row[key]
    return None


def compare_logs(a: LogInfo, b: LogInfo) -> LogComparison:
    res = LogComparison(drift_stats(a), drift_stats(b))
    map_a = {r[0]: r[2] for r in a.tickmaps}
    map_b = {r[0]: r[2] for r in b.tickmaps}
    deltas = []
    for stepped in sorted(set(map_a) & set(map_b)):
        delta = map_a[stepped] - map_b[stepped]
        deltas.append(abs(delta))
        if delta != 0 and res.observed_delta_first is None:
            res.observed_delta_first = (stepped, delta)
    res.observed_aligned = len(deltas)
    res.observed_delta_max = max(deltas) if deltas else None

    sa = {s[0]: s for s in a.samples if s[1] == 1}
    sb = {s[0]: s for s in b.samples if s[1] == 1}
    common = sorted(set(sa) & set(sb))
    if common:
        base_a, base_b = sa[common[0]][3], sb[common[0]][3]
        res.sample_delta_max = max(abs((sa[n][3] - base_a) - (sb[n][3] - base_b)) for n in common)
        res.sample_aligned = len(common)

    # Callbacki GUI (gs_guiUpdate) czytają licznik w dowolnej fazie względem kroków symulacji,
    # więc ±1 między instancjami to wyścig, nie rozjazd (docs/re_notes/mpfever_blockers_40444.md §4;
    # losowania GUI nie wpływają na symulację). Wyłączone z porównania sekwencji.
    ev_a = [e for e in a.reseed_events if GUI_REF not in e[2]]
    ev_b = [e for e in b.reseed_events if GUI_REF not in e[2]]
    res.reseed_gui_skipped = (len(a.reseed_events) - len(ev_a), len(b.reseed_events) - len(ev_b))
    res.reseed_a, res.reseed_b = len(ev_a), len(ev_b)
    for i, (ea, eb) in enumerate(zip(ev_a, ev_b)):
        if ea != eb:
            res.reseed_first_diff = (i, ea, eb)
            break
    res.reseed_nonce_diff = bool(a.reseed_nonces and b.reseed_nonces and a.reseed_nonces[-1] != b.reseed_nonces[-1])

    for key in sorted(set(a.type_counts) | set(b.type_counts)):
        va, vb = a.type_counts.get(key), b.type_counts.get(key)
        if va != vb:
            res.type_count_diffs.append((key, va, vb))
    res.last_tick_a = _last_status_value(a, "tick")
    res.last_tick_b = _last_status_value(b, "tick")

    # Sumy świata: na tym samym ticku obie strony odczytały świat w pauzie, więc liczba kont,
    # krawędzi i węzłów musi być równa; różnica pokazuje, po której stronie brakuje drogi.
    for tick in sorted(set(a.world_sums) & set(b.world_sums)):
        res.world_aligned += 1
        wa, wb = a.world_sums[tick], b.world_sums[tick]
        if wa != wb and res.world_first_diff is None:
            res.world_first_diff = (tick, wa, wb)
    last = []
    for lg in (a, b):
        last.append((max(lg.world_sums), lg.world_sums[max(lg.world_sums)]) if lg.world_sums else None)
    res.world_last = (last[0], last[1])
    return res


# ---------------------------------------------------------------------------
# Wynik całościowy


@dataclass
class Verdict:
    result: str  # OK | DESYNC | INCONCLUSIVE
    reasons: list[str] = field(default_factory=list)
    warnings: list[str] = field(default_factory=list)
    basis: list[str] = field(default_factory=list)

    @property
    def exit_code(self) -> int:
        return {"OK": EXIT_OK, "DESYNC": EXIT_DESYNC}.get(self.result, EXIT_INCONCLUSIVE)


def decide(
    inst: list[Instance],
    rec: RecordComparison | None,
    logs: LogComparison | None,
    max_drift: int | None,
) -> Verdict:
    v = Verdict("INCONCLUSIVE")
    desync = False

    if rec is not None:
        if rec.sum_diffs:
            first = rec.sum_diffs[0]
            lanes = ", ".join(f"{lane_name(lane)}({lane})" for lane, _, _ in first.lanes)
            v.reasons.append(f"sumy różne od ticku {first.tick}, lane: {lanes}")
            desync = True
        if rec.tick_diffs:
            v.reasons.append(f"bundle/komendy różne od ticku {rec.tick_diffs[0].tick}")
            desync = True
        for label, tick, lane in rec.desync_notes:
            v.reasons.append(f"zapis {label} zawiera notatkę DESYNC: tick {tick}, lane {lane_name(lane)}({lane})")
            desync = True
        if rec.common:
            v.basis.append(f"ticki wspólne: {rec.common}")
        if rec.sums_compared:
            v.basis.append(f"sumy: {rec.sums_compared} porównań w {rec.ticks_with_sums} tickach")
        if rec.sums_unsampled:
            v.basis.append(f"pominięte nieodczytane sumy: {rec.sums_unsampled}")
        if rec.sums_clock_skipped:
            v.basis.append(f"pominięte sumy świata przy różnym zegarze świata: {rec.sums_clock_skipped}")
        if rec.overlap is None and rec.range_a and rec.range_b:
            v.warnings.append(f"zapisy nie mają wspólnych ticków (A {rec.range_a[0]}..{rec.range_a[1]}, B {rec.range_b[0]}..{rec.range_b[1]})")
        if rec.nonce_mismatch:
            v.warnings.append("różny nonce świata: to nie jest ta sama sesja")
        if rec.only_a or rec.only_b:
            v.warnings.append(f"luki w zakresie wspólnym: brak {len(rec.only_a)} ticków u B, {len(rec.only_b)} u A")
        if rec.one_sided_sums:
            v.warnings.append(f"{rec.one_sided_sums} ticków ma sumy tylko po jednej stronie")
        if rec.common and rec.sums_compared == 0 and not rec.desync_notes:
            if rec.sums_unsampled:
                v.warnings.append("wszystkie wspólne sumy nieodczytane po którejś stronie: porównano tylko komendy")
            else:
                v.warnings.append("zapisy bez sum stanu: porównano tylko komendy")
    for i in inst:
        if i.recording is not None and i.recording.duplicates:
            v.warnings.append(f"{i.label}: {i.recording.duplicates} ticków zapisanych wielokrotnie (liczy ostatni)")

    log_desync = False
    abnormal_stop = False
    for i in inst:
        if i.log is None:
            continue
        for tick, lane in i.log.desyncs:
            v.reasons.append(f"log {i.label} (pid {i.log.pid}): DESYNC tick {tick}, lane {lane}")
            log_desync = True
        for reason in i.log.stopped:
            if not reason.startswith("session halted"):
                v.warnings.append(f"log {i.label}: sesja zakończona: {reason}")
                abnormal_stop = True
        if i.log.counts_total.get("events_dropped", 0):
            v.warnings.append(f"log {i.label}: logger zgubił {i.log.counts_total['events_dropped']} zdarzeń")
    desync = desync or log_desync

    if logs is not None:
        if logs.reseed_first_diff is not None:
            idx, ea, eb = logs.reseed_first_diff
            v.reasons.append(f"reseed: sekwencja różni się od zdarzenia #{idx + 1}: A={ea[:2]} B={eb[:2]}")
            desync = True
        if logs.reseed_nonce_diff:
            v.warnings.append("różny nonce reseedu między instancjami")
        if logs.world_first_diff is not None:
            tick, wa, wb = logs.world_first_diff
            v.reasons.append(
                f"sumy świata różne od ticku {tick}: A konta/krawędzie/węzły={wa[0]}/{wa[1]}/{wa[2]}, "
                f"B={wb[0]}/{wb[1]}/{wb[2]}")
            desync = True
        if logs.world_aligned:
            v.basis.append(f"sumy świata: {logs.world_aligned} wspólnych odczytów")
        if max_drift is not None:
            worst = max(
                abs(x) for x in (
                    logs.drift_a.min, logs.drift_a.max, logs.drift_b.min, logs.drift_b.max,
                ) if x is not None
            ) if any(x is not None for x in (logs.drift_a.min, logs.drift_a.max, logs.drift_b.min, logs.drift_b.max)) else 0
            if worst > max_drift:
                v.reasons.append(f"dryf tick↔updateCount {worst} > limit {max_drift}")
                desync = True
            if logs.observed_delta_max is not None and logs.observed_delta_max > max_drift:
                v.reasons.append(f"rozjazd updateCount między instancjami {logs.observed_delta_max} > limit {max_drift}")
                desync = True
        if logs.observed_aligned:
            v.basis.append(f"dryf: {logs.observed_aligned} wspólnych próbek tickmap")
        if logs.reseed_a or logs.reseed_b:
            v.basis.append(f"reseed: {min(logs.reseed_a, logs.reseed_b)} zdarzeń porównanych")

    ran = any(i.log is not None and (i.log.session_running or i.log.status) for i in inst)
    compared = rec is not None and rec.common > 0

    if desync:
        v.result = "DESYNC"
    elif compared:
        v.result = "OK"
    elif ran and not abnormal_stop:
        v.result = "OK"
        v.basis.append("tylko logi: brak sum stanu, sprawdzono DESYNC/STOPPED, dryf i reseed")
        v.warnings.append("wynik OK oparty wyłącznie na logach: bez sum nie wykryje rozbieżności stanu")
    else:
        v.result = "INCONCLUSIVE"
        if not v.reasons:
            v.reasons.append("za mało danych do porównania (brak wspólnych ticków i brak działającej sesji w logach)")
    return v


# ---------------------------------------------------------------------------
# Raport


def _hexv(v: int | None) -> str:
    return "-" if v is None else f"{v:016x}"


def render_text(
    inst: list[Instance],
    rec: RecordComparison | None,
    logs: LogComparison | None,
    verdict: Verdict,
    notes: list[str],
    max_show: int,
) -> str:
    out: list[str] = []
    w = out.append
    w(f"WYNIK: {verdict.result}")
    for r in verdict.reasons:
        w(f"  - {r}")
    w("")
    for i in inst:
        parts = []
        if i.recording:
            s = i.recording.span()
            rng = f"ticki {s[0]}..{s[1]}, {len(i.recording.ticks)} zapisanych" if s else "pusty"
            parts.append(f"zapis {i.recording.fmt} {Path(i.recording.path).name} ({rng})")
        if i.log:
            parts.append(f"log pid {i.log.pid} ({i.log.lines} wierszy, {i.log.first_ts}..{i.log.last_ts})")
        w(f"{i.label}: " + ("; ".join(parts) if parts else "(brak danych)"))
    for n in notes:
        w(f"uwaga: {n}")
    if verdict.basis:
        w("podstawa: " + "; ".join(verdict.basis))

    if rec is not None and (rec.common or rec.overlap or rec.desync_notes):
        w("")
        w("== Rozbieżność stanu (sumy per lane) ==")
        if rec.sum_diffs:
            first = rec.sum_diffs[0]
            w(f"pierwszy tick z różnicą sum: {first.tick}")
            for lane, va, vb in first.lanes:
                w(f"  lane {lane} {lane_name(lane)}: A={_hexv(va)} B={_hexv(vb)}")
            w(f"ticków z różnymi sumami: {len(rec.sum_diffs)} z {rec.ticks_with_sums}")
            for sd in rec.sum_diffs[1:max_show]:
                lanes = ",".join(str(lane) for lane, _, _ in sd.lanes)
                w(f"  tick {sd.tick}: lane {lanes}")
            if len(rec.sum_diffs) > max_show:
                w(f"  ... (+{len(rec.sum_diffs) - max_show} ticków, --max-show)")
        elif rec.sums_compared:
            w(f"brak różnic ({rec.sums_compared} porównań w {rec.ticks_with_sums} tickach)")
        else:
            w("brak sum do porównania w zakresie wspólnym")
        if rec.sums_unsampled:
            w(f"pominięto {rec.sums_unsampled} par (tick, lane) z sumą nieodczytaną po którejś stronie")
        if rec.sums_clock_skipped:
            w(f"pominięto {rec.sums_clock_skipped} par (tick, lane) sum świata: różny zegar świata (lane 10)")

        w("")
        w("== Sekwencja komend ==")
        w(f"ticki porównane: {rec.common}; komendy A={rec.cmds_a} B={rec.cmds_b}")
        if rec.tick_diffs:
            w(f"ticków z różnicą bundle/komend: {len(rec.tick_diffs)}; pierwszy: {rec.tick_diffs[0].tick}")
            for td in rec.tick_diffs[:max_show]:
                w(f"  tick {td.tick}:")
                for name, va, vb in td.fields:
                    w(f"    {name}: A={va} B={vb}")
                for cd in td.cmds[:max_show]:
                    w(f"    cmd #{cd.index}: A={cd.a.describe() if cd.a else '(brak)'}")
                    w(f"    {' ' * len(f'cmd #{cd.index}')}  B={cd.b.describe() if cd.b else '(brak)'}"
                      + (f"  [pierwszy różny bajt danych: {cd.first_byte}]" if cd.first_byte is not None else ""))
                if len(td.cmds) > max_show:
                    w(f"    ... (+{len(td.cmds) - max_show} komend)")
            if len(rec.tick_diffs) > max_show:
                w(f"  ... (+{len(rec.tick_diffs) - max_show} ticków)")
        else:
            w("identyczna (kolejność, klient, seq, rodzaj, długość i FNV danych)")
        if rec.only_a or rec.only_b:
            w(f"luki: brak u B {_ranges(rec.only_a)}; brak u A {_ranges(rec.only_b)}")
        if rec.range_a and rec.range_b:
            w(f"zakres A {rec.range_a[0]}..{rec.range_a[1]}, B {rec.range_b[0]}..{rec.range_b[1]}"
              + (f", wspólny {rec.overlap[0]}..{rec.overlap[1]}" if rec.overlap else ", brak wspólnego"))
        for label, tick, lane in rec.desync_notes:
            w(f"zapis {label}: DESYNC na ticku {tick}, lane {lane_name(lane)}({lane})")

    if logs is not None:
        w("")
        w("== Dryf tick↔updateCount (tickmap) ==")
        for label, d in (("A", logs.drift_a), ("B", logs.drift_b)):
            if d.samples == 0:
                w(f"{label}: brak próbek")
                continue
            slope = f", trend {d.per_1000_ticks:+.2f} / 1000 ticków" if d.per_1000_ticks is not None else ""
            nz = f", pierwszy ≠0 przy stepped_ticks={d.first_nonzero_stepped}" if d.first_nonzero_stepped is not None else ", zawsze 0"
            w(f"{label}: {d.samples} próbek, dryf {d.first}→{d.last} (min {d.min}, max {d.max}){slope}{nz}")
        if logs.observed_aligned:
            first = f"; pierwsza różnica przy stepped_ticks={logs.observed_delta_first[0]} (Δ={logs.observed_delta_first[1]:+d})" if logs.observed_delta_first else ""
            w(f"A vs B (równe stepped_ticks, {logs.observed_aligned} próbek): max |Δ observed_updates| = {logs.observed_delta_max}{first}")
        else:
            w("A vs B: brak wspólnych próbek tickmap")
        if logs.sample_aligned:
            w(f"gametime sample (równe n, {logs.sample_aligned}): max |Δ updateCount względem pierwszej próbki| = {logs.sample_delta_max}")
        if logs.last_tick_a is not None or logs.last_tick_b is not None:
            w(f"ostatni tick w logu: A={logs.last_tick_a} B={logs.last_tick_b}")
        if any(logs.world_last):
            w("")
            w("== Sumy świata (world_sums=1, odczyt w pauzie) ==")
            for label, last in zip(("A", "B"), logs.world_last):
                w(f"{label}: " + ("brak odczytów" if last is None else
                                  f"ostatni tick {last[0]}: konta={last[1][0]} krawędzie={last[1][1]} węzły={last[1][2]}"))
            if logs.world_first_diff is not None:
                tick, wa, wb = logs.world_first_diff
                w(f"pierwsza różnica na ticku {tick}: A {wa[0]}/{wa[1]}/{wa[2]}, B {wb[0]}/{wb[1]}/{wb[2]}")
            elif logs.world_aligned:
                w(f"zgodne na {logs.world_aligned} wspólnych tickach")
            else:
                w("brak ticku odczytanego po obu stronach")

    if any(i.log for i in inst):
        w("")
        w("== Statystyki ==")
        for i in inst:
            if not i.log:
                continue
            lg = i.log
            rc = lg.reseed_counts
            rs = (
                f"reseed callbacks={rc.get('callbacks', 0)} applied={rc.get('applied', 0)} refused={rc.get('refused', 0)} "
                f"explicit={rc.get('explicit', 0)} stale={rc.get('stale', 0)} nocounter={rc.get('nocounter', 0)}"
                if rc else "reseed: brak liczników"
            )
            w(f"{i.label}: {rs}; zdarzeń reseed w logu: {len(lg.reseed_events)}")
            last = lg.status[-1] if lg.status else {}
            gate = " ".join(f"{k}={last[k]}" for k in ("intercepted", "dropped", "passed_sim", "other_thread", "taken", "released", "pending", "remote_refused") if last.get(k) is not None)
            w(f"   odrzucone/problemy: rejected={lg.counters['rejected']} suppressed={lg.counters['suppressed']} exec_failed={lg.counters['exec_failed']}"
              + (f"; bramka: {gate}" if gate else ""))
            reasons = {k[9:]: v for k, v in lg.counters.items() if k.startswith("rejected:")}
            if reasons:
                w("   powody odrzucenia: " + " ".join(f"{k}={v}" for k, v in sorted(reasons.items())))
        if logs is not None:
            if logs.reseed_first_diff is None and logs.reseed_a and logs.reseed_b:
                w(f"reseed A vs B: sekwencje zgodne ({min(logs.reseed_a, logs.reseed_b)} zdarzeń)")
            if any(logs.reseed_gui_skipped):
                w(f"reseed: pominięto zdarzenia gs_guiUpdate (A={logs.reseed_gui_skipped[0]}, B={logs.reseed_gui_skipped[1]})")
            elif logs.reseed_first_diff is not None:
                idx, ea, eb = logs.reseed_first_diff
                w(f"reseed A vs B: różnica w zdarzeniu #{idx + 1}: A counter={ea[0]} seed={ea[1]}; B counter={eb[0]} seed={eb[1]}")
            if logs.type_count_diffs:
                w(f"liczniki komend (commands.log) różne dla {len(logs.type_count_diffs)} kluczy (caller,type):")
                for (caller, typ), va, vb in logs.type_count_diffs[:max_show]:
                    w(f"  caller={caller} type={typ}: A={va} B={vb}")
        events = [(i.label, e) for i in inst if i.log for e in i.log.events if e[1] in ("desync", "stopped", "warning", "exec_failed")]
        if events:
            w("zdarzenia:")
            for label, (ts, kind, text) in events[:max_show * 2]:
                w(f"  {label} {ts} {kind}: {text}")

    if verdict.warnings:
        w("")
        w("== Ostrzeżenia ==")
        for x in verdict.warnings:
            w(f"  - {x}")
    return "\n".join(out) + "\n"


def _ranges(ticks: list[int]) -> str:
    if not ticks:
        return "-"
    out, start, prev = [], ticks[0], ticks[0]
    for t in ticks[1:]:
        if t != prev + 1:
            out.append((start, prev))
            start = t
        prev = t
    out.append((start, prev))
    return ",".join(f"{a}" if a == b else f"{a}-{b}" for a, b in out[:8]) + (" ..." if len(out) > 8 else "")


def to_json(inst: list[Instance], rec: RecordComparison | None, logs: LogComparison | None, verdict: Verdict, notes: list[str]) -> dict[str, Any]:
    def cmd(c: Cmd | None) -> Any:
        return None if c is None else {"company": c.company, "client": c.client, "seq": c.seq, "kind": c.kind, "len": c.length, "fnv": f"{c.fnv:016x}"}

    data: dict[str, Any] = {
        "result": verdict.result,
        "reasons": verdict.reasons,
        "warnings": verdict.warnings,
        "basis": verdict.basis,
        "notes": notes,
        "instances": [
            {
                "label": i.label,
                "record": None if not i.recording else {"path": i.recording.path, "format": i.recording.fmt, "ticks": len(i.recording.ticks), "span": i.recording.span()},
                "log_pid": None if not i.log else i.log.pid,
            }
            for i in inst
        ],
    }
    if rec is not None:
        data["records"] = {
            "common_ticks": rec.common,
            "overlap": rec.overlap,
            "missing_in_b": rec.only_a,
            "missing_in_a": rec.only_b,
            "sums_compared": rec.sums_compared,
            "sums_unsampled": rec.sums_unsampled,
            "sums_clock_skipped": rec.sums_clock_skipped,
            "first_sum_diff": None if not rec.sum_diffs else {
                "tick": rec.sum_diffs[0].tick,
                "lanes": [{"lane": lane, "name": lane_name(lane), "a": va, "b": vb} for lane, va, vb in rec.sum_diffs[0].lanes],
            },
            "sum_diff_ticks": [d.tick for d in rec.sum_diffs],
            "command_diff_ticks": [d.tick for d in rec.tick_diffs],
            "first_command_diff": None if not rec.tick_diffs else {
                "tick": rec.tick_diffs[0].tick,
                "fields": [{"name": n, "a": a, "b": b} for n, a, b in rec.tick_diffs[0].fields],
                "cmds": [{"index": c.index, "a": cmd(c.a), "b": cmd(c.b), "first_byte": c.first_byte} for c in rec.tick_diffs[0].cmds],
            },
            "desync_notes": [{"side": s, "tick": t, "lane": lane} for s, t, lane in rec.desync_notes],
        }
    if logs is not None:
        def drift(d: DriftStats) -> dict[str, Any]:
            return {"samples": d.samples, "first": d.first, "last": d.last, "min": d.min, "max": d.max,
                    "first_nonzero_stepped_ticks": d.first_nonzero_stepped, "per_1000_ticks": d.per_1000_ticks}
        data["logs"] = {
            "drift_a": drift(logs.drift_a),
            "drift_b": drift(logs.drift_b),
            "observed_delta_max": logs.observed_delta_max,
            "observed_aligned": logs.observed_aligned,
            "reseed_events": {"a": logs.reseed_a, "b": logs.reseed_b, "first_diff_index": None if logs.reseed_first_diff is None else logs.reseed_first_diff[0]},
            "counters": {i.label: i.log.counters for i in inst if i.log},
            "reseed_counts": {i.label: i.log.reseed_counts for i in inst if i.log},
            "world_sums": {
                "aligned": logs.world_aligned,
                "first_diff": None if logs.world_first_diff is None else {
                    "tick": logs.world_first_diff[0],
                    "a": dict(zip(("accounts", "edges", "nodes"), logs.world_first_diff[1])),
                    "b": dict(zip(("accounts", "edges", "nodes"), logs.world_first_diff[2])),
                },
            },
        }
    return data


# ---------------------------------------------------------------------------
# CLI


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="mf3_logdiff",
        description="Porównuje zapisy (MF3L / zrzut tekstowy) i logi mostu (bridge.log, commands.log) "
        "dwóch instancji MultiFever3. Wynik: OK / DESYNC / INCONCLUSIVE.",
    )
    p.add_argument("files", nargs="*", help="tryb automatyczny: pliki zapisów i logów (dwa procesy w logach = A i B)")
    p.add_argument("-a", dest="a", nargs="+", metavar="PLIK", help="pliki instancji A")
    p.add_argument("-b", dest="b", nargs="+", metavar="PLIK", help="pliki instancji B")
    p.add_argument("--pid-a", type=int, help="pid instancji A we wspólnym logu")
    p.add_argument("--pid-b", type=int, help="pid instancji B we wspólnym logu")
    p.add_argument("--max-drift", type=int, default=None, help="limit dryfu updateCount; powyżej = DESYNC (domyślnie tylko raport)")
    p.add_argument("--max-show", type=int, default=5, help="ile różnic pokazać w raporcie (domyślnie 5)")
    p.add_argument("--json", action="store_true", help="raport w JSON zamiast tekstu")
    return p


def run(argv: list[str]) -> int:
    args = build_parser().parse_args(argv)
    try:
        if args.a or args.b:
            if args.files:
                raise FormatError("nie mieszaj plików pozycyjnych z -a/-b")
            files_a, files_b = list(args.a or []), list(args.b or [])
            if not files_a or not files_b:
                if not (args.pid_a is not None and args.pid_b is not None):
                    raise FormatError("podaj -a i -b (albo oba pid z jednym zestawem logów)")
        else:
            files_a, files_b = list(args.files), []
        if not files_a and not files_b:
            raise FormatError("podaj pliki wejściowe (patrz --help)")
        if args.pid_a is not None or args.pid_b is not None:
            # wspólny zestaw logów dla obu stron, gdy -b nie podano
            if not files_b:
                files_b = list(files_a)
        inst, notes = build_instances(files_a, files_b, args.pid_a, args.pid_b)
    except FormatError as exc:
        print(f"mf3_logdiff: błąd: {exc}", file=sys.stderr)
        return EXIT_ERROR

    rec = None
    if inst[0].recording and inst[1].recording:
        rec = compare_recordings(inst[0].recording, inst[1].recording)
    elif inst[0].recording or inst[1].recording:
        notes.append("zapis tylko po jednej stronie: sumy i komendy nie są porównywane")
        only = inst[0].recording or inst[1].recording
        if only and only.desync is not None:
            rec = RecordComparison(desync_notes=[("A" if inst[0].recording else "B", only.desync[0], only.desync[1])])
    logs = None
    if inst[0].log and inst[1].log:
        logs = compare_logs(inst[0].log, inst[1].log)
    elif inst[0].log or inst[1].log:
        notes.append("log tylko po jednej stronie: dryf i reseed nie są porównywane")

    verdict = decide(inst, rec, logs, args.max_drift)
    if args.json:
        print(json.dumps(to_json(inst, rec, logs, verdict, notes), indent=2, ensure_ascii=False, default=str))
    else:
        sys.stdout.write(render_text(inst, rec, logs, verdict, notes, args.max_show))
    return verdict.exit_code


def main() -> None:
    sys.exit(run(sys.argv[1:]))


if __name__ == "__main__":
    main()
