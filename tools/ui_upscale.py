"""NF22: AI-upscaled copies of U2's HUD, menu and map textures (user 2026-12-02: "upscale the minimap, map, and other
elements of the UI and HUD"; upscaler picked by the user: Real-ESRGAN).

    python tools/ui_upscale.py list  [file ...]          textures per pack (hash, name, size, format)
    python tools/ui_upscale.py build [--only HASH,...]   upscale every texture of PACKS into OUT_DIR
    python tools/ui_upscale.py zip                       dist/NFSU2PursuitMod-UpscaledUI.zip (the optional
                                                         download beside the release, user 2026-12-02)

Reads U2's own texture packs (TPK v5, tpk.py) from the game folder, decodes each texture's top level (DXT1/3/5,
A8R8G8B8, P8), upscales it x4 with realesrgan-ncnn-vulkan (model realesr-animevideov3: flat art, keeps the tones: grey streets stay grey),
then writes <game>/scripts/NFSU2UI/<hash:08X>.dds (x4; pictures over 256 x 256 x2, the map x4): DXT5 with a full mip chain made from the upscaled image. The mod
(uitextures.cpp) puts that in place of U2's D3D texture when U2 creates it (0x5CE170). U2 keeps the TextureInfo's own
size, and its menus / HUD / map address textures in 0..1 units, so only the sharpness changes.

Transparent pixels get the colour of the nearest visible ones before upscaling (the upscaler would otherwise smear
the undefined colours under alpha 0 into the edges).
"""
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import jdlz  # noqa: E402
import tpk  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GAME = os.path.join(ROOT, 'Need for Speed - Underground 2')
OUT_DIR = os.path.join(GAME, 'scripts', 'NFSU2UI')
ESRGAN = os.environ.get('REALESRGAN', r'C:\Users\admin\Tools\realesrgan\realesrgan-ncnn-vulkan.exe')
MODEL = 'realesr-animevideov3-x4'   # keeps U2's tones (user 2026-12-02: x4plus-anime turned the grey streets white)
SCALE = 4          # the model's own factor
MAX_SIDE = 2048
BIG = 256 * 256    # textures larger than this (menu pictures) are kept at x2 (U2 is a 32-bit game): x4 then halved
ALWAYS_X4 = {0xF7600936}   # the free-roam map (TRACKMAP4000), 512 x 512 -> 2048 x 2048


def factor(t):
    return SCALE if t.w * t.h <= BIG or t.hash in ALWAYS_X4 else 2

# U2's HUD, menu, font and map packs (world, car and effect packs are left alone)
PACKS = ['GLOBAL/InGameCommon.bun', 'GLOBAL/InGameFreeRoam.bun', 'GLOBAL/InGameRace.bun', 'GLOBAL/InGameDrag.bun',
         'GLOBAL/InGameDrift.bun', 'GLOBAL/InGamePerformanceTuning.bun', 'GLOBAL/HUD_CustomTextures_ALL.bin',
         'FRONTEND/FrontB.lzc', 'TRACKS/TRACKMAP4000.BIN']

FMT_ARGB, FMT_P8 = 0x15, 0x29


def bin_hash(s):
    h = 0xFFFFFFFF
    for ch in s.upper().encode():
        h = (h * 33 + ch) & 0xFFFFFFFF
    return h


def names():
    p = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'ext', 'speed_hashes.txt')
    out = {}
    for line in open(p, encoding='latin1'):
        s = line.strip()
        if s:
            out.setdefault(bin_hash(s), s)
    return out


class Tex:
    def __init__(self, info, fmt, pixels, palette):
        self.hash = struct.unpack_from('<I', info, 0x24)[0]
        self.w, self.h = struct.unpack_from('<HH', info, 0x44)
        self.mips = info[0x4E]
        self.fourcc = fmt[0x14:0x18]
        self.code = struct.unpack_from('<I', fmt, 0x14)[0]
        self.pixels = pixels
        self.palette = palette

    def kind(self):
        return self.fourcc.decode() if self.fourcc[:3] == b'DXT' else {FMT_ARGB: 'ARGB', FMT_P8: 'P8'}.get(self.code, hex(self.code))

    def image(self):
        """The top level as an RGBA PIL image, or None for a format this tool doesn't read."""
        w, h = self.w, self.h
        if self.fourcc in (b'DXT1', b'DXT3', b'DXT5'):
            blk = 8 if self.fourcc == b'DXT1' else 16
            size = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * blk
            hdr = struct.pack('<4s7I44x2I4s20xI16x', b'DDS ', 124, 0x81007, h, w, size, 0, 1, 32, 4, self.fourcc, 0x1000)
            return Image.open(io.BytesIO(hdr + self.pixels[:size])).convert('RGBA')
        if self.code == FMT_ARGB:
            a = np.frombuffer(self.pixels[:w * h * 4], np.uint8).reshape(h, w, 4)[:, :, [2, 1, 0, 3]]
            return Image.fromarray(a.copy(), 'RGBA')
        if self.code == FMT_P8 and self.palette:
            pal = np.frombuffer(self.palette, np.uint8).reshape(-1, 4)[:, [2, 1, 0, 3]]
            idx = np.frombuffer(self.pixels[:w * h], np.uint8).reshape(h, w)
            return Image.fromarray(pal[idx].copy(), 'RGBA')
        return None


