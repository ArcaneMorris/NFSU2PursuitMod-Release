"""Overlapping data places in a car texture pack (B20/B11).

U2 0x494A50 hands a loaded texture's data window [place, place + size + palsize) to every texture of the pack whose
place lies in it, so two records whose windows overlap get each other's bytes. JDLZ records are read here; HUFF
records (no codec in the tools) come from the game's own decoder via the mod's "-texdump" log lines.
usage: python texplaces.py <TEXTURES.BIN> <NFSU2Pursuit.log>
"""
import re
import struct
import sys

import jdlz
from tpk import find_tpks, read_tpk


def main():
    pack, log = sys.argv[1:3]
    d = open(pack, 'rb').read()
    _, texs = read_tpk(d, *find_tpks(d)[0])
    recs = []   # (place, end, name, kind)
    still_huff = {t.hash for t in texs if t.block[:4] == b'HUFF'}
    for t in texs:
        if t.block[:4] != b'JDLZ':
            continue
        raw = jdlz.decompress(t.block)
        i = len(raw) - 0x9C
        name = raw[i + 0x0C:i + 0x24].split(b'\0')[0].decode('latin-1')
        place, _, size, palsize = struct.unpack_from('<IIII', raw, i + 0x30)
        recs.append((place, place + size + palsize, name, 'JDLZ'))
    pat = re.compile(r'texdump: HUFF ([0-9A-F]{8}) (\S+)\s+place ([0-9A-F]{8}) pal ([0-9A-F]{8}) size ([0-9A-F]{8}) '
                     r'palsize ([0-9A-F]{8})')
    huff = []
    for line in open(log, encoding='latin-1'):
        m = pat.search(line)
        if m and int(m.group(1), 16) in still_huff:
            place, size, palsize = int(m.group(3), 16), int(m.group(5), 16), int(m.group(6), 16)
            huff.append((place, place + size + palsize, m.group(2), 'HUFF'))
    print('%d JDLZ, %d HUFF records' % (len(recs), len(huff)))
    allr = sorted(recs + huff)
    hits = 0
    for h in huff:
        for r in allr:
            if r is h or r[1] <= h[0] or r[0] >= h[1]:
                continue
            hits += 1
            print('%-24s %s [%08X, %08X) overlaps %-24s %s [%08X, %08X)' % (h[2], h[3], h[0], h[1], r[2], r[3], r[0], r[1]))
    print('%d overlaps' % hits)
    # any two records (JDLZ ones too): sorted by place, each against the furthest end so far
    far, pairs = None, 0
    for r in allr:
        if far and r[0] < far[1] and r[1] > r[0]:
            pairs += 1
            print('  %s [%08X, %08X) inside %s [%08X, %08X)' % (r[2], r[0], r[1], far[2], far[0], far[1]))
        if not far or r[1] > far[1]:
            far = r
    print('%d overlapping records in all' % pairs)


if __name__ == '__main__':
    main()
