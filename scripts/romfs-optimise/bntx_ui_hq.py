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
import zstandard as zstd
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from bntx_downscale import BLOCK_BYTES, gob_offsets, pick_bh_log2
from compress_extra_assets import parse_index, read_entry
from hookymod.zs import frame_info


def _encode_bc4_blocks(alpha_blocks: np.ndarray) -> np.ndarray:
    """Vectorized BC4 / BC3-alpha encoder. Input: (N, 16) uint8. Output: (N, 8) uint8."""
    a = alpha_blocks.astype(np.float32)
    a_max = a.max(axis=1)
    a_min = a.min(axis=1)
    a0 = np.clip(np.rint(a_max), 0, 255).astype(np.uint8)
    a1 = np.clip(np.rint(a_min), 0, 255).astype(np.uint8)
    # 8-level interpolation requires a0 > a1; if constant, emit all index 0.
    same = a0 == a1
    a0f = a0.astype(np.float32)
    a1f = a1.astype(np.float32)
    span = np.where(same, 1.0, a0f - a1f)[:, None]
    # Build palette (N, 8): [a0, a1, (6a0+a1)/7, (5a0+2a1)/7, ..., (a0+6a1)/7]
    pal = np.empty((a.shape[0], 8), dtype=np.float32)
    pal[:, 0] = a0f
    pal[:, 1] = a1f
    for i in range(6):
        pal[:, 2 + i] = ((6 - i) * a0f + (1 + i) * a1f) / 7.0
    # Nearest palette entry per pixel
    diff = np.abs(a[:, :, None] - pal[:, None, :])
    idx = np.argmin(diff, axis=2).astype(np.uint64)
    idx[same] = 0
    # Pack 16 x 3-bit indices into 6 little-endian bytes
    bits = np.zeros(a.shape[0], dtype=np.uint64)
    for k in range(16):
        bits |= idx[:, k] << np.uint64(3 * k)
    out = np.empty((a.shape[0], 8), dtype=np.uint8)
    out[:, 0] = a0
    out[:, 1] = a1
    for b in range(6):
        out[:, 2 + b] = ((bits >> np.uint64(8 * b)) & np.uint64(0xFF)).astype(np.uint8)
    return out


def _rgb_to_565(rgb: np.ndarray) -> np.ndarray:
    """rgb: (..., 3) float32 [0..255] -> uint16 RGB565."""
    r = np.clip(np.rint(rgb[..., 0] * (31.0 / 255.0)), 0, 31).astype(np.uint16)
    g = np.clip(np.rint(rgb[..., 1] * (63.0 / 255.0)), 0, 63).astype(np.uint16)
    b = np.clip(np.rint(rgb[..., 2] * (31.0 / 255.0)), 0, 31).astype(np.uint16)
    return (r << np.uint16(11)) | (g << np.uint16(5)) | b


def _565_to_rgb(c: np.ndarray) -> np.ndarray:
    """c: (N,) uint16 -> (N, 3) float32 [0..255]."""
    r = ((c >> np.uint16(11)) & np.uint16(31)).astype(np.float32)
    g = ((c >> np.uint16(5)) & np.uint16(63)).astype(np.float32)
    b = (c & np.uint16(31)).astype(np.float32)
    r = r * (255.0 / 31.0)
    g = g * (255.0 / 63.0)
    b = b * (255.0 / 31.0)
    return np.stack([r, g, b], axis=-1)


