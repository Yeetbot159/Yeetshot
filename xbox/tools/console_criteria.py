#!/usr/bin/env python3
"""Check the ten console criteria from pr-goal.md in launcher.log and longshot_log.txt.

Plain Python 3, no dependencies. The logs are read as they are on the console:
- launcher.log: lines with an HH:MM:SS prefix, plus one ==== YeetShot ..., Series S/X, ... ==== header
- longshot_log.txt: lines with a [hos <thread>] prefix and no timestamps

Usage:
  python -I xbox/tools/console_criteria.py <folder with the logs>
  python -I xbox/tools/console_criteria.py --baseline baseline.json
  python -I xbox/tools/console_criteria.py --save-baseline baseline.json
  python -I xbox/tools/console_criteria.py --json [folder with the logs]

Baselines B6, B7, B8 and C0 are measured and compared when a baseline JSON is given.
--save-baseline merges the measured values into the JSON (or creates it).
For criterion 9, the tool searches the folders of the log files for longshot_frames.csv, then
RX_VK_FRAME_LOG, and uses the first file with usable frame-time values. It reads only known
millisecond columns: frametime_ms, frame_time_ms, frame_ms and ms. --frame-times overrides
that search. The max frame time is not written in launcher.log or longshot_log.txt.
--json prints one compact JSON report with criterion statuses, measurements, peaks and
failure reasons.

Exit code: 0 when no criterion fails (and, with --strict, none has NO DATA);
1 when a criterion fails (or --strict and NO DATA); 2 when a file cannot be read.
"""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import sys


TIME_RE = re.compile(r"^(\d{2}):(\d{2}):(\d{2})  (.*)$")
HOS_PREFIX_RE = re.compile(r"^\[hos [^\]]+\]\s*(?:\[(?:error|warn|debug|trace)\]\s*)?(.*)$")
CONT_PREFIX = "d3d12:   ... "

HOST_CRASH_RE = re.compile(
    r"^CRASH: exception 0x(?P<code>[0-9a-fA-F]+) \((?P<op>[^)]*guest 0x[0-9a-fA-F]+)\) "
    r"at (?P<module>.+?)\+0x(?P<off>[0-9a-fA-F]+)"
    r"(?: mem (?P<used>\d+)/(?P<limit>\d+) MB level (?P<level>-?\d+)"
    r"(?:, (?P<making>-?\d+) making, (?P<waiting>-?\d+) waiting)?)?$"
)
LAUNCHER_CRASH_RE = re.compile(
    r"^CRASH: exception 0x(?P<code>[0-9a-fA-F]+) \((?P<op>[^)]*)\) "
    r"at (?P<module>.+?)\+0x(?P<off>[0-9a-fA-F]+) "
    r"\(tid (?P<tid>\d+), rip 0x[0-9a-fA-F]+ rsp 0x[0-9a-fA-F]+\)"
    r"(?: mem (?P<used>\d+)/(?P<limit>\d+) MB level (?P<level>-?\d+)"
    r"(?:, (?P<making>-?\d+) making, (?P<waiting>-?\d+) waiting)?)?$"
)
POOL_OPEN_RE = re.compile(
    r"^d3d12: pool (0x[0-9a-fA-F]+) \(([\d.]+) MB\) "
    r"(opened in place|copied for the GPU|copied for the GPU as far as there is room, the rest a part at a time as it is used)"
    r" in ([\d.]+) ms$"
)
POOL_NOT_OPENED_RE = re.compile(
    r"^d3d12: pool (0x[0-9a-fA-F]+) \(([\d.]+) MB\) is not opened in place: "
    r"(.*) \(0x[0-9a-fA-F]+\); its storage buffers are copies$"
)
POOL_GROW_RE = re.compile(
    r"^d3d12: pool (0x[0-9a-fA-F]+) \((\d+) MB\): opened further, "
    r"0x[0-9a-fA-F]+-0x[0-9a-fA-F]+ \(([\d.]+) MB, ([\d.]+) MB of it not used yet\)$"
)
SPLIT_RE = re.compile(
    r"^d3d12: open_pool (0x[0-9a-fA-F]+) \((\d+) MB\): split into (\d+) (?:committed )?runs "
    r"\((\d+) MB opened, (\d+) MB holes left uncommitted, "
    r"(?:([\d.]+) MB zeros skipped, )?([\d.]+) MB pad-commit\)$"
)
ZERO_SPAN_RE = re.compile(
    r"^d3d12: the game's memory (0x[0-9a-fA-F]+-0x[0-9a-fA-F]+), copied for the GPU: "
    r"([\d.]+) of ([\d.]+) MB of it hold nothing but zeros$"
)
SUMMARY_RE = re.compile(
    r"^d3d12: copied pools(?: \(final\))?: (?P<pools>\d+) pools, (?P<copied>[\d.]+) MB copied, "
    r"(?:peak (?P<peak>[\d.]+) MB copied, )?(?P<zero>[\d.]+) MB zero blocks skipped, "
    r"(?P<parts>\d+) in parts, (?P<notyet>[\d.]+) MB not yet copied$"
)
COPIED_POOL_RE = re.compile(
    r"^d3d12: copied pool (0x[0-9a-fA-F]+) \(([\d.]+) MB\): (?P<reason>.+)$"
)
REPLAY_RE = re.compile(
    r"^d3d12: the replay's last ([\d.]+) s: ([\d.]+) ms in (\d+) runs \(longest ([\d.]+) ms\)(.*)$"
)
REPLAY_TIMED_RE = re.compile(r"^(\d+) (.+?) ([\d.]+) ms \(longest ([\d.]+)\)(?: ([\d.]+) MB)?$")
REPLAY_COUNT_RE = re.compile(r"^(\d+) (.+)$")
REPLAY_DROPPED_RE = re.compile(r"^(\d+) draws and dispatches left out$")
WAIT_RE = re.compile(
    r"^d3d12: pipeline waits: program (?P<program>[0-9a-fA-F]{16}) asked (?P<asked>\d+) times, "
    r"waited (?P<waited>[\d.]+) ms,"
    r"(?: oldest wait (?P<oldest>[\d.]+) ms, reason (?P<reason>memory hold|worker stall|compile),)? "
    r"(?P<kb>\d+) KB DXIL$"
)
PRESSURE_RE = re.compile(
    r"^d3d12: pressure level (-?\d+) at (\d+) MB of (\d+), "
    r"(\d+) shaders and pipelines being made, (\d+) waiting$"
)
MEM_USE_RE = re.compile(
    r"^d3d12: (\d+) MB in use of (\d+), (\d+) shaders and pipelines being made, (\d+) waiting;"
)
MEM_LIMIT_RE = re.compile(r"^d3d12: (\d+) MB in use, the limit is (\d+):")
HOST_STATUS_RE = re.compile(
    r"^status: (\d{2}):(\d{2}):(\d{2}), \d+:\d+ in: (\d+) frames shown of (\d+) asked for "
    r"\(([\d.]+) a second\), (\d+) draws, (\d+) MB in use \(most (\d+)\) of (\d+);"
)
LAUNCHER_STATUS_RE = re.compile(
    r"^status: (\d+) MB in use, (\d+) MB by the app's own count"
)
PREP_PIPES_RE = re.compile(
    r"^d3d12: the preparation: (\d+) pipelines made (?:and kept on the disk|for the game to take) "
    r"in ([\d.]+) s(?:, stopped)?, (\d+) kept from before "
    r"\((\d+) refused by the driver, (\d+) not made in ([\d.]+) s\); (\d+) MB in use$"
)
PREP_DRAWS_RE = re.compile(
    r"^d3d12: the preparation: (\d+) pipelines of draws made (?:and kept on the disk|for the game to take) "
    r"in ([\d.]+) s(?:, stopped)?, (\d+) kept from before "
    r"\((\d+) refused by the driver, (\d+) whose shaders are not made yet\); (\d+) MB in use$"
)
PREP_SHADERS_RE = re.compile(
    r"^d3d12: the preparation: (done|stopped) in ([\d.]+) s: of (\d+) programs, "
    r"(\d+) variants translated"
)
PREP_KEPT_RE = re.compile(r"^d3d12: the preparation: every shader of .* is kept from before$")
SLOW_FRAME_RE = re.compile(r"^prof: a slow frame, ([\d.]+) ms: (.*)$")
HEADER_RE = re.compile(r"^====.*====$")
CONSOLE_RE = re.compile(r"\b(Series [SX])\b")


