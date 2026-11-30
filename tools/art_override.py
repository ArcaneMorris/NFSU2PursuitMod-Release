"""NF20: our own artwork over MW textures (U2 adaptation, a deliberate departure from MW's branding).

<dir>/textures.json (written by gen_branding_art.py): {"<TEXTURE_NAME>": {"size": [w, h], "erase": [...]}}, each
erase entry {"box": [x0, y0, x1, y1], "mode": ...}:
  "clear"    transparent (the DXT3 decals)
  "ellipse"  the ellipse in the box filled with the texture's colour at "from": [x, y] (flat paint)
  "smooth"   the box filled from the colours along its four edges, soft at the border (cloth, paper)
then <dir>/<TEXTURE_NAME>.png (RGBA, the texture's size) is drawn over it. A name ending _SKIN1 covers SKIN1..SKIN8.
The files hold our art and coordinates only (nothing of EA's), so they can be committed. Only the pixels / DXT blocks
an edit touches are written; every mip level is edited.

Used by build_cop_textures.py --art (CARS\\TEXTURES.BIN) and from the command line:
  python tools/art_override.py nis <dir> <in dir with Scene_Arrest*BundleB.bun> <out dir>   (arrest-scene uniforms)
  python tools/art_override.py ticket <dir> <MW root> <out dir>   (MW's ticket art with ours, read by the mod)
"""
import glob
import json
import os
import struct
import sys

import numpy as np
from PIL import Image

import jdlz
from dxt import decode_dxt1, decode_dxt3, encode_dxt1
from nfsgeom import bhash
from tpk import Texture, find_tpks, read_tpk


def load(art_dir):
    """-> {texture hash: (name, spec, RGBA overlay)}"""
    spec = json.load(open(os.path.join(art_dir, 'textures.json')))
    out = {}
    for name, s in spec.items():
        png = np.array(Image.open(os.path.join(art_dir, name + '.png')).convert('RGBA'))
        assert png.shape[:2] == (s['size'][1], s['size'][0]), (name, 'PNG size differs from textures.json')
        targets = ['%s%d' % (name[:-1], n) for n in range(1, 9)] if name.endswith('_SKIN1') else [name]
        for t in targets:
            out[bhash(t)] = (name, s, png)
    return out


def in_pack(name):
    """Textures of CARS\TEXTURES.BIN (the others are in the arrest bundles or MW's frontend)."""
    return name.endswith(('_BADGING', '_SKIN1', '_DRIVER')) or name == 'DRIVER_COP'


def _shrink(png, w, h):
    """The overlay at a mip level's size (alpha-weighted box filter)."""
    if png.shape[1] == w:
        return png
    f = png.astype(np.float32)
    f[:, :, :3] *= f[:, :, 3:] / 255.0
    sy, sx = png.shape[0] // h, png.shape[1] // w
    f = f.reshape(h, sy, w, sx, 4).mean(axis=(1, 3))
    a = f[:, :, 3:]
    f[:, :, :3] = np.where(a > 0, f[:, :, :3] * 255.0 / np.maximum(a, 1e-3), 0)
    return np.clip(f + 0.5, 0, 255).astype(np.uint8)


