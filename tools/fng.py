"""FEng screen packages (.fng) as used by NFS Underground 2 and Most Wanted.

Package: 'FEng' magic, then tagged chunks (4-char tag + u32 size). Containers end their tag in 0xCC or
0xEA: 'Res\\xCC' (resource names 'RsNm' + requests 'RsRq'), 'Obj\\xCC' (button map + one 'FOb\\xEA' per
object). An object holds 'ObjD' (2-char tagged fields: tag, u16 size, data) and 'Scrp' (animation
scripts, 2-char tagged fields too).

usage: python fng.py dump <bundle> <package name> [filter]
"""
import struct
import sys

import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))


def find_package(bundle_bytes, name):
    """(chunk payload) of the 0x30203 chunk holding package `name`; compressed (JDLZ) packages are expanded."""
    import re
    import jdlz
    for m in re.finditer(rb'JDLZ', bundle_bytes):
        head = jdlz.decompress(bundle_bytes[m.start():m.start() + 16 + struct.unpack_from('<I', bundle_bytes, m.start() + 12)[0]])
        if name.encode() in head[:400]:
            return head
    i = bundle_bytes.find(name.encode())
    o = 0
    while o < len(bundle_bytes) - 8:
        cid, sz = struct.unpack_from('<II', bundle_bytes, o)
        if o <= i < o + 8 + sz:
            return bundle_bytes[o + 8:o + 8 + sz]
        o += 8 + sz
    raise KeyError(name)


def chunks(seg, o, end):
    while o + 8 <= end:
        tag = seg[o:o + 4]
        sz = struct.unpack_from('<I', seg, o + 4)[0]
        if not all(32 <= c < 127 for c in tag[:3]) or o + 8 + sz > end:
            return
        yield tag, o + 8, sz
        o += 8 + sz


def fields(data):
    o = 0
    while o + 4 <= len(data):
        tag = data[o:o + 2].decode('latin1')
        sz = struct.unpack_from('<H', data, o + 2)[0]
        yield tag, data[o + 4:o + 4 + sz]
        o += 4 + sz


def objects(seg):
    """Yield (ObjD bytes, [Scrp bytes], [MsgR bytes]) for every object of the package."""
    start = seg.find(b'PkHd')
    for tag, o, sz in chunks(seg, start, len(seg)):
        if tag == b'Obj\xcc':
            for t2, o2, s2 in chunks(seg, o, o + sz):
                if t2 == b'FOb\xea':
                    objd, scr, msg = b'', [], []
                    for t3, o3, s3 in chunks(seg, o2, o2 + s2):
                        if t3 == b'ObjD':
                            objd = seg[o3:o3 + s3]
                        elif t3 == b'Scrp':
                            scr.append(seg[o3:o3 + s3])
                        elif t3 == b'MsgR':
                            msg.append(seg[o3:o3 + s3])
                    yield objd, scr, msg


def resource_names(seg):
    start = seg.find(b'PkHd')
    for tag, o, sz in chunks(seg, start, len(seg)):
        if tag == b'Res\xcc':
            for t2, o2, s2 in chunks(seg, o, o + sz):
                if t2 == b'RsNm':
                    return seg[o2:o2 + s2]
    return b''


if __name__ == '__main__':
    bundle, pkg = sys.argv[2], sys.argv[3]
    flt = sys.argv[4] if len(sys.argv) > 4 else None
    seg = find_package(open(bundle, 'rb').read(), pkg)
    from collections import Counter
    tags = Counter()
    for objd, scr, msg in objects(seg):
        fl = list(fields(objd))
        for t, v in fl:
            tags[(t, len(v))] += 1
    print(sorted(tags.items()))