def read_pack(path):
    d = open(path, 'rb').read()
    if d[:4] == b'JDLZ':
        d = jdlz.decompress(d)
    out = []
    for start, size in tpk.find_tpks(d):
        c = {}

        def walk(o, end):
            for oo, cid, sz in tpk._chunks(d, o, end):
                if cid in (0xB3310000, 0xB3320000):
                    walk(oo + 8, oo + 8 + sz)
                elif cid:
                    c[cid] = (oo, sz)
        walk(start + 8, start + 8 + size)
        if 0x33310003 in c:   # compressed blocks: pixels, then the 0x7C info, then the 0x20 format record
            o, sz = c[0x33310003]
            for i in range(sz // 24):
                _, off, clen, _, _, _ = struct.unpack_from('<6I', d, o + 8 + 24 * i)
                blk = d[off:off + clen]
                if blk[:4] != b'JDLZ':
                    blk = d[start + off:start + off + clen]
                if blk[:4] != b'JDLZ':
                    continue
                raw = jdlz.decompress(blk)
                info, fmt = raw[-0x9C:-0x20], raw[-0x20:]
                place, palplace, size_, palsize = struct.unpack_from('<IIII', info, 0x30)
                out.append(Tex(info, fmt, raw[place:place + size_], raw[palplace:palplace + palsize] if palsize else None))
        elif 0x33310004 in c:
            io_, isz = c[0x33310004]
            fo, _ = c[0x33310005]
            do, _ = c[0x33320002]
            base = do + 8 + 0x78
            for i in range(isz // 0x7C):
                info = d[io_ + 8 + 0x7C * i:io_ + 8 + 0x7C * (i + 1)]
                fmt = d[fo + 8 + 0x20 * i:fo + 8 + 0x20 * (i + 1)]
                place, palplace, size_, palsize = struct.unpack_from('<IIII', info, 0x30)
                out.append(Tex(info, fmt, d[base + place:base + place + size_],
                               d[base + palplace:base + palplace + palsize] if palsize else None))
    return out


def bleed(img):
    """RGB of fully transparent pixels from their nearest visible neighbours (alpha kept)."""
    a = np.asarray(img).astype(np.float32)
    rgb, alpha = a[:, :, :3], a[:, :, 3]
    known = alpha > 0
    if known.all() or not known.any():
        return img
    acc, have = rgb * known[:, :, None], known.astype(np.float32)
    for _ in range(max(img.size)):
        if have.min() > 0:
            break
        s = np.zeros_like(acc)
        n = np.zeros_like(have)
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0), (1, 1), (1, -1), (-1, 1), (-1, -1)):
            s += np.roll(np.roll(acc * (have[:, :, None] > 0), dy, 0), dx, 1)
            n += np.roll(np.roll((have > 0).astype(np.float32), dy, 0), dx, 1)
        fill = (have == 0) & (n > 0)
        acc[fill] = s[fill] / n[fill][:, None]
        have[fill] = 1
    out = np.concatenate([acc, alpha[:, :, None]], 2)
    return Image.fromarray(np.clip(out + 0.5, 0, 255).astype(np.uint8), 'RGBA')


def resize(img, size, flt):
    """Colour and alpha resized apart: Pillow weights RGBA colour by alpha, so all-transparent art (the map, alpha 0)
    would shrink to black."""
    r = img.convert('RGB').resize(size, flt)
    r.putalpha(img.getchannel('A').resize(size, flt))
    return r


def matches(img, big):
    """The upscaled image shrunk back looks like its source (mean colour difference over visible pixels)."""
    a = np.asarray(img).astype(np.float32)
    b = np.asarray(resize(big, img.size, Image.BOX)).astype(np.float32)
    vis = a[:, :, 3] > 0
    if not vis.any():
        vis = np.ones(vis.shape, bool)
    return float(np.abs(a - b)[:, :, :3][vis].mean()) < 20 and float(np.abs(a - b)[:, :, 3].mean()) < 20