def _encode_bc3_blocks(rgba_blocks: np.ndarray) -> np.ndarray:
    """Vectorized BC3 (DXT5) encoder. Input: (N, 16, 4) uint8 RGBA. Output: (N, 16) uint8."""
    n = rgba_blocks.shape[0]
    alpha = _encode_bc4_blocks(rgba_blocks[:, :, 3])
    rgb = rgba_blocks[:, :, :3].astype(np.float32)
    a_vis = rgba_blocks[:, :, 3] > 8
    # Use visible pixels when computing RGB endpoints so transparent black fringes don't darken edges.
    any_vis = a_vis.any(axis=1)
    big = np.where(a_vis[:, :, None], rgb, -1.0)
    sml = np.where(a_vis[:, :, None], rgb, 256.0)
    c_max = big.max(axis=1)
    c_min = sml.min(axis=1)
    # Fallback for fully transparent blocks
    c_max[~any_vis] = rgb[~any_vis].max(axis=1)
    c_min[~any_vis] = rgb[~any_vis].min(axis=1)

    # Inset slightly for better RMS error, then pick principal diagonal via covariance sign
    mean = np.where(a_vis[:, :, None], rgb, 0.0).sum(axis=1) / np.maximum(a_vis.sum(axis=1, keepdims=True), 1.0)
    mean[~any_vis] = rgb[~any_vis].mean(axis=1)
    d = rgb - mean[:, None, :]
    d_vis = np.where(a_vis[:, :, None], d, 0.0)
    # 2 power-iteration steps for dominant color axis per block
    axis = c_max - c_min
    norm = np.linalg.norm(axis, axis=1, keepdims=True)
    axis = np.where(norm > 1e-4, axis / np.maximum(norm, 1e-4), np.array([1.0, 1.0, 1.0], dtype=np.float32))
    for _ in range(2):
        proj = (d_vis * axis[:, None, :]).sum(axis=2, keepdims=True)  # (N, 16, 1)
        new_axis = (d_vis * proj).sum(axis=1)
        nnorm = np.linalg.norm(new_axis, axis=1, keepdims=True)
        axis = np.where(nnorm > 1e-4, new_axis / np.maximum(nnorm, 1e-4), axis)

    proj = (d * axis[:, None, :]).sum(axis=2)
    proj_hi = np.where(a_vis, proj, -1e9)
    proj_lo = np.where(a_vis, proj, 1e9)
    hi_idx = np.argmax(proj_hi, axis=1)
    lo_idx = np.argmin(proj_lo, axis=1)
    rows = np.arange(n)
    e0 = np.where(any_vis[:, None], rgb[rows, hi_idx], c_max)
    e1 = np.where(any_vis[:, None], rgb[rows, lo_idx], c_min)

    c0 = _rgb_to_565(e0)
    c1 = _rgb_to_565(e1)
    # BC3 always uses 4-color mode (c0 > c1)
    swap = c0 < c1
    c0_s = np.where(swap, c1, c0)
    c1_s = np.where(swap, c0, c1)
    c0, c1 = c0_s, c1_s

    p0 = _565_to_rgb(c0)
    p1 = _565_to_rgb(c1)
    pal = np.empty((n, 4, 3), dtype=np.float32)
    pal[:, 0] = p0
    pal[:, 1] = p1
    pal[:, 2] = (2.0 * p0 + p1) / 3.0
    pal[:, 3] = (p0 + 2.0 * p1) / 3.0

    # Squared distance to 4 palette colors
    diff = rgb[:, :, None, :] - pal[:, None, :, :]
    dist = (diff * diff).sum(axis=3)
    idx = np.argmin(dist, axis=2).astype(np.uint32)
    idx[c0 == c1] = 0

    bits = np.zeros(n, dtype=np.uint32)
    for k in range(16):
        bits |= idx[:, k] << np.uint32(2 * k)

    out = np.empty((n, 16), dtype=np.uint8)
    out[:, :8] = alpha
    out[:, 8] = (c0 & np.uint16(0xFF)).astype(np.uint8)
    out[:, 9] = (c0 >> np.uint16(8)).astype(np.uint8)
    out[:, 10] = (c1 & np.uint16(0xFF)).astype(np.uint8)
    out[:, 11] = (c1 >> np.uint16(8)).astype(np.uint8)
    out[:, 12] = (bits & np.uint32(0xFF)).astype(np.uint8)
    out[:, 13] = ((bits >> np.uint32(8)) & np.uint32(0xFF)).astype(np.uint8)
    out[:, 14] = ((bits >> np.uint32(16)) & np.uint32(0xFF)).astype(np.uint8)
    out[:, 15] = ((bits >> np.uint32(24)) & np.uint32(0xFF)).astype(np.uint8)
    return out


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


def _to_blocks(arr: np.ndarray, channels: int) -> np.ndarray:
    """Pad (H, W, C) to multiples of 4 and reshape into (by*bx, 16, C)."""
    h, w = arr.shape[:2]
    ph = ((h + 3) // 4) * 4
    pw = ((w + 3) // 4) * 4
    if ph != h or pw != w:
        pad = np.zeros((ph, pw, channels), dtype=arr.dtype)
        pad[:h, :w] = arr
        pad[h:, :w] = arr[h - 1 : h, :w]
        pad[:h, w:] = arr[:h, w - 1 : w]
        pad[h:, w:] = arr[h - 1 : h, w - 1 : w]
        arr = pad
    bx, by = pw // 4, ph // 4
    return arr.reshape(by, 4, bx, 4, channels).transpose(0, 2, 1, 3, 4).reshape(by * bx, 16, channels)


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

    # Message/balloon windows are 9-sliced by the game's layouts and were authored for these pixel sizes: resizing
    # them (4x/2x) makes the boxes and their borders draw from the wrong texels ("text boxes don't load correctly").
    # Keep their pixels and only convert the format; the whole set costs ~8 MB more than the 4x-downscaled one.
    keep_size = ("messagewindow", "messagenametextbg", "menumessage", "messagebtn", "messagelog",
                 "messagedemonamebase", "balloonwindow")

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
                and not any(k in name.lower() for k in keep_size):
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
        new_mips[brti] = new_mip0

    if changed == 0:
        return None, 0

    for brti, new_mip0 in new_mips.items():
        struct.pack_into("<Q", out_head, brti + 0x2A0, new_mip0)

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
            did, _ = frame_info(raw_zs)
            if did != 0:
                continue
            dec = zstd.ZstdDecompressor().decompress(raw_zs, max_output_size=1 << 30)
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
