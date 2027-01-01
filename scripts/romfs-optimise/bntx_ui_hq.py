#!/usr/bin/env python3
"""High-quality UI BNTX downscaler: decode ASTC/BC4 -> premultiplied Lanczos resize -> vectorized BC3/BC4 re-encode.

Replaces raw 4x4 block-dropping (which caused blocky mosaics on UI logos and item/equipment icons)
while keeping the EXACT same pixel dimensions and byte footprint (ASTC 4x4 and BC3 are both 16 B/block).

Reads read-only from the .nup via longshot_romfs.idx (never modifies the .nup).

    python scripts/romfs-optimise/bntx_ui_hq.py <longshot_romfs.idx> <out-romfs-dir> [--only SUBSTR]
"""
import argparse
import os
import struct
import sys

import numpy as np
import texture2ddecoder
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import zstandard as zstd
from bntx_downscale import BLOCK_BYTES, gob_offsets, pick_bh_log2
from compress_extra_assets import parse_index, read_entry
from hookymod.zs import frame_info, is_zstd
from ui_shrink import KEEP_SIZE, _encode_bc3_blocks, _encode_bc4_blocks, _to_blocks


def _resize_rgba_premul(rgba: np.ndarray, nw: int, nh: int) -> np.ndarray:
    """Premultiplied-alpha Lanczos resize to avoid dark halos around UI icon edges."""
    a = rgba[:, :, 3:4].astype(np.float32) / 255.0
    rgb_pm = rgba[:, :, :3].astype(np.float32) * a
    # Resize each channel smoothly with Lanczos
    out = np.empty((nh, nw, 4), dtype=np.uint8)
    a_img = Image.fromarray(rgba[:, :, 3], mode="L").resize((nw, nh), Image.Resampling.LANCZOS)
    a_out = np.asarray(a_img, dtype=np.float32)
    out[:, :, 3] = np.clip(np.rint(a_out), 0, 255).astype(np.uint8)
    denom = np.maximum(a_out / 255.0, 1e-3)
    vis = a_out >= 1.0
    for c in range(3):
        ch = Image.fromarray(rgb_pm[:, :, c], mode="F").resize((nw, nh), Image.Resampling.LANCZOS)
        ch_arr = np.where(vis, np.asarray(ch, dtype=np.float32) / denom, 0.0)
        out[:, :, c] = np.clip(np.rint(ch_arr), 0, 255).astype(np.uint8)
    return out


def downscale_layer_hq(raw_layer: bytes, fmt: int, w: int, h: int, nw: int, nh: int, bh_log2: int, new_bh_log2: int):
    fmt_hi = (fmt >> 8) & 0xFF
    bpb = BLOCK_BYTES[fmt_hi]
    bx, by = (w + 3) // 4, (h + 3) // 4
    ls, src_offs = gob_offsets(bx, by, bpb, bh_log2)
    if ls != len(raw_layer):
        return None, fmt
    lin = np.frombuffer(raw_layer, dtype=np.uint8)[src_offs.ravel()].tobytes()

    nbx, nby = (nw + 3) // 4, (nh + 3) // 4
    new_ls, dst_offs = gob_offsets(nbx, nby, bpb, new_bh_log2)

    if fmt_hi == 0x2D:  # ASTC 4x4 -> Lanczos -> BC3 (same 16 B/block!)
        bgra = np.frombuffer(texture2ddecoder.decode_astc(lin, w, h, 4, 4), dtype=np.uint8).reshape(h, w, 4)
        rgba = bgra[:, :, [2, 1, 0, 3]]
        small = _resize_rgba_premul(rgba, nw, nh)
        blocks = _to_blocks(small, 4)
        encoded = _encode_bc3_blocks(blocks).ravel()
        new_fmt = (0x1C << 8) | (fmt & 0xFF)
    elif fmt_hi == 0x1D:  # BC4 -> Lanczos -> BC4
        bgra = np.frombuffer(texture2ddecoder.decode_bc4(lin, w, h), dtype=np.uint8).reshape(h, w, 4)
        gray = bgra[:, :, 2]  # R channel in BGRA
        small_g = np.asarray(Image.fromarray(gray, mode="L").resize((nw, nh), Image.Resampling.LANCZOS), dtype=np.uint8)
        blocks = _to_blocks(small_g[:, :, None], 1)[:, :, 0]
        encoded = _encode_bc4_blocks(blocks).ravel()
        new_fmt = fmt
    elif fmt_hi == 0x1C:  # BC3 -> Lanczos -> BC3
        bgra = np.frombuffer(texture2ddecoder.decode_bc3(lin, w, h), dtype=np.uint8).reshape(h, w, 4)
        rgba = bgra[:, :, [2, 1, 0, 3]]
        small = _resize_rgba_premul(rgba, nw, nh)
        blocks = _to_blocks(small, 4)
        encoded = _encode_bc3_blocks(blocks).ravel()
        new_fmt = fmt
    elif fmt_hi == 0x1A:  # BC1 -> Lanczos -> BC3 (keeps alpha crisp; or stays BC1? Use BC3 only if same bpb — skip BC1 size growth)
        return None, fmt
    else:
        return None, fmt

    out = np.zeros(new_ls, dtype=np.uint8)
    out[dst_offs.ravel()] = encoded
    return out.tobytes(), new_fmt


