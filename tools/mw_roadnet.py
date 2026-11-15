"""MW's road network (WRoadNetwork) from TRACKS\\L2RA.BUN: resource 'RNgp' (loader speed.exe 0x789980) =
RNhd header (u16 profiles, nodes, segments, ?, roads) followed by RNnd nodes (0x20), RNpf profiles (0x40),
RNrd roads (8), RNsg segments (0x16), each block 16-byte aligned.
  python mw_roadnet.py <L2RA.BUN> [stats]"""
import struct
import sys

LEN = 1000.0 / 65535      # segment length unit, speed.exe [0x9B3A14] (0x88D560)
CTRL = 500.0 / 65535      # Bezier control length unit, [0x9B3950] / [0x8EB344]
LANE = 100.0 / 8191       # lane offset/width unit, [0x9B3A68] (0x88D520)


def align(n):
    return (n + 15) & ~15


def load(path):
    d = open(path, 'rb').read()
    # resource table entries: tag, u32 (type | size << 8), u32 count, u32 offset; the counts locate the header block
    def entry(tag):
        i = d.find(tag)
        assert i >= 0, tag
        return struct.unpack_from('<III', d, i + 4)
    nn, np_, nr, ns = (entry(t)[1] for t in (b'dnNR', b'fpNR', b'drNR', b'gsNR'))
    p = d.find(struct.pack('<3H', np_, nn, ns))
    assert p >= 0, 'header not found'
    nx, nr2 = struct.unpack_from('<2H', d, p + 6)
    assert nr2 == nr
    hdr = (p, np_, nn, ns, nx, nr)
    p, np_, nn, ns, nx, nr = hdr
    q = align(p + 14)
    nodes = []
    for k in range(nn):
        e = q + k * 0x20
        x, y, z = struct.unpack_from('<3f', d, e)
        idx, prof, cnt = struct.unpack_from('<hhB', d, e + 12)
        segs = struct.unpack_from('<7H', d, e + 0x12)[:cnt]
        nodes.append({'pos': (x, y, z), 'idx': idx, 'prof': prof, 'segs': segs})
    q = align(q + nn * 0x20)
    profiles = []
    for k in range(np_):
        e = q + k * 0x40
        n, n1 = d[e], d[e + 1]
        lanes = []
        for l in range(n):
            v = struct.unpack_from('<I', d, e + 4 + 4 * l)[0]
            off = struct.unpack_from('<i', d, e + 4 + 4 * l)[0] >> 18
            w = ((v << 14) & 0xFFFFFFFF)
            w = (struct.unpack('<i', struct.pack('<I', w))[0]) >> 18
            lanes.append({'type': v & 15, 'width': w * LANE, 'offset': off * LANE})
        profiles.append({'n': n, 'n1': n1, 'lanes': lanes})
    q = align(q + np_ * 0x40)
    roads = [struct.unpack_from('<HHBBh', d, q + k * 8) for k in range(nr)]
    q = align(q + nr * 8)
    segs = []
    for k in range(ns):
        e = q + k * 0x16
        n0, n1, ln, road, idx, fl, c0, c1 = struct.unpack_from('<HHHhhHHH', d, e)
        d0 = struct.unpack_from('<3b', d, e + 0x10)
        d1 = struct.unpack_from('<3b', d, e + 0x13)
        segs.append({'n': (n0, n1), 'len': ln * LEN, 'road': road, 'idx': idx, 'flags': fl,
                     'c1': tuple(v / 127.0 * c0 * CTRL for v in d0), 'c0': tuple(v / 127.0 * c1 * CTRL for v in d1), 'd1': d0, 'd0': d1})
    return nodes, profiles, roads, segs


if __name__ == '__main__':
    import collections
    import math
    nodes, profiles, roads, segs = load(sys.argv[1])
    print(len(nodes), 'nodes', len(profiles), 'profiles', len(roads), 'roads', len(segs), 'segments')
    assert all(s['idx'] == k for k, s in enumerate(segs)) and all(n['idx'] == k for k, n in enumerate(nodes))
    print('segments per node', sorted(collections.Counter(len(n['segs']) for n in nodes).items()))
    print('flags', collections.Counter(s['flags'] for s in segs).most_common(20))
    con = [s for s in segs if s['flags'] & 1]
    print('connectors', len(con), 'curved', sum(1 for s in segs if s['flags'] & 0x100),
          'curved connectors', sum(1 for s in con if s['flags'] & 0x100))
    L = sorted(s['len'] for s in segs if not s['flags'] & 1)
    print('road seg length median %.1f p10 %.1f p90 %.1f' % (L[len(L) // 2], L[len(L) // 10], L[9 * len(L) // 10]))
    L = sorted(s['len'] for s in con)
    print('connector length median %.1f p10 %.1f p90 %.1f' % (L[len(L) // 2], L[len(L) // 10], L[9 * len(L) // 10]))
    # how nodes mix road segments and connectors
    mix = collections.Counter()
    for n in nodes:
        r = sum(1 for s in n['segs'] if not segs[s]['flags'] & 1)
        mix[(r, len(n['segs']) - r)] += 1
    print('node (road segs, connectors)', sorted(mix.items(), key=lambda kv: -kv[1])[:12])
    print('profile lane counts', collections.Counter((p['n'], p['n1']) for p in profiles).most_common(10))
    print('lane types', collections.Counter(l['type'] for p in profiles for l in p['lanes']).most_common())
    print('profile 0', profiles[0])
    print('nodes with profile', sum(1 for n in nodes if n['prof'] >= 0))
    # straightness of curved control vectors vs chord
    s = next(s for s in con if s['flags'] & 0x100)
    a, b = nodes[s['n'][0]]['pos'], nodes[s['n'][1]]['pos']
    print('curved connector', s, a, b)
    print('road 0..3', roads[:4])
