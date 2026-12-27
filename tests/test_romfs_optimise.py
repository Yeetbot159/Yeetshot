"""The ROMFS optimiser, as the Xbox app and the PC program run it, on a made-up ROMFS (no game file):
- a file that holds a texture of one mip (downscaled) and one of several (its top mips dropped) gets both, and every mip
  pointer left in it still points at its own texture's bytes;
- with one worker, which is all a console can run, each script says how far it is while it works, not once it is done;
- the app takes the steps in the same order as the PC program.

    python -I -B tests/test_romfs_optimise.py
"""
import io
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

RUN_ALL_MODULES = ["zstandard", "numpy"]

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "scripts/romfs-optimise"
sys.path[:0] = [str(SCRIPTS), str(ROOT / "scripts/model-optimise")]
import zstandard  # noqa: E402

BC7 = 0x2001
bad = []


def check(ok, what):
    print("%s: %s" % ("ok  " if ok else "FAIL", what))
    if not ok:
        bad.append(what)


def bntx(textures):
    """A BNTX of (width, height, block height log2, [each mip's bytes]) textures"""
    array = 0x40
    heads = []
    at = array + 8 * len(textures)
    for t in textures:
        heads.append(at)
        at += 0x2A0 + 8 * len(t[3])
    brtd = at
    data = (brtd + 0x10 + 0x1FF) & ~0x1FF
    out = bytearray(data)
    out[:4] = b"BNTX"
    struct.pack_into("<III", out, 0x24, len(textures), array, 0)
    struct.pack_into("<I", out, 0x30, brtd)
    out[brtd:brtd + 4] = b"BRTD"
    for i, (w, h, bh, mips) in enumerate(textures):
        o = heads[i]
        struct.pack_into("<Q", out, array + 8 * i, o)
        out[o:o + 4] = b"BRTI"
        struct.pack_into("<H", out, o + 0x16, len(mips))
        struct.pack_into("<IIIIII", out, o + 0x1C, BC7, 0, w, h, 1, 1)
        struct.pack_into("<I", out, o + 0x34, bh)
        struct.pack_into("<II", out, o + 0x50, sum(map(len, mips)), 0x200)
        out.extend(b"\0" * (-len(out) & 0x1FF))
        for n, m in enumerate(mips):
            struct.pack_into("<Q", out, o + 0x2A0 + 8 * n, len(out))
            out += m
    end = len(out)
    struct.pack_into("<Q", out, brtd + 8, end - brtd)
    rlt = end + (-end & 0xF)
    out.extend(b"\0" * (rlt - end))
    out += struct.pack("<4sIII", b"_RLT", rlt, 1, 0) + struct.pack("<QIIII", 0, brtd, end - brtd, 0, 0)
    struct.pack_into("<II", out, 0x18, rlt, len(out))
    return bytes(out)


def textures(b):
    """(width, height, the byte each mip's pointer leads to: "?" past the file's end) of each texture"""
    count, array = struct.unpack_from("<II", b, 0x24)
    got = []
    for i in range(count):
        o = struct.unpack_from("<Q", b, array + 8 * i)[0]
        mips = struct.unpack_from("<H", b, o + 0x16)[0]
        w, h = struct.unpack_from("<II", b, o + 0x24)
        got.append((w, h, "".join(chr(b[p]) if p < len(b) else "?" for p in struct.unpack_from("<%dQ" % mips, b, o + 0x2A0))))
    return got


single = (256, 256, 3, [b"A" * 65536])   # (64 KB of BC7 in 8-GOB blocks: the least the downscaler takes)
chain = (64, 64, 0, [b"B" * 4096, b"C" * 1024, b"D" * 512])
deep = (1024, 1024, 0, [bytes([97 + i]) * max(512, 1048576 >> 2 * i) for i in range(7)])   # (a .. g)
mixed = bntx([single, chain])
assert textures(mixed) == [(256, 256, "A"), (64, 64, "BCD")]

import bntx_downscale  # noqa: E402
small, changed = bntx_downscale.downscale_bntx(mixed, is_ui=False)
check(changed == 1 and textures(small) == [(128, 128, "A"), (64, 64, "BCD")],
      "a texture made smaller moves the next one's every mip, not its first alone: %s" % textures(small))

