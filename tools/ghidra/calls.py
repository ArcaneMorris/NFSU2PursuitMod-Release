# calls.py <exe> <decomp.c> 0xADDR...: E8/E9 rel32 callers of each address, with the enclosing decompiled function
import struct, sys, bisect, re
d = open(sys.argv[1], 'rb').read()
pe = struct.unpack_from('<I', d, 0x3C)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]; opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
vs, va, rs, ro = struct.unpack_from('<IIII', d, pe + 24 + opt + 8)  # .text first
starts = sorted(int(m, 16) for m in re.findall(r'^// ==== ([0-9a-f]{8})', open(sys.argv[2], encoding='latin-1').read(), re.M))
t = d[ro:ro + rs]
for a in sys.argv[3:]:
    tgt = int(a, 0); print(f'== {tgt:08X}')
    for i in range(len(t) - 5):
        if t[i] in (0xE8, 0xE9):
            src = base + va + i
            if src + 5 + struct.unpack_from('<i', t, i + 1)[0] == tgt:
                k = bisect.bisect_right(starts, src) - 1
                print(f'  {src:08X} {"call" if t[i]==0xE8 else "jmp "} in {starts[k]:08X}' if k >= 0 else f'  {src:08X}')
