"""Check xbox/tools/console_criteria.py with synthetic console logs.

The real console logs are not in the repository, so these fixtures use the exact
line formats from the D3D12 renderer, the host and the launcher:
- launcher.log with HH:MM:SS prefixes and a Series S/X header
- longshot_log.txt with [hos <thread>] prefixes and no timestamps
- a replay work_report split into d3d12:   ... pieces
- baselines B6/B7/B8/C0 saved and compared
- pressure levels, crash memory lines, pipeline waits, prep lines and slow frames

python -I -B tests/test_console_criteria.py
"""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "xbox/tools/console_criteria.py"


def split_replay(line, width=90):
    """Split a d3d12 line the way log_long does, at '; ' boundaries."""
    pieces = []
    rest = line
    while len(rest) > width:
        cut = rest.rfind("; ", 0, width)
        if cut <= 0:
            cut = rest.find("; ", width)
        if cut < 0:
            break
        pieces.append(rest[:cut + 2])
        rest = rest[cut + 2:]
    pieces.append(rest)
    out = ["[hos vk] " + pieces[0]]
    out += ["[hos vk] d3d12:   ... " + p for p in pieces[1:]]
    return out


def replay_line(*, storage_ms=2.0, inplace_ms=3.0, wait_ms=20.0,
                dropped=0, left_draws=0, left_dispatches=0, left_mesh=0):
    fields = [
        "d3d12: the replay's last 5.0 s: 1000 ms in 5 runs (longest 300 ms)",
        "1 storage snapshots %.0f ms (longest %.1f) 10.0 MB" % (storage_ms, storage_ms / 2.0),
        "1 pools opened in place %.0f ms (longest %.1f) 4.0 MB" % (inplace_ms, inplace_ms),
        "1 waits for pipelines %.0f ms (longest %.1f)" % (wait_ms, wait_ms),
        "ops: 100 draws, 0 indexed, 0 indirect, 0 mesh, 0 dispatches, 0 indirect dispatches, 0 masked clears",
        "%d draws and dispatches left out" % dropped,
    ]
    if left_draws:
        fields.append("%d draws left out while their program or pipeline was made" % left_draws)
    if left_dispatches:
        fields.append("%d dispatches left out while their pipeline was made" % left_dispatches)
    if left_mesh:
        fields.append("%d mesh draws left out while their pipelines were made" % left_mesh)
    fields.append("rings: upload 0.0 MB")
    return "; ".join(fields)


