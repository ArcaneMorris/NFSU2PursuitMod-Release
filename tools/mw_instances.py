"""MW scenery instances (research aid): each scenery section (chunk 0x80034100 in TRACKS/STREAML2RA.BUN) holds a
SceneryInfo table (0x48 bytes: DebugName[24], NameHash[4], ...) and a SceneryInstance table (0x40 bytes: bbox floats
+0x00 / +0x0C, ExcludeFlags +0x18, Position float[3] +0x20, Rotation short[9] x 1/8192 +0x2C, SceneryInfoNumber +0x3E)
(MW decompilation World/Scenery.hpp). Chunks: 0x34102 info records from the payload start, 0x34103 instance records after
0x11 filler bytes (16-byte alignment).

usage: python tools/mw_instances.py "<MW>/TRACKS/STREAML2RA.BUN" NAME_SUBSTRING [...]
"""
import struct
import sys


def chunks(d, o, end):
    while o + 8 <= end:
        cid, size = struct.unpack_from('<II', d, o)
        yield o, cid, size
        o += 8 + size


def sections(d):
    """[(infos [(name)], instances [(name, pos, rot3x3)])] for every 0x80034100 section."""
    out = []
    for o, cid, size in chunks(d, 0, len(d)):
        if cid != 0x80034100:
            continue
        subs = {}
        for so, scid, ssize in chunks(d, o + 8, o + 8 + size):
            subs.setdefault(scid, []).append((so + 8, ssize))
        infos = []
        for so, ssize in subs.get(0x00034102, []):
            p = so   # no padding before the info records
            for k in range((so + ssize - p) // 0x48):
                name = d[p + 0x48 * k: p + 0x48 * k + 24].split(b'\0')[0].decode('latin1')
                infos.append((name, struct.unpack_from('<I', d, p + 0x48 * k + 0x18)[0]))   # NameHash[0]: the model
        inst = []
        for so, ssize in subs.get(0x00034103, []):
            p = so
            while p < so + ssize and d[p] == 0x11:   # 0x11 filler up to the 16-aligned records
                p += 1
            for k in range((so + ssize - p) // 0x40):
                r = d[p + 0x40 * k: p + 0x40 * (k + 1)]
                pos = struct.unpack_from('<3f', r, 0x20)
                rot = [x / 8192.0 for x in struct.unpack_from('<9h', r, 0x2C)]
                n = struct.unpack_from('<h', r, 0x3E)[0]
                name, model = infos[n] if 0 <= n < len(infos) else ('?%d' % n, 0)
                inst.append((name, pos, rot, model))
        out.append((infos, inst))
    return out


if __name__ == '__main__':
    d = open(sys.argv[1], 'rb').read()
    secs = sections(d)
    print('%d sections, %d instances' % (len(secs), sum(len(s[1]) for s in secs)))
    for infos, inst in secs:
        for name, pos, rot, model in inst:
            if any(k.upper() in name.upper() for k in sys.argv[2:]):
                print('%-36s pos %8.1f %8.1f %6.1f  x axis %5.2f %5.2f' % (name, pos[0], pos[1], pos[2], rot[0], rot[1]))
