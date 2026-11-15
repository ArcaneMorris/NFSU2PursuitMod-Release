"""Most Wanted HUD assets: lists the texture packs in MW's GLOBAL files and extracts HUD textures to PNG.

usage: python mw_hud.py list
       python mw_hud.py extract <outdir> [name ...]   (names without .tga; default: the pursuit HUD set)
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tpk  # noqa: E402

MW = os.path.join(os.path.dirname(__file__), '..', '..', 'Need For Speed Most Wanted Black Edition', 'GLOBAL')
FILES = ['HUDTEXRACE.BIN', 'InGameB.bun', 'InGameA.bun', 'GLOBALB.BUN', 'GLOBALA.BUN', 'INGAMEC.BUN']
PURSUIT = ['Pursuit_Backing_Top', 'Pursuit_Backing_Bottom', 'Heat_Icon', 'Heat_Icon_Additive', 'Meter_Backing',
           'Meter_Backing2', 'Cops_Icon', 'Cops_Damaged_Icon', 'Cops_TakenOut_Icon', 'Generic_Infraction',
           'Persuit_Icon', 'Milestone_Cost_To_State', 'Milestone_Pursuit_MaxTime', 'Milestone_Roadblocks',
           'Milestone_SpikeStrips', 'Radar_Backing', 'Radar_Icon', 'Radar_LEDs_Color', 'Radar_DirectionArrow',
           'Helicopter_Minimap_Icon', 'Helicopter_Line_Of_Sight', 'Info_Flasher_Panel', 'BasePoly',
           'Pursuit_LeaderList_Pulse', 'Hide_Car_Icon', 'Minimap_Icon_Pursuit_Breaker', 'Minimap_Icon_Hiding_Spot']


def bin_hash(s):
    """EA's string hash (bStringHash) of the upper-cased texture name."""
    h = 0xFFFFFFFF
    for ch in s.upper().encode():
        h = (h * 33 + ch) & 0xFFFFFFFF
    return h


def packs():
    for f in FILES:
        path = os.path.join(MW, f)
        if not os.path.exists(path):
            continue
        d = open(path, 'rb').read()
        for start, size in tpk.find_tpks(d):
            c = {}

            def walk(o, end):
                for oo, cid, sz in tpk._chunks(d, o, end):
                    if cid in (0xB3310000, 0xB3320000):
                        walk(oo + 8, oo + 8 + sz)
                    elif cid:
                        c[cid] = (oo, sz)
            walk(start + 8, start + 8 + size)
            yield f, d, start, c


def textures(d, c):
    """(hash, width, height, fourcc/format, pixels) for each texture of an uncompressed pack."""
    if 0x33310004 not in c:
        return
    io, isz = c[0x33310004]
    fo, fsz = c[0x33310005]
    do, dsz = c[0x33320002]
    base = do + 8 + 0x78
    for i in range(isz // 0x7C):
        info = d[io + 8 + 0x7C * i:io + 8 + 0x7C * (i + 1)]
        fmt = d[fo + 8 + 0x20 * i:fo + 8 + 0x20 * (i + 1)]
        h = struct.unpack_from('<I', info, 0x24)[0]
        place, palplace, size, palsize = struct.unpack_from('<IIII', info, 0x30)
        w, hh = struct.unpack_from('<HH', info, 0x44)
        fourcc = struct.unpack_from('<I', fmt, 0xC)[0]
        yield h, w, hh, fourcc, info, d[base + place:base + place + size], d[base + palplace:base + palplace + palsize]


def decode(w, h, kind, px, pal):
    """RGBA bytes for a texture: kind 36 = DXT5 (1 byte per pixel), 129 = 8-bit with a BGRA palette."""
    import numpy as np
    from dxt import _565
    if kind == 129:
        p = np.frombuffer(pal, np.uint8).reshape(-1, 4)[:, [2, 1, 0, 3]]
        return p[np.frombuffer(px, np.uint8)].reshape(h, w, 4)
    out = np.zeros((h, w, 4), np.uint8)
    bw = max(1, w // 4)
    for by in range(max(1, h // 4)):
        for bx in range(bw):
            o = 16 * (by * bw + bx)
            a0, a1 = px[o], px[o + 1]
            abits = int.from_bytes(px[o + 2:o + 8], 'little')
            if a0 > a1:
                al = [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
            else:
                al = [a0, a1] + [((5 - i) * a0 + i * a1) // 5 for i in range(1, 5)] + [0, 255]
            c0, c1, bits = struct.unpack_from('<HHI', px, o + 8)
            q0, q1 = _565(c0), _565(c1)
            pal4 = [q0, q1, (2 * q0 + q1) / 3, (q0 + 2 * q1) / 3]
            for k in range(16):
                y, x = by * 4 + k // 4, bx * 4 + k % 4
                if y < h and x < w:
                    out[y, x, :3] = pal4[(bits >> (2 * k)) & 3]
                    out[y, x, 3] = al[(abits >> (3 * k)) & 7]
    return out


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'list'
    want = {bin_hash(n): n for n in (sys.argv[3:] or PURSUIT)}
    found = {}
    for f, d, start, c in packs():
        o, sz = c[0x33310001]
        name = d[o + 8 + 4:o + 8 + 0x24].split(b'\0')[0].decode(errors='replace')
        n = c[0x33310002][1] // 8
        kind = 'compressed' if 0x33310003 in c else 'raw'
        if cmd == 'list':
            print(f'{f} @{start:x} {name}: {n} textures ({kind})')
        for h, w, hh, fourcc, info, px, pal in textures(d, c):
            if h in want:
                found[want[h]] = (f, w, hh, fourcc, info[0x4A], len(px), len(pal))
                if cmd == 'extract':
                    from PIL import Image
                    os.makedirs(sys.argv[2], exist_ok=True)
                    Image.fromarray(decode(w, hh, info[0x4A], px, pal), 'RGBA').save(os.path.join(sys.argv[2], want[h] + '.png'))
    for k in (sys.argv[3:] or PURSUIT):
        print(k, found.get(k, 'not found'))
