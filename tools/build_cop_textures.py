"""Build U2's CARS/TEXTURES.BIN + GlobalMemoryFile.bin for the ported MW cops (see NOTES.md).

- Each MW cop's skin (cop_skin.py: DXT1 or DXT3, any size) is copied as-is into the car's own SKIN1..SKIN8 textures,
  because U2 resolves traffic skins through those per-model names (DUMMY_SKIN<n>, 0x61C280).
  Each cop is a car type of its own built on a template car (4DR_SEDAN02): its SKIN1..SKIN8 are new entries, and the
  template keeps its own. (A cop named like the template would replace the template's skins instead.)
- MW's other cop textures and the MW-global ones the models use are appended as new entries (the first car wins
  when two share a name).
- The load cache (GlobalMemoryFile.bin) is regenerated so its cached pack header matches.
Every cop goes into one pack, built from the backup's original CARS/TEXTURES.BIN.
usage: python build_cop_textures.py <MW root> <U2 root> <backup dir> <out dir> <template car> <cop car> [<cop car> ...]
       [--art <dir>]   (NF20: e.g. ..\art\textures, our artwork over named textures)
(a cop car may be SLOT=MWCAR: the slot's skins from another MW car's model, e.g. COPSUVPATROL=COPSUV)
"""
import os
import struct
import sys

import cop_skin
from dxt import encode_dxt1, resize
import jdlz
from build_textures import MW_GLOBAL_TEXTURES, MW_GLOBAL_TEXTURES_OTHER
from nfsgeom import bhash
from tpk import Texture, find_tpks, merge_preserving, patch_memory_file, read_tpk

CARTEXTURES_CACHE_HASH = 0x0287BF4F


# U2 adaptation (B10): U2 couldn't hold eight copies of MW's 1024x1024 skins (1 MB DXT3 / 512 KB DXT1 each): while
# copsporthench streamed in (or never finished), other cars lost their body textures (transparent player car, play
# test 14). Skins over MAX_SKIN are resized to MAX_SKIN DXT1, the size and format of MW's own COPMIDSIZE skin.
MAX_SKIN = 512


# NF5 shadows (2026-12-31): U2 draws a car's soft ground shadow with <CAR>_SHADOWIG, which it requests for every car it
# loads (0x631E20 "%s_SHADOW%s"; CarRenderInfo +0x33C, ctor 0x638190). MW's cops have none (MW PC draws shadow maps), so
# each cop gets U2's own shadow art of the traffic car of its build under its own name (U2 adaptation).
SHADOW_DONORS = (('COPSUV', 'SUV'), ('COPGTO', 'COUPE'), ('COPSPORT', 'COUPE'), ('COP', '4DR_SEDAN'))


def cop_shadow(slot, u2map):
    donor = next(d for p, d in SHADOW_DONORS if slot.startswith(p))
    t = u2map[bhash(donor + '_SHADOWIG')]
    raw = bytearray(jdlz.decompress(t.block))
    name = slot + '_SHADOWIG'
    i = len(raw) - 0x9C
    raw[i + 0x0C:i + 0x24] = name.encode().ljust(0x18, b'\0')
    struct.pack_into('<I', raw, i + 0x24, bhash(name))
    return Texture(bhash(name), jdlz.compress(bytes(raw)), len(raw), t.flags)


def cop_skins(mw_skin, atlas, slot, template, u2map, replace, small_info=None):
    """<slot>_SKIN1..8 = MW's own <CAR>_SKIN1 record (pixels + info, MW's size, format and mip count; B1: the skins
    used to be resized to the template's 128x128), renamed (info name +0x0C, hash +0x24); the template's flags.
    Over MAX_SKIN: the atlas resized to MAX_SKIN DXT1 in small_info's record (a MAX_SKIN DXT1 one-mip skin)."""
    raw = jdlz.decompress(mw_skin.block) if mw_skin.block[:4] == b'JDLZ' else mw_skin.block
    w, hh = struct.unpack_from('<HH', raw, len(raw) - 0x9C + 0x44)
    if max(w, hh) > MAX_SKIN:
        assert small_info is not None
        raw = encode_dxt1(resize(atlas, MAX_SKIN, MAX_SKIN)) + small_info
    skins = []
    for n in range(1, 9):
        name = '%s_SKIN%d' % (slot, n)
        h = bhash(name)
        th = bhash('%s_SKIN%d' % (template, n))
        info = bytearray(raw[-0x9C:])
        info[0x0C:0x24] = name.encode().ljust(0x18, b'\0')
        struct.pack_into('<I', info, 0x24, h)
        blob = raw[:-0x9C] + bytes(info)
        (replace if th == h else skins).append(Texture(h, jdlz.compress(blob), len(blob), u2map[th].flags))
    return skins