def compose(img, spec, png, scale):
    """img (h x w x 4, one mip level; scale = level 0 width / this width) with the edits; -> (new image, touched mask)."""
    h, w = img.shape[:2]
    out = img.astype(np.float32)
    touched = np.zeros((h, w), bool)
    for e in spec.get('erase', []):
        x0, y0 = int(e['box'][0] // scale), int(e['box'][1] // scale)
        x1, y1 = min(w, int(-(-e['box'][2] // scale))), min(h, int(-(-e['box'][3] // scale)))
        if x1 <= x0 or y1 <= y0:
            continue
        mode, region = e['mode'], np.zeros((h, w), bool)
        if mode == 'ellipse':
            yy, xx = np.mgrid[y0:y1, x0:x1]
            cx, cy, rx, ry = (x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) / 2, (y1 - y0) / 2
            region[y0:y1, x0:x1] = ((xx + .5 - cx) / rx) ** 2 + ((yy + .5 - cy) / ry) ** 2 <= 1.0
            fx, fy = e['from']
            out[region, :3] = img[int(fy // scale), int(fx // scale), :3]
        elif mode == 'clear':
            region[y0:y1, x0:x1] = True
            out[region] = (255, 255, 255, 0)
        else:
            assert mode == 'smooth', mode
            region[y0:y1, x0:x1] = True
            src = img.astype(np.float32)
            n, m = y1 - y0, x1 - x0
            line = lambda a: (np.roll(a, 1, 0) + a * 2 + np.roll(a, -1, 0)) / 4 if len(a) > 2 else a
            top, bot = line(src[max(y0 - 1, 0), x0:x1, :3]), line(src[min(y1, h - 1), x0:x1, :3])
            left, right = line(src[y0:y1, max(x0 - 1, 0), :3]), line(src[y0:y1, min(x1, w - 1), :3])
            v = (np.arange(n) + .5)[:, None, None] / n
            u = (np.arange(m) + .5)[None, :, None] / m
            wv = np.minimum(v, 1 - v) + 1e-3   # weight each direction by its nearness to an edge
            wu = np.minimum(u, 1 - u) + 1e-3
            across = top[None] * (1 - v) + bot[None] * v
            along = left[:, None] * (1 - u) + right[:, None] * u
            fill = (across * wu + along * wv) / (wu + wv)
            yy, xx = np.mgrid[0:n, 0:m]
            soft = np.clip(np.minimum(np.minimum(yy, n - 1 - yy), np.minimum(xx, m - 1 - xx)) / 2.0 + 0.5, 0, 1)[:, :, None]
            out[y0:y1, x0:x1, :3] = fill * soft + src[y0:y1, x0:x1, :3] * (1 - soft)
        touched |= region
    over = _shrink(png, w, h).astype(np.float32)
    a = over[:, :, 3:] / 255.0
    base_a = out[:, :, 3:] / 255.0
    new_a = a + base_a * (1 - a)
    rgb = (over[:, :, :3] * a + out[:, :, :3] * base_a * (1 - a)) / np.maximum(new_a, 1e-6)
    drawn = over[:, :, 3] > 0
    out[drawn, :3] = rgb[drawn]
    out[drawn, 3] = new_a[drawn, 0] * 255.0
    touched |= drawn
    return np.clip(out + 0.5, 0, 255).astype(np.uint8), touched


def _levels(w, h, size, bytes_for):
    """Mip levels of a record: [(offset, w, h)]."""
    o, out = 0, []
    while o < size:
        out.append((o, w, h))
        o += bytes_for(w, h)
        w, h = max(1, w // 2), max(1, h // 2)
    assert o == size, ('unexpected mip layout', size, o)
    return out


def edit_dxt(pixels, w, h, fourcc, spec, png):
    """pixels: bytearray holding every mip level of a DXT1 / DXT3 texture; edited in place."""
    block = 8 if fourcc == b'DXT1' else 16
    bytes_for = lambda a, b: max(1, a // 4) * max(1, b // 4) * block
    for o, lw, lh in _levels(w, h, len(pixels), bytes_for):
        data = bytes(pixels[o:o + bytes_for(lw, lh)])
        img = (decode_dxt1 if block == 8 else decode_dxt3)(data, lw, lh)
        new, touched = compose(img, spec, png, w / lw)
        for by in range(max(1, lh // 4)):
            for bx in range(max(1, lw // 4)):
                y, x = by * 4, bx * 4
                if not touched[y:y + 4, x:x + 4].any():
                    continue
                px = new[y:y + 4, x:x + 4]
                if block == 8:
                    enc = encode_dxt1(px)
                else:
                    px = np.resize(px, (4, 4, 4))
                    alpha = 0
                    for k, a in enumerate(px[:, :, 3].reshape(-1)):
                        alpha |= ((int(a) + 8) // 17) << (4 * k)
                    enc = alpha.to_bytes(8, 'little') + encode_dxt1(px)   # DXT3 colour = a 4-colour DXT1 block
                p = o + block * (by * max(1, lw // 4) + bx)
                pixels[p:p + block] = enc


def edit_p8(pixels, palette, w, h, spec, png, spare=32):
    """P8 with mips (indices) and its BGRA palette, both bytearrays: the least used entries become our colours."""
    levels = _levels(w, h, len(pixels), lambda a, b: a * b)
    pal = np.frombuffer(bytes(palette), np.uint8).reshape(-1, 4).copy()
    idx = np.frombuffer(bytes(pixels), np.uint8).copy()
    edits = []
    for o, lw, lh in levels:
        img = pal[idx[o:o + lw * lh]].reshape(lh, lw, 4)[:, :, [2, 1, 0, 3]]
        new, touched = compose(img, spec, png, w / lw)
        edits.append((o, new.reshape(-1, 4)[touched.reshape(-1)], np.flatnonzero(touched.reshape(-1))))
    wanted = np.concatenate([e[1][:, :3] for e in edits])
    q = Image.fromarray(wanted[None]).quantize(spare, method=Image.MEDIANCUT)
    ours = np.array(q.getpalette()[:3 * spare], np.uint8).reshape(-1, 3)
    free = np.argsort(np.bincount(idx, minlength=len(pal)), kind='stable')[:len(ours)]
    keep = np.setdiff1d(np.arange(len(pal)), free)

    def nearest(colours, among):
        cand = pal[among][:, [2, 1, 0]].astype(np.int32)
        return np.array([among[np.argmin(((cand - c) ** 2).sum(axis=1))] for c in colours.astype(np.int32)], np.uint8)

    remap = np.arange(len(pal), dtype=np.uint8)
    remap[free] = nearest(pal[free][:, [2, 1, 0]], keep)
    idx = remap[idx]
    pal[free, 0], pal[free, 1], pal[free, 2] = ours[:, 2], ours[:, 1], ours[:, 0]
    every = np.arange(len(pal))
    for o, colours, at in edits:
        uniq, back = np.unique(colours[:, :3], axis=0, return_inverse=True)
        idx[o + at] = nearest(uniq, every)[back.reshape(-1)]
    pixels[:] = idx.tobytes()
    palette[:] = pal.tobytes()


def apply(texture, art):
    """A pack texture (a JDLZ block or raw record: pixels, 0x7C info, 0x20 format) with the art written into it."""
    name, spec, png = art
    raw = bytearray(jdlz.decompress(texture.block) if texture.block[:4] == b'JDLZ' else texture.block)
    info = len(raw) - 0x9C
    w, h = struct.unpack_from('<HH', raw, info + 0x44)
    size = struct.unpack_from('<I', raw, info + 0x38)[0]
    fourcc = bytes(raw[info + 0x90:info + 0x94])
    assert [w, h] == spec['size'] and fourcc in (b'DXT1', b'DXT3'), (name, w, h, fourcc)
    pixels = raw[:size]
    edit_dxt(pixels, w, h, fourcc, spec, png)
    raw[:size] = pixels
    return Texture(texture.hash, jdlz.compress(bytes(raw)), len(raw), texture.flags)


def _chunk_map(d, o, end, out):
    while o + 8 <= end:
        cid, sz = struct.unpack_from('<II', d, o)
        if cid in (0xB3310000, 0xB3320000):
            _chunk_map(d, o + 8, o + 8 + sz, out)
        elif cid:
            out[cid] = (o + 8, sz)
        o += 8 + sz


def patch_bundle(data, art):
    """An arrest scene bundle (uncompressed texture packs) with the art; -> (bytes, names edited). Sizes unchanged."""
    d = bytearray(data)
    done = []
    by_name = {v[0][:23]: v for v in art.values()}   # the info record keeps 23 characters (CORRIN_..._CO[LOR])
    for start, size in find_tpks(data):
        c = {}
        _chunk_map(data, start + 8, start + 8 + size, c)
        if 0x33310004 not in c:
            continue
        o, sz = c[0x33310004]
        formats = c[0x33310005][0]
        base = c[0x33320002][0] + 0x78
        for k in range(sz // 0x7C):
            info = data[o + 0x7C * k:o + 0x7C * (k + 1)]
            hit = by_name.get(info[0x0C:0x24].split(b'\0')[0].decode('latin1'))
            if not hit:
                continue
            name, spec, png = hit
            place, palplace, psize, palsize = struct.unpack_from('<IIII', info, 0x30)
            w, h = struct.unpack_from('<HH', info, 0x44)
            assert [w, h] == spec['size'], (name, w, h)
            pixels = bytearray(d[base + place:base + place + psize])
            if info[0x4A] == 8:
                palette = bytearray(d[base + palplace:base + palplace + palsize])
                edit_p8(pixels, palette, w, h, spec, png)
                d[base + palplace:base + palplace + palsize] = palette
            else:
                fmt = data[formats + 0x20 * k:formats + 0x20 * (k + 1)]
                assert b'DXT1' in fmt, (name, fmt)
                edit_dxt(pixels, w, h, b'DXT1', spec, png)
            d[base + place:base + place + psize] = pixels
            done.append(name)
    assert len(d) == len(data)
    return bytes(d), done


def main():
    kind, art_dir, src, out = sys.argv[1:5]
    art = load(art_dir)
    os.makedirs(out, exist_ok=True)
    if kind == 'nis':
        for p in sorted(glob.glob(os.path.join(src, 'Scene_Arrest*BundleB.bun'))):
            data, done = patch_bundle(open(p, 'rb').read(), art)
            assert done, ('no uniform found in', p)
            open(os.path.join(out, os.path.basename(p)), 'wb').write(data)
            print('%s: %s' % (os.path.basename(p), ', '.join(done)))
    else:
        assert kind == 'ticket', kind
        d = jdlz.decompress(open(os.path.join(src, 'FRONTEND', 'FrontB.lzc'), 'rb').read())
        name = 'INFRACTION_TICKET'
        t = next(t for s, z in find_tpks(d) for t in read_tpk(d, s, z)[1] if t.hash == bhash(name))
        raw = jdlz.decompress(apply(t, art[bhash(name)]).block)
        w, h = art[bhash(name)][1]['size']
        size = struct.unpack_from('<I', raw, len(raw) - 0x9C + 0x38)[0]
        fourcc = raw[len(raw) - 0x9C + 0x90:len(raw) - 0x9C + 0x94]
        open(os.path.join(out, name + '.tex'), 'wb').write(fourcc + struct.pack('<III', w, h, size) + raw[:size])
        print('%s.tex: %dx%d %s, %d bytes' % (name, w, h, fourcc.decode(), size))


if __name__ == '__main__':
    main()
