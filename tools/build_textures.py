"""Add the textures a ported MW cop car needs to U2's shared car pack (CARS/TEXTURES.BIN).

usage: python build_textures.py <MW root> <U2 root> <MW car name> <out file>
U2 looks traffic textures up in CARS/TEXTURES.BIN only, so the cop's own pack and the MW-global
car textures it uses (glass, door lines, tires) are merged into a copy of that file.
"""
import os
import struct
import sys

import jdlz
from tpk import find_tpks, merge_into, read_tpk

MW_GLOBAL_TEXTURES = {
    0x7B220DDF: 'WINDOW_FRONT', 0xCC772AFB: 'DOORLINE', 0x1B049702: 'WINDOW_MASK',
    0xE38806E3: 'TIRE_BACK', 0x03C906EF: 'TREAD',
    0x721AFF7C: 'CARBONFIBRE',   # copgto*, copsport*, copsuv
    0x0A155545: 'WINDOW_DAMAGE0',   # B28/NF1: MW's cracked glass (VehiclePartDamageBehaviour::ManageGlassDamage)
}
# MW textures from other MW GLOBAL bundles (build_cop_textures.py scans each file for its hashes)
MW_GLOBAL_TEXTURES_OTHER = {
    # B93 driver (2026-11-25): every MW cop's DRIVER_A solid uses DRIVER_COP (256x256 DXT1: face, hair, uniform, badge),
    # stored in MW's GLOBAL\InGameA.bun; U2's DRIVER (GLOBALB, 64x64 silhouette) drew MW's driver mesh grey.
    'InGameA.bun': {0xBF19330C: 'DRIVER_COP'},
}


def main():
    mw, u2, car, out = sys.argv[1:5]
    extra = []
    d = open(os.path.join(mw, 'CARS', car, 'TEXTURES.BIN'), 'rb').read()
    for start, size in find_tpks(d):
        extra += read_tpk(d, start, size)[1]
    print('%s pack: %d textures' % (car, len(extra)))
    d = open(os.path.join(mw, 'GLOBAL', 'GLOBALB.BUN'), 'rb').read()
    found = set()
    for start, size in find_tpks(d):
        for t in read_tpk(d, start, size)[1]:
            if t.hash in MW_GLOBAL_TEXTURES and t.hash not in found and t.ulen > 0x9C:
                extra.append(t)
                found.add(t.hash)
                print('  + MW global %s' % MW_GLOBAL_TEXTURES[t.hash])
    missing = set(MW_GLOBAL_TEXTURES) - found
    if missing:
        print('  missing:', [MW_GLOBAL_TEXTURES[h] for h in missing])
    added, total = merge_into(os.path.join(u2, 'CARS', 'TEXTURES.BIN'), out, extra)
    print('wrote %s: %d textures added, %d total' % (out, added, total))

    # Verify: every entry decompresses and names the hash it is filed under.
    d = open(out, 'rb').read()
    (start, size), = find_tpks(d)[:1]
    c, texs = read_tpk(d, start, size)
    hashes = [t.hash for t in texs]
    assert hashes == sorted(hashes), 'hash list not sorted'
    bad = 0
    for t in texs:
        if t.block[:4] != b'JDLZ':
            continue
        raw = jdlz.decompress(t.block)
        h = struct.unpack_from('<I', raw, len(raw) - 0x9C + 0x24)[0]
        bad += (h != t.hash) or (len(raw) != t.ulen)
    print('verified %d entries, %d bad' % (len(texs), bad))


if __name__ == '__main__':
    main()