def clock_seconds(clock):
    h, m, s = (int(x) for x in clock.split(":"))
    return h * 3600 + m * 60 + s


def time_diff(a, b):
    d = abs(a - b)
    return min(d, 86400 - d)


def pressure_level(used, limit):
    if used >= limit:
        return 3
    if used >= limit - 150:
        return 2
    if used >= limit - 400:
        return 1
    return 0


def parse_entries(path, launcher):
    entries = []
    with open(path, "r", encoding="utf-8-sig", errors="replace") as f:
        for lineno, raw in enumerate(f, 1):
            raw = raw.rstrip("\r\n")
            time_str = None
            if launcher:
                m = TIME_RE.match(raw)
                if m:
                    time_str = "%s:%s:%s" % (m.group(1), m.group(2), m.group(3))
                    text = m.group(4)
                else:
                    text = raw
            else:
                m = HOS_PREFIX_RE.match(raw)
                text = m.group(1) if m else raw
            text = text.strip()
            if not text:
                continue
            if text.startswith(CONT_PREFIX) and entries and entries[-1]["text"].startswith("d3d12:"):
                piece = text[len(CONT_PREFIX):]
                # (strip() drops the space log_long leaves after "; " or ", "; put it back)
                if entries[-1]["text"].endswith(";") or entries[-1]["text"].endswith(","):
                    entries[-1]["text"] += " "
                entries[-1]["text"] += piece
                continue
            entries.append({"line": lineno, "time": time_str, "text": text})
    return entries


def parse_replay_line(m, rec):
    w = {
        "line": rec["line"],
        "seconds": float(m.group(1)),
        "ms": float(m.group(2)),
        "runs": int(m.group(3)),
        "longest": float(m.group(4)),
        "fields": {},
        "counts": {},
        "dropped": 0,
        "waits": [],
    }
    for part in m.group(5).split("; "):
        part = part.strip()
        if not part:
            continue
        dm = REPLAY_DROPPED_RE.match(part)
        if dm:
            w["dropped"] = int(dm.group(1))
            continue
        tm = REPLAY_TIMED_RE.match(part)
        if tm:
            w["fields"][tm.group(2)] = {
                "n": int(tm.group(1)),
                "ms": float(tm.group(3)),
                "longest": float(tm.group(4)),
                "mb": float(tm.group(5)) if tm.group(5) else None,
            }
            continue
        cm = REPLAY_COUNT_RE.match(part)
        if cm and not part.startswith("ops:"):
            w["counts"][cm.group(2)] = int(cm.group(1))
    return w


def field_ms(window, name):
    return window["fields"].get(name, {}).get("ms", 0.0)


def count_n(window, name):
    return window["counts"].get(name, 0)


LEFT_OUT_NAMES = (
    "draws left out while their program or pipeline was made",
    "dispatches left out while their pipeline was made",
    "mesh draws left out while their pipelines were made",
)


def parse_logs(launcher_entries, log_entries):
    d = {
        "console": None,
        "headers": [],
        "launcher_crashes": [],
        "host_crashes_launcher": [],
        "host_crashes_log": [],
        "pool_inplace": [],
        "pool_copied": [],
        "pool_lazy": [],
        "pool_not_opened": [],
        "grow_lines": [],
        "split_pools": [],
        "zero_spans": [],
        "summaries": [],
        "copied_pool_lines": [],
        "replays": [],
        "wait_lines": [],
        "orphan_waits": [],
        "pressure": [],
        "mem_lines": [],
        "prep_pipes": [],
        "prep_draws": [],
        "prep_shaders": [],
        "prep_kept_shader": [],
        "pipeline_store": [],
        "share_trial": [],
        "slow_frames": [],
        "host_status": [],
        "status_points": [],
    }

    def add_crash(m, rec, source, kind):
        crash = {
            "source": source,
            "line": rec["line"],
            "time": rec["time"],
            "time_s": clock_seconds(rec["time"]) if rec["time"] else None,
            "code": m.group("code"),
            "used": int(m.group("used")) if m.group("used") is not None else None,
            "limit": int(m.group("limit")) if m.group("limit") is not None else None,
            "level": int(m.group("level")) if m.group("level") is not None else None,
            "making": int(m.group("making")) if m.group("making") is not None else None,
            "waiting": int(m.group("waiting")) if m.group("waiting") is not None else None,
        }
        if kind == "host_launcher":
            d["host_crashes_launcher"].append(crash)
        elif kind == "host_log":
            d["host_crashes_log"].append(crash)
        else:
            d["launcher_crashes"].append(crash)

    for rec in log_entries:
        t = rec["text"]
        line = rec["line"]
        m = POOL_OPEN_RE.match(t)
        if m:
            kind = m.group(3)
            pool = {
                "addr": m.group(1),
                "size_mb": float(m.group(2)),
                "ms": float(m.group(4)),
                "line": line,
            }
            if kind == "opened in place":
                d["pool_inplace"].append(pool)
            elif kind == "copied for the GPU":
                d["pool_copied"].append(pool)
            else:
                d["pool_lazy"].append(pool)
            continue
        m = POOL_NOT_OPENED_RE.match(t)
        if m:
            d["pool_not_opened"].append({"addr": m.group(1), "size_mb": float(m.group(2)), "line": line})
            continue
        m = POOL_GROW_RE.match(t)
        if m:
            d["grow_lines"].append({"addr": m.group(1), "size_mb": int(m.group(2)), "line": line})
            continue
        m = SPLIT_RE.match(t)
        if m:
            d["split_pools"].append({
                "addr": m.group(1),
                "size_mb": int(m.group(2)),
                "runs": int(m.group(3)),
                "opened_mb": int(m.group(4)),
                "holes_mb": int(m.group(5)),
                "zero_skipped": float(m.group(6)) if m.group(6) else None,
                "line": line,
            })
            continue
        m = ZERO_SPAN_RE.match(t)
        if m:
            d["zero_spans"].append({
                "range": m.group(1),
                "zero_mb": float(m.group(2)),
                "total_mb": float(m.group(3)),
                "line": line,
            })
            continue
        m = COPIED_POOL_RE.match(t)
        if m:
            reason = m.group("reason").strip()
            lazy = reason.startswith("lazy reason ")
            d["copied_pool_lines"].append({
                "addr": m.group(1),
                "size_mb": float(m.group(2)),
                "lazy": lazy,
                "reason": reason.removeprefix("lazy reason "),
                "line": line,
            })
            continue
        m = SUMMARY_RE.match(t)
        if m:
            d["summaries"].append({
                "pools": int(m.group("pools")),
                "copied_mb": float(m.group("copied")),
                "peak_copied_mb": float(m.group("peak")) if m.group("peak") is not None else None,
                "zero_skipped_mb": float(m.group("zero")),
                "in_parts": int(m.group("parts")),
                "not_yet_mb": float(m.group("notyet")),
                "final": "(final)" in t,
                "line": line,
            })
            continue
        m = REPLAY_RE.match(t)
        if m:
            d["replays"].append(parse_replay_line(m, rec))
            continue
        m = WAIT_RE.match(t)
        if m:
            wait = {
                "line": line,
                "program": m.group("program"),
                "asked": int(m.group("asked")),
                "waited_ms": float(m.group("waited")),
                "oldest_ms": float(m.group("oldest")) if m.group("oldest") is not None else None,
                "reason": m.group("reason"),
                "dxil_kb": int(m.group("kb")),
            }
            d["wait_lines"].append(wait)
            if d["replays"] and line > d["replays"][-1]["line"]:
                d["replays"][-1]["waits"].append(wait)
            else:
                d["orphan_waits"].append(wait)
            continue
        m = PRESSURE_RE.match(t)
        if m:
            d["pressure"].append({
                "level": int(m.group(1)),
                "used": int(m.group(2)),
                "limit": int(m.group(3)),
                "making": int(m.group(4)),
                "waiting": int(m.group(5)),
                "line": line,
            })
            d["mem_lines"].append({"used": int(m.group(2)), "limit": int(m.group(3)), "line": line, "kind": "pressure"})
            continue
        m = MEM_USE_RE.match(t)
        if m:
            d["mem_lines"].append({"used": int(m.group(1)), "limit": int(m.group(2)), "line": line, "kind": "memory"})
            continue
        m = MEM_LIMIT_RE.match(t)
        if m:
            d["mem_lines"].append({"used": int(m.group(1)), "limit": int(m.group(2)), "line": line, "kind": "limit"})
            continue
        m = PREP_PIPES_RE.match(t)
        if m:
            d["prep_pipes"].append({
                "made": int(m.group(1)),
                "seconds": float(m.group(2)),
                "kept": int(m.group(3)),
                "refused": int(m.group(4)),
                "not_made": int(m.group(5)),
                "not_made_s": float(m.group(6)),
                "used_mb": int(m.group(7)),
                "line": line,
            })
            continue
        m = PREP_DRAWS_RE.match(t)
        if m:
            d["prep_draws"].append({
                "made": int(m.group(1)),
                "seconds": float(m.group(2)),
                "kept": int(m.group(3)),
                "refused": int(m.group(4)),
                "not_made": int(m.group(5)),
                "used_mb": int(m.group(6)),
                "line": line,
            })
            continue
        m = PREP_SHADERS_RE.match(t)
        if m:
            d["prep_shaders"].append({
                "done": m.group(1),
                "seconds": float(m.group(2)),
                "programs": int(m.group(3)),
                "variants": int(m.group(4)),
                "line": line,
            })
            continue
        if PREP_KEPT_RE.match(t):
            d["prep_kept_shader"].append({"line": line})
            continue
        if t.startswith("d3d12: the pipeline store:"):
            d["pipeline_store"].append({"text": t, "line": line})
            continue
        if t.startswith("d3d12: shared memory:"):
            d["share_trial"].append({"text": t, "line": line})
            continue
        m = SLOW_FRAME_RE.match(t)
        if m:
            d["slow_frames"].append({"ms": float(m.group(1)), "line": line})
            continue
        m = HOST_STATUS_RE.match(t)
        if m:
            tm = clock_seconds("%s:%s:%s" % (m.group(1), m.group(2), m.group(3)))
            s = {
                "source": "log",
                "line": line,
                "time": tm,
                "shown": int(m.group(4)),
                "asked": int(m.group(5)),
                "fps": float(m.group(6)),
                "draws": int(m.group(7)),
                "used": int(m.group(8)),
                "most": int(m.group(9)),
                "limit": int(m.group(10)),
            }
            d["host_status"].append(s)
            d["status_points"].append(s)
            continue
        m = HOST_CRASH_RE.match(t)
        if m:
            add_crash(m, rec, "log", "host_log")
            continue
        m = LAUNCHER_CRASH_RE.match(t)
        if m:
            add_crash(m, rec, "log", "launcher")
            continue

    for rec in launcher_entries:
        t = rec["text"]
        line = rec["line"]
        if HEADER_RE.match(t):
            d["headers"].append(t)
            cm = CONSOLE_RE.search(t)
            if cm:
                d["console"] = cm.group(1)
            continue
        m = HOST_STATUS_RE.match(t)
        if m:
            tm = clock_seconds("%s:%s:%s" % (m.group(1), m.group(2), m.group(3)))
            s = {
                "source": "launcher",
                "line": line,
                "time": tm,
                "shown": int(m.group(4)),
                "asked": int(m.group(5)),
                "fps": float(m.group(6)),
                "draws": int(m.group(7)),
                "used": int(m.group(8)),
                "most": int(m.group(9)),
                "limit": int(m.group(10)),
            }
            d["host_status"].append(s)
            d["status_points"].append(s)
            continue
        m = LAUNCHER_STATUS_RE.match(t)
        if m and rec["time"]:
            d["status_points"].append({
                "source": "launcher own",
                "line": line,
                "time": clock_seconds(rec["time"]),
                "used": int(m.group(1)),
                "limit": None,
            })
            continue
        m = SLOW_FRAME_RE.search(t)
        if m:
            d["slow_frames"].append({"ms": float(m.group(1)), "line": line})
            continue
        m = HOST_CRASH_RE.match(t)
        if m:
            add_crash(m, rec, "launcher", "host_launcher")
            continue
        m = LAUNCHER_CRASH_RE.match(t)
        if m:
            add_crash(m, rec, "launcher", "launcher")
            continue

    # (status lines can be in both files; keep one copy of each host status sample)
    seen = set()
    uniq = []
    for s in d["host_status"]:
        key = (s["time"], s["shown"], s["asked"], round(s["fps"], 1), s["used"])
        if key not in seen:
            seen.add(key)
            uniq.append(s)
    d["host_status"] = uniq
    return d


