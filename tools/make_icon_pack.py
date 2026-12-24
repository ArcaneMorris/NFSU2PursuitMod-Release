"""NF25: Most Wanted's own HUD, minimap and world icons in one small file, for players without Most Wanted.

usage: python tools/make_icon_pack.py  (MW install next to the U2 folder)

Writes scripts/NFSU2Pursuit/MWIcons.bin in this PC's U2 install (an asset: record it with syncdata.py assets --write).
The pixels are MW's, unchanged. Read by mwfe::LoadIconPack when no MW install is found.
Format: "MWIC", count, then per texture: name hash (upper case, h * 33 + c), width, height, format
(overlay::TexFormat: 0 ARGB8, 1 DXT1, 2 DXT3, 3 DXT5), size, pixels. All uint32 little-endian.
"""
import glob
import os
import struct

import numpy as np

import jdlz
from tpk import find_tpks

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
U2 = os.path.join(os.path.dirname(REPO), 'Need for Speed - Underground 2')
BUNDLES = ('GLOBAL/HUDTEXRACE.BIN', 'GLOBAL/InGameA.bun', 'GLOBAL/InGameB.bun', 'GLOBAL/GLOBALB.BUN',
           'GLOBAL/GLOBALA.BUN', 'FRONTEND/FrontB.lzc')   # mwfe.cpp kBundles order
ICONS = ('Heat_Icon', 'Persuit_Icon', 'Cops_Icon', 'Cops_Damaged_Icon', 'Cops_TakenOut_Icon',        # custom HUD
         'Minimap_Icon_Car', 'MINIMAP_ICON_COPCAR', 'MINIMAP_ICON_ROADBLOCK', 'MINIMAP_ICON_PURSUIT_BREAKER',
         'MINIMAP_ICON_HIDING_SPOT',                                                                 # minimap
         'FX_WORLD_PURSUITBREAKER', 'FX_HIDE_CAR_ICON', 'FX_MARKER_BG', 'OBJ_CHECKPOINT_SCROLL')     # in the world


def name_hash(s):
    h = 0xFFFFFFFF
    for c in s.upper().encode():
        h = (h * 33 + c) & 0xFFFFFFFF
    return h


def textures(d, want):
    """{hash: (w, h, fmt, pixels)} of the wanted textures in a bundle's uncompressed packs (as mwfe.cpp LoadTextures)."""
    out = {}
    for start, size in find_tpks(d):
        c = {}

        def walk(o, end):
            while o + 8 <= end:
                cid, sz = struct.unpack_from('<II', d, o)
                if cid in (0xB3310000, 0xB3320000):
                    walk(o + 8, o + 8 + sz)
                elif cid:
                    c[cid] = (o + 8, sz)
                o += 8 + sz
        walk(start + 8, start + 8 + size)
        if 0x33310004 not in c or 0x33320002 not in c:
            continue
        info0, isz = c[0x33310004]
        base = c[0x33320002][0] + 0x78
        for i in range(isz // 0x7C):
            p = info0 + 0x7C * i
            h, = struct.unpack_from('<I', d, p + 0x24)
            if h not in want or h in out:
                continue
            place, pal, n, npal = struct.unpack_from('<4I', d, p + 0x30)
            w, hh = struct.unpack_from('<2H', d, p + 0x44)
            px = d[base + place:base + place + n]
            if d[p + 0x4A] in (0x81, 0x08) and npal >= 1024 and n >= w * hh:
                colours = np.frombuffer(d, '<u4', 256, base + pal)
                out[h] = (w, hh, 0, colours[np.frombuffer(px, np.uint8, w * hh)].tobytes())
                continue
            fourcc = d[c[0x33310005][0] + 0x20 * i + 0x18:][:4]
            by_size = 0 if n >= w * hh * 4 else 2 if n >= w * hh else 1   # no FourCC: as mwfe.cpp
            fmt = {b'DXT1': 1, b'DXT3': 2, b'DXT5': 3}.get(fourcc, by_size)
            top = w * hh * 4 if fmt == 0 else max(1, w // 4) * max(1, hh // 4) * (8 if fmt == 1 else 16)
            assert len(px) >= top, (hex(h), fourcc, w, hh, n)
            out[h] = (w, hh, fmt, px[:top])   # the first mip level is all the mod draws
    return out


def main():
    mw = glob.glob(os.path.join(os.path.dirname(REPO), 'Need For Speed Most Wanted*'))[0]
    want = {name_hash(n): n for n in ICONS}
    got = {}
    for b in BUNDLES:
        d = open(os.path.join(mw, b), 'rb').read()
        if d[:4] == b'JDLZ':
            d = bytes(jdlz.decompress(d))
        for h, t in textures(d, set(want) - set(got)).items():
            got[h] = t
        if len(got) == len(want):
            break
    missing = [n for h, n in want.items() if h not in got]
    if missing:
        raise SystemExit('not found: %s' % ', '.join(missing))
    out = b'MWIC' + struct.pack('<I', len(want))
    for h, n in want.items():
        w, hh, fmt, px = got[h]
        out += struct.pack('<5I', h, w, hh, fmt, len(px)) + px
        print('%-30s %3d x %-3d format %d, %d bytes' % (n, w, hh, fmt, len(px)))
    path = os.path.join(U2, 'scripts', 'NFSU2Pursuit', 'MWIcons.bin')
    open(path, 'wb').write(out)
    print('wrote', len(out), 'bytes to', path)


if __name__ == '__main__':
    main()
