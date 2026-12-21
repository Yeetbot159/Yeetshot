#!/usr/bin/env python3
"""YeetShot ROMFS optimiser (PC) - the launcher's Optimise ROMFS pipeline as one program.

Console:    YeetShot-RomfsOptimise.exe --cli "D:\\path\\to\\your\\romfs" [out folder] [--passes N] [--no-models] [--jobs N]
GUI:        YeetShot-RomfsOptimise.exe            (no arguments - the window)
Checkout:   python scripts\\pc\\romfs_optimise.py "D:\\path\\to\\your\\romfs"

Works on YOUR OWN extracted romfs (longshot-builder extract-romfs --game your.nup --out <dir>):
nothing here contains or downloads game data. The source folder is never modified; the result is a
full playable copy in <out> (default: <parent>\\romfs-optimised or <parent>\\romfs-optimised-N).

Pipeline (same as the Xbox app's Optimise ROMFS row):
  * copy the selected ROMFS to the output folder (a complete playable copy);
  * N passes (default 5) of the texture mip-drop;
  * single-mip UI and RBake downscale (bntx_downscale, directory mode - no .nup needed);
  * the extra RBake lightmap pass (rbake_pass);
  * the game's HeapDef trim (heapdef_patch);
  * 1-LOD BFRES model reduction (model-optimise/optimise_romfs.py, keep-lods 1, no vertex welding).
"""
import argparse
import os
import shutil
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
# (PyInstaller one-file: the scripts are bundled under _MEIPASS; a checkout: ../romfs-optimise beside this file)
if getattr(sys, "frozen", False) and hasattr(sys, "_MEIPASS"):
    ROOT = sys._MEIPASS
    ROMFS_OPT = os.path.join(ROOT, "romfs-optimise")
    MODEL_OPT = os.path.join(ROOT, "model-optimise")
else:
    ROOT = os.path.dirname(os.path.dirname(HERE))
    ROMFS_OPT = os.path.join(ROOT, "scripts", "romfs-optimise")
    MODEL_OPT = os.path.join(ROOT, "scripts", "model-optimise")
for p in (ROMFS_OPT, MODEL_OPT):
    if p not in sys.path:
        sys.path.insert(0, p)


def _run(name, fn, *args):
    """Run one of the bundled optimiser scripts through its argparse main with our own argv."""
    old = sys.argv
    try:
        sys.argv = [name, *args]
        try:
            rc = fn()
        except SystemExit as e:
            rc = e.code if isinstance(e.code, int) else (0 if e.code in (None, "") else 1)
        return rc if isinstance(rc, int) else 0
    finally:
        sys.argv = old


def _mp_batch(src, out, jobs):
    import bntx_mipdrop_batch
    return _run("bntx_mipdrop_batch.py", bntx_mipdrop_batch.main, src, out, "--jobs", str(jobs))


def _downscale(src, out, jobs):
    import bntx_downscale
    return _run("bntx_downscale.py", bntx_downscale.main, src, out, "--jobs", str(jobs))


def _rbake(out, jobs):
    import rbake_pass
    return _run("rbake_pass.py", rbake_pass.main, out, "--jobs", str(jobs))


def _heapdef(out):
    import heapdef_patch
    if hasattr(heapdef_patch, "main"):
        return _run("heapdef_patch.py", lambda: heapdef_patch.main([sys.argv[0], out]))
    return 1


def _models(romfs, out, jobs):
    import optimise_romfs
    return _run("optimise_romfs.py", lambda: optimise_romfs.main([romfs, out,
                                                                "--keep-lods", "1", "--cell", "0",
                                                                "--jobs", str(jobs)]))


def human(n):
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if n < 1024 or unit == "TB":
            return f"{n:.1f} {unit}"
        n /= 1024


def tree_bytes(p):
    return sum(os.path.getsize(os.path.join(dp, f)) for dp, _, fs in os.walk(p) for f in fs)


def pick_out(src, out=None):
    """The output folder: the given one (made unique), or <parent>/romfs-optimised[-N]."""
    parent = os.path.dirname(os.path.abspath(src).rstrip("\\/"))
    out = os.path.abspath(out) if out else os.path.join(parent, "romfs-optimised")
    base = out
    n = 2
    while os.path.exists(out):
        out = f"{base}-{n}"
        n += 1
    return out


def copy_tree(src, dst, skip_rel="romfs-optimised"):
    """A full playable copy of the extracted ROMFS (the optimisers write only the files they change)."""
    n = 0
    for dirpath, dirnames, filenames in os.walk(src):
        rel = os.path.relpath(dirpath, src)
        if rel == ".":
            rel = ""
        if rel.split(os.sep)[0].startswith(skip_rel):
            dirnames[:] = []
            continue
        for name in filenames:
            s = os.path.join(dirpath, name)
            d = os.path.join(dst, rel, name) if rel else os.path.join(dst, name)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            if not os.path.exists(d) or os.path.getsize(d) != os.path.getsize(s):
                shutil.copy2(s, d)
                n += 1
    return n


def check_source(src):
    src = os.path.abspath(src).rstrip("\\/")
    if not os.path.isdir(src):
        return src, f"not a folder: {src}"
    if not os.path.exists(os.path.join(src, "Pack", "ZsDic.pack.zs")):
        return src, "Pack\\ZsDic.pack.zs not found - point this at your own extracted romfs"
    return src, None


