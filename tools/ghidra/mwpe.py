"""Small read-only lookups in MW's speed.exe (or U2's) for research. Run with `python -I` (stdlib + nothing else).

usage: python -I tools/ghidra/mwpe.py <exe> <command> [args]
  f   VA...           float and int at each VA            (constants, e.g. f 0x890DBC)
  s   VA...           C string at each VA                 (e.g. a pointer table's names)
  vt  VA [n]          n dwords from a vtable              (vt 0x892770 81: IPursuit)
  ref STRING...       the string's VA and every dword that points at it (static registrations, pushes)
  hash NAME...        bStringHash (h = -1; h*33 + c) and where that dword occurs
Disassembly: copy dis.py to a scratch name (it shadows the stdlib `dis`) and run it with `python -I`.
"""
import struct
import sys

d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3C)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
secs = [struct.unpack_from('<IIII', d, pe + 24 + opt + i * 40 + 8) for i in range(nsec)]


def off(va):
    for _, rva, size, raw in secs:
        if base + rva <= va < base + rva + size:
            return raw + va - base - rva
    return None


def va_of(o):
    for _, rva, size, raw in secs:
        if raw <= o < raw + size:
            return base + rva + o - raw
    return None


def occurrences(blob):
    out, k = [], d.find(blob)
    while k >= 0:
        out.append(hex(va_of(k) or 0))
        k = d.find(blob, k + 1)
    return out


def bhash(s):
    h = 0xFFFFFFFF
    for c in s.encode():
        h = (h * 33 + c) & 0xFFFFFFFF
    return h


cmd, args = sys.argv[2], sys.argv[3:]
if cmd == 'f':
    for a in args:
        o = off(int(a, 0))
        print(a, struct.unpack_from('<f', d, o)[0], struct.unpack_from('<i', d, o)[0]) if o is not None else print(a, 'not mapped')
elif cmd == 's':
    for a in args:
        o = off(int(a, 0))
        print(a, repr(d[o:d.index(b'\0', o)].decode('latin1')) if o is not None else 'not mapped')
elif cmd == 'vt':
    va, n = int(args[0], 0), int(args[1], 0) if len(args) > 1 else 16
    print(' '.join('+%x:%08x' % (k * 4, struct.unpack_from('<I', d, off(va) + k * 4)[0]) for k in range(n)))
elif cmd == 'ref':
    for s in args:
        k = d.find(s.encode() + b'\0')
        while k > 0 and d[k - 1] != 0:
            k = d.find(s.encode() + b'\0', k + 1)
        sva = va_of(k)
        print(s, hex(sva), occurrences(struct.pack('<I', sva))[:12])
elif cmd == 'hash':
    for s in args:
        h = bhash(s)
        print(s, '%08X' % h, occurrences(struct.pack('<I', h))[:12])
else:
    raise SystemExit(__doc__)
