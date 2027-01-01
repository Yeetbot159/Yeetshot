#!/usr/bin/env python3
"""Vectorized single-mip Tegra block-linear BNTX downscaler (read-only from .nup via longshot_romfs.idx).

Never modifies the .nup file. Writes downscaled .bntx.zs replacements into a Longshot mod romfs folder.
UI textures are downscaled, their pixels averaged where a decoder is there (ui_shrink.py), else by blocks left out; Tex/RBake_* lightmaps are left at full size (the current game stops loading a
save when they are downscaled).

    python scripts/romfs-optimise/bntx_downscale.py <longshot_romfs.idx> <out-romfs-dir> [--filter SUBSTR] [--jobs N]
"""
import argparse
import os
import struct
import sys
import threading
from concurrent.futures import ThreadPoolExecutor

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import console_progress
import ui_shrink
import zstandard as zstd
from compress_extra_assets import parse_index, read_entry
from hookymod.zs import frame_info, is_zstd

# format high byte ((fmt >> 8) & 0xFF) -> bytes per 4x4 block
BLOCK_BYTES = {
    0x1A: 8,   # BC1
    0x1B: 16,  # BC2
    0x1C: 16,  # BC3
    0x1D: 8,   # BC4
    0x1E: 16,  # BC5
    0x1F: 16,  # BC6H
    0x20: 16,  # BC7
    0x2D: 16,  # ASTC_4x4
}


