# dw.py <exe> 0xVA...: every file location (as VA) holding each dword
import struct, sys
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3C)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
secs = [struct.unpack_from('<IIII', d, pe + 24 + opt + i * 40 + 8) for i in range(nsec)]
for a in sys.argv[2:]:
    b = struct.pack('<I', int(a, 0)); i = d.find(b); out = []
    while i >= 0:
        for vs, va, rs, ro in secs:
            if ro <= i < ro + rs: out.append(hex(base + va + i - ro))
        i = d.find(b, i + 1)
    print(a, out)
