"""BC4, BC5 and R8G8B8A8 DDS encoding and decoding with full mip chains."""

from pathlib import Path
from struct import pack, unpack_from

import numpy as np

BC4_UNORM, BC5_UNORM, RGBA8_UNORM = 80, 83, 28
DDSD = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000  # caps, height, width, pixel format, mip count
DDSCAPS = 0x8 | 0x1000 | 0x400000  # complex, texture, mipmap


def mip_count(width, height):
    """Returns the number of levels down to 1x1."""
    return int(np.log2(max(width, height))) + 1


def box_down(image):
    """Halves an (H, W, ...) float image with a 2x2 box filter. A 1-pixel axis stays 1 pixel."""
    if image.shape[0] > 1:
        image = 0.5 * (image[0::2] + image[1::2])
    if image.shape[1] > 1:
        image = 0.5 * (image[:, 0::2] + image[:, 1::2])
    return image


def chain(image, down=box_down):
    """Returns the full mip chain of an (H, W, ...) float image, level 0 first."""
    levels = [image]
    while max(levels[-1].shape[:2]) > 1:
        levels.append(down(levels[-1]))
    return levels


def normal_chain(slopes):
    """Returns the mip chain of normals from an (H, W, 2) slope field.

    Slopes are box-filtered, which equals filtering the height field, then turned into unit normals.
    """
    return [slopes_to_normals(level) for level in chain(slopes)]


def slopes_to_normals(slopes):
    """Returns unit tangent-space normals (H, W, 3) for surface slopes dh/du, dh/dv."""
    n = np.concatenate([-slopes, np.ones(slopes.shape[:2] + (1,), slopes.dtype)], axis=2)
    return n / np.linalg.norm(n, axis=2, keepdims=True)