def is_lazy_mode(d):
    return bool(
        d["pool_lazy"]
        or d["grow_lines"]
        or any(s["in_parts"] > 0 for s in d["summaries"])
    )


def peak_memory_mb(d):
    values = [s["used"] for s in d["status_points"] if s.get("used") is not None]
    values += [s["most"] for s in d["host_status"]]
    values += [m["used"] for m in d["mem_lines"]]
    values += [p["used"] for p in d["pressure"]]
    return max(values) if values else None


def choose_prep_line(lines):
    if not lines:
        return None
    return max(lines, key=lambda x: (x["made"], x["line"]))


def measure(d):
    measured = {}
    pipes = choose_prep_line(d["prep_pipes"])
    draws = choose_prep_line(d["prep_draws"])
    if pipes or draws:
        b6 = {}
        if pipes:
            b6.update({
                "pipelines": pipes["made"],
                "seconds": pipes["seconds"],
                "kept": pipes["kept"],
                "refused": pipes["refused"],
                "not_made": pipes["not_made"],
            })
        if draws:
            b6.update({
                "draw_pipelines": draws["made"],
                "draw_seconds": draws["seconds"],
                "draw_kept": draws["kept"],
                "draw_refused": draws["refused"],
                "draw_not_made": draws["not_made"],
            })
        measured["B6"] = b6
    if d["pool_inplace"] or d["pool_not_opened"]:
        peak = peak_memory_mb(d)
        if peak is not None:
            measured["B7"] = {
                "peak_mb": peak,
                "pool_open_lines": len(d["pool_inplace"]),
            }
    if d["replays"]:
        total = sum(w["dropped"] for w in d["replays"])
        measured["B8"] = {
            "dropped_draws": total,
            "max_window_dropped": max(w["dropped"] for w in d["replays"]),
        }
    if d["summaries"] and not is_lazy_mode(d):
        measured["C0"] = {"copied_mb": d["summaries"][0]["copied_mb"]}
    return measured


def load_baseline(path):
    with open(path, "r", encoding="utf-8") as f:
        data = json.load(f)
    if not isinstance(data, dict):
        raise ValueError("baseline JSON must be an object")
    return data


def save_baseline(path, measured, console):
    payload = {}
    if path.exists():
        try:
            old = load_baseline(path)
            if isinstance(old, dict):
                payload = old
        except (OSError, ValueError):
            payload = {}
    payload.setdefault("version", 1)
    if console:
        payload["console"] = console
    for key in ("B6", "B7", "B8", "C0"):
        if measured.get(key):
            payload[key] = measured[key]
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(payload, f, indent=2)
        f.write("\n")


