"""A UI texture made 2 or 4 times smaller by averaging its pixels, for the console: numpy, and texture2ddecoder (MIT) to decode.

The downscaler's other way (bntx_downscale.py) keeps every 2nd or 4th block of 4x4 pixels as it is and drops those between, which
needs no decoder and tears a picture into squares: the title's logo was a mosaic. Here the blocks are decoded, each 2x2 or 4x4
pixels averaged with their alpha counted in (no dark edge around a cut-out), and encoded again: ASTC 4x4, BC7 and BC3 as BC3,
BC4 as BC4, BC5 as BC5, each of the same bytes a block as it was. bntx_ui_hq.py, the PC's, has these encoders too.
"""
import numpy as np

try:
    import texture2ddecoder as decoder
except ImportError:   # (a package without it: the caller drops blocks, as before)
    decoder = None

CHUNK = 1 << 16   # (blocks encoded at a time: a float32 of every pixel, colour and palette entry would be a GB for a large one)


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


def shrink(rgba: np.ndarray, scale: int) -> np.ndarray:
    """(H, W, 4) uint8 averaged over scale x scale pixels, each weighed by its alpha."""
    h, w = rgba.shape[0] // scale * scale, rgba.shape[1] // scale * scale
    px = rgba[:h, :w].astype(np.uint32)
    a = px[:, :, 3]
    small = lambda c: c.reshape(h // scale, scale, w // scale, scale).sum(axis=(1, 3))
    alpha = small(a)
    out = np.empty((h // scale, w // scale, 4), dtype=np.uint8)
    out[:, :, 3] = (alpha + scale * scale // 2) // (scale * scale)
    for c in range(3):
        # (a wholly clear square keeps its colour's average: the sampler blends it into the edge beside it)
        clear = small(px[:, :, c])
        out[:, :, c] = np.where(alpha > 0, (small(px[:, :, c] * a) + alpha // 2) // np.maximum(alpha, 1),
                                (clear + scale * scale // 2) // (scale * scale))
    return out


def _encode(encode, blocks: np.ndarray) -> np.ndarray:
    return np.concatenate([encode(blocks[i : i + CHUNK]) for i in range(0, len(blocks), CHUNK)])


# (the format's high byte in a BNTX -> its decoder)
DECODERS = {
    0x1C: "decode_bc3",
    0x1D: "decode_bc4",
    0x1E: "decode_bc5",
    0x20: "decode_bc7",
    0x2D: "decode_astc",
}
# (the game's 9-sliced message and balloon windows: their layouts name texels, so a smaller one draws its borders from the wrong
# ones; kept whole, about 8 MB. And the pictures of the controller, about 7 MB, which the builder draws the Xbox's buttons on: at
# another size it leaves the game's own, every button's icon with them (builder/crates/build-assets/src/prompts/textures.rs KNOWN))
KEEP_SIZE = ("messagewindow", "messagenametextbg", "menumessage", "messagebtn", "messagelog", "messagedemonamebase",
             "balloonwindow", "controller_pro", "controllerguide_pro", "controllersh_pro")
SIGNED = 2   # (a format's low byte: SNORM, whose BC4 and BC5 are other codes)


def can_shrink(fmt: int, w: int, h: int, scale: int) -> bool:
    return (decoder is not None and fmt >> 8 & 0xFF in DECODERS and fmt & 0xFF != SIGNED
            and w >= 4 * scale and h >= 4 * scale)


def shrink_layer(blocks: bytes, fmt: int, w: int, h: int, scale: int):
    """One layer's blocks, row by row, made `scale` times smaller: (the new format, its blocks as an (N, bytes) array)."""
    kind = fmt >> 8 & 0xFF
    decode = getattr(decoder, DECODERS[kind])
    bgra = decode(blocks, w, h, 4, 4) if kind == 0x2D else decode(blocks, w, h)
    rgba = np.frombuffer(bgra, dtype=np.uint8).reshape(h, w, 4)[:, :, [2, 1, 0, 3]]
    if kind in (0x1D, 0x1E):   # (one or two channels of data, no alpha)
        rgba = rgba.copy()
        rgba[:, :, 3] = 255
    b = _to_blocks(shrink(rgba, scale), 4)
    if kind == 0x1D:
        return fmt, _encode(_encode_bc4_blocks, b[:, :, 0])
    if kind == 0x1E:
        return fmt, np.concatenate([_encode(_encode_bc4_blocks, b[:, :, 0]), _encode(_encode_bc4_blocks, b[:, :, 1])], axis=1)
    return 0x1C << 8 | fmt & 0xFF, _encode(_encode_bc3_blocks, b)