HUFF_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'out', 'huff')
# --huffdump: HUFF records without a decoded copy stay raw (MW places, not re-placed). That pack is only for one hidden
# "-texdump" run, which writes them to out\huff (U2 decodes HUFF from the installed pack only); then rebuild without it.
HUFF_DUMP = '--huffdump' in sys.argv
if HUFF_DUMP:
    sys.argv.remove('--huffdump')


def decoded(t):
    """A record's decoded bytes (pixels, 0x7C info, 0x20 format). HUFF records (no codec here) come from U2's own
    decoder 0x5744C0 via the mod's "-texdump" test switch (tools\\out\\huff\\<hash>.bin)."""
    if t.block[:4] == b'JDLZ':
        return jdlz.decompress(t.block)
    if t.block[:4] == b'HUFF':
        p = os.path.join(HUFF_DIR, '%08X.bin' % t.hash)
        if not os.path.exists(p):
            if HUFF_DUMP:
                return None
            sys.exit('HUFF record %#010x has no decoded copy: build again with --huffdump, install that pack, run the game '
                     'with "-bgtest -texdump" (tools\\test\\bglaunch.ps1 -extra "-texdump"), then rebuild' % t.hash)
        raw = open(p, 'rb').read()
        assert struct.unpack_from('<I', raw, len(raw) - 0x9C + 0x24)[0] == t.hash
        return raw
    return None


def place_after(textures, base):
    """Give each added texture its own data place (info +0x30, palette +0x34 right after it) behind U2's own textures.
    U2 0x494A50 hands a loaded data window [place, place + size) to every texture of the pack whose place lies in it,
    so places must not overlap: the MW records kept their MW packs' places (B2/B1: a 1024x1024 skin's window took in
    other cop textures, which were then built from the wrong bytes, past the buffer's end - crash at 0x5CE3AE).
    HUFF records are re-placed too, from their decoded copies, and stored as JDLZ (B20/B11: 22 MW HUFF records kept
    their MW places over U2's traffic skins and racer decals, 66 overlaps, tools\\texplaces.py)."""
    end = 0
    for t in base:   # U2's own layout is back to back, its 5 HUFF records included
        raw = decoded(t)
        if raw is None:
            continue
        place, _, size, palsize = struct.unpack_from('<IIII', raw, len(raw) - 0x9C + 0x30)
        end = max(end, place + size + palsize)
    out = []
    for t in textures:
        raw = decoded(t)
        if raw is None:
            out.append(t)
            continue
        end = (end + 0xFF) & ~0xFF
        raw = bytearray(raw)
        i = len(raw) - 0x9C
        size, palsize = struct.unpack_from('<I', raw, i + 0x38)[0], struct.unpack_from('<I', raw, i + 0x3C)[0]
        struct.pack_into('<II', raw, i + 0x30, end, end + size)
        end += size + palsize
        out.append(Texture(t.hash, jdlz.compress(bytes(raw)), len(raw), t.flags))
    return out


