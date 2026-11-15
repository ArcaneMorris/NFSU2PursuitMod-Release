# Dump a game's light-flare type table: per type two layer pointers, each layer =
# {min size, max size, R, G, B, A, ?, ?, size clamp lo, size clamp hi, texture slot} (floats; slot int).
import os, struct, sys
import pefile
exe, table, n = sys.argv[1], int(sys.argv[2], 0), int(sys.argv[3])
pe = pefile.PE(exe, fast_load=True)
def rd(a, size):
    rva = a - pe.OPTIONAL_HEADER.ImageBase
    for s in pe.sections:
        if s.VirtualAddress <= rva < s.VirtualAddress + max(s.Misc_VirtualSize, s.SizeOfRawData):
            d = s.get_data()
            o = rva - s.VirtualAddress
            return d[o:o + size] if o + size <= len(d) else None
for t in range(n):
    ptrs = struct.unpack('<2I', rd(table + t * 8, 8))
    out = []
    for p in ptrs:
        if not p: out.append('-'); continue
        b = rd(p, 44)
        if b is None: out.append('%X(bss)' % p); continue
        f = struct.unpack('<10f', b[:40]); slot = struct.unpack_from('<i', b, 40)[0]
        out.append('%X: size %.2f-%.2f rgba %.0f %.0f %.0f %.0f | %.2f %.2f clamp %.2f-%.2f tex %d' % ((p,) + f + (slot,)))
    print(t, ' || '.join(out))
