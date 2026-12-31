#!/usr/bin/env python3
"""Extra downscale pass over the RBake baked-lightmap BNTX textures in a mod romfs.

The baked lightmaps (Tex/RBake_*) are the bulk of the romfs texture data. The Optimise ROMFS
pipeline already downscales the vanilla originals once (1536 -> 384 etc.); this pass trims the
already-optimised copies one step further (384 -> 192, 286x764 -> 71x191, ...), leaving the
lightmaps softer but intact. Uses bntx_downscale.downscale_bntx (block-linear safe).

    python scripts/romfs-optimise/rbake_pass.py <romfs-dir> [--jobs N]
"""
import argparse
import os
import sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import bntx_downscale
import zstandard as zstd   # (the console's is in this folder)


def one(path):
    raw = open(path, "rb").read()
    try:
        dec = zstd.ZstdDecompressor().decompress(raw, max_output_size=1 << 30)
    except Exception as exc:
        return (path, "decode", str(exc))
    part = path + ".part"
    try:
        out, changed = bntx_downscale.downscale_bntx(dec, False)
        if not out:
            return (path, "unchanged", "")
        packed = zstd.ZstdCompressor(level=6).compress(out)
        # (beside it first: a write that fails leaves the lightmap as it was)
        with open(part, "wb") as f:
            f.write(packed)
        os.replace(part, path)
    except Exception as exc:
        if os.path.exists(part):
            os.remove(part)
        return (path, "damaged", str(exc))
    return (path, "shrunk", f"{len(raw)}->{len(packed)}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("romfs")
    ap.add_argument("--jobs", type=int, default=8)
    args = ap.parse_args()
    tex = os.path.join(args.romfs, "Tex")
    files = [os.path.join(tex, n) for n in os.listdir(tex) if n.startswith("RBake_") and n.endswith(".zs")]
    files.sort()
    shrunk = unchanged = errs = 0
    with ThreadPoolExecutor(max_workers=args.jobs) as ex:
        for path, kind, info in ex.map(one, files):
            if kind == "shrunk":
                shrunk += 1
                print("  shrunk", os.path.basename(path), info)
            elif kind == "unchanged":
                unchanged += 1
            else:
                errs += 1
                print("  ERR", os.path.basename(path), info)
    print(f"rbake: {shrunk} shrunk, {unchanged} unchanged, {errs} errors of {len(files)}")


if __name__ == "__main__":
    main()