with tempfile.TemporaryDirectory() as tmp:
    romfs, out = Path(tmp) / "romfs", Path(tmp) / "out"
    zs = zstandard.ZstdCompressor(level=3)
    (romfs / "Pack").mkdir(parents=True)
    (romfs / "Pack/ZsDic.pack.zs").write_bytes(zs.compress(b"no dictionary"))
    (romfs / "Tex").mkdir()
    (romfs / "Tex/mixed.bntx.zs").write_bytes(zs.compress(mixed))
    for i in range(3):
        (romfs / ("Tex/chain%d.bntx.zs" % i)).write_bytes(zs.compress(bntx([chain])))
    before = {p: p.read_bytes() for p in romfs.rglob("*") if p.is_file()}

    r = subprocess.run([sys.executable, "-I", "-B", str(ROOT / "scripts/pc/romfs_optimise.py"), str(romfs), str(out), "--jobs", "1"],
                       capture_output=True, text=True, errors="replace", timeout=120)
    if r.returncode:
        raise SystemExit("the PC program failed:\n%s%s" % (r.stdout, r.stderr))
    done = zstandard.ZstdDecompressor().decompress((out / "Tex/mixed.bntx.zs").read_bytes())
    check(textures(done) == [(128, 128, "A"), (16, 16, "D")],
          "a file with both kinds of texture is downscaled and has its mips dropped: %s" % textures(done))
    check(before == {p: p.read_bytes() for p in romfs.rglob("*") if p.is_file()}, "the player's own ROMFS is not touched")

    def drop(src, dst, passes):
        subprocess.run([sys.executable, "-I", "-B", str(SCRIPTS / "bntx_mipdrop_batch.py"), str(src), str(dst), "--passes", str(passes),
                        "--jobs", "1"], check=True, capture_output=True, timeout=120, env={**os.environ, "ROMFS_ROOT": str(romfs)})
        return {p.name: p.read_bytes() for p in (dst / "Tex").iterdir()}

    drop(romfs, Path(tmp) / "one", 1)
    twice = drop(Path(tmp) / "one", Path(tmp) / "two", 1)
    check(len(twice) == 4 and drop(romfs, Path(tmp) / "at-once", 2) == twice, "two mips dropped at once are the files two runs leave")
    # (what the Xbox app does, five at once, against the five runs of 4.0.39 to 4.0.41: the same bytes, so the game's textures take the
    # same memory; the deep one has two mips left of its seven, the short ones their last)
    (romfs / "Tex/deep.bntx.zs").write_bytes(zs.compress(bntx([deep, chain])))
    last = romfs
    for n in range(1, 6):
        five = drop(last, Path(tmp) / ("run%d" % n), 1)
        for p in (last / "Tex").iterdir():   # (a file with nothing left to drop is not written again: it stays as it was)
            if last != romfs and p.name not in five:
                (Path(tmp) / ("run%d" % n) / "Tex" / p.name).write_bytes(p.read_bytes())
        last = Path(tmp) / ("run%d" % n)
    five = {p.name: p.read_bytes() for p in (last / "Tex").iterdir()}
    at_once = drop(romfs, Path(tmp) / "five-at-once", 5)
    check(at_once == five, "five mips dropped at once are the files five runs leave")
    size = lambda files: sum(len(zstandard.ZstdDecompressor().decompress(z)) for z in files.values())   # noqa: E731
    check(size(at_once) < size(drop(romfs, Path(tmp) / "two-at-once", 2)), "and are smaller than two dropped")
    check(textures(zstandard.ZstdDecompressor().decompress(at_once["deep.bntx.zs"]))[0] == (32, 32, "fg"), "five of seven mips are gone")
    (romfs / "Tex/deep.bntx.zs").unlink()

    # (each script's own worker in place of the real one: what it has said by the time it takes the last file)
    os.environ["ROMFS_ROOT"] = str(romfs)
    os.environ["LONGSHOT_CONSOLE"] = "1"
    import bntx_mipdrop_batch  # noqa: E402
    import optimise_romfs  # noqa: E402

    def said(module, worker, result, argv, run):
        heard, at_last = io.StringIO(), []
        setattr(module, worker, lambda job: (at_last.append(heard.getvalue()), result)[1])
        old = sys.stdout, sys.argv
        sys.stdout, sys.argv = heard, ["x", *argv]
        try:
            run()
        finally:
            sys.stdout, sys.argv = old
        return at_last[-1], heard.getvalue()

    for name in ("a", "b", "c"):
        (romfs / ("Tex/%s.bfres.zs" % name)).write_bytes(b"")
    for what, last, whole in (
            ("mip drop", *said(bntx_mipdrop_batch, "_process_one", "ok", [str(romfs), str(out), "--jobs", "1"], bntx_mipdrop_batch.main)),
            ("model", *said(optimise_romfs, "_reduce_one", ("optimised", 2, 1, ""), [],
                            lambda: optimise_romfs.main([str(romfs), str(out), "--jobs", "1"])))):
        n = 4 if what == "mip drop" else 3
        check("progress: %d/%d\n" % (n - 1, n) in last and whole.count("progress: %d/%d\n" % (n, n)) == 1,
              "the %s step says how far it is while it works" % what)
    r = subprocess.run([sys.executable, "-I", "-B", str(SCRIPTS / "bntx_downscale.py"), str(romfs), str(out), "--jobs", "1"],
                       capture_output=True, text=True, timeout=120)
    check(r.returncode == 0 and "progress: 4/4\n" in r.stdout, "the downscale step says how far it is")
    del os.environ["LONGSHOT_CONSOLE"]
    r = subprocess.run([sys.executable, "-I", "-B", str(SCRIPTS / "bntx_downscale.py"), str(romfs), str(out), "--jobs", "1"],
                       capture_output=True, text=True, timeout=120)
    check("progress:" not in r.stdout, "only the app asks for those lines")

app = (ROOT / "xbox/app/launcher.cpp").read_text(encoding="utf-8")
app = app[app.index("void run_romfs_optimise() {"):app.index("void run_or_measure_build() {")]
steps = [app.find("run_python_tool(py_exe, %s" % s) for s in ("downscale_script", "script", "heap_script", "model_script")]
check(-1 not in steps and steps == sorted(steps), "the app downscales the copy before it drops its mips, as the PC program does")

sys.exit(1 if bad else 0)
