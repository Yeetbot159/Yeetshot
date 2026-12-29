"""The ROMFS optimiser, as the Xbox app and the PC program run it, on a made-up ROMFS (no game file):
- a file that holds a texture of one mip (downscaled) and one of several (its top mips dropped) gets both, and every mip
  pointer left in it still points at its own texture's bytes;
- an interface picture is made smaller by averaging its pixels, not by dropping blocks of them (the title's logo was a
  mosaic), a message window keeps its size, and without the decoder the blocks are dropped as before;
- with one worker, which is all a console can run, each script says how far it is while it works, not once it is done;
- the game's resource size table sets aside what the smaller files take, not what the whole ones did;
- the app takes the steps in the same order as the PC program.

    python -I -B tests/test_romfs_optimise.py
"""
import io
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

RUN_ALL_MODULES = ["zstandard", "numpy"]

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "scripts/romfs-optimise"
sys.path[:0] = [str(SCRIPTS), str(ROOT / "scripts/model-optimise")]
import size_table  # noqa: E402
import zstandard  # noqa: E402

BC7 = 0x2001
bad = []


def size_table_file(hashed, named):
    """A RESTBL: {crc32, size} by the hash, then {name, size}"""
    rows = sorted((zlib.crc32(k.encode()), v) for k, v in hashed.items())
    return b"RESTBL" + struct.pack("<IIII", 1, 160, len(rows), len(named)) + b"".join(struct.pack("<II", *r) for r in rows) + \
        b"".join(k.encode().ljust(160, b"\0") + struct.pack("<I", v) for k, v in named.items())


def check(ok, what):
    print("%s: %s" % ("ok  " if ok else "FAIL", what))
    if not ok:
        bad.append(what)


def bntx(textures):
    """A BNTX of (width, height, block height log2, [each mip's bytes], its format: BC7, its name: none) textures"""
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
    for i, (w, h, bh, mips, *more) in enumerate(textures):
        o = heads[i]
        struct.pack_into("<Q", out, array + 8 * i, o)
        out[o:o + 4] = b"BRTI"
        struct.pack_into("<H", out, o + 0x16, len(mips))
        struct.pack_into("<IIIIII", out, o + 0x1C, more[0] if more else BC7, 0, w, h, 1, 1)
        if len(more) > 1:
            struct.pack_into("<Q", out, o + 0x60, len(out))
            out += struct.pack("<H", len(more[1])) + more[1].encode()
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

# (the interface's pictures. 64 KB and more, 1024 pixels wide: made 4 times smaller)
import numpy as np  # noqa: E402
import ui_shrink  # noqa: E402

