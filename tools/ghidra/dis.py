# dis.py <exe> start end [grep]: capstone disassembly of a VA range
import struct, sys, capstone
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3C)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
secs = [struct.unpack_from('<IIII', d, pe + 24 + opt + i * 40 + 8) for i in range(nsec)]
def off(va):
    r = va - base
    for vs, va_, rs, ro in secs:
        if va_ <= r < va_ + rs: return ro + r - va_
s, e = int(sys.argv[2], 0), int(sys.argv[3], 0)
g = sys.argv[4] if len(sys.argv) > 4 else None
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
o = off(s)
for i in md.disasm(d[o:o + e - s], s):
    t = f'{i.address:08x}  {i.mnemonic} {i.op_str}'
    if not g or g in t: print(t)