def _blocks(channel):
    """Splits an (H, W) channel into (N, 16) 4x4 blocks, padding levels under 4 pixels by repetition."""
    h, w = channel.shape
    ph, pw = max(h, 4), max(w, 4)
    if (ph, pw) != (h, w):
        channel = np.tile(channel, (ph // h, pw // w))
    return channel.reshape(ph // 4, 4, pw // 4, 4).transpose(0, 2, 1, 3).reshape(-1, 16), (ph, pw)


def _palette(r0, r1):
    """Returns the (N, 8) BC4 palette in the eight-value mode (r0 > r1)."""
    weights = np.array([[7, 0], [0, 7], [6, 1], [5, 2], [4, 3], [3, 4], [2, 5], [1, 6]], np.float32) / 7.0
    return r0[:, None] * weights[None, :, 0] + r1[:, None] * weights[None, :, 1]


def encode_bc4(channel):
    """Encodes an (H, W) channel in [0, 1] as BC4 blocks.

    Endpoints start at the block's range and are refined once by least squares; the lower-error result is kept.
    """
    blocks, _ = _blocks(np.clip(channel, 0.0, 1.0).astype(np.float32) * 255.0)

    def fit(r0, r1):
        r0, r1 = np.clip(np.round(r0), 0, 255), np.clip(np.round(r1), 0, 255)
        r0, r1 = np.maximum(r0, r1), np.minimum(r0, r1)
        # The eight-value mode needs r0 > r1.
        equal = r0 == r1
        r1 = np.where(equal & (r1 > 0), r1 - 1, r1)
        r0 = np.where(equal & (r1 == 0) & (r0 == 0), 1, r0)
        palette = _palette(r0, r1)
        index = np.abs(blocks[:, :, None] - palette[:, None, :]).argmin(axis=2)
        error = ((np.take_along_axis(palette, index, axis=1) - blocks) ** 2).sum(axis=1)
        return r0, r1, index, error

    r0, r1, index, error = fit(blocks.max(axis=1), blocks.min(axis=1))
    # Least-squares endpoints for the chosen indices: value = a * r0 + b * r1.
    a = np.array([7, 0, 6, 5, 4, 3, 2, 1], np.float32)[index] / 7.0
    b = 1.0 - a
    aa, bb, ab = (a * a).sum(1), (b * b).sum(1), (a * b).sum(1)
    ax, bx = (a * blocks).sum(1), (b * blocks).sum(1)
    det = aa * bb - ab * ab
    safe = np.abs(det) > 1e-6
    det = np.where(safe, det, 1.0)
    l0 = np.where(safe, (ax * bb - bx * ab) / det, r0)
    l1 = np.where(safe, (bx * aa - ax * ab) / det, r1)
    s0, s1, sindex, serror = fit(l0, l1)
    better = serror < error
    r0, r1 = np.where(better, s0, r0), np.where(better, s1, r1)
    index = np.where(better[:, None], sindex, index)

    bits = (index.astype(np.uint64) << (3 * np.arange(16, dtype=np.uint64))).sum(axis=1)
    out = np.zeros((len(blocks), 8), np.uint8)
    out[:, 0], out[:, 1] = r0, r1
    for i in range(6):
        out[:, 2 + i] = (bits >> np.uint64(8 * i)) & np.uint64(0xFF)
    return out


def decode_bc4(data, width, height):
    """Decodes BC4 block bytes (N, 8) into an (H, W) float channel."""
    ph, pw = max(height, 4), max(width, 4)
    r0, r1 = data[:, 0].astype(np.float32), data[:, 1].astype(np.float32)
    six = r0 <= r1
    palette = _palette(r0, r1)
    w6 = np.array([[5, 0], [0, 5], [4, 1], [3, 2], [2, 3], [1, 4]], np.float32) / 5.0
    p6 = r0[:, None] * w6[None, :, 0] + r1[:, None] * w6[None, :, 1]
    p6 = np.concatenate([p6, np.zeros_like(r0)[:, None], np.full_like(r0, 255)[:, None]], axis=1)
    palette = np.where(six[:, None], p6, palette)
    bits = np.zeros(len(data), np.uint64)
    for i in range(6):
        bits |= data[:, 2 + i].astype(np.uint64) << np.uint64(8 * i)
    index = ((bits[:, None] >> (3 * np.arange(16, dtype=np.uint64))) & np.uint64(7)).astype(np.int64)
    values = np.take_along_axis(palette, index, axis=1) / 255.0
    image = values.reshape(ph // 4, pw // 4, 4, 4).transpose(0, 2, 1, 3).reshape(ph, pw)
    return image[:height, :width]


def write_dds(path, levels, fmt):
    """Writes a 2D DDS with a DX10 header.

    levels: mip chain level 0 first. BC4 levels are (H, W) in [0, 1]; BC5 levels are (H, W, 2) in [0, 1] (X, Y);
    RGBA8 levels are (H, W, 4) in [0, 1].
    """
    height, width = levels[0].shape[:2]
    payload = []
    for level in levels:
        if fmt == BC4_UNORM:
            payload.append(encode_bc4(level).tobytes())
        elif fmt == BC5_UNORM:
            x, y = encode_bc4(level[..., 0]), encode_bc4(level[..., 1])
            payload.append(np.concatenate([x, y], axis=1).tobytes())
        else:
            payload.append(np.round(np.clip(level, 0, 1) * 255).astype(np.uint8).tobytes())
    pitch = len(payload[0])
    pixel_format = pack("<II4s5I", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)
    header = pack("<4s7I44x", b"DDS ", 124, DDSD | 0x80000, height, width, pitch, 0, len(levels))
    header += pixel_format + pack("<5I", DDSCAPS, 0, 0, 0, 0)
    dx10 = pack("<5I", fmt, 3, 0, 1, 0)
    Path(path).write_bytes(header + dx10 + b"".join(payload))


def read_dds(path):
    """Reads a DDS written by write_dds. Returns (format, levels) with levels decoded to float."""
    data = Path(path).read_bytes()
    height, width, _, _, count = unpack_from("<5I", data, 12)
    fmt = unpack_from("<I", data, 128)[0]
    offset, levels = 148, []
    for i in range(count):
        w, h = max(width >> i, 1), max(height >> i, 1)
        blocks = max(w, 4) // 4 * (max(h, 4) // 4)
        if fmt == BC4_UNORM:
            raw = np.frombuffer(data, np.uint8, blocks * 8, offset).reshape(-1, 8)
            levels.append(decode_bc4(raw, w, h))
            offset += blocks * 8
        elif fmt == BC5_UNORM:
            raw = np.frombuffer(data, np.uint8, blocks * 16, offset).reshape(-1, 16)
            levels.append(np.stack([decode_bc4(raw[:, :8], w, h), decode_bc4(raw[:, 8:], w, h)], axis=2))
            offset += blocks * 16
        else:
            raw = np.frombuffer(data, np.uint8, w * h * 4, offset).reshape(h, w, 4)
            levels.append(raw / 255.0)
            offset += w * h * 4
    return fmt, levels