BC3, BC4, ASTC = 0x1C06, 0x1D01, 0x2D06
ys, xs = np.mgrid[0:256, 0:1024]
art = np.stack([xs // 5, 255 - xs // 5, 60 + ys // 2, np.where((xs // 37 + ys // 29) % 3 > 0, 255, 0)], axis=2).astype(np.uint8)


def laid_out(blocks, w, h, bpb, bh):
    """Row by row blocks in the console's order, as a texture of that size holds them"""
    size, at = bntx_downscale.gob_offsets((w + 3) // 4, (h + 3) // 4, bpb, bh)
    o = np.zeros(size, dtype=np.uint8)
    o[at.ravel()] = np.asarray(blocks, dtype=np.uint8).ravel()
    return o.tobytes()


def picture(b, decode, bpb):
    """The first texture's pixels, RGBA"""
    o = struct.unpack_from("<Q", b, struct.unpack_from("<I", b, 0x28)[0])[0]
    (w, h), bh = struct.unpack_from("<II", b, o + 0x24), struct.unpack_from("<I", b, o + 0x34)[0]
    at = struct.unpack_from("<Q", b, o + 0x2A0)[0]
    size, offs = bntx_downscale.gob_offsets((w + 3) // 4, (h + 3) // 4, bpb, bh)
    lin = np.frombuffer(b[at:at + size], dtype=np.uint8)[offs.ravel()].tobytes()
    return np.frombuffer(decode(lin, w, h), dtype=np.uint8).reshape(h, w, 4)[:, :, [2, 1, 0, 3]].astype(int)


form = lambda b: struct.unpack_from("<I", b, struct.unpack_from("<Q", b, struct.unpack_from("<I", b, 0x28)[0])[0] + 0x1C)[0]  # noqa: E731
want = ui_shrink.shrink(art, 4).astype(int)
flat = np.zeros((8, 8, 4), dtype=np.uint8)
flat[:, :4] = 200, 100, 50, 255
flat[:, 4:] = 0, 0, 0, 0
check(ui_shrink.shrink(flat, 8)[0, 0].tolist() == [200, 100, 50, 128], "a cut-out's edge keeps its colour, not the clear pixels' black")
bc3 = laid_out(ui_shrink._encode_bc3_blocks(ui_shrink._to_blocks(art, 4)), 1024, 256, 16, 3)
logo = bntx([(1024, 256, 3, [bc3], BC3, "Logo_Title"), chain])
had = ui_shrink.decoder
if had is None and os.environ.get("LONGSHOT_NEED_DECODER"):
    check(False, "texture2ddecoder is here (pip install texture2ddecoder)")
if had is None:
    print("skip: no texture2ddecoder: the averaged pictures are not checked")
else:
    small, changed = bntx_downscale.downscale_bntx(logo, is_ui=True)
    got = picture(small, had.decode_bc3, 16)
    seen = want[:, :, 3] > 0
    off = np.abs(got - want)
    check(changed == 1 and got.shape == (64, 256, 4) and form(small) == BC3 and textures(small)[1] == (64, 64, "BCD"),
          "an interface picture is made 4 times smaller, the texture after it left whole")
    check(off[seen].mean() < 6 and off[:, :, 3].mean() < 6, "it is the picture averaged: %.1f off" % off[seen].mean())
    ui_shrink.decoder = None
    rough, _ = bntx_downscale.downscale_bntx(logo, is_ui=True)
    ui_shrink.decoder = had
    torn = np.abs(picture(rough, had.decode_bc3, 16) - want)
    check(torn[:, :, 3].mean() > 4 * off[:, :, 3].mean(), "which blocks left out are not: %.1f against %.1f" % (torn[:, :, 3].mean(), off[:, :, 3].mean()))
    one = bytes([0xFC, 0xFD]) + b"\xff" * 6 + struct.pack("<4H", 0x8080, 0x4040, 0xC0C0, 0xFFFF)   # (an ASTC block of one colour)
    small, _ = bntx_downscale.downscale_bntx(bntx([(1024, 256, 3, [laid_out(np.frombuffer(one * 16384, dtype=np.uint8), 1024, 256, 16, 3)], ASTC)]), is_ui=True)
    check(form(small) == BC3 and np.abs(picture(small, had.decode_bc3, 16) - [0x80, 0x40, 0xC0, 0xFF]).max() <= 6,
          "ASTC comes out as BC3 of the same colour space")
    grey = laid_out(ui_shrink._encode_bc4_blocks(ui_shrink._to_blocks(art[:, :, :1], 1)[:, :, 0]), 1024, 256, 8, 3)
    small, _ = bntx_downscale.downscale_bntx(bntx([(1024, 256, 3, [grey], BC4)]), is_ui=True)
    mean = art[:, :, 0].reshape(64, 4, 256, 4).mean(axis=(1, 3))
    check(form(small) == BC4 and np.abs(picture(small, had.decode_bc4, 8)[:, :, 0] - mean).mean() < 3, "BC4 stays BC4, averaged")
    check(bntx_downscale.downscale_bntx(bntx([(1024, 256, 3, [bc3], BC3, "MessageWindow_00")]), is_ui=True) == (None, 0),
          "a message window keeps its size: its layout names its texels")
had, decoders = ui_shrink.decoder, {ui_shrink.decoder, None}
prompts = (ROOT / "builder/crates/build-assets/src/prompts/textures.rs").read_text(encoding="utf-8")
known = re.findall(r'\("(\w+)", 0x\w+, (\d+), (\d+)\)', prompts[prompts.index("pub const KNOWN"):prompts.index("];", prompts.index("pub const KNOWN"))])
check(len(known) == 18, "the textures the builder draws the buttons on are read")
for ui_shrink.decoder in decoders:
    for name, w, h in known:
        if max(int(w), int(h)) >= 256:
            check(bntx_downscale.downscale_bntx(bntx([(1024, 256, 3, [bc3], BC3, name)]), is_ui=True) == (None, 0),
                  name + " keeps its size: the builder draws the Xbox's buttons on it")
ui_shrink.decoder = had

with tempfile.TemporaryDirectory() as tmp:
    romfs, out = Path(tmp) / "romfs", Path(tmp) / "out"
    zs = zstandard.ZstdCompressor(level=3)
    (romfs / "Pack").mkdir(parents=True)
    (romfs / "Pack/ZsDic.pack.zs").write_bytes(zs.compress(b"no dictionary"))
    (romfs / "Tex").mkdir()
    (romfs / "Tex/mixed.bntx.zs").write_bytes(zs.compress(mixed))
    for i in range(3):
        (romfs / ("Tex/chain%d.bntx.zs" % i)).write_bytes(zs.compress(bntx([chain])))
    whole = {"Tex/mixed.bntx": len(mixed), "Tex/chain0.bntx": len(bntx([chain]))}
    (romfs / "System/Resource").mkdir(parents=True)
    TABLE = "System/Resource/ResourceSizeTable.Product.110.rsizetable.zs"
    (romfs / TABLE).write_bytes(zs.compress(size_table_file(
        {"Tex/mixed.bntx": len(mixed) + 0x180, "Tex/chain1.bntx": 7 * len(bntx([chain])), "Other/file.byml": 4321},
        {"Tex/chain0.bntx": len(bntx([chain])) + 0x20})))
    before = {p: p.read_bytes() for p in romfs.rglob("*") if p.is_file()}

    r = subprocess.run([sys.executable, "-I", "-B", str(ROOT / "scripts/pc/romfs_optimise.py"), str(romfs), str(out), "--jobs", "1"],
                       capture_output=True, text=True, errors="replace", timeout=120)
    if r.returncode:
        raise SystemExit("the PC program failed:\n%s%s" % (r.stdout, r.stderr))
    done = zstandard.ZstdDecompressor().decompress((out / "Tex/mixed.bntx.zs").read_bytes())
    check(textures(done) == [(128, 128, "A"), (16, 16, "D")],
          "a file with both kinds of texture is downscaled and has its mips dropped: %s" % textures(done))
    check(before == {p: p.read_bytes() for p in romfs.rglob("*") if p.is_file()}, "the player's own ROMFS is not touched")

    unpacked = lambda p: zstandard.ZstdDecompressor().decompress(p.read_bytes())   # noqa: E731
    table, first = size_table.SizeTable(unpacked(out / TABLE)), size_table.SizeTable(unpacked(romfs / TABLE))
    entry = lambda t, key: t.get(t.place(key))   # noqa: E731
    for key, room in (("Tex/mixed.bntx", 0x180), ("Tex/chain0.bntx", 0x20)):
        small = len(unpacked(out / (key + ".zs")))
        check(small < whole[key] and entry(table, key) == small + room,
              "the game sets aside %s's new size and what it kept beside it: %d for %d" % (key, entry(table, key), small))
    check(entry(table, "Tex/chain1.bntx") == entry(first, "Tex/chain1.bntx") and entry(table, "Other/file.byml") == 4321,
          "an entry that is not its file's size, and one of a file nobody changed, stay")
    check(table.place("Tex/chain2.bntx") is None and len(table.data) == len(first.data), "no entry comes or goes")
    lowered_table = (out / TABLE).read_bytes()
    size_table.main([str(romfs), str(out)])
    check((out / TABLE).read_bytes() == lowered_table, "a second run lowers nothing twice")
    # (a model keeps its own objects in memory beside the file: its entry may be up to twice the file)
    check(size_table.lowered(1500, 1000, 400, True) == 900 and size_table.lowered(2100, 1000, 400, True) is None, "a model keeps its objects' room")
    check(size_table.lowered(900, 1000, 400, False) is None and size_table.lowered(1000, 400, 400, False) is None and
          size_table.lowered(1010, 1000, 1200, False) is None and size_table.lowered(1000 + 0x4001, 1000, 400, False) is None,
          "an entry smaller than its file, far larger, or of a file that did not shrink stays")
    bare = Path(tmp) / "bare"
    (bare / "Pack").mkdir(parents=True)
    check(size_table.main([str(bare), str(out)]) == 0 and (out / TABLE).read_bytes() == lowered_table, "a ROMFS with no table is left alone")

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
ends = [app.find(s, steps[-1]) for s in ("lower_sizes(romfs_folder, out);", "whole();")]
check(-1 not in ends and ends == sorted(ends), "the app lowers the size table after the last step that makes files smaller")
check(-1 not in steps and steps == sorted(steps), "the app downscales the copy before it drops its mips, as the PC program does")

sys.exit(1 if bad else 0)