def process_bntx_ui_hq(src: bytes, scale_override: int = 0):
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
        name = ""
        nptr = struct.unpack_from("<Q", src, brti + 0x60)[0]
        if 0 < nptr < len(src) - 2:
            nlen = struct.unpack_from("<H", src, nptr)[0]
            if nptr + 2 + nlen <= len(src):
                name = src[nptr + 2 : nptr + 2 + nlen].decode("utf-8", "replace")
        texs.append((i, brti, mips, fmt, w, h, d, layers, bh_log2, img_sz, tex_align, mip0, name))
    if not texs:
        return None, 0

    texs.sort(key=lambda t: t[11])
    brtd_data_start = texs[0][11]
    out_head = bytearray(src[:brtd_data_start])
    payload = bytearray()
    changed = 0
    new_mips = {}

    for i, brti, mips, fmt, w, h, d, layers, bh_log2, img_sz, tex_align, mip0, name in texs:
        raw_data = src[mip0 : mip0 + img_sz]
        fmt_hi = (fmt >> 8) & 0xFF
        bpb = BLOCK_BYTES.get(fmt_hi)
        align = max(0x200, tex_align if (tex_align & (tex_align - 1)) == 0 else 0x200)
        cur = brtd_data_start + len(payload)
        pad = (-cur) & (align - 1)
        if pad:
            payload.extend(b"\x00" * pad)
        new_mip0 = brtd_data_start + len(payload)

        did_scale = False
        if mips == 1 and d == 1 and fmt_hi in (0x2D, 0x1D, 0x1C) and bpb is not None and img_sz >= 65536 and bh_log2 <= 4 \
                and not any(k in name.lower() for k in KEEP_SIZE):
            max_dim = max(w, h)
            if scale_override >= 2:
                scale = scale_override if max_dim >= 256 else 0
            else:
                scale = 4 if max_dim >= 1024 else (2 if max_dim >= 256 else 0)
            if scale >= 2:
                nw = max(16, w // scale)
                nh = max(16, h // scale)
                bx, by = (w + 3) // 4, (h + 3) // 4
                nbx, nby = (nw + 3) // 4, (nh + 3) // 4
                src_ls, _ = gob_offsets(bx, by, bpb, bh_log2)
                new_bh_log2 = pick_bh_log2(nby, bh_log2)
                dst_ls, _ = gob_offsets(nbx, nby, bpb, new_bh_log2)
                if src_ls * layers == len(raw_data) and dst_ls < src_ls:
                    parts = []
                    new_fmt = fmt
                    ok_all = True
                    for l in range(layers):
                        l_bytes = raw_data[l * src_ls : (l + 1) * src_ls]
                        enc_l, nf = downscale_layer_hq(l_bytes, fmt, w, h, nw, nh, bh_log2, new_bh_log2)
                        if enc_l is None:
                            ok_all = False
                            break
                        parts.append(enc_l)
                        new_fmt = nf
                    if ok_all:
                        new_data = b"".join(parts)
                        struct.pack_into("<I", out_head, brti + 0x1C, new_fmt)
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

    # (every mip of a texture moves with its first, as in bntx_downscale.py)
    for brti, (mips, moved) in new_mips.items():
        for at in range(brti + 0x2A0, brti + 0x2A0 + 8 * max(1, mips), 8):
            struct.pack_into("<Q", out_head, at, struct.unpack_from("<Q", src, at)[0] + moved)

    new_brtd_end = brtd_data_start + len(payload)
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
    ap.add_argument("idx")
    ap.add_argument("out_romfs")
    ap.add_argument("--only", action="append", default=["ui/layout2archive/common.product."])
    ap.add_argument("--scale", type=int, default=0, help="0 = auto (4 for >=1024, 2 for >=256)")
    args = ap.parse_args()

    filters = [f.lower() for f in args.only]
    nup_path, _, entries = parse_index(args.idx)
    with open(nup_path, "rb") as f:
        for rel, off, sz, stored, zf in entries:
            low = rel.lower()
            if not low.endswith(".bntx.zs") or "title.product." in low:
                continue
            if not any(fl in low for fl in filters):
                continue
            raw_zs = read_entry(f, off, sz, stored, zf)
            if is_zstd(raw_zs):
                did, _ = frame_info(raw_zs)
                if did != 0:
                    continue
                dec = zstd.ZstdDecompressor().decompress(raw_zs, max_output_size=1 << 30)
            else:
                dec = raw_zs
            out_dec, changed = process_bntx_ui_hq(dec, scale_override=args.scale)
            if out_dec is None:
                print(f"SKIP {rel}", flush=True)
                continue
            out_zs = zstd.ZstdCompressor(level=6).compress(out_dec)
            dst = os.path.normpath(os.path.join(args.out_romfs, rel.replace("/", os.sep)))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            tmp = dst + ".tmp"
            with open(tmp, "wb") as wf:
                wf.write(out_zs)
            os.replace(tmp, dst)
            print(
                f"OK {rel}: {changed} texs, dec {len(dec)/1048576:.1f}->{len(out_dec)/1048576:.1f} MB, "
                f"zs {len(raw_zs)/1048576:.1f}->{len(out_zs)/1048576:.1f} MB",
                flush=True,
            )


if __name__ == "__main__":
    main()