def prepare_results(d, baseline, frame_times_path, frame_values, frame_error):
    results = []

    def add(num, title, status, detail):
        results.append({"num": num, "title": title, "status": status, "detail": detail})

    # ---- 1. lazy pool copy -------------------------------------------------
    if not d["replays"]:
        add(1, "Lazy pool copy keeps startup hitches <= 10 ms", "NO DATA",
            ["no `d3d12: the replay's last` lines found"])
    else:
        max_storage = max(field_ms(w, "storage snapshots") for w in d["replays"])
        max_inplace = max(field_ms(w, "pools opened in place") for w in d["replays"])
        max_sum = max(field_ms(w, "storage snapshots") + field_ms(w, "pools opened in place")
                      for w in d["replays"])
        lazy = is_lazy_mode(d)
        counts = (
            "lazy copy lines=%d, grow lines=%d, in-parts summaries=%d, whole-copy lines=%d"
            % (len(d["pool_lazy"]), len(d["grow_lines"]),
               sum(1 for s in d["summaries"] if s["in_parts"] > 0), len(d["pool_copied"]))
        )
        if lazy:
            ok = max_storage <= 5.0 + 1e-9 and max_inplace <= 5.0 + 1e-9 and max_sum <= 10.0 + 1e-9
            detail = [
                "lazy mode: max storage snapshots %.1f ms (limit 5), max pools opened in place %.1f ms "
                "(limit 5), max sum %.1f ms (limit 10) over %d replay windows"
                % (max_storage, max_inplace, max_sum, len(d["replays"])),
                counts,
            ]
            add(1, "Lazy pool copy keeps startup hitches <= 10 ms", "PASS" if ok else "FAIL", detail)
        else:
            pressure_before_large_copy = []
            for p in d["pool_copied"]:
                if p["size_mb"] >= 32 and any(
                    pr["level"] >= 1 and pr["line"] < p["line"] for pr in d["pressure"]
                ):
                    pressure_before_large_copy.append(p)
            if pressure_before_large_copy:
                add(1, "Lazy pool copy keeps startup hitches <= 10 ms", "FAIL", [
                    "memory pressure level >= 1 was logged before %d whole copy(s) of pools >= 32 MB: %s"
                    % (len(pressure_before_large_copy),
                       ", ".join("%.0f MB" % p["size_mb"] for p in pressure_before_large_copy[:5])),
                    counts,
                ])
            elif d["pool_copied"] or d["pool_inplace"] or d["summaries"]:
                add(1, "Lazy pool copy keeps startup hitches <= 10 ms", "PASS", [
                    "default mode: whole-copy/in-place pool lines kept; lazy copy is not active",
                    counts,
                ])
            else:
                add(1, "Lazy pool copy keeps startup hitches <= 10 ms", "NO DATA",
                    ["no d3d12 pool copy lines found", counts])

    # ---- 2. zero-block skipping and summary --------------------------------
    split149 = [p for p in d["split_pools"] if p["size_mb"] == 149]
    final_summaries = [s for s in d["summaries"] if s.get("final")]
    if not d["summaries"]:
        status = "FAIL" if (d["replays"] or d["pool_copied"] or d["pool_lazy"]) else "NO DATA"
        add(2, "Zero-block skipping and copied-pools summary", status,
            ["no `d3d12: copied pools:` summary line found (expected every 600 presents and a final summary at exit)"])
    elif not final_summaries:
        add(2, "Zero-block skipping and copied-pools summary", "FAIL", [
            "no `d3d12: copied pools (final):` summary line at exit",
            "periodic copied-pools summary line(s) found: %d" % len(d["summaries"]),
        ])
    elif not split149:
        if d["split_pools"]:
            add(2, "Zero-block skipping and copied-pools summary", "FAIL",
                ["no 149 MB split pool found; split pool sizes: %s"
                 % ", ".join(str(p["size_mb"]) for p in d["split_pools"])])
        else:
            add(2, "Zero-block skipping and copied-pools summary", "NO DATA",
                ["no `d3d12: open_pool ... split into ...` line found"])
    else:
        p149 = split149[-1]
        runs_ok = p149["runs"] == 33
        zero_ok = p149["zero_skipped"] is not None and p149["zero_skipped"] >= 68.4 - 1e-6
        need_span = any(p["size_mb"] >= 32 for p in d["pool_copied"])
        span_ok = bool(d["zero_spans"]) or not need_span
        s = final_summaries[-1]
        peak = s.get("peak_copied_mb")
        peak_ok = peak is not None
        detail = [
            "149 MB pool: runs=%d (want 33), zeros skipped=%s MB (want >= 68.4), opened=%d MB, holes=%d MB"
            % (p149["runs"],
               "%.1f" % p149["zero_skipped"] if p149["zero_skipped"] is not None else "absent",
               p149["opened_mb"], p149["holes_mb"]),
            "final summary: %d pools, %.1f MB copied, peak %s MB copied, %.1f MB zero blocks skipped, %d in parts, %.1f MB not yet copied"
            % (s["pools"], s["copied_mb"],
               "%.1f" % peak if peak is not None else "absent",
               s["zero_skipped_mb"], s["in_parts"], s["not_yet_mb"]),
            "zeros-span line: %s" % ("present" if d["zero_spans"] else ("absent" if need_span else "not needed")),
        ]
        if not peak_ok:
            detail.append("final copied-pools summary has no peak copied MB")
        if need_span and not d["zero_spans"]:
            detail.append("whole copy >= 32 MB needs `the game's memory ... hold nothing but zeros` line")
        pool_lines = d["copied_pool_lines"]
        lazy_count = sum(1 for p in pool_lines if p["lazy"])
        detail.append("copied pool lines: %d (lazy=%d, not lazy=%d)"
                      % (len(pool_lines), lazy_count, len(pool_lines) - lazy_count))
        for p in pool_lines[:8]:
            reason = ("lazy reason " + p["reason"]) if p["lazy"] else p["reason"]
            detail.append("copied pool %s (%.1f MB): %s" % (p["addr"], p["size_mb"], reason))
        if len(pool_lines) > 8:
            detail.append("... %d more copied pool line(s)" % (len(pool_lines) - 8))
        add(2, "Zero-block skipping and copied-pools summary",
            "PASS" if (runs_ok and zero_ok and span_ok and peak_ok) else "FAIL", detail)

    # ---- 3. crash memory snapshots -----------------------------------------
    launcher_crashes = d["launcher_crashes"]
    host_launcher = d["host_crashes_launcher"]
    host_log = d["host_crashes_log"]
    all_crash_lines = launcher_crashes + host_log + host_launcher
    if not all_crash_lines:
        add(3, "Crash memory snapshots in both logs", "NO DATA",
            ["no `CRASH: exception` lines found in either log"])
    else:
        missing_mem = [
            c for c in all_crash_lines
            if any(c[key] is None for key in ("used", "limit", "level", "making", "waiting"))
        ]
        detail = [
            "CRASH lines: launcher=%d, host in launcher.log=%d, host in longshot_log.txt=%d"
            % (len(launcher_crashes), len(host_launcher), len(host_log))
        ]
        if missing_mem:
            detail.append("%d CRASH line(s) have no full `mem used/limit MB level N, M making, W waiting`"
                          % len(missing_mem))
            add(3, "Crash memory snapshots in both logs", "FAIL", detail)
        elif len(launcher_crashes) < 5 or len(host_log) < 5:
            detail.append("need 5 launcher and 5 host forced access violations for the 5/5 check")
            add(3, "Crash memory snapshots in both logs", "NO DATA", detail)
        else:
            # (timing: host crash line copied into launcher.log within 1 s of its own line)
            timing_gaps = []
            timed_out = []
            for c in launcher_crashes:
                if c["time_s"] is None:
                    continue
                best = None
                for h in host_launcher:
                    if h["time_s"] is None or h["code"] != c["code"]:
                        continue
                    gap = time_diff(c["time_s"], h["time_s"])
                    if best is None or gap < best:
                        best = gap
                if best is None:
                    timed_out.append(c)
                else:
                    timing_gaps.append(best)
            timing_ok = len(timed_out) == 0 and len(host_launcher) >= 5 and all(g <= 1 for g in timing_gaps)
            if timed_out:
                detail.append("%d launcher crash line(s) have no host CRASH line in launcher.log within 1 s"
                              % len(timed_out))
            if host_launcher:
                detail.append("launcher/host time gaps: max %ds, paired %d/%d"
                              % (max(timing_gaps) if timing_gaps else 0, len(timing_gaps), len(launcher_crashes)))

            # (value: compare each crash with nearest d3d12 memory line, else nearest status line)
            bad_values = []
            missing_refs = []
            max_d3d_delta = None
            max_status_delta = None
            for i, c in enumerate(launcher_crashes):
                if i >= len(host_log):
                    missing_refs.append((i + 1, "no matching host CRASH line"))
                    continue
                hl = host_log[i]
                ref = None
                if d["mem_lines"]:
                    ref = min(d["mem_lines"], key=lambda r: abs(r["line"] - hl["line"]))
                sp = None
                if d["status_points"] and c["time_s"] is not None:
                    sp = min(d["status_points"], key=lambda s: time_diff(s["time"], c["time_s"]))
                    sp = dict(sp)
                    sp["gap"] = time_diff(sp["time"], c["time_s"])
                d3d_delta = None
                if ref is not None:
                    d3d_delta = abs(c["used"] - ref["used"])
                    max_d3d_delta = d3d_delta if max_d3d_delta is None else max(max_d3d_delta, d3d_delta)
                status_delta = None
                if sp is not None:
                    status_delta = abs(c["used"] - sp["used"])
                    max_status_delta = status_delta if max_status_delta is None else max(max_status_delta, status_delta)
                d3d_ok = (ref is not None and ref["limit"] == c["limit"] and d3d_delta <= 100)
                status_ok = (sp is not None and sp["gap"] <= 60 and status_delta <= 100
                             and (sp.get("limit") is None or sp.get("limit") == c["limit"]))
                if ref is None and sp is None:
                    missing_refs.append((i + 1, "no d3d12 memory line and no status line"))
                    continue
                if not d3d_ok and not status_ok:
                    why = []
                    if ref is not None:
                        why.append("nearest d3d12 line %d MB of %d: delta %d MB, limit %s"
                                   % (ref["used"], ref["limit"], d3d_delta,
                                      "matches" if ref["limit"] == c["limit"] else "differs"))
                    if sp is not None:
                        why.append("nearest status %d MB at %ds: delta %d MB"
                                   % (sp["used"], sp["gap"], status_delta))
                    bad_values.append((i + 1, "; ".join(why) or "no usable reference"))
                detail.append(
                    "#%d launcher %d/%d MB level %s making=%s waiting=%s, host %d/%d MB; ref d3d12=%s, status=%s"
                    % (i + 1, c["used"], c["limit"], c["level"],
                       c["making"] if c["making"] is not None else "?",
                       c["waiting"] if c["waiting"] is not None else "?",
                       hl["used"] if hl["used"] is not None else "?",
                       hl["limit"] if hl["limit"] is not None else "?",
                       ("%d MB (delta %d)" % (ref["used"], d3d_delta)) if ref is not None else "none",
                       ("%d MB (delta %d, %ds)" % (sp["used"], status_delta, sp["gap"])) if sp is not None else "none")
                )
            if max_d3d_delta is not None:
                detail.append("max d3d12 memory delta: %d MB (limit 100)" % max_d3d_delta)
            if max_status_delta is not None:
                detail.append("max status memory delta: %d MB (limit 100; status fallback needs steady load)" % max_status_delta)
            if bad_values:
                for n, why in bad_values:
                    detail.append("#%d failed memory comparison: %s" % (n, why))
                add(3, "Crash memory snapshots in both logs", "FAIL", detail)
            elif missing_refs:
                for n, why in missing_refs:
                    detail.append("#%d missing reference: %s" % (n, why))
                add(3, "Crash memory snapshots in both logs", "NO DATA", detail)
            elif not timing_ok:
                if len(host_launcher) < 5:
                    detail.append("host CRASH line was not copied into launcher.log with a timestamp 5 times")
                add(3, "Crash memory snapshots in both logs", "FAIL", detail)
            else:
                add(3, "Crash memory snapshots in both logs", "PASS", detail)

    # ---- 4. pressure-level logging -----------------------------------------
    if not d["pressure"] and not d["mem_lines"] and not d["host_status"] and not d["status_points"]:
        add(4, "Pressure-level logging", "NO DATA",
            ["no d3d12 memory, pressure or status lines found"])
    else:
        limit = None
        if d["pressure"]:
            limit = d["pressure"][-1]["limit"]
        elif d["mem_lines"]:
            limit = d["mem_lines"][-1]["limit"]
        elif d["host_status"]:
            limit = d["host_status"][-1]["limit"]
        else:
            for s in d["status_points"]:
                if s.get("limit") is not None:
                    limit = s["limit"]
                    break
        if limit is None:
            add(4, "Pressure-level logging", "NO DATA", ["no memory limit found in the logs"])
        else:
            peak = peak_memory_mb(d)
            if peak is None:
                add(4, "Pressure-level logging", "NO DATA", ["no memory usage values found"])
            else:
                thresholds = [(1, limit - 400), (2, limit - 150), (3, limit)]
                expected = [lvl for lvl, th in thresholds if peak >= th]
                present = sorted(set(p["level"] for p in d["pressure"]))
                missing = [lvl for lvl in expected if lvl not in present]
                inconsistent = []
                for p in d["pressure"]:
                    want = pressure_level(p["used"], p["limit"])
                    if p["level"] != want:
                        inconsistent.append((p, want))
                dupes = []
                for a, b in zip(d["pressure"], d["pressure"][1:]):
                    if a["level"] == b["level"]:
                        dupes.append((a, b))
                detail = [
                    "limit %d MB: thresholds %d / %d / %d MB; peak %d MB; expected levels %s; logged levels %s"
                    % (limit, thresholds[0][1], thresholds[1][1], thresholds[2][1], peak,
                       expected or "none", present or "none"),
                    "pressure lines: %d; missing=%s; inconsistent=%d; identical consecutive=%d"
                    % (len(d["pressure"]), missing or "none", len(inconsistent), len(dupes)),
                    "note: longshot_log.txt has no timestamps, so the 10 s duplicate throttle is checked only by "
                    "immediate repeats and level consistency",
                ]
                if inconsistent:
                    detail.append("inconsistent pressure level line(s): " + "; ".join(
                        "line %d level %d at %d/%d (expected %d)" % (p["line"], p["level"], p["used"], p["limit"], want)
                        for p, want in inconsistent[:5]))
                if dupes:
                    detail.append("identical consecutive level(s): " + ", ".join(
                        "level %d at lines %d/%d" % (a["level"], a["line"], b["line"]) for a, b in dupes[:5]))
                ok = not missing and not inconsistent and not dupes
                add(4, "Pressure-level logging", "PASS" if ok else "FAIL", detail)

    # ---- 5. pipeline waits name programs -----------------------------------
    if not d["replays"]:
        add(5, "Pipeline waits name top programs", "NO DATA",
            ["no `d3d12: the replay's last` lines found"])
    else:
        missing_windows = []
        bad_order = []
        too_many = []
        needs_count = 0
        max_wait = 0.0
        for i, w in enumerate(d["replays"], 1):
            wait_ms = field_ms(w, "waits for pipelines")
            max_wait = max(max_wait, wait_ms)
            left = sum(count_n(w, n) for n in LEFT_OUT_NAMES)
            needs = wait_ms > 0 or left > 0
            if needs:
                needs_count += 1
                if not w["waits"]:
                    missing_windows.append(i)
            if len(w["waits"]) > 5:
                too_many.append((i, len(w["waits"])))
            ws = [x["waited_ms"] for x in w["waits"]]
            if any(a < b for a, b in zip(ws, ws[1:])):
                bad_order.append(i)
        detail = [
            "replay windows=%d, windows with waits for pipelines or left-out counts=%d, "
            "windows without `pipeline waits` line=%d"
            % (len(d["replays"]), needs_count, len(missing_windows)),
            "max waits for pipelines in a window: %.1f ms (follow-up target only: <= 10 ms)" % max_wait,
        ]
        if missing_windows:
            detail.append("missing line in window(s): " + ", ".join(str(x) for x in missing_windows[:10]))
        if too_many:
            detail.append("more than 5 programs in window(s): "
                          + ", ".join("%d (%d)" % x for x in too_many[:5]))
        if bad_order:
            detail.append("wait lines not sorted by waited ms in window(s): "
                          + ", ".join(str(x) for x in bad_order[:10]))
        ok = not missing_windows and not too_many and not bad_order
        add(5, "Pipeline waits name top programs", "PASS" if ok else "FAIL", detail)

    # ---- 6. Precompile no regression ---------------------------------------
    pipes = choose_prep_line(d["prep_pipes"])
    draws = choose_prep_line(d["prep_draws"])
    if not pipes or not draws:
        detail = []
        if not pipes:
            detail.append("no `d3d12: the preparation: N pipelines made` line found")
        if not draws:
            detail.append("no `d3d12: the preparation: N pipelines of draws made` line found")
        add(6, "Precompile no regression", "NO DATA", detail)
    else:
        p, d_ = pipes["made"], draws["made"]
        t, td = pipes["seconds"], draws["seconds"]
        summary_ok = bool(d["prep_shaders"] or d["prep_kept_shader"])
        detail = [
            "current B6: P=%d, D=%d, T=%.0f s, Td=%.0f s" % (p, d_, t, td),
            "summary lines: shader=%s, pipelines=yes, draws=yes; pipeline store line=%s; share trial line=%s"
            % ("yes" if (d["prep_shaders"] or d["prep_kept_shader"]) else "no",
               "seen" if d["pipeline_store"] else "not seen",
               "seen" if d["share_trial"] else "not seen (trial logs only once per driver)"),
        ]
        b6 = (baseline or {}).get("B6") if isinstance(baseline, dict) else None
        need = ("pipelines", "draw_pipelines", "seconds", "draw_seconds")
        if not isinstance(b6, dict) or any(k not in b6 for k in need):
            detail.append("no complete B6 baseline supplied (need P0, D0, T0, Td0)")
            add(6, "Precompile no regression", "NO DATA", detail)
        else:
            p0, d0 = b6["pipelines"], b6["draw_pipelines"]
            t0, td0 = b6["seconds"], b6["draw_seconds"]
            checks = [
                ("P >= P0", p >= p0, "%d >= %d" % (p, p0)),
                ("D >= D0", d_ >= d0, "%d >= %d" % (d_, d0)),
                ("T <= 1.10*T0", t <= 1.10 * t0 + 1e-9, "%.0f <= %.0f" % (t, 1.10 * t0)),
                ("Td <= 1.10*Td0", td <= 1.10 * td0 + 1e-9, "%.0f <= %.0f" % (td, 1.10 * td0)),
                ("summary lines present", summary_ok, "shader/pipelines/draws"),
            ]
            detail.append("baseline B6: P0=%s, D0=%s, T0=%s s, Td0=%s s" % (p0, d0, t0, td0))
            for name, ok, text in checks:
                detail.append("%s: %s [%s]" % (name, "PASS" if ok else "FAIL", text))
            add(6, "Precompile no regression",
                "PASS" if all(ok for _, ok, _ in checks) else "FAIL", detail)

    # ---- 7. Series X opens pools in place ----------------------------------
    if d["console"] == "Series S":
        add(7, "Series X opens pools in place", "N/A",
            ["Series S run: the Series X in-place check is not active"])
    elif not (d["pool_inplace"] or d["pool_copied"] or d["pool_lazy"] or d["pool_not_opened"]):
        add(7, "Series X opens pools in place", "NO DATA",
            ["console=%s; no `d3d12: pool ...` open lines found" % (d["console"] or "unknown")])
    elif d["console"] != "Series X":
        add(7, "Series X opens pools in place", "NO DATA",
            ["console=%s in launcher.log header; cannot identify a Series X run"
             % (d["console"] or "unknown"),
             "opened in place=%d, copied=%d, lazy=%d, not opened=%d"
             % (len(d["pool_inplace"]), len(d["pool_copied"]), len(d["pool_lazy"]), len(d["pool_not_opened"]))])
    else:
        peak = peak_memory_mb(d)
        structural = (
            bool(d["pool_inplace"])
            and not d["pool_not_opened"]
            and not d["pool_copied"]
            and not d["pool_lazy"]
        )
        detail = [
            "Series X: opened in place=%d, not opened=%d, copied=%d, lazy=%d, grow=%d; peak=%s MB"
            % (len(d["pool_inplace"]), len(d["pool_not_opened"]), len(d["pool_copied"]),
               len(d["pool_lazy"]), len(d["grow_lines"]), peak if peak is not None else "?"),
        ]
        if not structural:
            if not d["pool_inplace"]:
                detail.append("no `d3d12: pool ... opened in place ...` lines found")
            if d["pool_not_opened"]:
                detail.append("%d `is not opened in place` line(s)" % len(d["pool_not_opened"]))
            if d["pool_copied"] or d["pool_lazy"]:
                detail.append("%d pool(s) copied for the GPU instead of opened in place"
                              % (len(d["pool_copied"]) + len(d["pool_lazy"])))
            add(7, "Series X opens pools in place", "FAIL", detail)
        else:
            b7 = (baseline or {}).get("B7") if isinstance(baseline, dict) else None
            if not isinstance(b7, dict) or "peak_mb" not in b7 or "pool_open_lines" not in b7:
                detail.append("no B7 baseline supplied (need peak_mb M0 and pool_open_lines P0)")
                add(7, "Series X opens pools in place", "NO DATA", detail)
            else:
                m0 = b7["peak_mb"]
                p0 = b7["pool_open_lines"]
                peak_ok = peak is not None and peak <= m0 + 50
                count_ok = len(d["pool_inplace"]) == p0
                detail.append("baseline B7: M0=%s MB (limit %s MB), P0=%s pool open lines"
                              % (m0, m0 + 50, p0))
                detail.append("peak <= M0+50: %s [%s <= %s]"
                              % ("PASS" if peak_ok else "FAIL", peak, m0 + 50))
                detail.append("pool open line count == P0: %s [%d vs %s]"
                              % ("PASS" if count_ok else "FAIL", len(d["pool_inplace"]), p0))
                add(7, "Series X opens pools in place",
                    "PASS" if (peak_ok and count_ok) else "FAIL", detail)

    # ---- 8. no dropped draws ------------------------------------------------
    if not d["replays"]:
        add(8, "No dropped draws at route end", "NO DATA",
            ["no `d3d12: the replay's last` lines found"])
    else:
        total = sum(w["dropped"] for w in d["replays"])
        maxw = max(w["dropped"] for w in d["replays"])
        max_left = {n: max(count_n(w, n) for w in d["replays"]) for n in LEFT_OUT_NAMES}
        b8 = (baseline or {}).get("B8") if isinstance(baseline, dict) else None
        l0 = b8.get("dropped_draws") if isinstance(b8, dict) else None
        detail = [
            "replay windows=%d, total dropped draws/dispatches L=%d, max per window=%d"
            % (len(d["replays"]), total, maxw),
            "left-out counts per window: " + "; ".join("%s max=%d" % (n, max_left[n]) for n in LEFT_OUT_NAMES),
        ]
        if l0 is not None:
            detail.append("baseline B8: L0=%s" % l0)
        else:
            detail.append("baseline B8 L0 not supplied; checking L=0 and zero left-out fields")
        ok = total == 0 and maxw == 0 and all(v == 0 for v in max_left.values())
        if l0 is not None and total > l0:
            ok = False
            detail.append("L <= L0 failed: %d > %s" % (total, l0))
        add(8, "No dropped draws at route end", "PASS" if ok else "FAIL", detail)

    # ---- 9. frame time ------------------------------------------------------
    slow_ge50 = [s for s in d["slow_frames"] if s["ms"] >= 50.0]
    fps_vals = [s["fps"] for s in d["host_status"] if s.get("fps")]
    max_frame = max(frame_values) if frame_values else None
    detail = []
    if fps_vals:
        detail.append("status FPS samples=%d, min=%.1f, mean=%.1f, last=%.1f"
                      % (len(fps_vals), min(fps_vals), sum(fps_vals) / len(fps_vals), fps_vals[-1]))
    else:
        detail.append("no `status: ... frames ... a second` samples found")
    if d["slow_frames"]:
        detail.append("slow-frame lines=%d, max=%.1f ms, lines >= 50 ms=%d"
                      % (len(d["slow_frames"]), max(s["ms"] for s in d["slow_frames"]), len(slow_ge50)))
    else:
        detail.append("slow-frame lines (`prof: a slow frame`): 0")
    if max_frame is not None:
        detail.append("frame-time CSV: %s, frames=%d, max=%.1f ms (limit 50)"
                      % (frame_times_path, len(frame_values), max_frame))
    elif frame_error:
        detail.append(frame_error)
    else:
        detail.append("no longshot_frames.csv or RX_VK_FRAME_LOG found in the log folders; pass --frame-times "
                      "<path> to check the 50 ms limit")
    if slow_ge50:
        detail.append("slow-frame line(s) >= 50 ms: " + ", ".join(
            "%.1f ms (line %d)" % (s["ms"], s["line"]) for s in slow_ge50[:5]))
        add(9, "Frame time <= 50 ms", "FAIL", detail)
    elif max_frame is None:
        add(9, "Frame time <= 50 ms", "NO DATA", detail)
    elif max_frame > 50.0 + 1e-9:
        detail.append("max frame time %.1f ms > 50 ms" % max_frame)
        add(9, "Frame time <= 50 ms", "FAIL", detail)
    else:
        add(9, "Frame time <= 50 ms", "PASS", detail)

    # ---- 10. lazy copy <= 250 MB vs default C0 -----------------------------
    lazy = is_lazy_mode(d)
    b_c0 = (baseline or {}).get("C0") if isinstance(baseline, dict) else None
    c0_base = b_c0.get("copied_mb") if isinstance(b_c0, dict) else None
    if not d["summaries"]:
        status = "FAIL" if lazy else "NO DATA"
        add(10, "Lazy copy memory <= 250 MB vs default C0", status,
            ["no `d3d12: copied pools:` summary line found"])
    elif not lazy:
        c0 = d["summaries"][0]["copied_mb"]
        detail = ["default mode: C0=%.1f MB copied (first copied-pools summary)" % c0,
                  "lazy copy criterion is not active in default mode"]
        if c0_base is not None:
            detail.append("baseline C0=%.1f MB" % c0_base)
        add(10, "Lazy copy memory <= 250 MB vs default C0", "N/A", detail)
    else:
        values = [s["copied_mb"] for s in d["summaries"]]
        max_copied = max(values)
        last_copied = values[-1]
        detail = [
            "lazy mode: MB copied in summaries max=%.1f, last=%.1f (limit 250) over %d summary line(s)"
            % (max_copied, last_copied, len(values)),
        ]
        if c0_base is not None:
            detail.append("baseline C0=%.1f MB; lazy max - C0 = %+.1f MB" % (c0_base, max_copied - c0_base))
        else:
            detail.append("baseline C0 not supplied; record it from a default-switch run with --save-baseline")
        add(10, "Lazy copy memory <= 250 MB vs default C0",
            "PASS" if max_copied <= 250.0 + 1e-9 else "FAIL", detail)

    return results