def main():
    art = {}
    if '--art' in sys.argv:   # NF20: our artwork over MW cop textures (art_override.py); without it the pack is MW's
        import art_override
        k = sys.argv.index('--art')
        art = art_override.load(sys.argv[k + 1])
        del sys.argv[k:k + 2]
    mw, u2, backup, out, template = sys.argv[1:6]
    cars = [c.upper() for c in sys.argv[6:]]
    base_pack = os.path.join(backup, 'CARS', 'TEXTURES.BIN')
    d = open(base_pack, 'rb').read()
    _, u2tex = read_tpk(d, *find_tpks(d)[0])
    u2map = {t.hash: t for t in u2tex}

    replace, extra, added = [], [], set()
    # info record of a MAX_SKIN x MAX_SKIN one-mip DXT1 skin: MW's COPMIDSIZE_SKIN1 (512x512)
    _, mid, _ = cop_skin.load(os.path.join(mw, 'CARS', 'COPMIDSIZE'), 'COPMIDSIZE')
    mraw = jdlz.decompress(mid.block) if mid.block[:4] == b'JDLZ' else mid.block
    small_info = mraw[-0x9C:]
    assert struct.unpack_from('<HH', small_info, 0x44) == (MAX_SKIN, MAX_SKIN) and small_info[0x90:0x94] == b'DXT1'
    for car in cars:
        # SLOT=MWCAR: a car type on another MW car's model (pvehicle MODEL: copsuvpatrol drives MW's COPSUV)
        slot, _, model = car.partition('=')
        model = model or slot
        atlas, skin, coptex = cop_skin.load(os.path.join(mw, 'CARS', model), model)
        skins = cop_skins(skin, atlas, slot, template, u2map, replace, small_info)
        for t in skins + [cop_shadow(slot, u2map)] + [t for t in coptex if t.hash != skin.hash]:
            if t.hash in added:
                print('  %s: texture %#010x already added by an earlier car' % (slot, t.hash))
                continue
            added.add(t.hash)
            extra.append(t)
        print('%s: atlas %dx%d, %d skins, %d MW textures' % (slot, atlas.shape[1], atlas.shape[0], len(skins), len(coptex) - 1))
    g = open(os.path.join(mw, 'GLOBAL', 'GLOBALB.BUN'), 'rb').read()
    for st, sz in find_tpks(g):
        for t in read_tpk(g, st, sz)[1]:
            if t.hash in MW_GLOBAL_TEXTURES and t.hash not in added and t.ulen > 0x9C:
                extra.append(t)
                added.add(t.hash)
    for bundle, wanted in MW_GLOBAL_TEXTURES_OTHER.items():
        g = open(os.path.join(mw, 'GLOBAL', bundle), 'rb').read()
        for st, sz in find_tpks(g):
            for t in read_tpk(g, st, sz)[1]:
                if t.hash in wanted and t.hash not in added and t.ulen > 0x9C:
                    extra.append(t)
                    added.add(t.hash)
        missing = [n for h, n in wanted.items() if h not in added]
        assert not missing, (bundle, missing)
    if art:
        missing = [v[0] for h, v in art.items() if h not in added and art_override.in_pack(v[0])]
        assert not missing, ('art for textures not in the pack', missing)
        extra = [art_override.apply(t, art[t.hash]) if t.hash in art else t for t in extra]
        print('art: %s' % ', '.join(sorted({v[0] for h, v in art.items() if h in added})))
    extra = place_after(extra + replace, u2tex)
    replace = extra[len(extra) - len(replace):]
    extra = extra[:len(extra) - len(replace)]
    pack, hsz, n = merge_preserving(base_pack, extra, replace)
    os.makedirs(out, exist_ok=True)
    open(os.path.join(out, 'CARS_TEXTURES.BIN'), 'wb').write(pack)
    patch_memory_file(os.path.join(backup, 'GLOBAL', 'GlobalMemoryFile.bin'), os.path.join(out, 'GlobalMemoryFile.bin'),
                      CARTEXTURES_CACHE_HASH, len(pack), pack[:hsz])
    print('pack %d bytes, %d new + %d replaced textures, cached header %#x' % (len(pack), n - len(replace), len(replace), hsz))
    # verify
    _, texs = read_tpk(pack, *find_tpks(pack)[0])
    bad = sum(1 for t in texs if t.block[:4] == b'JDLZ' and struct.unpack_from('<I', jdlz.decompress(t.block), t.ulen - 0x9C + 0x24)[0] != t.hash)
    print('verified %d entries, %d bad' % (len(texs), bad))


if __name__ == '__main__':
    main()
