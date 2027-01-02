"""The pool of the textures the game makes while it plays (DynamicTextureAllocatorMem) keeps its shipped 305 MB: a conversation with a
camera of its own filled the 112 MB Optimise ROMFS left it, and the game read through a null pointer (issue 90).

- Optimise ROMFS (scripts/romfs-optimise/heapdef_patch.py) does not lower it, and lowers the others as before;
- host/heapdef.h gives a file with 112 or 192 MB its 305 back as the game decodes it, changes those 4 bytes alone, and leaves a file
  with as much or more, another file, and one cut short or with wild offsets alone, never reading outside it (AddressSanitizer);
- host/hos_zstd.c calls it after the whole-buffer decode, before the pages are marked as written.

The HeapDef files are made here (no game data).

    python -I -B tests/test_heapdef.py [--cxx g++]
"""
import argparse
import importlib.util
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
POOL = "DynamicTextureAllocatorMem"


def byml(heaps):
    """A little-endian BYML: {"Heaps": {name: {"Size": KB}}}"""
    names = sorted({"Heaps", "Size", *heaps})
    table = struct.pack("<I", 0xC2 | len(names) << 8)
    texts, at = b"", 4 + 4 * (len(names) + 1)
    for n in names:
        table += struct.pack("<I", at + len(texts))
        texts += n.encode() + b"\0"
    table += struct.pack("<I", at + len(texts)) + texts
    table += bytes(-len(table) % 4)

    def dic(entries):
        return struct.pack("<I", 0xC1 | len(entries) << 8) + b"".join(
            struct.pack("<II", names.index(k) | t << 24, v) for k, t, v in entries)

    root = 16 + len(table)
    inner = root + 12
    each = inner + 4 + 8 * len(heaps)
    ordered = sorted(heaps)
    out = b"YB" + struct.pack("<HIII", 7, 16, 0, root) + table + dic([("Heaps", 0xC1, inner)])
    out += dic([(k, 0xC1, each + 12 * i) for i, k in enumerate(ordered)])
    return out + b"".join(dic([("Size", 0xD1, heaps[k])]) for k in ordered)


def optimiser():
    spec = importlib.util.spec_from_file_location("heapdef_patch", ROOT / "scripts/romfs-optimise/heapdef_patch.py")
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


MAIN = r'''
#include <stdio.h>
#include <stdlib.h>
#include "heapdef.h"
int main(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb");
    static uint8_t all[1 << 20];
    const size_t n = fread(all, 1, sizeof all, f);
    fclose(f);
    if (argc > 2) {   /* every length, then every byte made wild: nothing outside the file is touched */
        for (size_t k = 0; k <= n; k++) {
            uint8_t *b = (uint8_t *)malloc(k ? k : 1);
            memcpy(b, all, k);
            hos_heapdef_restore(b, k);
            free(b);
        }
        for (size_t k = 0; k < n; k++)
            for (int v = 0; v < 3; v++) {
                uint8_t *b = (uint8_t *)malloc(n);
                memcpy(b, all, n);
                b[k] = (uint8_t[]){0xFF, 0x7F, 0x00}[v];
                hos_heapdef_restore(b, n);
                free(b);
            }
        return 0;
    }
    uint8_t *b = (uint8_t *)malloc(n);
    memcpy(b, all, n);
    printf("%u\n", hos_heapdef_restore(b, n));
    f = fopen(argv[1], "wb");
    fwrite(b, 1, n, f);
    fclose(f);
    free(b);
    return 0;
}
'''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="g++")
    cxx = ap.parse_args().cxx
    cc = {"g++": "gcc", "clang++": "clang"}.get(Path(cxx).name, "cc")
    cc = shutil.which(cc) or shutil.which("cc")
    shipped = {"Actor": 407 << 10, POOL: 305 << 10, "Graphics": 841 << 10, "TextureHeap": 2400 << 10}

    patched, changed = optimiser().patch_byml(byml(shipped), lambda s: None)
    assert patched == byml({**shipped, "Actor": 300 << 10, "Graphics": 680 << 10, "TextureHeap": 112 << 10}), changed

    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "t.c").write_text(MAIN)
        (d / "e.c").write_text("int main(void) { return 0; }")
        checked = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-g"]   # (left out where the compiler comes without them)
        if subprocess.run([cc, *checked, str(d / "e.c"), "-o", str(d / "e")], capture_output=True).returncode:
            checked = []
        subprocess.run([cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", *checked, "-I", str(ROOT / "host"), str(d / "t.c"), "-o", str(d / "t")],
                       check=True)

        def host(data):
            (d / "f").write_bytes(data)
            said = int(subprocess.run([str(d / "t"), str(d / "f")], check=True, capture_output=True, text=True).stdout)
            return said, (d / "f").read_bytes()

        for mb in (112, 192):
            assert host(byml({**shipped, POOL: mb << 10})) == (mb << 10, byml(shipped)), mb
        bigger = byml({**shipped, POOL: 512 << 10})
        for same in (byml(shipped), bigger, byml({"Actor": 1}), b"YB" + bytes(30), b"Yaz0" + bytes(64), b"", bytes(300000)):
            assert host(same) == (0, same), same[:16]
        (d / "f").write_bytes(byml({**shipped, POOL: 112 << 10}))
        subprocess.run([str(d / "t"), str(d / "f"), "wild"], check=True)

    decode = (ROOT / "host/hos_zstd.c").read_text(encoding="utf-8").split("int hos_zstd_frames(Ctx *c) {")[1]
    at = [decode.index(s) for s in ("ZSTD_decompress_usingDDict(", "hos_heapdef_restore(", "HOS_WRITTEN(GP(dst), room)")]
    assert at == sorted(at), "the sizes are put back between the decode and the marking"
    print("ok")


if __name__ == "__main__":
    main()
