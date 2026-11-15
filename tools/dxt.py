"""Minimal DXT1/DXT3 decode, DXT1 encode (numpy) for moving textures between texture slots."""
import struct

import numpy as np


def _565(c):
    r = ((c >> 11) & 31) * 255 // 31
    g = ((c >> 5) & 63) * 255 // 63
    b = (c & 31) * 255 // 31
    return np.array([r, g, b], dtype=np.float32)


def decode_dxt1(data, w, h, stride=8, offset=0, four_colour=False):
    out = np.zeros((h, w, 4), dtype=np.uint8)
    bw, bh = max(1, w // 4), max(1, h // 4)
    for by in range(bh):
        for bx in range(bw):
            c0, c1, bits = struct.unpack_from('<HHI', data, stride * (by * bw + bx) + offset)
            p0, p1 = _565(c0), _565(c1)
            if c0 > c1 or four_colour:
                pal = [p0, p1, (2 * p0 + p1) / 3, (p0 + 2 * p1) / 3]
                alpha = [255, 255, 255, 255]
            else:
                pal = [p0, p1, (p0 + p1) / 2, np.zeros(3, np.float32)]
                alpha = [255, 255, 255, 0]
            for k in range(16):
                i = (bits >> (2 * k)) & 3
                y, x = by * 4 + k // 4, bx * 4 + k % 4
                if y < h and x < w:
                    out[y, x, :3] = pal[i]
                    out[y, x, 3] = alpha[i]
    return out


def decode_dxt3(data, w, h):
    """DXT3: per block 8 bytes of 4-bit alpha, then a DXT1 colour block that always uses 4 colours."""
    out = decode_dxt1(data, w, h, stride=16, offset=8, four_colour=True)
    bw = max(1, w // 4)
    for b in range(max(1, w // 4) * max(1, h // 4)):
        a = int.from_bytes(data[16 * b:16 * b + 8], 'little')
        by, bx = divmod(b, bw)
        for k in range(16):
            y, x = by * 4 + k // 4, bx * 4 + k % 4
            if y < h and x < w:
                out[y, x, 3] = ((a >> (4 * k)) & 15) * 17
    return out


def resize(img, w, h):
    """Box filter when shrinking by a whole factor, nearest pixel otherwise (e.g. a 32x32 skin onto a bigger slot)."""
    if img.shape[0] % h == 0 and img.shape[1] % w == 0:
        return resize_box(img, w, h)
    ys = np.arange(h) * img.shape[0] // h
    xs = np.arange(w) * img.shape[1] // w
    return img[ys][:, xs]


def resize_box(img, w, h):
    sh, sw = img.shape[0] // h, img.shape[1] // w
    return img[:h * sh, :w * sw].reshape(h, sh, w, sw, 4).astype(np.float32).mean(axis=(1, 3)).astype(np.uint8)


def _to565(c):
    r, g, b = (int(round(float(v))) for v in c)
    return ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5 | ((b * 31 + 127) // 255)


def encode_dxt1(img):
    """Opaque 4-colour DXT1, endpoints from the block's colour bounding box along its main axis."""
    h, w = img.shape[:2]
    out = bytearray()
    for by in range(0, max(h, 4), 4):
        for bx in range(0, max(w, 4), 4):
            blk = img[by:by + 4, bx:bx + 4, :3].reshape(-1, 3).astype(np.float32)
            if blk.shape[0] < 16:
                blk = np.resize(blk, (16, 3))
            mean = blk.mean(axis=0)
            cov = np.cov((blk - mean).T) if np.ptp(blk) > 0 else np.eye(3)
            axis = np.linalg.eigh(cov)[1][:, -1]
            t = (blk - mean) @ axis
            c0 = np.clip(mean + axis * t.max(), 0, 255)
            c1 = np.clip(mean + axis * t.min(), 0, 255)
            e0, e1 = _to565(c0), _to565(c1)
            if e0 < e1:
                e0, e1 = e1, e0
            if e0 == e1:
                out += struct.pack('<HHI', e0, e1, 0)
                continue
            p0, p1 = _565(e0), _565(e1)
            pal = np.stack([p0, p1, (2 * p0 + p1) / 3, (p0 + 2 * p1) / 3])
            idx = np.argmin(((blk[:, None, :] - pal[None]) ** 2).sum(axis=2), axis=1)
            bits = 0
            for k in range(16):
                bits |= int(idx[k]) << (2 * k)
            out += struct.pack('<HHI', e0, e1, bits)
    return bytes(out)
