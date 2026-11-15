# refs.py <exe> <decomp.c> 0xADDR... : every .text occurrence of each dword, with the enclosing decompiled function
import struct, sys, bisect, re
exe, dec = sys.argv[1], sys.argv[2]
d = open(exe, 'rb').read()
pe = struct.unpack_from('<I', d, 0x3C)[0]
nsec = struct.unpack_from('<H', d, pe + 6)[0]
opt = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + opt + i * 40
    name = d[o:o + 8].rstrip(b'\0'); vs, va, rs, ro = struct.unpack_from('<IIII', d, o + 8)
    secs.append((name, va, vs, ro, rs))
starts = sorted(int(m, 16) for m in re.findall(r'^// ==== ([0-9a-f]{8})', open(dec, encoding='latin-1').read(), re.M))
for a in sys.argv[3:]:
    v = int(a, 0); pat = struct.pack('<I', v)
    print(f'== {v:08X}')
    for name, va, vs, ro, rs in secs:
        if name != b'.text': continue
        blob = d[ro:ro + rs]; i = blob.find(pat)
        while i >= 0:
            addr = base + va + i
            k = bisect.bisect_right(starts, addr) - 1
            print(f'  {addr:08X}  in {starts[k]:08X}' if k >= 0 else f'  {addr:08X}')
            i = blob.find(pat, i + 1)