def measure_peaks(d, frame_values):
    peaks = {
        "memory_mb": peak_memory_mb(d),
        "pressure_level": max((p["level"] for p in d["pressure"]), default=None),
        "storage_snapshot_ms": None,
        "pools_opened_in_place_ms": None,
        "startup_hitch_ms": None,
        "pipeline_wait_ms": None,
        "pipeline_oldest_wait_ms": None,
        "copied_pools_mb": None,
        "copied_pools_peak_mb": None,
        "slow_frame_ms": max((s["ms"] for s in d["slow_frames"]), default=None),
        "frame_time_ms": None,
        "dropped_draws_total": None,
        "dropped_draws_per_window": None,
    }
    if d["replays"]:
        peaks["storage_snapshot_ms"] = max(field_ms(w, "storage snapshots") for w in d["replays"])
        peaks["pools_opened_in_place_ms"] = max(field_ms(w, "pools opened in place") for w in d["replays"])
        peaks["startup_hitch_ms"] = max(
            field_ms(w, "storage snapshots") + field_ms(w, "pools opened in place")
            for w in d["replays"]
        )
        peaks["pipeline_wait_ms"] = max(field_ms(w, "waits for pipelines") for w in d["replays"])
        peaks["dropped_draws_total"] = sum(w["dropped"] for w in d["replays"])
        peaks["dropped_draws_per_window"] = max(w["dropped"] for w in d["replays"])
    oldest = [w["oldest_ms"] for w in d["wait_lines"] if w.get("oldest_ms") is not None]
    if oldest:
        peaks["pipeline_oldest_wait_ms"] = max(oldest)
    if d["summaries"]:
        peaks["copied_pools_mb"] = max(s["copied_mb"] for s in d["summaries"])
        finals = [s for s in d["summaries"] if s.get("final") and s.get("peak_copied_mb") is not None]
        copied_peaks = [s["peak_copied_mb"] for s in d["summaries"] if s.get("peak_copied_mb") is not None]
        if finals:
            peaks["copied_pools_peak_mb"] = finals[-1]["peak_copied_mb"]
        elif copied_peaks:
            peaks["copied_pools_peak_mb"] = max(copied_peaks)
    if frame_values:
        peaks["frame_time_ms"] = max(frame_values)
    return peaks