def write_dds(path, img):
    """DXT5 DDS with every mip level down to 1 x 1."""
    w, h = img.size
    levels = []
    lw, lh, cur = w, h, img
    while True:
        b = io.BytesIO()
        cur.save(b, 'DDS', pixel_format='DXT5')
        levels.append(b.getvalue()[128:])
        if lw == 1 and lh == 1:
            break
        lw, lh = max(1, lw // 2), max(1, lh // 2)
        cur = resize(img, (lw, lh), Image.LANCZOS)
    hdr = struct.pack('<4s7I44x2I4s20xI16x', b'DDS ', 124, 0xA1007, h, w, len(levels[0]), 0, len(levels),
                      32, 4, b'DXT5', 0x401008)
    with open(path, 'wb') as f:
        f.write(hdr)
        for lv in levels:
            f.write(lv)


def cmd_list(files):
    nm = names()
    for p in files or PACKS:
        t = read_pack(os.path.join(GAME, p))
        print('%s: %d textures' % (p, len(t)))
        for x in t:
            print('  %08X %-40s %4dx%-4d %-4s mips %d' % (x.hash, nm.get(x.hash, '?'), x.w, x.h, x.kind(), x.mips))


def cmd_build(only):
    os.makedirs(OUT_DIR, exist_ok=True)
    work = tempfile.mkdtemp(prefix='ui_upscale_')
    src, dst = os.path.join(work, 'in'), os.path.join(work, 'out')
    os.makedirs(src)
    os.makedirs(dst)
    seen, skipped = {}, 0
    for p in PACKS:
        for x in read_pack(os.path.join(GAME, p)):
            if x.hash in seen or (only and x.hash not in only):
                continue
            img = x.image()
            k = factor(x)
            if img is None or x.w * k > MAX_SIDE or x.h * k > MAX_SIDE:
                skipped += 1
                continue
            seen[x.hash] = (x.w * k, x.h * k, img)
    print('upscaling %d textures (%d skipped)' % (len(seen), skipped))
    # one call per texture: the upscaler's folder mode hands back other textures' results (2026-12-02: 25 of 40
    # wrong in one InGameCommon batch, also with -j 1:1:1); each result is checked against its source
    n = fallback = 0
    for h, (w, hh, img) in seen.items():
        fi, fo = os.path.join(src, '%08X.png' % h), os.path.join(dst, '%08X.png' % h)
        al = np.asarray(img)[:, :, 3]
        # one alpha for the whole texture (the map: all 0): colour only, the model blanks fully transparent colour
        (img.convert('RGB') if al.min() == al.max() else bleed(img)).save(fi)
        subprocess.run([ESRGAN, '-i', fi, '-o', fo, '-n', MODEL, '-s', str(SCALE), '-f', 'png'],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        big = Image.open(fo).convert('RGBA') if os.path.exists(fo) else None
        if big is not None and big.size != (w, hh):
            big = resize(big, (w, hh), Image.LANCZOS)
        if big is not None and al.min() == al.max():   # put the source's single alpha back
            big = big.convert('RGB')
            big.putalpha(int(al[0, 0]))
        if big is None or not matches(img, big):
            big = resize(img, (w, hh), Image.LANCZOS)   # never another texture's art: a plain resize instead
            fallback += 1
            print('  %08X: upscaler result off, plain resize' % h)
        write_dds(os.path.join(OUT_DIR, '%08X.dds' % h), big)
        n += 1
        if n % 50 == 0:
            print('  %d / %d' % (n, len(seen)), flush=True)
    shutil.rmtree(work, ignore_errors=True)
    print('wrote %d textures to %s (%d plain resizes)' % (n, OUT_DIR, fallback))


PACK_README = r"""NFSU2 PURSUIT MOD - UPSCALED UI (optional)

Sharper Underground 2 HUD, menu and map art: {n} of the game's own textures upscaled with an AI upscaler
(Real-ESRGAN, x4; large menu pictures x2). Same art, same colours, only crisper. Needs the NFSU2 Pursuit Mod
v0.6.6 (2 December 2026 build) or any later version.

INSTALL: copy this zip's "Need for Speed - Underground 2" folder into your game folder (it adds scripts\NFSU2UI).
TURN OFF: [HUD] UpscaledUI = 0 in scripts\NFSU2Pursuit.ini, or delete the scripts\NFSU2UI folder.
Memory: about 35 MB more in game.
"""


def cmd_zip():
    import zipfile
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    version = open(os.path.join(repo, 'VERSION')).read().strip()
    files = sorted(f for f in os.listdir(OUT_DIR) if f.lower().endswith('.dds'))
    out = os.path.join(repo, 'dist', 'NFSU2PursuitMod-UpscaledUI.zip')  # no version: U2's own textures, any mod build with NF22 (user 2026-12-02)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('README-UpscaledUI.txt', PACK_README.format(version=version, n=len(files)).replace(chr(10), chr(13) + chr(10)))
        for f in files:
            z.write(os.path.join(OUT_DIR, f), 'Need for Speed - Underground 2/scripts/NFSU2UI/' + f)
    print('wrote %s (%.1f MB, %d textures)' % (out, os.path.getsize(out) / 1e6, len(files)))


if __name__ == '__main__':
    a = sys.argv[1:]
    if a and a[0] == 'zip':
        cmd_zip()
    elif a and a[0] == 'list':
        cmd_list(a[1:])
    elif a and a[0] == 'build':
        only = set()
        if '--only' in a:
            only = {int(h, 16) for h in a[a.index('--only') + 1].split(',')}
        cmd_build(only)
    else:
        sys.exit(__doc__)