def run_pipeline(src, out, passes=5, jobs=8, models=True, stop=None, log=print):
    """The optimisation, stage by stage. stop: an optional threading.Event checked between stages.

    Returns (ok, message). Every stage's exit code is checked; a failed stage stops the pipeline and
    reports which one."""
    started = time.time()
    src_bytes = tree_bytes(src)
    log(f"source: {src} ({human(src_bytes)})")
    log(f"output: {out}")
    log("copying the ROMFS...")
    t0 = time.time()
    copied = copy_tree(src, out)
    log(f"  copied {copied} files ({human(src_bytes)}) in {time.time() - t0:.1f}s")
    # (the launcher's Optimise ROMFS: the dictionaries come from the player's own source romfs, Pack\ZsDic.pack.zs)
    os.environ["ROMFS_ROOT"] = src

    for p in range(1, max(1, int(passes)) + 1):
        if stop is not None and stop.is_set():
            return False, f"stopped before mip-drop pass {p}"
        log(f"texture mip drop pass {p}/{passes}...")
        # (the first pass reads the source romfs into the copy; the rest work inside the copy - as the launcher does)
        rc = _mp_batch(src, out, jobs) if p == 1 else _mp_batch(out, out, jobs)
        if rc not in (0, None):
            return False, f"texture mip-drop pass {p} failed (exit {rc})"
        log(f"  pass {p} done")

    if stop is not None and stop.is_set():
        return False, "stopped before the UI/RBake downscale"
    # (the launcher runs the single-mip downscaler on the copy's data\longshot_romfs.idx when it is there; the
    # PC extracted romfs has the index in its data folder too when it came from a Longshot game folder)
    idx = os.path.join(out, "data", "longshot_romfs.idx")
    if os.path.exists(idx):
        log("single-mip UI / RBake downscale...")
        rc = _downscale(idx, out, jobs)
        if rc not in (0, None):
            return False, f"UI/RBake downscale failed (exit {rc})"
        log("  done")
    else:
        log(f"no {idx}: UI/RBake downscale skipped (the launcher skips it too).")

    if stop is not None and stop.is_set():
        return False, "stopped before the RBake lightmap pass"
    log("RBake lightmap extra pass...")
    rc = _rbake(out, jobs)
    if rc not in (0, None):
        return False, f"RBake lightmap pass failed (exit {rc})"
    log("  done")

    log("HeapDef trim...")
    rc = _heapdef(out)
    if rc not in (0, None):
        return False, f"HeapDef trim failed (exit {rc})"
    log("  done")

    if models and not (stop is not None and stop.is_set()):
        log("BFRES models to 1 LOD...")
        rc = _models(src, out, jobs)
        if rc not in (0, None):
            return False, f"BFRES model reduction failed (exit {rc})"
        log("  done")
    elif stop is not None and stop.is_set():
        return False, "stopped before the BFRES model reduction"

    total = tree_bytes(out)
    log(f"Done in {time.time() - started:.1f}s. Output romfs: {out} ({human(total)}, was {human(src_bytes)}).")
    log("Point the launcher / game at the output folder instead of your original romfs.")
    # (a marker the Xbox launcher reads: this ROMFS has already been optimised, so select it and Build directly
    # instead of making another copy)
    try:
        with open(os.path.join(out, "YeetShot-romfs-optimised.txt"), "w", encoding="utf-8") as f:
            f.write("optimised by the YeetShot PC ROMFS optimiser\n")
            f.write(f"passes={passes}\nmodels={'yes' if models else 'no'}\n")
    except OSError:
        pass
    return True, f"optimised in {out}"


def main(argv=None):
    ap = argparse.ArgumentParser(prog="YeetShot-RomfsOptimise",
                                 description="Optimise your own extracted YeetShot ROMFS for less RAM/VRAM.")
    ap.add_argument("romfs", help="your extracted romfs folder")
    ap.add_argument("out", nargs="?", default=None, help="output folder (default: <parent>\\romfs-optimised)")
    ap.add_argument("--passes", type=int, default=5, help="texture mip-drop passes (default 5)")
    ap.add_argument("--jobs", type=int, default=8, help="worker threads/processes (default 8)")
    ap.add_argument("--no-models", action="store_true", help="skip the BFRES model reduction")
    args = ap.parse_args(argv)

    src, err = check_source(args.romfs)
    if err:
        print(f"error: {err}", file=sys.stderr)
        return 2
    parent = os.path.dirname(src)
    out = pick_out(src, args.out)
    if os.path.abspath(out) == src:
        print("error: the output folder must differ from the source.", file=sys.stderr)
        return 2
    free = shutil.disk_usage(parent).free
    need = tree_bytes(src) + (1 << 30)
    if free < need:
        print(f"error: not enough free space on {os.path.splitdrive(parent)[0]}: need {human(need)}, have {human(free)}.",
              file=sys.stderr)
        return 2
    ok, msg = run_pipeline(src, out, passes=args.passes, jobs=args.jobs, models=not args.no_models)
    if not ok:
        print(f"error: {msg}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
