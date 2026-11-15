"""Dump classes/collections from NFS Most Wanted's GLOBAL/attributes.bin to JSON.

usage: python dump_vault.py <attributes.bin> <out.json> [class names...]
Names come from strings in the file itself plus Attribulator's hashes.txt (tools/ext).
"""
import json
import os
import struct
import sys

from vlt import hash32

HERE = os.path.dirname(os.path.abspath(__file__))


def load_names(blob):
    import re
    names = {}
    for m in re.finditer(rb'[\x20-\x7e]{2,}', blob):
        s = m.group().decode('latin1')
        names[hash32(s)] = s
    path = os.path.join(HERE, 'ext', 'speed_hashes.txt')
    if os.path.exists(path):
        for line in open(path, encoding='latin1'):
            s = line.rstrip('\r\n')
            if s:
                names[hash32(s)] = s
    return names


class Vault:
    def __init__(self, path):
        self.d = open(path, 'rb').read()
        d = self.d
        assert d[:4] == b'VPAK'
        _, _, _, _, self.binSize, self.vltSize, self.binOff, self.vltOff, _ = struct.unpack_from('<9I', d, 4)
        self.names = load_names(d)
        self.chunks = {}
        off = self.vltOff
        while off < self.vltOff + self.vltSize:
            tag, size = d[off:off + 4][::-1].decode(), struct.unpack_from('<I', d, off + 4)[0]
            self.chunks[tag] = (off, size)
            off += size
        o, s = self.chunks['PtrN']
        self.fix = {}
        for i in range((s - 8) // 12):
            fo, ty, ix, dst = struct.unpack_from('<IHHI', d, o + 8 + 12 * i)
            self.fix[fo] = (ty, ix, dst)
        o, s = self.chunks['ExpN']
        n = struct.unpack_from('<I', d, o + 8)[0]
        self.exports = [struct.unpack_from('<5I', d, o + 12 + 20 * i) for i in range(n)]
        self.classes, self.collections = {}, {}
        for key, typ, _, size, off in self.exports:
            if typ == hash32('Attrib::ClassLoadData'):
                self.classes[key] = self._class(off)
            elif typ == hash32('Attrib::CollectionLoadData'):
                c = self._collection(off)
                self.collections[(c['class'], c['key'])] = c

    def name(self, h):
        return self.names.get(h, '0x%08x' % h)

    def ptr(self, vltOffset):
        """Resolve a pointer slot in the vlt to an absolute file offset (bin data)."""
        ty, ix, dst = self.fix[vltOffset]
        return self.binOff + dst if ix == 1 else self.vltOff + dst

    def u32(self, o): return struct.unpack_from('<I', self.d, o)[0]

    def _class(self, off):
        d, base = self.d, self.vltOff + off
        key, ncol, nfields, _, layoutSize, _, nbase = struct.unpack_from('<7I', d, base)
        defs = self.ptr(off + 12)
        fields = {}
        for i in range(nfields):
            k, t, o, sz, mx, fl, al = struct.unpack_from('<IIHHHBB', d, defs + 16 * i)
            fields[k] = dict(key=k, name=self.name(k), type=self.name(t), offset=o, size=sz, max=mx, flags=fl)
        return dict(key=key, name=self.name(key), fields=fields, layoutSize=layoutSize)

    def _collection(self, off):
        d, base = self.d, self.vltOff + off
        key, cls, parent, reserve, _, nent, ntypes = struct.unpack_from('<7I', d, base)
        layout = self.ptr(off + 0x1C) if (off + 0x1C) in self.fix else None
        types = list(struct.unpack_from('<%dI' % ntypes, d, base + 0x20))
        eo = 0x20 + 4 * ntypes
        entries = []
        for i in range(nent):
            k, v, tix, fl = struct.unpack_from('<IIHH', d, base + eo + 12 * i)
            slot = off + eo + 12 * i + 4
            entries.append(dict(key=k, raw=v, type=self.name(types[tix]) if tix < len(types) else '?', flags=fl,
                                ptr=self.ptr(slot) if slot in self.fix else None))
        return dict(key=key, name=self.name(key), class_=cls, **{'class': cls}, parent=parent, layout=layout, entries=entries)

    # ---- values --------------------------------------------------------------------------
    def scalar(self, typ, o, size):
        d = self.d
        if typ == 'EA::Reflection::Float': return round(struct.unpack_from('<f', d, o)[0], 4)
        if typ == 'EA::Reflection::Int32': return struct.unpack_from('<i', d, o)[0]
        if typ == 'EA::Reflection::UInt32': return struct.unpack_from('<I', d, o)[0]
        if typ == 'EA::Reflection::Int8': return struct.unpack_from('<b', d, o)[0]
        if typ == 'EA::Reflection::UInt8': return d[o]
        if typ == 'EA::Reflection::Bool': return bool(d[o])
        if typ == 'CopCountRecord':
            # two unknown hashes, the pvehicle collection key, padding, count, chance (%)
            _, _, vehicle, _, count, chance = struct.unpack_from('<IIIIii', d, o)
            return dict(cop=self.name(vehicle), count=count, chance=chance)
        if typ == 'CopFormationRecord':
            ftype, dur, freq = struct.unpack_from('<Iff', d, o)  # 1 PIT, 2 BOX_IN, 3 ROLLING_BLOCK, 4 FOLLOW, 6 HERD
            return dict(formation=ftype, duration=round(dur, 3), frequency=round(freq, 3))
        if typ == 'Attrib::RefSpec':
            cls, col, _ = struct.unpack_from('<III', d, o)
            return '%s/%s' % (self.name(cls), self.name(col))
        return d[o:o + size].hex()

    def array(self, typ, o, elem):
        alloc, count, esize, _ = struct.unpack_from('<HHHH', self.d, o)
        esize = esize or elem
        return [self.scalar(typ, o + 8 + i * esize, esize) for i in range(count)]

    def values(self, c):
        cls = self.classes[c['class']]
        out = {}
        if c['parent']:
            p = self.collections.get((c['class'], c['parent']))
            if p: out.update(self.values(p))
        for f in cls['fields'].values():
            if f['flags'] & 2 and c['layout'] is not None:  # stored in the collection's layout block
                o = c['layout'] + f['offset']
                out[f['name']] = self.array(f['type'], o, f['size']) if f['flags'] & 1 else self.scalar(f['type'], o, f['size'])
        for e in c['entries']:
            f = cls['fields'].get(e['key'])
            if not f: continue
            if e['flags'] & 0x20:  # inline value
                out[f['name']] = self.scalar(f['type'], 0, 0) if False else self._inline(f['type'], e['raw'])
            elif e['ptr'] is not None:
                out[f['name']] = self.array(f['type'], e['ptr'], f['size']) if f['flags'] & 1 else self.scalar(f['type'], e['ptr'], f['size'])
        return out

    def _inline(self, typ, raw):
        b = struct.pack('<I', raw)
        if typ == 'EA::Reflection::Float': return round(struct.unpack('<f', b)[0], 4)
        if typ in ('EA::Reflection::Int8',): return struct.unpack('<b', b[:1])[0]
        if typ in ('EA::Reflection::UInt8', 'EA::Reflection::Bool'): return b[0]
        if typ == 'EA::Reflection::Int32': return struct.unpack('<i', b)[0]
        return raw


def main():
    v = Vault(sys.argv[1])
    wanted = set(sys.argv[3:]) or None
    out = {}
    for (ck, kk), c in sorted(v.collections.items(), key=lambda x: (v.name(x[0][0]), v.name(x[0][1]))):
        cname = v.name(ck)
        if wanted and cname not in wanted: continue
        out.setdefault(cname, {})[c['name']] = dict(parent=v.name(c['parent']) if c['parent'] else None, values=v.values(c))
    json.dump(out, open(sys.argv[2], 'w'), indent=1)
    print('classes:', ', '.join(sorted(v.name(k) for k in v.classes)))
    for cname, cols in out.items():
        print(cname, len(cols), 'collections')


if __name__ == '__main__':
    main()
