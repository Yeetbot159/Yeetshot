#!/usr/bin/env python3
"""Extract (read-only from .nup via longshot_romfs.idx) and mip-drop missed .bntx.zs assets.

Never modifies the .nup file. Writes optimised replacements into a Longshot mod romfs folder,
skipping any path that already exists there.

    python scripts/romfs-optimise/compress_extra_assets.py <longshot_romfs.idx> <out-romfs-dir> [--jobs N] [--dry-run]
"""
import argparse
import os
import struct
import sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import bntx_mipdrop2
import zstandard as zstd
from hookymod.zs import ZstdDicts, frame_info

HEADER = 0x40
ENTRY = 32


def parse_index(idx_path):
    raw = open(idx_path, "rb").read()
    if len(raw) < HEADER or raw[:4] != b"LSRI" or struct.unpack_from("<I", raw, 4)[0] != 1:
        raise ValueError(f"not a valid LSRI v1 index: {idx_path}")
    count = struct.unpack_from("<I", raw, 8)[0]
    nup_size = struct.unpack_from("<Q", raw, 0x10)[0]
    path_n = struct.unpack_from("<I", raw, 0x38)[0]
    names_n = struct.unpack_from("<I", raw, 0x3C)[0]
    table_at = (HEADER + path_n + 7) // 8 * 8
    names_at = table_at + count * ENTRY
    if names_at + names_n != len(raw):
        raise ValueError(f"truncated/damaged index: {idx_path}")
    nup_path = raw[HEADER : HEADER + path_n].decode("utf-8")
    entries = []
    for k in range(count):
        pos = table_at + k * ENTRY
        offset, size, stored = struct.unpack_from("<QQQ", raw, pos)
        name_off, name_len = struct.unpack_from("<IH", raw, pos + 24)
        zstd_flag = raw[pos + 30]
        rel = raw[names_at + name_off : names_at + name_off + name_len].decode("utf-8")
        entries.append((rel, offset, size, stored, zstd_flag))
    return nup_path, nup_size, entries


