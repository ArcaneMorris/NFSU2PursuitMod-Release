# Per class program of an ABKC bank: which Csis members reach a sample player's pitch (type 0) / volume (2) / pan (3).
# Validates the instance layout: every F1B block must have count (+0xE) == (size-0x1C)/12 and sane type bytes.
import sys, struct, re, capstone
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
TY = {0:'PITCH',1:'t1',2:'VOL',3:'PAN'}
def off(op, reg='esi'):
    m = re.search(r'\[' + reg + r'(?: ([+-]) (0x[0-9a-f]+|\d+))?\]', op)
    return None if not m else (int(m.group(2),0)*(1 if m.group(1)=='+' else -1) if m.group(2) else 0)
def analyse(path):
    d = open(path,'rb').read(); hdr = struct.unpack_from('<I', d, 0x18)[0]
    names = [m.group().decode() for m in re.finditer(rb'[A-Za-z_][A-Za-z0-9_]{4,}', d[struct.unpack_from('<I',d,0x38)[0]:])]
    print('=====', path, 'ids', names[:8])
    for m in re.finditer(rb'\x56\x8b\x74\x24\x08', d[:hdr]):
        p = m.start()
        recs = [o for o in range(0x5c, p, 4) if struct.unpack_from('<I', d, o)[0] == p]
        if not recs: continue
        T, size = struct.unpack_from('<2I', d, recs[-1]+4)
        esi = 0; blocks = [[0,None]]; edges = []; src = None
        for ins in md.disasm(d[p:hdr], p):
            mn, op = ins.mnemonic, ins.op_str
            if mn == 'ret': break
            if mn == 'add' and op.startswith('esi, '):
                esi += int(op.split(', ')[1],0)
                if blocks[-1][0] != esi: blocks.append([esi,None])
            elif mn == 'call':
                blocks[-1][1] = struct.unpack_from('<i', d, ins.address+1)[0]; src = ('blk', esi)
            elif mn == 'mov' and op.startswith('eax, dword ptr [esi'): src = ('loc', esi+off(op))
            elif mn == 'mov' and op.startswith('dword ptr [esi') and op.endswith(', eax'):
                edges.append((src, esi+off(op.split(',')[0])))
            elif 'eax' in op.split(',')[0] and mn not in ('push','cmp','test'): src = ('blk', esi)
        ends = [b[0] for b in blocks[1:]] + [blocks[-1][0]+0x40]
        blk = [(b[0],e,b[1]) for b,e in zip(blocks, ends)]
        def find(a):
            for b in blk:
                if b[0] <= a < b[1]: return b
        pl = [b for b in blk if b[2] == 0x1B]
        def ok(s): return sum(1 for b in pl if d[T+s+b[0]+0xE]*12+0x1C == b[1]-b[0])
        s = max(range(-0x40,0x44,4), key=ok) if pl else 0
        print(' program 0x%X template 0x%X size 0x%X shift %+#x: %d/%d players valid' % (p, T, size, s, ok(s), len(pl)))
        mb = [b for b in blk if b[2] == 1]
        if not mb: print('  no F01 member block'); continue
        base = mb[0][0] + 0x14; mend = mb[0][1]
        outs = {}
        for sr, dst in edges: outs.setdefault(sr, []).append(dst)
        res = {}
        for sr in [k for k in outs if k[0]=='loc' and base <= k[1] < mend]:
            seen, st, hit = set(), [(x,(sr,)) for x in outs[sr]], set()
            while st:
                a, _ = st.pop(); b = find(a)
                if not b: continue
                if b[2] == 0x1B:
                    k = a-b[0]
                    if k == 0x18: hit.add('state')
                    elif k == 0x14: hit.add('sample')
                    elif k >= 0x1C and (k-0x1C)%12 == 8: hit.add(TY.get(d[T+s+b[0]+k-8], 't%d'%d[T+s+b[0]+k-8]))
                    continue
                if b in seen: continue
                seen.add(b); st += [(x,_) for x in outs.get(('blk',b[0]),[])]
            res[sr[1]-base] = sorted(hit)
        for k in range(0, mend-base, 4):
            print('   data+0x%02X default %-7d -> %s' % (k, struct.unpack_from('<i', d, T+s+base+k)[0], res.get(k, 'not read')))
for f in sys.argv[1:]:
    try: analyse(f)
    except Exception as e: print(f, 'ERR', repr(e))