def status_counts(results):
    counts = {status: 0 for status in ("PASS", "FAIL", "NO DATA", "N/A")}
    for r in results:
        counts[r["status"]] += 1
    return counts


def build_json_report(d, measured, results, peaks):
    counts = status_counts(results)
    return {
        "version": 1,
        "console": d["console"] or "unknown",
        "summary": {
            "pass": counts["PASS"],
            "fail": counts["FAIL"],
            "no_data": counts["NO DATA"],
            "na": counts["N/A"],
        },
        "criteria": [
            {"num": r["num"], "status": r["status"], "title": r["title"]}
            for r in results
        ],
        "measurements": measured,
        "peaks": peaks,
        "copied_pool_lines": [
            {"addr": p["addr"], "size_mb": p["size_mb"], "lazy": p["lazy"], "reason": p["reason"]}
            for p in d["copied_pool_lines"]
        ],
        "failures": [
            {"criterion": r["num"], "title": r["title"], "reasons": list(r["detail"])}
            for r in results if r["status"] == "FAIL"
        ],
    }


FRAME_TIME_FILES = ("longshot_frames.csv", "RX_VK_FRAME_LOG")
FRAME_TIME_COLUMNS = ("frametime_ms", "frame_time_ms", "frame_ms", "ms")


def find_frame_times(folders):
    """Frame-time files to try: longshot_frames.csv before RX_VK_FRAME_LOG, in folder order."""
    found = []
    for name in FRAME_TIME_FILES:
        for folder in folders:
            path = folder / name
            if path.is_file() and path not in found:
                found.append(path)
    return found