def make_log(*, lazy=True, series="Series S", storage_ms=2.0, inplace_ms=3.0,
             wait_ms=20.0, dropped=0, left_draws=0, runs=33, zero_skipped="68.4",
             copied_mb=120.0, in_parts=1, pressure_levels=(1, 2, 3),
             crash_mem=True, prep_seconds=40.0, prep_time_ok=True,
             slow_ms=48.0, duplicate_pressure=False, host_copies=True):
    """Return (launcher_text, log_text)."""
    launcher = [
        "==== YeetShot 4.4.0.197, %s, 4.4.0 ====" % series,
        "12:00:00  status: 4500 MB in use, 4400 MB by the app's own count",
        "12:00:05  status: 12:00:05, 0:05 in: 300 frames shown of 300 asked for "
        "(60.0 a second), 10 draws, 4500 MB in use (most 5024) of 5024; ok",
    ]
    log = [
        "[hos host] status: 12:00:05, 0:05 in: 300 frames shown of 300 asked for "
        "(60.0 a second), 10 draws, 4500 MB in use (most 5024) of 5024; ok",
    ]
    # Precompile summaries and the store evidence.
    log += [
        "[hos prepare] d3d12: the preparation: done in 40 s: of 100 programs, 10 variants translated into the "
        "program cache (0 for bone indices, 0 for packed attributes 1 and 2, 0 mesh programs; 0 failed in their "
        "back half, not kept), 5 kept already; left to play: 0 that ask whether a constant-buffer word is a "
        "storage buffer's address, 0 that fail with nothing bound; 0 not as the game's",
        "[hos prepare] d3d12: the preparation: 100 pipelines made and kept on the disk in %.0f s, 10 kept from "
        "before (0 refused by the driver, 0 not made in 50 s); 4300 MB in use" % prep_seconds,
        "[hos prepare] d3d12: the preparation: 50 pipelines of draws made and kept on the disk in 20 s, 5 kept "
        "from before (0 refused by the driver, 0 whose shaders are not made yet); 4300 MB in use",
        "[hos prepare] d3d12: the pipeline store: 100 pipelines kept, 10.0 MB of 1024 MB, read in 5 ms (test)",
        "[hos prepare] d3d12: shared memory: whether this driver opens a file mapping is tried once "
        "(RX_D3D12_SHARE_TRIAL)",
    ]
    # Pool lines, copy summary and the zero-span line.
    if lazy:
        log += [
            "[hos vk] d3d12: pool 0x1068740000 (149.0 MB) copied for the GPU as far as there is room, the rest "
            "a part at a time as it is used in 12.0 ms",
            "[hos vk] d3d12: pool 0x1068740000 (149 MB): opened further, 0x1068740000-0x1068800000 "
            "(1.0 MB, 0.5 MB of it not used yet)",
        ]
    else:
        log += [
            "[hos vk] d3d12: pool 0x1068740000 (149.0 MB) copied for the GPU in 12.0 ms",
        ]
    log += [
        "[hos vk] d3d12: open_pool 0x1068740000 (149 MB): split into %d runs (81 MB opened, 0 MB holes left "
        "uncommitted, %s MB zeros skipped, 0.0 MB pad-commit)" % (runs, zero_skipped),
        "[hos vk] d3d12: the game's memory 0x1068740000-0x1069a00000, copied for the GPU: 68.4 of 149.0 MB "
        "of it hold nothing but zeros",
        "[hos vk] d3d12: copied pools: 4 pools, %.1f MB copied, peak %.1f MB copied, 68.4 MB zero blocks skipped, "
        "%d in parts, 30.0 MB not yet copied" % (copied_mb, copied_mb, in_parts),
        "[hos vk] d3d12: copied pools (final): 4 pools, %.1f MB copied, peak %.1f MB copied, 68.4 MB zero blocks skipped, "
        "%d in parts, 30.0 MB not yet copied" % (copied_mb, copied_mb, in_parts),
        "[hos vk] d3d12: copied pool 0x1068740000 (149.0 MB): lazy reason memory level 1",
        "[hos vk] d3d12: copied pool 0x1068800000 (8.0 MB): not lazy, whole copy",
        "[hos vk] d3d12: copied pool 0x1068900000 (20.0 MB): lazy reason no room for a whole copy",
    ]
    # Pressure lines (limit 5024 -> 4624 / 4874 / 5024).
    uses = {1: 4624, 2: 4874, 3: 5024}
    for lvl in pressure_levels:
        log.append("[hos vk] d3d12: pressure level %d at %d MB of 5024, 0 shaders and pipelines being made, 0 waiting"
                   % (lvl, uses.get(lvl, 5000)))
    if duplicate_pressure:
        log.append("[hos vk] d3d12: pressure level 3 at 5024 MB of 5024, 0 shaders and pipelines being made, 0 waiting")
        log.append("[hos vk] d3d12: pressure level 2 at 4900 MB of 5024, 0 shaders and pipelines being made, 0 waiting")
    # Five forced access violations, each near a d3d12 memory line.
    for i in range(5):
        t = "12:01:%02d" % i
        log += [
            "[hos vk] d3d12: 5000 MB in use of 5024, 0 shaders and pipelines being made, 0 waiting; "
            "4500 MB of it the GPU's, 500 MB the shaders' code",
        ]
        if crash_mem:
            log.append("[hos Main] CRASH: exception 0xc0000005 (read 0x0, guest 0x0) at longshot_game.dll+0x1000 "
                       "mem 5000/5024 MB level 3, 2 making, 5 waiting")
            launcher.append("%s  CRASH: exception 0xc0000005 (read 0x0) at longshot_d3d12.dll+0x1234 "
                            "(tid 9, rip 0x1 rsp 0x2) mem 5000/5024 MB level 3, 2 making, 5 waiting" % t)
            if host_copies:
                launcher.append("%s  CRASH: exception 0xc0000005 (read 0x0, guest 0x0) at longshot_game.dll+0x1000 "
                                "mem 5000/5024 MB level 3, 2 making, 5 waiting" % t)
        else:
            log.append("[hos Main] CRASH: exception 0xc0000005 (read 0x0, guest 0x0) at longshot_game.dll+0x1000")
            launcher.append("%s  CRASH: exception 0xc0000005 (read 0x0) at longshot_d3d12.dll+0x1234 "
                            "(tid 9, rip 0x1 rsp 0x2)" % t)
    # One replay window, split into continuation pieces like log_long.
    log += split_replay(replay_line(
        storage_ms=storage_ms, inplace_ms=inplace_ms, wait_ms=wait_ms,
        dropped=dropped, left_draws=left_draws,
    ))
    log += [
        "[hos vk] d3d12: pipeline waits: program 0123456789abcdef asked 2 times, waited %.0f ms, "
        "oldest wait 120 ms, reason memory hold, 42 KB DXIL" % wait_ms,
        "[hos vk] d3d12: pipeline waits: program fedcba9876543210 asked 1 times, waited 5 ms, "
        "oldest wait 15 ms, reason compile, 12 KB DXIL",
        "[hos game] prof: a slow frame, %.1f ms: menu" % slow_ms,
    ]
    return "\n".join(launcher) + "\n", "\n".join(log) + "\n"


