#!/usr/bin/env python3
"""YeetShot ROMFS optimiser (PC) - the launcher's Optimise ROMFS pipeline in one console program.

    YeetShot-RomfsOptimise.exe "D:\\path\\to\\your\\romfs" [out folder] [--passes N] [--no-models] [--jobs N]

Works on YOUR OWN extracted romfs (longshot-builder extract-romfs --game your.nup --out <dir>):
nothing here contains or downloads game data. The source folder is never modified; the result is a
full playable copy in <out> (default: <parent>\\romfs-optimised or <parent>\\romfs-optimised-N).

Pipeline (same as the Xbox app's Optimise ROMFS row):
  * copy the selected ROMFS to the output folder (a complete playable copy);
  * 5 passes of the texture mip-drop (Textures in Tex/**, etc.);
  * single-mip UI and RBake downscale (bntx_downscale, directory mode - no .nup needed);
  * the extra RBake lightmap pass (rbake_pass);
  * the game's HeapDef trim (heapdef_patch);
  * 1-LOD BFRES model reduction (model-optimise/optimise_romfs.py, keep-lods 1, no vertex welding).

The output folder can be selected in the launcher / pointed at by the game.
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
    ROMFS_OPT = os.path.join(ROOT, "romfs-optimise")
    MODEL_OPT = os.path.join(ROOT, "model-optimise")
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


def _human(n):
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if n < 1024 or unit == "TB":
            return f"{n:.1f} {unit}"
        n /= 1024


def _copy_tree(src, dst, skip_rel="romfs-optimised"):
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


def main():
    ap = argparse.ArgumentParser(prog="YeetShot-RomfsOptimise",
                                 description="Optimise your own extracted YeetShot ROMFS for less RAM/VRAM.")
    ap.add_argument("romfs", help="your extracted romfs folder")
    ap.add_argument("out", nargs="?", default=None, help="output folder (default: <parent>\\romfs-optimised)")
    ap.add_argument("--passes", type=int, default=5, help="texture mip-drop passes (default 5)")
    ap.add_argument("--jobs", type=int, default=8, help="worker threads/processes (default 8)")
    ap.add_argument("--no-models", action="store_true", help="skip the BFRES model reduction")
    args = ap.parse_args()

    src = os.path.abspath(args.romfs).rstrip("\\/")
    if not os.path.isdir(src):
        print(f"error: not a folder: {src}", file=sys.stderr)
        return 2
    if not os.path.exists(os.path.join(src, "Pack", "ZsDic.pack.zs")):
        print("error: Pack\\ZsDic.pack.zs not found - point this at your own extracted romfs.", file=sys.stderr)
        return 2
    parent = os.path.dirname(src)
    out = os.path.abspath(args.out) if args.out else os.path.join(parent, "romfs-optimised")
    if os.path.abspath(out) == src:
        print("error: the output folder must differ from the source.", file=sys.stderr)
        return 2
    n = 2
    base = out
    while os.path.exists(out):
        out = f"{base}-{n}"
        n += 1

    src_bytes = sum(os.path.getsize(os.path.join(dp, f)) for dp, _, fs in os.walk(src) for f in fs)
    free = shutil.disk_usage(parent).free
    print(f"source: {src} ({_human(src_bytes)})")
    print(f"output: {out}")
    if free < src_bytes + (1 << 30):
        print(f"error: not enough free space on {os.path.splitdrive(parent)[0]}: need "
              f"{_human(src_bytes + (1 << 30))}, have {_human(free)}.", file=sys.stderr)
        return 2

    t0 = time.time()
    print("copying the ROMFS...", flush=True)
    copied = _copy_tree(src, out)
    print(f"  copied {copied} files ({_human(src_bytes)}) in {time.time() - t0:.1f}s", flush=True)
    os.environ["ROMFS_ROOT"] = out

    for p in range(1, max(1, args.passes) + 1):
        print(f"texture mip drop pass {p}/{args.passes}...", flush=True)
        rc = _mp_batch(out, out, args.jobs)
        print(f"  pass {p} exit {rc}", flush=True)

    print("single-mip UI / RBake downscale...", flush=True)
    print(f"  exit {_downscale(out, out, args.jobs)}", flush=True)
    print("RBake lightmap extra pass...", flush=True)
    print(f"  exit {_rbake(out, args.jobs)}", flush=True)
    print("HeapDef trim...", flush=True)
    print(f"  exit {_heapdef(out)}", flush=True)
    if not args.no_models:
        print("BFRES models to 1 LOD...", flush=True)
        print(f"  exit {_models(src, out, args.jobs)}", flush=True)

    total = sum(os.path.getsize(os.path.join(dp, f)) for dp, _, fs in os.walk(out) for f in fs)
    print(f"\nDone in {time.time() - t0:.1f}s. Output romfs: {out} ({_human(total)}, was {_human(src_bytes)}).")
    print("Point the launcher / game at the output folder instead of your original romfs.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