def load_frame_times(paths):
    """The first file with frame-time values: (path, values, error)."""
    error = None
    for path in paths:
        try:
            values = read_frame_times(path)
        except OSError as e:
            error = "could not read %s: %s" % (path, e)
            continue
        if values:
            return path, values, None
        error = "no frame-time values found in %s" % path
    return None, None, error


def read_frame_times(path):
    """The millisecond column of a frame-time CSV (longshot_frames.csv or RX_VK_FRAME_LOG)."""
    with open(path, "r", encoding="utf-8-sig", errors="replace", newline="") as f:
        rows = csv.reader(line for line in f if line.strip() and not line.lstrip().startswith("#"))
        try:
            header = [c.strip().lower() for c in next(rows)]
        except StopIteration:
            return []
        idx = next((header.index(key) for key in FRAME_TIME_COLUMNS if key in header), None)
        if idx is None:
            return []
        values = []
        for row in rows:
            if idx >= len(row):
                continue
            try:
                v = float(row[idx])
            except ValueError:
                continue
            if math.isfinite(v) and v >= 0.0:
                values.append(v)
        return values


def top_pipeline_waits(d):
    progs = {}
    for w in d["wait_lines"]:
        p = progs.setdefault(w["program"], {
            "program": w["program"],
            "asked": 0,
            "waited_ms": 0.0,
            "dxil_kb": 0,
            "oldest_ms": None,
            "reason": None,
            "first_line": w["line"],
        })
        p["asked"] += w["asked"]
        p["waited_ms"] += w["waited_ms"]
        p["dxil_kb"] = max(p["dxil_kb"], w["dxil_kb"])
        p["first_line"] = min(p["first_line"], w["line"])
        if w.get("oldest_ms") is not None:
            p["oldest_ms"] = w["oldest_ms"] if p["oldest_ms"] is None else max(p["oldest_ms"], w["oldest_ms"])
        if p["reason"] is None:
            p["reason"] = w.get("reason")
    return sorted(progs.values(), key=lambda p: (-p["waited_ms"], -p["asked"], p["program"]))