def write_case(folder, launcher, log):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "launcher.log").write_text(launcher, encoding="utf-8")
    (folder / "longshot_log.txt").write_text(log, encoding="utf-8")


def run(script_args):
    result = subprocess.run(
        [sys.executable, "-I", "-B", str(SCRIPT)] + [str(a) for a in script_args],
        capture_output=True, text=True, timeout=30,
    )
    return result


def statuses(stdout):
    out = {}
    for line in stdout.splitlines():
        for n in range(1, 11):
            prefix = "%2d. [" % n
            if line.startswith(prefix):
                out[n] = line[len(prefix):line.index("]")]
    return out


def check(cond, message, output=""):
    if not cond:
        raise AssertionError(message + ("\n--- output ---\n" + output if output else ""))


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    baseline = tmp / "baseline.json"
    frames = tmp / "longshot_frames.csv"
    frames.write_text("frame,ms,pipe_waits,pipe_wait_ms,left_out\n0,16.0,0,0,0\n1,16.9,0,0,0\n", encoding="utf-8")

    # 1) Default-switch run: measure C0 and save B6/B8/C0.
    default_dir = tmp / "default"
    write_case(default_dir, *make_log(lazy=False, copied_mb=300.0, in_parts=0))
    r = run([default_dir, "--save-baseline", baseline, "--frame-times", frames])
    check(r.returncode == 0, "default baseline run should exit 0", r.stdout + r.stderr)
    check("C0  Default copied pools: first=300.0 MB" in r.stdout, "C0 should be 300 MB", r.stdout)
    saved = json.loads(baseline.read_text(encoding="utf-8"))
    check(saved["C0"]["copied_mb"] == 300.0, "saved C0 should be 300", json.dumps(saved))
    check("B7" not in saved, "Series S baseline should not save B7", json.dumps(saved))
    check(saved["B6"]["pipelines"] == 100 and saved["B6"]["draw_pipelines"] == 50, "saved B6 mismatch", json.dumps(saved))
    check(saved["B8"]["dropped_draws"] == 0, "saved B8 mismatch", json.dumps(saved))
    st = statuses(r.stdout)
    check(st.get(10) == "N/A", "default run criterion 10 should be N/A", r.stdout)

    # 2) Lazy run against the saved baseline: all ten criteria pass.
    lazy_dir = tmp / "lazy"
    write_case(lazy_dir, *make_log(lazy=True, copied_mb=120.0))
    r = run([lazy_dir, "--baseline", baseline, "--frame-times", frames])
    check(r.returncode == 0, "lazy run should exit 0", r.stdout + r.stderr)
    st = statuses(r.stdout)
    expected = {1: "PASS", 2: "PASS", 3: "PASS", 4: "PASS", 5: "PASS",
                6: "PASS", 7: "N/A", 8: "PASS", 9: "PASS", 10: "PASS"}
    check(st == expected, "unexpected statuses: %r" % (st,), r.stdout)
    check("max storage snapshots 2.0 ms" in r.stdout, "replay continuation line was not parsed", r.stdout)
    check("0123456789abcdef" in r.stdout and "waited 20.0 ms" in r.stdout, "top pipeline wait missing", r.stdout)
    check("reason memory hold" in r.stdout and "oldest wait 120 ms" in r.stdout,
          "pipeline wait reason/oldest age missing", r.stdout)
    check("baseline B8: L0=0" in r.stdout and "baseline C0: 300.0 MB" in r.stdout, "baseline values missing", r.stdout)
    check("making=2 waiting=5" in r.stdout, "crash line making/waiting counts missing", r.stdout)
    check("final summary: 4 pools, 120.0 MB copied, peak 120.0 MB copied" in r.stdout,
          "final copied-pools summary or peak missing", r.stdout)
    check("copied pool lines: 3 (lazy=2, not lazy=1)" in r.stdout,
          "copied pool line count mismatch", r.stdout)
    check("copied pool 0x1068740000 (149.0 MB): lazy reason memory level 1" in r.stdout,
          "lazy copied pool reason/size missing", r.stdout)
    check("copied pool 0x1068800000 (8.0 MB): not lazy, whole copy" in r.stdout,
          "not-lazy copied pool size/reason missing", r.stdout)

    # 2a) Criterion 2 fails without the final copied-pools summary at exit.
    no_final_dir = tmp / "no_final"
    lnf, gnf = make_log(lazy=True, copied_mb=120.0)
    gnf = "\n".join(line for line in gnf.splitlines() if "(final)" not in line) + "\n"
    write_case(no_final_dir, lnf, gnf)
    r = run([no_final_dir, "--baseline", baseline, "--frame-times", frames])
    check(r.returncode == 1, "missing final summary should exit 1", r.stdout + r.stderr)
    st = statuses(r.stdout)
    check(st.get(2) == "FAIL", "criterion 2 should FAIL without final summary", r.stdout)
    check("no `d3d12: copied pools (final):` summary line at exit" in r.stdout,
          "missing final summary reason not shown", r.stdout)

    # 2b) The final summary's peak copied MB is used for the peak, not an earlier summary's.
    peak_dir = tmp / "final_peak"
    lp, gp = make_log(lazy=True, copied_mb=120.0)
    gp = gp.replace(
        "d3d12: copied pools (final): 4 pools, 120.0 MB copied, peak 120.0 MB copied",
        "d3d12: copied pools (final): 4 pools, 120.0 MB copied, peak 123.5 MB copied",
    )
    write_case(peak_dir, lp, gp)
    r = run([peak_dir, "--baseline", baseline, "--frame-times", frames, "--json"])
    check(r.returncode == 0, "final peak JSON run should exit 0", r.stdout + r.stderr)
    report = json.loads(r.stdout)
    check(report["peaks"]["copied_pools_peak_mb"] == 123.5,
          "final summary peak copied MB not parsed", r.stdout)
    check(report["copied_pool_lines"] == [
        {"addr": "0x1068740000", "size_mb": 149.0, "lazy": True, "reason": "memory level 1"},
        {"addr": "0x1068800000", "size_mb": 8.0, "lazy": False, "reason": "not lazy, whole copy"},
        {"addr": "0x1068900000", "size_mb": 20.0, "lazy": True, "reason": "no room for a whole copy"},
    ], "copied pool lines not parsed with size and lazy reason", r.stdout)

    # 3) Without the frame CSV, criterion 9 has NO DATA; --strict fails on it.
    r = run([lazy_dir, "--baseline", baseline])
    check(r.returncode == 0, "non-strict without frame CSV should still exit 0", r.stdout + r.stderr)
    check(statuses(r.stdout).get(9) == "NO DATA", "criterion 9 should be NO DATA without frame CSV", r.stdout)
    r = run([lazy_dir, "--baseline", baseline, "--strict"])
    check(r.returncode == 1, "--strict should exit 1 on NO DATA", r.stdout + r.stderr)

    # 3a) longshot_frames.csv in the log folder is found automatically.
    auto_csv_dir = tmp / "auto_csv"
    write_case(auto_csv_dir, *make_log(lazy=True, copied_mb=120.0))
    (auto_csv_dir / "longshot_frames.csv").write_text(
        "frame,ms\n0,16.0\n1,16.5\n", encoding="utf-8")
    r = run([auto_csv_dir, "--baseline", baseline])
    check(r.returncode == 0, "auto longshot_frames.csv run should exit 0", r.stdout + r.stderr)
    check(statuses(r.stdout).get(9) == "PASS", "automatic longshot_frames.csv should pass criterion 9", r.stdout)
    check("frames=2, max=16.5 ms" in r.stdout, "automatic longshot_frames.csv was not read", r.stdout)

    # 3b) RX_VK_FRAME_LOG in the log folder is found automatically when no longshot_frames.csv is present.
    auto_env_dir = tmp / "auto_env"
    write_case(auto_env_dir, *make_log(lazy=True, copied_mb=120.0))
    (auto_env_dir / "RX_VK_FRAME_LOG").write_text(
        "frame,time_s,frametime_ms\n0,0.0,16.0\n1,0.016,60.0\n", encoding="utf-8")
    r = run([auto_env_dir, "--baseline", baseline])
    check(r.returncode == 1, "automatic RX_VK_FRAME_LOG with 60 ms frame should exit 1", r.stdout + r.stderr)
    check(statuses(r.stdout).get(9) == "FAIL", "automatic RX_VK_FRAME_LOG should fail criterion 9", r.stdout)
    check("RX_VK_FRAME_LOG" in r.stdout, "automatic RX_VK_FRAME_LOG was not read", r.stdout)

    # 3c) An unusable longshot_frames.csv does not hide a usable RX_VK_FRAME_LOG.
    fallback_dir = tmp / "auto_fallback"
    write_case(fallback_dir, *make_log(lazy=True, copied_mb=120.0))
    (fallback_dir / "longshot_frames.csv").write_text(
        "frame,time_s,other\n0,0.0,16.0\n1,1.0,60.0\n", encoding="utf-8")
    (fallback_dir / "RX_VK_FRAME_LOG").write_text(
        "frame,time_s,frametime_ms\n0,0.0,16.0\n1,0.016,16.5\n", encoding="utf-8")
    r = run([fallback_dir, "--baseline", baseline])
    check(r.returncode == 0, "automatic fallback to RX_VK_FRAME_LOG should exit 0", r.stdout + r.stderr)
    check(statuses(r.stdout).get(9) == "PASS", "automatic fallback should pass criterion 9", r.stdout)
    check("RX_VK_FRAME_LOG" in r.stdout and "frames=2, max=16.5 ms" in r.stdout,
          "automatic fallback did not read RX_VK_FRAME_LOG", r.stdout)

    # 3d) The automatic search also checks the default log folder when only --launcher is overridden.
    split_logs = tmp / "split_logs"
    write_case(split_logs, *make_log(lazy=True, copied_mb=120.0))
    (split_logs / "longshot_frames.csv").write_text("frame,ms\n0,16.0\n1,16.5\n", encoding="utf-8")
    other_launcher = tmp / "other_launcher"
    other_launcher.mkdir()
    (other_launcher / "launcher.log").write_text((split_logs / "launcher.log").read_text(encoding="utf-8"),
                                                   encoding="utf-8")
    r = run([split_logs, "--launcher", other_launcher / "launcher.log", "--baseline", baseline])
    check(r.returncode == 0, "--launcher with CSV in log folder should exit 0", r.stdout + r.stderr)
    check(statuses(r.stdout).get(9) == "PASS", "--launcher should still search the log folder", r.stdout)
    check("frames=2, max=16.5 ms" in r.stdout, "CSV in the log folder was not read", r.stdout)

    # 3e) An explicit missing or invalid frame-time file is an error, not NO DATA.
    r = run([lazy_dir, "--baseline", baseline, "--frame-times", tmp / "missing_frames.csv"])
    check(r.returncode == 2, "missing --frame-times should exit 2", r.stdout + r.stderr)
    check("frame-time file not found" in r.stderr, "missing --frame-times error missing", r.stderr)
    bad_header = tmp / "bad_header.csv"
    bad_header.write_text("frame,time_s,other\n0,0.0,16.0\n1,1.0,60.0\n", encoding="utf-8")
    r = run([lazy_dir, "--baseline", baseline, "--frame-times", bad_header])
    check(r.returncode == 2, "invalid --frame-times header should exit 2", r.stdout + r.stderr)
    check("no frame-time values found" in r.stderr, "invalid --frame-times error missing", r.stderr)
    no_values = tmp / "no_values.csv"
    no_values.write_text("frame,ms\n0,NaN\n1,-5.0\n", encoding="utf-8")
    r = run([lazy_dir, "--baseline", baseline, "--frame-times", no_values])
    check(r.returncode == 2, "negative or non-finite --frame-times should exit 2", r.stdout + r.stderr)
    check("no frame-time values found" in r.stderr, "negative or non-finite frame-time error missing", r.stderr)

    # 3f) longshot_frames.csv wins over RX_VK_FRAME_LOG in another log folder.
    priority_log_dir = tmp / "priority_log"
    write_case(priority_log_dir, *make_log(lazy=True, copied_mb=120.0))
    (priority_log_dir / "RX_VK_FRAME_LOG").write_text(
        "frame,time_s,frametime_ms\n0,0.0,60.0\n", encoding="utf-8")
    priority_launcher_dir = tmp / "priority_launcher"
    priority_launcher_dir.mkdir()
    (priority_launcher_dir / "launcher.log").write_text(
        (priority_log_dir / "launcher.log").read_text(encoding="utf-8"), encoding="utf-8")
    (priority_launcher_dir / "longshot_frames.csv").write_text(
        "frame,ms\n0,16.0\n1,16.5\n", encoding="utf-8")
    r = run([priority_log_dir, "--launcher", priority_launcher_dir / "launcher.log",
             "--baseline", baseline])
    check(r.returncode == 0, "longshot_frames.csv in launcher folder should win", r.stdout + r.stderr)
    check(statuses(r.stdout).get(9) == "PASS", "longshot_frames.csv should win over RX_VK_FRAME_LOG",
          r.stdout)
    check("frames=2, max=16.5 ms" in r.stdout and "longshot_frames.csv" in r.stdout,
          "cross-folder longshot_frames.csv was not preferred", r.stdout)

    # 3g) Other known millisecond columns are accepted.
    for col in ("frame_time_ms", "frame_ms"):
        col_dir = tmp / ("auto_" + col)
        write_case(col_dir, *make_log(lazy=True, copied_mb=120.0))
        (col_dir / "longshot_frames.csv").write_text(
            "frame,%s\n0,16.0\n1,16.5\n" % col, encoding="utf-8")
        r = run([col_dir, "--baseline", baseline])
        check(r.returncode == 0, "%s column should exit 0" % col, r.stdout + r.stderr)
        check(statuses(r.stdout).get(9) == "PASS", "%s column should pass criterion 9" % col, r.stdout)

    # 4) A Series X run checks in-place pools and B7 baseline comparison.
    x_dir = tmp / "seriesx"
    lx, gx = make_log(lazy=False, series="Series X", copied_mb=120.0, in_parts=0)
    # Replace the Series S pool lines with Series X opened-in-place lines.
    gx = gx.replace(
        "[hos vk] d3d12: pool 0x1068740000 (149.0 MB) copied for the GPU in 12.0 ms",
        "[hos vk] d3d12: pool 0x1068740000 (149.0 MB) opened in place in 4.0 ms",
    )
    write_case(x_dir, lx, gx)
    r = run([x_dir, "--baseline", baseline, "--save-baseline", baseline, "--frame-times", frames])
    check(r.returncode == 0, "Series X baseline save run should exit 0", r.stdout + r.stderr)
    check(statuses(r.stdout).get(7) == "NO DATA", "B7 is not saved until the first Series X run is saved", r.stdout)
    saved = json.loads(baseline.read_text(encoding="utf-8"))
    check(saved.get("B7", {}).get("pool_open_lines") == 1, "saved B7 mismatch", json.dumps(saved))
    r = run([x_dir, "--baseline", baseline, "--frame-times", frames])
    check(r.returncode == 0, "Series X comparison run should exit 0", r.stdout + r.stderr)
    check("PASS" == statuses(r.stdout).get(7), "Series X in-place check should pass with baseline", r.stdout)

    # 5) Failures are detected: hitch, zero skip, crash mem, pressure repeat, prep time,
    #    left out draws, frame time and copied MB.
    bad_dir = tmp / "bad"
    lb, gb = make_log(
        lazy=True, storage_ms=9.0, inplace_ms=7.0, wait_ms=25.0, dropped=1,
        left_draws=2, runs=30, zero_skipped="10.0", copied_mb=300.0,
        pressure_levels=(1, 2, 3), duplicate_pressure=True,
        crash_mem=False, prep_seconds=100.0, slow_ms=51.0,
    )
    write_case(bad_dir, lb, gb)
    bad_frames = tmp / "bad_frames.csv"
    bad_frames.write_text("frame,time_s,frametime_ms\n0,0.0,16.0\n1,0.016,60.0\n", encoding="utf-8")
    r = run([bad_dir, "--baseline", baseline, "--frame-times", bad_frames])
    check(r.returncode == 1, "bad run should exit 1", r.stdout + r.stderr)
    st = statuses(r.stdout)
    for n in (1, 2, 3, 4, 6, 8, 9, 10):
        check(st.get(n) == "FAIL", "criterion %d should FAIL, got %s" % (n, st.get(n)), r.stdout)

    # 5b) A CRASH line with mem/limit/level but no making/waiting fails criterion 3.
    partial_crash_dir = tmp / "partial_crash"
    lpc, gpc = make_log(lazy=True, copied_mb=120.0)
    gpc = gpc.replace("mem 5000/5024 MB level 3, 2 making, 5 waiting", "mem 5000/5024 MB level 3", 1)
    write_case(partial_crash_dir, lpc, gpc)
    r = run([partial_crash_dir, "--baseline", baseline, "--frame-times", frames])
    check(r.returncode == 1, "partial crash memory line should exit 1", r.stdout + r.stderr)
    check(statuses(r.stdout).get(3) == "FAIL", "criterion 3 should require making/waiting counts", r.stdout)
    check("no full `mem used/limit MB level N, M making, W waiting`" in r.stdout,
          "partial crash memory reason missing", r.stdout)

    # 5a) Compact JSON report has criteria statuses, measurements, peaks and failure reasons.
    r = run([bad_dir, "--baseline", baseline, "--frame-times", bad_frames, "--json"])
    check(r.returncode == 1, "bad JSON run should exit 1", r.stdout + r.stderr)
    check(r.stdout.count("\n") == 1 and r.stdout.endswith("\n"), "JSON report should be one compact line", r.stdout)
    report = json.loads(r.stdout)
    check(report["version"] == 1 and report["console"] == "Series S", "JSON header mismatch", r.stdout)
    status_by_num = {c["num"]: c["status"] for c in report["criteria"]}
    check(status_by_num.get(9) == "FAIL" and status_by_num.get(7) == "N/A",
          "JSON criteria statuses mismatch", r.stdout)
    check(report["summary"] == {"pass": 1, "fail": 8, "no_data": 0, "na": 1},
          "JSON summary mismatch", r.stdout)
    check(report["measurements"].get("B6", {}).get("pipelines") == 100,
          "JSON measurements missing B6", r.stdout)
    peaks = report["peaks"]
    check(peaks["memory_mb"] == 5024 and peaks["copied_pools_mb"] == 300.0,
          "JSON peak memory or copied pools mismatch", r.stdout)
    check(peaks["copied_pools_peak_mb"] == 300.0 and peaks["frame_time_ms"] == 60.0,
          "JSON copied peak or frame time mismatch", r.stdout)
    check(peaks["storage_snapshot_ms"] == 9.0 and peaks["pools_opened_in_place_ms"] == 7.0,
          "JSON startup peaks mismatch", r.stdout)
    check(peaks["startup_hitch_ms"] == 16.0 and peaks["pipeline_wait_ms"] == 25.0,
          "JSON hitch or pipeline wait peak mismatch", r.stdout)
    check(peaks["pipeline_oldest_wait_ms"] == 120.0 and peaks["slow_frame_ms"] == 51.0,
          "JSON oldest wait or slow frame peak mismatch", r.stdout)
    check(peaks["pressure_level"] == 3 and peaks["dropped_draws_total"] == 1
          and peaks["dropped_draws_per_window"] == 1,
          "JSON pressure or dropped-draw peaks mismatch", r.stdout)
    check(set(report) == {"version", "console", "summary", "criteria", "measurements", "peaks",
                          "copied_pool_lines", "failures"}, "JSON top-level keys mismatch", r.stdout)
    check(set(peaks) == {"memory_mb", "pressure_level", "storage_snapshot_ms",
                         "pools_opened_in_place_ms", "startup_hitch_ms", "pipeline_wait_ms",
                         "pipeline_oldest_wait_ms", "copied_pools_mb", "copied_pools_peak_mb",
                         "slow_frame_ms", "frame_time_ms", "dropped_draws_total",
                         "dropped_draws_per_window"}, "JSON peaks fields mismatch", r.stdout)
    check([c["num"] for c in report["criteria"]] == list(range(1, 11)),
          "JSON criteria order mismatch", r.stdout)
    failed_nums = {f["criterion"] for f in report["failures"]}
    check(failed_nums == {1, 2, 3, 4, 6, 8, 9, 10}, "JSON failure criteria mismatch", r.stdout)
    c9_fail = [f for f in report["failures"] if f["criterion"] == 9][0]
    check(any("max=60.0 ms" in x and "limit 50" in x for x in c9_fail["reasons"]),
          "JSON criterion 9 failure reason missing", r.stdout)
    check(all(f["reasons"] for f in report["failures"]), "JSON failure has no reasons", r.stdout)

    r = run([lazy_dir, "--baseline", baseline, "--json"])
    check(r.returncode == 0, "lazy JSON run should exit 0", r.stdout + r.stderr)
    report = json.loads(r.stdout)
    check(report["failures"] == [], "passing JSON report should have no failures", r.stdout)
    check({c["num"]: c["status"] for c in report["criteria"]}.get(9) == "NO DATA",
          "JSON criterion 9 should be NO DATA without frame CSV", r.stdout)
    check(report["peaks"]["frame_time_ms"] is None, "JSON frame peak should be null without CSV", r.stdout)

    # 6) Missing baseline keeps relative criteria as NO DATA, not a false PASS.
    r = run([lazy_dir, "--frame-times", frames])
    check(r.returncode == 0, "no baseline run has no FAIL", r.stdout + r.stderr)
    st = statuses(r.stdout)
    check(st.get(6) == "NO DATA", "criterion 6 should be NO DATA without baseline", r.stdout)
    check(st.get(10) == "PASS", "criterion 10 absolute 250 MB check should pass without C0", r.stdout)

print("ok: console_criteria.py parses both logs, checks all ten criteria, and saves/compares baselines")
