#!/usr/bin/env python3
"""Lower the game's resource size table by what the optimisers took out of its files.

    python3 scripts/romfs-optimise/size_table.py <romfs-dir> <optimised-dir>

`System/Resource/ResourceSizeTable.*.rsizetable.zs` says how much memory each file takes once it is unpacked, and the game sets
that much aside before it reads one. The mip drops and the model reduction left it as it was, so the game went on setting aside
what the whole textures and models took. This lowers the entry of each file that got smaller by exactly the bytes it lost: what
the game keeps beside the file (alignment, a model's own objects) stays in the entry.

An entry is only touched where it plainly is its file's size and that allowance: up to 16 KB for a texture, up to the file's
size again for a model. The others stay, too large and safe: the game refuses a file larger than its entry. The table is always
read from <romfs-dir>, so a second run gives the same file, and what it writes is read back first. Last of the steps.

The step and its rule for the allowance are from Oot-GonDog's tools/romfs-prep (MIT), which measured on a Switch 1 that the
least free memory while the game loads went from none to 476 MB with smaller textures and their lowered table.
"""
import glob
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import console_progress  # noqa: E402
from hookymod.zs import ZstdDicts, frame_info  # noqa: E402

TEXTURE_ROOM = 0x4000


class SizeTable:
    """"RESTBL", then little-endian u32: version, name length, hashed count, named count; {crc32, size} by the hash, then
    {name, size} for the names whose hash is another's too (host/restbl.c)."""

    def __init__(self, data):
        if len(data) < 22 or data[:6] != b"RESTBL":
            raise ValueError("not a resource size table")
        self.data = bytearray(data)
        _version, name_len, hashed, named = struct.unpack_from("<IIII", data, 6)
        if len(data) != 22 + hashed * 8 + named * (name_len + 4):
            raise ValueError("the resource size table's length is not what it says")
        self.hashed = {struct.unpack_from("<I", data, at)[0]: at + 4 for at in range(22, 22 + hashed * 8, 8)}
        self.named = {}
        for at in range(22 + hashed * 8, len(data), name_len + 4):
            self.named[bytes(data[at:at + name_len]).split(b"\0")[0]] = at + name_len

    def place(self, key):
        key = key.encode()
        at = self.named.get(key)
        return self.hashed.get(zlib.crc32(key)) if at is None else at

    def get(self, at):
        return struct.unpack_from("<I", self.data, at)[0]

    def put(self, at, size):
        struct.pack_into("<I", self.data, at, size)


def lowered(entry, was, now, model):
    """The entry for a file that took `was` bytes and takes `now`; None: left as it is"""
    if not 0 < now < was or not 0 <= entry - was <= (was if model else TEXTURE_ROOM):
        return None
    return entry - (was - now)


def unpacked_size(path, dicts):
    with open(path, "rb") as f:
        head = f.read(32)
        size = frame_info(head)[1]   # (in the frame's header: the file itself is not read)
        if size is None or size <= 0:
            size = len(dicts.decompress(head + f.read(), max_output_size=1 << 31))
    return size


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if len(argv) < 2:
        raise SystemExit(__doc__)
    source, out = argv[0], argv[1]
    tables = glob.glob(os.path.join(glob.escape(source), "System", "Resource", "ResourceSizeTable.*.rsizetable.zs"))
    if len(tables) != 1:
        print("size table: %d in this ROMFS, one is wanted; left as it is" % len(tables))
        return 0
    dicts = ZstdDicts()
    dicts.load_romfs(source)
    with open(tables[0], "rb") as f:
        raw = f.read()
    table = SizeTable(dicts.decompress(raw, max_output_size=1 << 28))
    files = []
    for folder, _, names in os.walk(out):
        for name in names:
            if name.endswith((".bntx.zs", ".bfres.zs")):
                files.append(os.path.relpath(os.path.join(folder, name), out))
    count = left = missing = before = after = 0
    for n, rel in enumerate(files):
        console_progress.say(n + 1, len(files))
        a, b = os.path.join(source, rel), os.path.join(out, rel)
        try:
            if os.path.getsize(a) == os.path.getsize(b):   # (the copy's file is the source's own)
                continue
            was, now = unpacked_size(a, dicts), unpacked_size(b, dicts)
        except Exception:   # (no such file in the source, or one that is no zstd frame: nothing is known of it)
            left += 1
            continue
        if was == now:
            continue
        key = rel.replace(os.sep, "/")[:-3]
        at = table.place(key)
        if at is None:
            missing += 1
            continue
        entry = table.get(at)
        size = lowered(entry, was, now, key.endswith(".bfres"))
        if size is None:
            left += 1
            continue
        table.put(at, size)
        count, before, after = count + 1, before + entry, after + size
    packed = dicts.compress(bytes(table.data), dict_id=frame_info(raw)[0], level=6)
    if dicts.decompress(packed, max_output_size=1 << 28) != bytes(table.data):
        print("size table: what was packed does not read back; left as it is")
        return 1
    path = os.path.join(out, os.path.relpath(tables[0], source))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path + ".longshot-tmp", "wb") as f:
        f.write(packed)
    os.replace(path + ".longshot-tmp", path)
    print("size table: %d entries lowered (%d -> %d MB for all of them); %d left as they are, %d not in the table"
          % (count, before >> 20, after >> 20, left, missing), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