def print_report(d, measured, baseline, results, top_n):
    console = d["console"] or "unknown"
    print("Console criteria report")
    print("  console: %s; headers: %d; replay windows: %d; pipeline wait lines: %d"
          % (console, len(d["headers"]), len(d["replays"]), len(d["wait_lines"])))
    print()

    print("Baselines and measurements")
    b6 = measured.get("B6")
    if b6 and "pipelines" in b6:
        print("  B6  Precompile: P=%d, T=%.0f s; D=%s, Td=%s s"
              % (b6["pipelines"], b6["seconds"], b6.get("draw_pipelines", "?"),
                 ("%.0f" % b6["draw_seconds"]) if "draw_seconds" in b6 else "?"))
    else:
        print("  B6  Precompile: not measured")
    base6 = baseline.get("B6") if isinstance(baseline, dict) else None
    if isinstance(base6, dict) and base6:
        print("      baseline B6: P0=%s, D0=%s, T0=%s s, Td0=%s s"
              % (base6.get("pipelines", "?"), base6.get("draw_pipelines", "?"),
                 base6.get("seconds", "?"), base6.get("draw_seconds", "?")))
    else:
        print("      baseline B6: not saved")
    b7 = measured.get("B7")
    if b7:
        print("  B7  Series X: peak=%s MB, pool open lines=%d"
              % (b7.get("peak_mb", "?"), b7.get("pool_open_lines", 0)))
    else:
        print("  B7  Series X: not measured")
    base7 = baseline.get("B7") if isinstance(baseline, dict) else None
    if isinstance(base7, dict) and base7:
        print("      baseline B7: M0=%s MB, P0=%s" % (base7.get("peak_mb", "?"), base7.get("pool_open_lines", "?")))
    else:
        print("      baseline B7: not saved")
    b8 = measured.get("B8")
    if b8:
        print("  B8  Dropped draws: total=%s, max/window=%s"
              % (b8.get("dropped_draws", "?"), b8.get("max_window_dropped", "?")))
    else:
        print("  B8  Dropped draws: not measured")
    base8 = baseline.get("B8") if isinstance(baseline, dict) else None
    if isinstance(base8, dict) and base8:
        print("      baseline B8: L0=%s" % base8.get("dropped_draws", "?"))
    else:
        print("      baseline B8: not saved")
    c0 = measured.get("C0")
    if c0:
        print("  C0  Default copied pools: first=%.1f MB" % c0["copied_mb"])
    else:
        print("  C0  Default copied pools: not measured")
    base10 = baseline.get("C0") if isinstance(baseline, dict) else None
    if isinstance(base10, dict) and base10:
        print("      baseline C0: %.1f MB" % base10.get("copied_mb", 0))
    else:
        print("      baseline C0: not saved")
    print()

    print("Top pipeline waits")
    waits = top_pipeline_waits(d)
    if not waits:
        print("  none")
    else:
        rows = waits if top_n <= 0 else waits[:top_n]
        for i, p in enumerate(rows, 1):
            extra = ""
            if p.get("reason"):
                extra += ", reason %s" % p["reason"]
            if p.get("oldest_ms") is not None:
                extra += ", oldest wait %.0f ms" % p["oldest_ms"]
            print("  %2d. %s: waited %.1f ms, asked %d times, %d KB DXIL%s (line %d)"
                  % (i, p["program"], p["waited_ms"], p["asked"], p["dxil_kb"], extra, p["first_line"]))
        if top_n > 0 and len(waits) > top_n:
            print("  ... %d more program(s)" % (len(waits) - top_n))
    print()

    print("Criteria")
    for r in results:
        print("%2d. [%s] %s" % (r["num"], r["status"], r["title"]))
        for line in r["detail"]:
            print("    " + line)
    print()
    counts = status_counts(results)
    print("Summary: %d PASS, %d FAIL, %d NO DATA, %d N/A"
          % (counts["PASS"], counts["FAIL"], counts["NO DATA"], counts["N/A"]))


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Check the ten console criteria from pr-goal.md in launcher.log and longshot_log.txt.")
    ap.add_argument("logs_dir", nargs="?", default=".",
                    help="folder with launcher.log and longshot_log.txt (default: current folder)")
    ap.add_argument("--launcher", type=Path, help="path to launcher.log (overrides logs_dir)")
    ap.add_argument("--log", type=Path, help="path to longshot_log.txt (overrides logs_dir)")
    ap.add_argument("--baseline", type=Path, help="baseline JSON to compare")
    ap.add_argument("--save-baseline", type=Path,
                    help="merge current B6/B7/B8/C0 values into this JSON (creates it if absent)")
    ap.add_argument("--frame-times", type=Path,
                    help="frame-time CSV for the 50 ms check (default: longshot_frames.csv or "
                         "RX_VK_FRAME_LOG in the log folders)")
    ap.add_argument("--top-waits", type=int, default=5,
                    help="number of pipeline wait programs to show (default 5; 0 shows all)")
    ap.add_argument("--strict", action="store_true",
                    help="exit 1 also when a criterion has NO DATA")
    ap.add_argument("--json", action="store_true",
                    help="print one compact JSON report instead of the text report")
    args = ap.parse_args(argv)

    folder = Path(args.logs_dir)
    launcher_path = args.launcher if args.launcher is not None else folder / "launcher.log"
    log_path = args.log if args.log is not None else folder / "longshot_log.txt"
    if not launcher_path.is_file():
        print("error: launcher log not found: %s" % launcher_path, file=sys.stderr)
        return 2
    if not log_path.is_file():
        print("error: longshot log not found: %s" % log_path, file=sys.stderr)
        return 2
    if args.top_waits < 0:
        print("error: --top-waits must be 0 or more", file=sys.stderr)
        return 2

    baseline = None
    if args.baseline is not None:
        if not args.baseline.is_file():
            print("error: baseline not found: %s" % args.baseline, file=sys.stderr)
            return 2
        try:
            baseline = load_baseline(args.baseline)
        except (OSError, ValueError) as e:
            print("error: cannot read baseline %s: %s" % (args.baseline, e), file=sys.stderr)
            return 2

    frame_dirs = []
    for path in (log_path, launcher_path):
        if path.parent not in frame_dirs:
            frame_dirs.append(path.parent)
    if args.frame_times is not None:
        if not args.frame_times.is_file():
            print("error: frame-time file not found: %s" % args.frame_times, file=sys.stderr)
            return 2
        frame_candidates = [args.frame_times]
    else:
        frame_candidates = find_frame_times(frame_dirs)
    frame_times_path, frame_values, frame_error = load_frame_times(frame_candidates)
    if args.frame_times is not None and frame_error:
        print("error: %s" % frame_error, file=sys.stderr)
        return 2

    launcher_entries = parse_entries(launcher_path, True)
    log_entries = parse_entries(log_path, False)
    d = parse_logs(launcher_entries, log_entries)
    measured = measure(d)
    results = prepare_results(d, baseline, frame_times_path, frame_values, frame_error)

    if args.save_baseline is not None:
        try:
            save_baseline(args.save_baseline, measured, d["console"])
        except OSError as e:
            print("error: cannot write baseline %s: %s" % (args.save_baseline, e), file=sys.stderr)
            return 2

    if args.json:
        peaks = measure_peaks(d, frame_values)
        print(json.dumps(build_json_report(d, measured, results, peaks), separators=(",", ":")))
    else:
        print_report(d, measured, baseline, results, args.top_waits)
        if args.save_baseline is not None:
            print("Saved baseline values to %s" % args.save_baseline)

    failed = any(r["status"] == "FAIL" for r in results)
    nodata = any(r["status"] == "NO DATA" for r in results)
    return 1 if (failed or (args.strict and nodata)) else 0


if __name__ == "__main__":
    sys.exit(main())
