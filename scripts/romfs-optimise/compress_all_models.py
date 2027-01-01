#!/usr/bin/env python3
"""Compress all remaining non-animation .bfres.zs models across the entire game (keep_lods=1).

Reads strictly read-only from the player's .nup via longshot_romfs.idx (never modifies the .nup).
Writes validated shrunk models into a Longshot mod romfs folder, skipping any path that already exists.

    python scripts/romfs-optimise/compress_all_models.py <longshot_romfs.idx> <out-romfs-dir> [--jobs N] [--keep-lods 1]
"""
import argparse
import os
import sys
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
MODEL_DIR = os.path.normpath(os.path.join(HERE, "..", "model-optimise"))
sys.path.insert(0, HERE)
sys.path.insert(0, MODEL_DIR)

import bfres_model
import optimise_model
import zstandard as zstd   # (the console's is in this folder)
from compress_extra_assets import parse_index, read_entry
from hookymod.sarc import SarcArchive
from hookymod.zs import ZstdDicts, dict_name_id, frame_info, is_zstd

_NUP_PATH = None
_KEEP_LODS = 1
_FILE = None
_DICTS = None


def _load_dicts_from_nup(nup_path, entries):
    dicts = ZstdDicts()
    de = next((e for e in entries if e[0].lower() == "pack/zsdic.pack.zs"), None)
    if de is None:
        return dicts, {}
    with open(nup_path, "rb") as f:
        raw_zs = read_entry(f, de[1], de[2], de[3], de[4])
    raw_pack = zstd.ZstdDecompressor().decompress(raw_zs, max_output_size=64 << 20) if is_zstd(raw_zs) else raw_zs
    arc = SarcArchive.parse(raw_pack)
    raw_by_id = {}
    for ent in arc.entries:
        did = dict_name_id(ent.name)
        if did:
            raw_by_id[did] = ent.data
        d = zstd.ZstdCompressionDict(ent.data, dict_type=zstd.DICT_TYPE_AUTO)
        dicts.by_name[ent.name] = d
        if did:
            dicts.by_id[did] = (ent.name, d)
    return dicts, raw_by_id


def _init_worker(nup_path, keep_lods, raw_by_id):
    global _NUP_PATH, _KEEP_LODS, _FILE, _DICTS
    _NUP_PATH = nup_path
    _KEEP_LODS = keep_lods
    _FILE = open(nup_path, "rb")
    _DICTS = ZstdDicts()
    for did, data in raw_by_id.items():
        d = zstd.ZstdCompressionDict(data, dict_type=zstd.DICT_TYPE_AUTO)
        _DICTS.by_name[f"dict_{did}"] = d
        _DICTS.by_id[did] = (f"dict_{did}", d)


def _work(item):
    rel, dst, offset, size, stored, zstd_flag = item
    try:
        raw_zs = read_entry(_FILE, offset, size, stored, zstd_flag)
        if is_zstd(raw_zs):
            did, _ = frame_info(raw_zs)
            if did != 0:
                if did not in _DICTS.by_id:
                    return ("skip_dict", rel, 0, 0, 0, 0)
                dec = _DICTS.decompress(raw_zs, max_output_size=1 << 30)
            else:
                dec = zstd.ZstdDecompressor().decompress(raw_zs, max_output_size=1 << 30)
        else:
            did, dec = 0, raw_zs
        out_dec = optimise_model.optimise_bytes(dec, keep_lods=_KEEP_LODS, cell=0.0, identity=False)
        if len(out_dec) >= len(dec):
            return ("skip_same", rel, len(dec), len(dec), len(raw_zs), len(raw_zs))
        if did != 0:
            out_zs = _DICTS.compress(out_dec, dict_id=did, level=6)
        else:
            out_zs = zstd.ZstdCompressor(level=6).compress(out_dec)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "wb") as wf:
            wf.write(out_zs)
        return ("ok", rel, len(dec), len(out_dec), len(raw_zs), len(out_zs))
    except bfres_model.BfresError:
        return ("skip_bfres", rel, 0, 0, 0, 0)
    except Exception:
        return ("skip_err", rel, 0, 0, 0, 0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("idx_path")
    ap.add_argument("out_romfs")
    ap.add_argument("--jobs", type=int, default=12)
    ap.add_argument("--keep-lods", type=int, default=1)
    ap.add_argument("--limit", type=int, default=0)
    args = ap.parse_args()

    nup_path, _nup_size, entries = parse_index(args.idx_path)
    dicts, raw_by_id = _load_dicts_from_nup(nup_path, entries)
    print(f"loaded {len(raw_by_id)} zstd dicts from nup Pack/ZsDic.pack.zs: {dicts.describe()}", flush=True)
    todo = []
    already = 0
    for rel, offset, size, stored, zstd_flag in entries:
        low = rel.lower()
        if not low.endswith(".bfres.zs") or low.endswith(".anim.bfres.zs"):
            continue
        dst = os.path.normpath(os.path.join(args.out_romfs, rel.replace("/", os.sep)))
        if os.path.exists(dst):
            already += 1
            continue
        todo.append((rel, dst, offset, size, stored, zstd_flag))

    if args.limit > 0:
        todo = todo[: args.limit]
    print(f"models already present: {already}; to process: {len(todo)} (jobs={args.jobs}, keep_lods={args.keep_lods})", flush=True)

    ok = skip_same = skip_bfres = skip_dict = skip_err = 0
    dec_in = dec_out = zs_in = zs_out = 0
    with ProcessPoolExecutor(
        max_workers=max(1, args.jobs),
        initializer=_init_worker,
        initargs=(nup_path, args.keep_lods, raw_by_id),
    ) as ex:
        for i, (st, rel, di, do, zi, zo) in enumerate(ex.map(_work, todo, chunksize=16), 1):
            if st == "ok":
                ok += 1
                dec_in += di
                dec_out += do
                zs_in += zi
                zs_out += zo
            elif st == "skip_same":
                skip_same += 1
            elif st == "skip_bfres":
                skip_bfres += 1
            elif st == "skip_dict":
                skip_dict += 1
            else:
                skip_err += 1
            if i % 250 == 0 or i == len(todo):
                print(
                    f"  [{i}/{len(todo)}] ok={ok} same={skip_same} bfres={skip_bfres} dict={skip_dict} err={skip_err} "
                    f"dec {dec_in/1048576:.1f}->{dec_out/1048576:.1f} MB, zs {zs_in/1048576:.1f}->{zs_out/1048576:.1f} MB",
                    flush=True,
                )
    print(
        f"DONE: ok={ok}, same={skip_same}, bfres={skip_bfres}, dict={skip_dict}, err={skip_err}; "
        f"dec {dec_in/1048576:.1f}->{dec_out/1048576:.1f} MB, zs {zs_in/1048576:.1f}->{zs_out/1048576:.1f} MB",
        flush=True,
    )


if __name__ == "__main__":
    main()
