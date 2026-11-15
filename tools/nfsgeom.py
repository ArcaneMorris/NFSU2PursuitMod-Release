"""Readers for Black Box NFS car geometry (U2 and MW share the chunk format; see NOTES.md)."""
import re
import struct


def bhash(s):
    h = 0xFFFFFFFF
    for ch in s.encode('latin1'):
        h = (h * 33 + ch) & 0xFFFFFFFF
    return h


def chunks(d, o, end):
    while o + 8 <= end:
        cid, sz = struct.unpack_from('<II', d, o)
        yield o, cid, sz
        o += 8 + sz


def data_start(d, o, sz, align):
    """First payload byte of a chunk whose payload is padded with 0x11 up to `align`."""
    p = o + 8
    while p < o + 8 + sz and (p % align) != 0 and d[p] == 0x11:
        p += 1
    return p


class Material:
    pass


class Solid:
    def __init__(self):
        self.name = ''
        self.header = b''
        self.textures = []      # texture name hashes
        self.lightmats = []     # light material hashes
        self.markers = b''      # raw 0x13401A payload (U2 style, 16-aligned)
        self.materials = []
        self.streams = []       # raw vertex buffers
        self.indices = b''
        self.transform = None


def read_mw(path):
    d = open(path, 'rb').read()
    out = []
    for o, cid, sz in chunks(d, 0, len(d)):
        if cid != 0x80134000:
            continue
        for o2, c2, s2 in chunks(d, o + 8, o + 8 + sz):
            if c2 != 0x80134010:
                continue
            s = Solid()
            for o3, c3, s3 in chunks(d, o2 + 8, o2 + 8 + s2):
                if c3 == 0x134011:
                    p = data_start(d, o3, s3, 16)
                    s.header = d[p:p + 0xA0]
                    s.name = d[p + 0xA0:o3 + 8 + s3].split(b'\0')[0].decode('latin1')
                    s.transform = struct.unpack_from('<16f', d, p + 0x40)
                elif c3 == 0x134012:
                    s.textures = [struct.unpack_from('<I', d, o3 + 8 + 8 * i)[0] for i in range(s3 // 8)]
                elif c3 == 0x134013:
                    s.lightmats = [struct.unpack_from('<I', d, o3 + 8 + 8 * i)[0] for i in range(s3 // 8)]
                elif c3 == 0x13401A:
                    p = data_start(d, o3, s3, 16)
                    s.markers = d[p:o3 + 8 + s3]
                elif c3 == 0x80134100:
                    names = []
                    for o4, c4, s4 in chunks(d, o3 + 8, o3 + 8 + s3):
                        if c4 == 0x134b01:
                            p = data_start(d, o4, s4, 0x80)
                            s.streams.append(d[p:o4 + 8 + s4])
                        elif c4 == 0x134b02:
                            p = data_start(d, o4, s4, 16)
                            n = (o4 + 8 + s4 - p) // 0x68
                            stream, last = 0, None
                            for i in range(n):
                                g = p + 0x68 * i
                                m = Material()
                                m.bmin = struct.unpack_from('<3f', d, g)
                                m.bmax = struct.unpack_from('<3f', d, g + 12)
                                m.diffuse, m.normal, m.height, m.specular, m.opacity, m.lightmat = d[g + 0x18:g + 0x1E]
                                m.effect, _, m.flags, m.nverts, m.ntris = struct.unpack_from('<IIIII', d, g + 0x30)
                                if i and m.effect != last:
                                    stream += 1
                                last = m.effect
                                m.stream = stream
                                s.materials.append(m)
                        elif c4 == 0x134b03:
                            p = data_start(d, o4, s4, 16)
                            s.indices = d[p:o4 + 8 + s4]
                        elif c4 == 0x134c02 and s4:
                            names.append(d[o4 + 8:o4 + 8 + s4].split(b'\0')[0].decode('latin1'))
                    for m, nm in zip(s.materials, names):
                        m.name = nm
            out.append(s)
    return out
