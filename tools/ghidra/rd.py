# rd.py <exe> 0xVA[:f|i|h|s] ... : read a float (default) / int / short / string at each VA
import struct, sys
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3C)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
secs = [struct.unpack_from('<IIII', d, pe + 24 + opt + i * 40 + 8) for i in range(nsec)]
def off(va):
    r = va - base
    for vs, va_, rs, ro in secs:
        if va_ <= r < va_ + max(vs, rs):
            return ro + r - va_ if r - va_ < rs else None
    return None
for a in sys.argv[2:]:
    k = a.split(':'); v = int(k[0], 0); t = k[1] if len(k) > 1 else 'f'; o = off(v)
    if o is None: print(f'{v:08X}: bss/none'); continue
    if t == 'f': print(f'{v:08X}: {struct.unpack_from("<f", d, o)[0]!r}  ({struct.unpack_from("<I", d, o)[0]:08X})')
    elif t == 'd': print(f'{v:08X}: {struct.unpack_from("<d", d, o)[0]!r}')
    elif t == 'i': print(f'{v:08X}: {struct.unpack_from("<i", d, o)[0]}')
    elif t == 'h': print(f'{v:08X}: {struct.unpack_from("<h", d, o)[0]}')
    elif t == 's': print(f'{v:08X}: {d[o:o+64].split(bytes(1))[0]!r}')
