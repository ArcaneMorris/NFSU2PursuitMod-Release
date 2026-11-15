"""Dump the solids of a U2 car GEOMETRY.BIN: name, transform, textures, light materials, groups, vertex bounds."""
import struct
import sys


def walk(d, o, end, depth, out):
    while o + 8 <= end:
        cid, sz = struct.unpack_from('<II', d, o)
        out.append((depth, cid, o + 8, sz))
        if cid & 0x80000000:
            walk(d, o + 8, o + 8 + sz, depth + 1, out)
        o += 8 + sz


def main(path, want=None):
    d = open(path, 'rb').read()
    ch = []
    walk(d, 0, len(d), 0, ch)
    for i, (dep, cid, o, sz) in enumerate(ch):
        if cid != 0x80134010:
            continue
        sub = [c for c in ch[i + 1:] if c[2] < o + sz]
        get = {c[1]: c for c in sub}
        h = get[0x134011]
        name = d[h[2] + 0xA4:h[2] + 0xA4 + 0x1C].split(b'\0')[0].decode()
        if want and want not in name:
            continue
        m = struct.unpack_from('<16f', d, h[2] + 0x40)
        print('==', name, 'translation', ['%.3f' % x for x in m[12:15]], 'scale diag', ['%.3f' % m[k] for k in (0, 5, 10)])
        t = get.get(0x134012)
        texs = [struct.unpack_from('<I', d, t[2] + 8 * k)[0] for k in range(t[3] // 8)] if t else []
        lm = get.get(0x134013)
        print('   textures', ['%08X' % x for x in texs])
        if lm:
            print('   lightmats raw', d[lm[2]:lm[2] + min(lm[3], 64)].hex())
        g = get.get(0x134b02)
        if g:
            for k in range(g[3] // 60):
                f = struct.unpack_from('<3fI3fIIIIIIII', d, g[2] + 60 * k)
                print('   group bmin %s bmax %s count %d tex %d lm %d st %d fl %#x' % (
                    ['%.2f' % x for x in f[0:3]], ['%.2f' % x for x in f[4:7]], f[3], f[7], f[8], f[13], f[14]))
        v = get.get(0x134b01)
        if v:
            # vertices start after alignment padding (0x11 bytes) at a 0x80 boundary
            s = v[2]
            while d[s] == 0x11:
                s += 1
            n = (v[2] + v[3] - s) // 36
            xs = [struct.unpack_from('<3f', d, s + 36 * k) for k in range(n)]
            lo = [min(p[a] for p in xs) for a in range(3)]
            hi = [max(p[a] for p in xs) for a in range(3)]
            print('   %d verts, bounds %s .. %s' % (n, ['%.3f' % x for x in lo], ['%.3f' % x for x in hi]))


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else None)
