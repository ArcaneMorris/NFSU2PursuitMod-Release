"""Point every PLAINNOTHING entry of the installed cop models' light material lists (0x134013) to MW_PLAINNOTHING, as
convert_cop.py writes them since 2026-12-22 (gen_lightmats.py COPIES). Same sizes: only the 4-byte hashes change.

usage: python tools/patch_plainnothing.py <backup folder> [<U2 folder>]
"""
import os
import shutil
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from nfsgeom import bhash, chunks  # noqa: E402

OLD, NEW = struct.pack('<I', bhash('PLAINNOTHING')), struct.pack('<I', bhash('MW_PLAINNOTHING'))


def main():
    backup = sys.argv[1]
    u2 = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, '..', '..', 'Need for Speed - Underground 2')
    for car in sorted(c for c in os.listdir(os.path.join(u2, 'CARS')) if c.upper().startswith('COP')):
        path = os.path.join(u2, 'CARS', car, 'GEOMETRY.BIN')
        if not os.path.isfile(path):
            continue
        d, n = bytearray(open(path, 'rb').read()), 0
        for o, cid, sz in chunks(d, 0, len(d)):
            if cid != 0x80134000:
                continue
            for o2, c2, s2 in chunks(d, o + 8, o + 8 + sz):
                if c2 != 0x80134010:
                    continue
                for o3, c3, s3 in chunks(d, o2 + 8, o2 + 8 + s2):
                    if c3 != 0x134013:
                        continue
                    for i in range(o3 + 8, o3 + 8 + s3 - 7, 8):
                        if d[i:i + 4] == OLD:
                            d[i:i + 4] = NEW
                            n += 1
        if n:
            dst = os.path.join(backup, car)
            os.makedirs(dst, exist_ok=True)
            if not os.path.exists(os.path.join(dst, 'GEOMETRY.BIN')):
                shutil.copy2(path, dst)
            open(path, 'wb').write(d)
        print('%-14s %3d entries moved to MW_PLAINNOTHING' % (car, n))


if __name__ == '__main__':
    main()