def read_entry(f, offset, size, stored, zstd_flag):
    f.seek(offset)
    buf = f.read(stored)
    if len(buf) != stored:
        raise IOError(f"short read at {offset}: got {len(buf)}, expected {stored}")
    if zstd_flag:
        return zstd.ZstdDecompressor().decompress(buf, max_output_size=max(size, 1))
    return buf


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("idx_path")
    ap.add_argument("out_romfs")
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--ui-passes", type=int, default=2)
    ap.add_argument("--other-passes", type=int, default=3)
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    nup_path, nup_size, entries = parse_index(args.idx_path)
    st = os.stat(nup_path)
    print(f"index: {len(entries)} entries; nup: {nup_path} ({st.st_size} bytes, expected {nup_size})")

    dicts = ZstdDicts()
    # Try loading ZsDic.pack.zs from the .nup if present
    dict_entry = next((e for e in entries if e[0].lower() == "pack/zsdic.pack.zs"), None)
    if dict_entry is not None:
        try:
            with open(nup_path, "rb") as f:
                zsdic_bytes = read_entry(f, dict_entry[1], dict_entry[2], dict_entry[3], dict_entry[4])
            # Extract zstd dicts if supported by hookymod.zs
            raw_pack = zstd.ZstdDecompressor().decompress(zsdic_bytes, max_output_size=64 << 20)
            from hookymod.sarc import SarcArchive
            arc = SarcArchive.from_bytes(raw_pack)
            for name in arc.names():
                data = arc.read(name)
                from hookymod.zs import dict_name_id
                did = dict_name_id(name)
                d = zstd.ZstdCompressionDict(data, dict_type=zstd.DICT_TYPE_RAWCONTENT)
                dicts.by_name[name] = d
                if did:
                    dicts.by_id[did] = (name, d)
            print(f"loaded {len(dicts)} zstd dicts from nup Pack/ZsDic.pack.zs: {dicts.describe()}")
        except Exception as exc:
            print(f"note: could not load Pack/ZsDic.pack.zs ({exc}); continuing without dicts")

    todo = []
    ui_count = ui_bytes = rbake_count = rbake_bytes = other_count = other_bytes = 0
    already_present = 0
    for rel, offset, size, stored, zstd_flag in entries:
        low = rel.lower()
        if not low.endswith(".bntx.zs"):
            continue
        dst = os.path.normpath(os.path.join(args.out_romfs, rel.replace("/", os.sep)))
        if os.path.exists(dst):
            already_present += 1
            continue
        todo.append((rel, dst, offset, size, stored, zstd_flag))
        if low.startswith("ui/"):
            ui_count += 1
            ui_bytes += size
        elif os.path.basename(low).startswith("rbake_"):
            rbake_count += 1
            rbake_bytes += size
        else:
            other_count += 1
            other_bytes += size

    total_mb = (ui_bytes + rbake_bytes + other_bytes) / 1048576.0
    print(f"already present (skipped): {already_present}")
    print(f"missed .bntx.zs total: {len(todo)} ({total_mb:.1f} MB)")
    print(f"  UI/:        {ui_count:5d} files ({ui_bytes / 1048576.0:7.1f} MB) -> {args.ui_passes} mip drops")
    print(f"  Tex/RBake_: {rbake_count:5d} files ({rbake_bytes / 1048576.0:7.1f} MB) -> {args.other_passes} mip drops")
    print(f"  Other:      {other_count:5d} files ({other_bytes / 1048576.0:7.1f} MB) -> {args.other_passes} mip drops")

    if args.dry_run:
        ui_list = sorted((t for t in todo if t[0].lower().startswith("ui/")), key=lambda x: -x[3])[:10]
        if ui_list:
            print("largest UI/ files:")
            for t in ui_list:
                print(f"  {t[3]/1048576.0:6.1f} MB  {t[0]}")
        other_list = sorted((t for t in todo if not t[0].lower().startswith("ui/") and not os.path.basename(t[0].lower()).startswith("rbake_")), key=lambda x: -x[3])[:10]
        if other_list:
            print("largest Other files:")
            for t in other_list:
                print(f"  {t[3]/1048576.0:6.1f} MB  {t[0]}")
        return

    if args.limit > 0:
        todo = todo[: args.limit]

    import threading
    tl = threading.local()

    def get_file():
        f = getattr(tl, "f", None)
        if f is None:
            f = open(nup_path, "rb")
            tl.f = f
        return f

    def process_one(item):
        rel, dst, offset, size, stored, zstd_flag = item
        f = get_file()
        raw_zs = read_entry(f, offset, size, stored, zstd_flag)
        try:
            did, _ = frame_info(raw_zs)
            dec = dicts.decompress(raw_zs, max_output_size=1 << 30)
        except Exception as exc:
            return ("skip_dec", rel, 0, 0, str(exc))
        passes = args.ui_passes if rel.lower().startswith("ui/") else args.other_passes
        cur = dec
        dropped_n = 0
        for _ in range(passes):
            nxt = bntx_mipdrop2.drop_bytes(cur)
            if nxt is None:
                break
            cur = nxt
            dropped_n += 1
        if dropped_n == 0:
            return ("skip_nomip", rel, len(raw_zs), len(raw_zs), "")
        try:
            out_zs = dicts.compress(cur, dict_id=did, level=6)
        except Exception as exc:
            return ("skip_comp", rel, len(raw_zs), len(raw_zs), str(exc))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "wb") as wf:
            wf.write(out_zs)
        return ("ok", rel, len(raw_zs), len(out_zs), f"{dropped_n}p")

    ok = skip_dec = skip_nomip = skip_comp = 0
    in_bytes = out_bytes = 0
    sample_errs = []
    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
        for i, (status, rel, b_in, b_out, info) in enumerate(ex.map(process_one, todo), 1):
            if status == "ok":
                ok += 1
                in_bytes += b_in
                out_bytes += b_out
            elif status == "skip_dec":
                skip_dec += 1
                if len(sample_errs) < 5:
                    sample_errs.append((status, rel, info))
            elif status == "skip_nomip":
                skip_nomip += 1
            else:
                skip_comp += 1
                if len(sample_errs) < 5:
                    sample_errs.append((status, rel, info))
            if i % 250 == 0 or i == len(todo):
                print(
                    f"  [{i}/{len(todo)}] ok={ok} skip_dec={skip_dec} skip_nomip={skip_nomip} skip_comp={skip_comp} "
                    f"({in_bytes/1048576.0:.1f} -> {out_bytes/1048576.0:.1f} MB)",
                    flush=True,
                )
    if sample_errs:
        print("sample errors:")
        for e in sample_errs:
            print(" ", e)
    print(f"DONE: ok={ok}, skip_dec={skip_dec}, skip_nomip={skip_nomip}, skip_comp={skip_comp}; "
          f"compressed {in_bytes/1048576.0:.1f} MB -> {out_bytes/1048576.0:.1f} MB")


if __name__ == "__main__":
    main()
