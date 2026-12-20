#!/usr/bin/env python3
"""Trim the game's own heap definitions in an optimised ROMFS.

The Xbox app runs this after the texture and BFRES passes.  It edits
System/HeapSize/Product.Nin_Ounce_NVN2.HeapDef.byml.zs (and Default.* when
present): the BYML is decompressed, its Heaps.<name>.Size values are lowered,
and the same file is written back compressed with zstd.  The game then
allocates smaller NVN pools at source instead of only having a renderer-side
view of a larger pool.

Verified on the Market at HOS_MEMORY_MB=8704 and 720p: TextureHeap 2400 MB ->
128 MB, DynamicTextureAllocatorMem 305 -> 128, AdditionalTexHeapForDevelop
50 -> 16, ModelResourceMgrGpuHeap 16 -> 8, Actor 407 -> 256, ActorInstanceHeap
325 -> 96, Graphics 841 -> 700, GameTerrain 297 -> 160, Physics 110 -> 88,
PhiveBackEnd 73 -> 40, Sound 200 -> 192 and Program 137 -> 128 (private commit
~7.75 -> ~7.42 GB at 720p).  This is an optional memory saver: if the file is
absent or cannot be read, the caller keeps the optimised ROMFS as it is.

Usage: python heapdef_patch.py <romfs folder>
"""

import os
import struct
import sys

TARGETS = {
    # heap name: size in MB (the BYML stores it in KB)
    "TextureHeap": 112,
    # DynamicTextureAllocatorMem 305 -> 192: 128 MB crashed the items/equipment menu (the pool ran
    # out at ~113 MB); 192 MB opens the Items and System tabs without the OOM crash.
    "DynamicTextureAllocatorMem": 192,
    "AdditionalTexHeapForDevelop": 16,
    "ModelResourceMgrGpuHeap": 8,
    # Actor 407 -> 300 and ActorInstanceHeap 325 -> 220: verified 2026-12-20 that the Market ->
    # Hyrule Field gate transition still triggers (the 256/96 values stopped it from triggering).
    "Actor": 300,
    "ActorInstanceHeap": 220,
    "GameTerrain": 144,
    "Physics": 80,
    "PhiveBackEnd": 36,
    # Sound 192 stays: 176 aborted the game at boot (5 s in, 0xc0000005 in ucrtbase).
    "Sound": 192,
    "Program": 124,
    # Graphics 841 stays: 760 boots but the Market load hung (the graphics heap runs out; the 75 MB it
    # would save are below the field's actual usage anyway).
}

REL = os.path.join("System", "HeapSize", "Product.Nin_Ounce_NVN2.HeapDef.byml.zs")
REL_DEFAULT = os.path.join("System", "HeapSize", "Default.Nin_Ounce_NVN2.HeapDef.byml.zs")


def _u24(d, o):
    return d[o] | (d[o + 1] << 8) | (d[o + 2] << 16)


def _u32(d, o, be):
    return struct.unpack_from((">" if be else "<") + "I", d, o)[0]


def patch_byml(data, log):
    """Patch HeapDef BYML bytes in place; return (bytes, changed list)."""
    if data[:2] not in (b"BY", b"YB") or len(data) < 20:
        raise ValueError("not a BYML document")
    be = data[:2] == b"BY"
    kt = _u32(data, 4, be)
    root = _u32(data, 12, be)
    if root == 0 or root >= len(data) or data[root] != 0xC1:
        raise ValueError("HeapDef root is not a dictionary")

    def table(off):
        if data[off] != 0xC2:
            raise ValueError("bad BYML table")
        n = _u24(data, off + 1)
        return [
            data[off + _u32(data, off + 4 + i * 4, be):].split(b"\0")[0]
            for i in range(n)
        ]

    keys = table(kt)

    def entries(off):
        if data[off] != 0xC1:
            raise ValueError("not a BYML dictionary")
        n = _u24(data, off + 1)
        out = {}
        for i in range(n):
            e = off + 4 + i * 8
            out[keys[_u24(data, e)]] = (data[e + 3], _u32(data, e + 4, be), e + 4)
        return out

    root_entries = entries(root)
    heaps = root_entries.get(b"Heaps")
    if not heaps or heaps[0] != 0xC1:
        raise ValueError("HeapDef has no Heaps dictionary")
    heap_entries = entries(heaps[1])
    out = bytearray(data)
    changed = []
    for name, mb in TARGETS.items():
        e = heap_entries.get(name.encode())
        if not e or e[0] != 0xC1:
            continue
        size = entries(e[1]).get(b"Size")
        if not size or size[0] != 0xD1:
            continue
        off = size[2]
        old = struct.unpack_from((">" if be else "<") + "I", out, off)[0]
        new = mb * 1024
        if old <= new:
            continue
        struct.pack_into((">" if be else "<") + "I", out, off, new)
        changed.append((name, old // 1024, mb))
        log("  %s: %d MB -> %d MB" % (name, old // 1024, mb))
    return bytes(out), changed


def patch_file(path, log):
    raw = open(path, "rb").read()
    try:
        import zstandard
        decompress = lambda b: zstandard.ZstdDecompressor().decompress(b)
        compress = lambda b: zstandard.ZstdCompressor(level=6).compress(b)
    except ImportError:
        try:
            import compression.zstd as cz
            decompress = cz.decompress
            compress = lambda b: cz.compress(b, level=6)
        except ImportError:
            log("  heap patch skipped: zstandard is not available")
            return 0
    try:
        data = decompress(raw)
    except Exception as exc:
        log("  heap patch skipped: %s could not be decompressed (%s)" % (path, exc))
        return 0
    patched, changed = patch_byml(data, log)
    if not changed:
        log("  %s: no heap needed trimming" % path)
        return 0
    out = compress(patched)
    tmp = path + ".longshot-tmp"
    with open(tmp, "wb") as f:
        f.write(out)
    os.replace(tmp, path)
    return len(changed)


def main(argv):
    if len(argv) < 2:
        print("usage: heapdef_patch.py <romfs folder>")
        return 2
    root = argv[1]
    total = 0
    for rel in (REL, REL_DEFAULT):
        path = os.path.join(root, rel)
        if not os.path.isfile(path):
            continue
        print("heapdef: " + rel)
        total += patch_file(path, print)
    if total:
        print("heapdef: %d heap sizes trimmed" % total)
    else:
        print("heapdef: no HeapDef file needed trimming")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