def gob_offsets(bx: int, by: int, bpb: int, bh_log2: int):
    """Return (layer_size, flat uint64 offset array of shape (by, bx, bpb)) for Tegra block-linear."""
    pitch = bx * bpb
    gobs_x = (pitch + 63) // 64
    gobs_y = (by + 7) // 8
    bh = 1 << bh_log2
    blocks_y = ((gobs_y + bh - 1) // bh) * bh
    layer_size = gobs_x * blocks_y * 512

    ys = np.arange(by, dtype=np.int64)[:, None]
    xs = np.arange(pitch, dtype=np.int64)[None, :]

    gob_y = ys >> 3
    gob_x = xs >> 6
    block_y = gob_y >> bh_log2
    local_gob_y = gob_y & (bh - 1)

    base = ((block_y * gobs_x + gob_x) << bh_log2 | local_gob_y) * 512

    # Tegra X1 / Maxwell / Switch 2 GOB swizzle (64 bytes x 8 rows = 512 bytes); matches d3d_texture.cpp:2853
    y = ys & 7
    x = xs & 63
    intra = (
        ((x & 0x20) << 3)
        | ((y & 0x04) << 5)
        | ((x & 0x10) << 2)
        | ((y & 0x02) << 4)
        | ((y & 0x01) << 4)
        | (x & 0x0F)
    )
    offs = base + intra  # (by, bx * bpb)
    return layer_size, offs.reshape(by, bx, bpb)


def pick_bh_log2(by: int, orig_bh_log2: int) -> int:
    gobs_y = (by + 7) // 8
    k = min(orig_bh_log2, 4)
    while k > 0 and (1 << k) > gobs_y:
        k -= 1
    return k


def downscale_texture_data(raw_data: bytes, w: int, h: int, layers: int, bpb: int, bh_log2: int, scale: int):
    bx = (w + 3) // 4
    by = (h + 3) // 4
    layer_size, src_offs = gob_offsets(bx, by, bpb, bh_log2)
    if layer_size * layers != len(raw_data):
        return None

    nw = max(16, w // scale)
    nh = max(16, h // scale)
    nbx = (nw + 3) // 4
    nby = (nh + 3) // 4
    new_bh_log2 = pick_bh_log2(nby, bh_log2)
    new_layer_size, dst_offs = gob_offsets(nbx, nby, bpb, new_bh_log2)
    if new_layer_size >= layer_size:
        return None

    src_iy = np.minimum(np.arange(nby, dtype=np.int64) * scale, by - 1)
    src_ix = np.minimum(np.arange(nbx, dtype=np.int64) * scale, bx - 1)
    # Build gather indices directly from destination linear block order
    sampled_offs = src_offs[np.ix_(src_iy, src_ix)]  # (nby, nbx, bpb)

    out = bytearray(new_layer_size * layers)
    src_arr = np.frombuffer(raw_data, dtype=np.uint8)
    dst_arr = np.frombuffer(out, dtype=np.uint8)
    dst_flat = dst_offs.ravel()
    src_flat = sampled_offs.ravel()
    for l in range(layers):
        l_src = src_arr[l * layer_size : (l + 1) * layer_size]
        l_dst = dst_arr[l * new_layer_size : (l + 1) * new_layer_size]
        l_dst[dst_flat] = l_src[src_flat]

    return nw, nh, new_bh_log2, bytes(out)


def shrink_texture_data(raw_data: bytes, fmt: int, w: int, h: int, layers: int, bpb: int, bh_log2: int, scale: int):
    """downscale_texture_data's result with the pixels averaged (ui_shrink.py), the format it has now first; None when it can't."""
    bx, by = (w + 3) // 4, (h + 3) // 4
    layer_size, src_offs = gob_offsets(bx, by, bpb, bh_log2)
    if layer_size * layers != len(raw_data):
        return None
    nw, nh = w // scale, h // scale
    nbx, nby = (nw + 3) // 4, (nh + 3) // 4
    new_bh_log2 = pick_bh_log2(nby, bh_log2)
    new_layer_size, dst_offs = gob_offsets(nbx, nby, bpb, new_bh_log2)
    if new_layer_size >= layer_size:
        return None
    src_arr = np.frombuffer(raw_data, dtype=np.uint8)
    out = np.zeros(new_layer_size * layers, dtype=np.uint8)
    for l in range(layers):
        linear = src_arr[l * layer_size : (l + 1) * layer_size][src_offs.ravel()].tobytes()
        new_fmt, blocks = ui_shrink.shrink_layer(linear, fmt, w, h, scale)
        out[l * new_layer_size : (l + 1) * new_layer_size][dst_offs.ravel()] = blocks.ravel()
    return new_fmt, nw, nh, new_bh_log2, out.tobytes()


def downscale_bntx(src: bytes, is_ui: bool):
    if len(src) < 0x40 or src[:4] != b"BNTX":
        return None, 0
    old_rlt = struct.unpack_from("<I", src, 0x18)[0]
    count = struct.unpack_from("<I", src, 0x24)[0]
    array = struct.unpack_from("<I", src, 0x28)[0]
    brtd = struct.unpack_from("<I", src, 0x30)[0]
    if src[brtd : brtd + 4] != b"BRTD" or src[old_rlt : old_rlt + 4] != b"_RLT":
        return None, 0

    old_brtd_size = struct.unpack_from("<Q", src, brtd + 8)[0]
    old_brtd_end = brtd + old_brtd_size

    def name_of(brti):
        at = struct.unpack_from("<Q", src, brti + 0x60)[0]
        n = struct.unpack_from("<H", src, at)[0] if 0 < at < len(src) - 2 else 0
        return src[at + 2 : at + 2 + n].decode("utf-8", "replace").lower()

    texs = []
    for i in range(count):
        brti = struct.unpack_from("<I", src, array + i * 8)[0]
        if src[brti : brti + 4] != b"BRTI":
            continue
        mips = struct.unpack_from("<H", src, brti + 0x16)[0]
        fmt = struct.unpack_from("<I", src, brti + 0x1C)[0]
        w, h, d = struct.unpack_from("<III", src, brti + 0x24)
        layers = struct.unpack_from("<I", src, brti + 0x30)[0] or 1
        bh_log2 = struct.unpack_from("<I", src, brti + 0x34)[0]
        img_sz = struct.unpack_from("<I", src, brti + 0x50)[0]
        tex_align = struct.unpack_from("<I", src, brti + 0x54)[0]
        mip0 = struct.unpack_from("<Q", src, brti + 0x2A0)[0]
        texs.append((i, brti, mips, fmt, w, h, d, layers, bh_log2, img_sz, tex_align, mip0))

    if not texs:
        return None, 0

    # Keep original order by mip0 for repacking without overlap
    texs.sort(key=lambda t: t[11])
    brtd_data_start = texs[0][11]
    out_head = bytearray(src[:brtd_data_start])
    payload = bytearray()
    changed = 0
    new_mips = {}

    for i, brti, mips, fmt, w, h, d, layers, bh_log2, img_sz, tex_align, mip0 in texs:
        raw_data = src[mip0 : mip0 + img_sz]
        bpb = BLOCK_BYTES.get((fmt >> 8) & 0xFF)
        align = max(0x200, tex_align if (tex_align & (tex_align - 1)) == 0 else 0x200)
        cur = brtd_data_start + len(payload)
        pad = (-cur) & (align - 1)
        if pad:
            payload.extend(b"\x00" * pad)
        new_mip0 = brtd_data_start + len(payload)

        did_scale = False
        if mips == 1 and d == 1 and bpb is not None and img_sz >= 65536 and bh_log2 <= 4:
            max_dim = max(w, h)
            if is_ui:
                scale = 4 if max_dim >= 1024 else (2 if max_dim >= 256 else 0)
            else:
                scale = 4 if max_dim >= 512 else (2 if max_dim >= 128 else 0)
            smooth = is_ui and scale >= 2 and ui_shrink.can_shrink(fmt, w, h, scale)
            if is_ui and scale and any(k in name_of(brti) for k in ui_shrink.KEEP_SIZE):
                scale = 0
            if scale >= 2:
                res = shrink_texture_data(raw_data, fmt, w, h, layers, bpb, bh_log2, scale) if smooth else None
                if res is not None:
                    fmt, *res = res
                    struct.pack_into("<I", out_head, brti + 0x1C, fmt)
                else:
                    res = downscale_texture_data(raw_data, w, h, layers, bpb, bh_log2, scale)
                if res is not None:
                    nw, nh, new_bh_log2, new_data = res
                    struct.pack_into("<I", out_head, brti + 0x24, nw)
                    struct.pack_into("<I", out_head, brti + 0x28, nh)
                    struct.pack_into("<I", out_head, brti + 0x34, new_bh_log2)
                    struct.pack_into("<I", out_head, brti + 0x50, len(new_data))
                    payload.extend(new_data)
                    changed += 1
                    did_scale = True

        if not did_scale:
            payload.extend(raw_data)
        new_mips[brti] = (mips, new_mip0 - mip0)

    if changed == 0:
        return None, 0

    # (every mip of a texture moves with its first: a smaller texture before it moves the whole chain)
    for brti, (mips, moved) in new_mips.items():
        for at in range(brti + 0x2A0, brti + 0x2A0 + 8 * max(1, mips), 8):
            struct.pack_into("<Q", out_head, at, struct.unpack_from("<Q", src, at)[0] + moved)

    new_brtd_end = brtd_data_start + len(payload)
    # Align _RLT start to 0x10 (same as original if aligned)
    rlt_pad = (-new_brtd_end) & 0xF
    if rlt_pad:
        payload.extend(b"\x00" * rlt_pad)
    new_rlt = brtd_data_start + len(payload)
    new_brtd_size = new_brtd_end - brtd
    delta_rlt = new_rlt - old_rlt

    rlt_bytes = bytearray(src[old_rlt:])
    struct.pack_into("<I", rlt_bytes, 4, new_rlt)
    ns = struct.unpack_from("<I", src, old_rlt + 8)[0]
    for k in range(ns):
        s_off = 0x10 + 0x18 * k
        sec_off = struct.unpack_from("<I", src, old_rlt + s_off + 8)[0]
        sec_sz = struct.unpack_from("<I", src, old_rlt + s_off + 0xC)[0]
        if sec_off == brtd or (sec_off < old_brtd_end and sec_off + sec_sz == old_brtd_end):
            struct.pack_into("<I", rlt_bytes, s_off + 0xC, new_brtd_end - sec_off)
        elif sec_off >= old_brtd_end:
            struct.pack_into("<I", rlt_bytes, s_off + 8, sec_off + delta_rlt)

    struct.pack_into("<Q", out_head, brtd + 8, new_brtd_size)
    struct.pack_into("<I", out_head, 0x18, new_rlt)
    struct.pack_into("<I", out_head, 0x1C, new_rlt + len(rlt_bytes))

    return bytes(out_head) + bytes(payload) + bytes(rlt_bytes), changed


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("source", help="longshot_romfs.idx file OR an extracted romfs folder")
    ap.add_argument("out_romfs")
    ap.add_argument("--filter", action="append", default=[], help="case-insensitive substring match (repeatable)")
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--limit", type=int, default=0)
    ap.add_argument("--skip-existing", action="store_true", help="skip entries whose destination file already exists")
    args = ap.parse_args()

    filters = [f.lower() for f in args.filter]
    dir_mode = os.path.isdir(args.source)
    nup_path = None
    todo = []
    if dir_mode:
        for dirpath, _dirnames, filenames in os.walk(args.source):
            for name in filenames:
                if not name.lower().endswith(".bntx.zs"):
                    continue
                full = os.path.join(dirpath, name)
                rel = os.path.relpath(full, args.source).replace(os.sep, "/")
                if "title.product." in rel.lower():
                    continue
                if "/rbake_" in rel.lower() or rel.lower().startswith("rbake_"):
                    continue  # (the current game only loads full RBake lightmaps)
                if filters and not any(f in rel.lower() for f in filters):
                    continue
                dst = os.path.normpath(os.path.join(args.out_romfs, rel.replace("/", os.sep)))
                if args.skip_existing and os.path.abspath(dst) != os.path.abspath(full) and os.path.exists(dst):
                    continue
                todo.append((rel, dst, full, 0, 0, 0))
    else:
        nup_path, _nup_size, entries = parse_index(args.source)
        for rel, offset, size, stored, zstd_flag in entries:
            low = rel.lower()
            if not low.endswith(".bntx.zs") or "title.product." in low:
                continue
            if "/rbake_" in low or low.startswith("rbake_"):
                continue  # (the current game only loads full RBake lightmaps)
            if filters and not any(f in low for f in filters):
                continue
            dst = os.path.normpath(os.path.join(args.out_romfs, rel.replace("/", os.sep)))
            if args.skip_existing and os.path.exists(dst):
                continue
            todo.append((rel, dst, offset, size, stored, zstd_flag))

    if args.limit > 0:
        todo = todo[: args.limit]
    print("UI textures: " + ("their pixels averaged" if ui_shrink.decoder is not None
                             else "blocks left out (no texture2ddecoder here): coarse"), flush=True)
    print(f"matched {len(todo)} .bntx.zs files (mode={'dir' if dir_mode else 'idx'}, jobs={args.jobs})", flush=True)

    tl = threading.local()

    def get_file():
        f = getattr(tl, "f", None)
        if f is None:
            f = open(nup_path, "rb")
            tl.f = f
        return f

    def work(item):
        rel, dst, src_or_off, size, stored, zstd_flag = item
        try:
            if dir_mode:
                with open(src_or_off, "rb") as rf:
                    raw_zs = rf.read()
            else:
                f = get_file()
                raw_zs = read_entry(f, src_or_off, size, stored, zstd_flag)
            if is_zstd(raw_zs):
                did, _ = frame_info(raw_zs)
                if did != 0:
                    return ("skip_dict", rel, 0, 0, 0, 0, 0)
                dec = zstd.ZstdDecompressor().decompress(raw_zs, max_output_size=1 << 30)
            else:
                dec = raw_zs
            is_ui = rel.lower().startswith("ui/")
            out_dec, changed = downscale_bntx(dec, is_ui=is_ui)
            if out_dec is None:
                return ("skip_unchanged", rel, len(dec), len(dec), len(raw_zs), len(raw_zs), 0)
            out_zs = zstd.ZstdCompressor(level=6).compress(out_dec)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            tmp_dst = dst + ".tmp"
            with open(tmp_dst, "wb") as wf:
                wf.write(out_zs)
            os.replace(tmp_dst, dst)
            return ("ok", rel, len(dec), len(out_dec), len(raw_zs), len(out_zs), changed)
        except Exception as exc:
            return ("err", rel, 0, 0, 0, 0, str(exc))

    ok = skipped = errs = 0
    dec_in = dec_out = zs_in = zs_out = 0
    def handle(i, res):
        nonlocal ok, skipped, errs, dec_in, dec_out, zs_in, zs_out
        st, rel, di, do, zi, zo, info = res
        if st == "ok":
            ok += 1
            dec_in += di
            dec_out += do
            zs_in += zi
            zs_out += zo
            if len(todo) <= 50 or "common.product" in rel.lower():
                print(f"  OK {rel}: {info} texs, dec {di/1048576:.1f}->{do/1048576:.1f} MB, zs {zi/1048576:.1f}->{zo/1048576:.1f} MB", flush=True)
        elif st == "err":
            errs += 1
            if errs <= 10:
                print(f"  ERR {rel}: {info}", flush=True)
        else:
            skipped += 1
        console_progress.say(i, len(todo))
        if i % 100 == 0 or i == len(todo):
            print(
                f"  [{i}/{len(todo)}] ok={ok} skip={skipped} err={errs} "
                f"dec {dec_in/1048576:.1f}->{dec_out/1048576:.1f} MB, zs {zs_in/1048576:.1f}->{zs_out/1048576:.1f} MB",
                flush=True,
            )

    if args.jobs <= 1:
        # (in-process: UWP app containers restrict worker pools)
        for i, item in enumerate(todo, 1):
            handle(i, work(item))
    else:
        with ThreadPoolExecutor(max_workers=args.jobs) as ex:
            for i, res in enumerate(ex.map(work, todo), 1):
                handle(i, res)


if __name__ == "__main__":
    main()
