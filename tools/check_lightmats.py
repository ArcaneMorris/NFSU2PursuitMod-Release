"""Audit the light materials of the converted cop models: every mesh of every CARS\\COP*\\GEOMETRY.BIN that points to
PLAINNOTHING (draws flat black in U2: B1 / B50 / B93 / B101) or to a light material U2 doesn't have.

usage: python tools/check_lightmats.py [<U2 folder> [<MW folder>]]     exit code 1 when a mesh points to either.
Reads the files as installed, not the converter's rules. MW's own meshes are listed next to them: "MW: A = X" is the
name and light material of the MW mesh with the same bounds.
"""
import collections
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import convert_cop as cc  # noqa: E402
from nfsgeom import bhash, chunks, data_start, read_mw  # noqa: E402

GAMES = os.path.join(HERE, '..', '..')
MODEL_OF = {'COPSUVPATROL': 'COPSUV'}
PLAIN = bhash('PLAINNOTHING')


def solids(path):
    """(solid name, [(texture hash, light material hash, bounds)]) of a U2 GEOMETRY.BIN."""
    d = open(path, 'rb').read()
    for o, cid, sz in chunks(d, 0, len(d)):
        if cid != 0x80134000:
            continue
        for o2, c2, s2 in chunks(d, o + 8, o + 8 + sz):
            if c2 != 0x80134010:
                continue
            name, tex, lms, groups = '?', [], [], []
            for o3, c3, s3 in chunks(d, o2 + 8, o2 + 8 + s2):
                if c3 == 0x134011:
                    p = data_start(d, o3, s3, 16)
                    name = d[p + 0xA4:o3 + 8 + s3].split(b'\0')[0].decode('latin1')
                elif c3 in (0x134012, 0x134013):
                    v = [struct.unpack_from('<I', d, o3 + 8 + i)[0] for i in range(0, s3 - 7, 8)]
                    if c3 == 0x134012:
                        tex = v
                    else:
                        lms = v
                elif c3 == 0x80134100:
                    for o4, c4, s4 in chunks(d, o3 + 8, o3 + 8 + s3):
                        if c4 == 0x134B02:
                            p = data_start(d, o4, s4, 16)
                            for q in range(p, o4 + 8 + s4 - 59, 60):
                                g = struct.unpack_from('<3fI3fIIIIIIII', d, q)
                                groups.append((tex[g[7]], lms[g[8]], tuple(round(x, 3) for x in g[:3] + g[4:7])))
            yield name, groups


def main():
    u2 = sys.argv[1] if len(sys.argv) > 1 else os.path.join(GAMES, 'Need for Speed - Underground 2')
    mw = sys.argv[2] if len(sys.argv) > 2 else os.path.join(GAMES, 'Need For Speed Most Wanted Black Edition')
    lib = cc.read_u2_library(os.path.join(u2, 'GLOBAL', 'GLOBALB.BUN'))
    known = dict(lib)
    known.update({h: n for n, h in cc.U2_LIGHTMATS.items() if n.startswith(cc.COP_COPY_PREFIX)})   # the mod registers them
    bad = 0
    for car in sorted(c for c in os.listdir(os.path.join(u2, 'CARS')) if c.upper().startswith('COP')):
        path = os.path.join(u2, 'CARS', car, 'GEOMETRY.BIN')
        if not os.path.isfile(path):
            continue
        model = MODEL_OF.get(car.upper(), car.upper())
        orig = collections.defaultdict(set)
        src = os.path.join(mw, 'CARS', model, 'GEOMETRY.BIN')
        if os.path.isfile(src):
            for s in read_mw(src):
                for m in s.materials:
                    orig[tuple(round(x, 3) for x in tuple(m.bmin) + tuple(m.bmax))].add((getattr(m, 'name', '?'), s.lightmats[m.lightmat]))
        n, hits = 0, collections.Counter()
        for name, groups in solids(path):
            for tex, lm, box in groups:
                n += 1
                if lm == PLAIN or lm not in known:
                    o = sorted(orig.get(box, ()))
                    names = ', '.join('%s = %s' % (a, lib.get(b, '%08X' % b)) for a, b in o) or 'no MW mesh with these bounds'
                    hits[(known.get(lm, 'UNKNOWN %08X' % lm), '%08X' % tex, names)] += 1
        print('%-14s %4d meshes, %3d to PLAINNOTHING / unknown' % (car, n, sum(hits.values())))
        for (lm, tex, names), k in sorted(hits.items()):
            print('    %3dx %s, texture %s; MW: %s' % (k, lm, tex, names))
        bad += sum(hits.values())
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
