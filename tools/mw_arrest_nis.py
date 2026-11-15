"""List MW NISAudio arrest/ending rows (NIS_Select_End, bank 0x4023) and print per-channel RMS per second of chosen rows.
Usage: python -I tools/mw_arrest_nis.py <MW root> <repo tools dir> [row ...]
"""
import struct, sys, math, wave
from pathlib import Path
sys.path.insert(0, sys.argv[2])
import ea_audio
mw = Path(sys.argv[1]) / 'SOUND/STREAMS'
idx = (mw / 'NISAudio.idx').read_bytes(); d = (mw / 'NISAudio.big').read_bytes()
END = {1:'M01',2:'M04',4:'M06',8:'M14',16:'M16',32:'M19',64:'M23',128:'F02',256:'F06',512:'F07',1024:'F14',2048:'F23',
       4096:'E3',8192:'opm',16384:'F18',32768:'M07',65536:'generic',131072:'end01',262144:'end02',524288:'end03',1048576:'end04'}
key, size, at, base = struct.unpack_from('<4I', idx, 0x58 + 16*2)
bank = idx[at:at+size]; assert bank[:2] == b'\x23\x40'
def hdr(o):
    hs = struct.unpack_from('<I', d, o+4)[0]; p = o+16 if d[o+8:o+12]==b'GSTR' else o+12; f={}
    while p < o+hs:
        t=d[p]; p+=1
        if t==0xFF: break
        if t in (0xFC,0xFD,0xFE): continue
        n=d[p]; p+=1; f[t]=int.from_bytes(d[p:p+n],'big'); p+=n
    return f, o+hs
def decode(o):
    f, b = hdr(o); ch=f.get(0x82,1); tot=f[0x85]; rate=f[0x84]
    pcm=[[] for _ in range(ch)]; st=[[0,0] for _ in range(ch)]
    while True:
        tag=d[b:b+4]; sz=struct.unpack_from('<I',d,b+4)[0]
        if tag==b'SCDl':
            n=struct.unpack_from('<I',d,b+8)[0]; offs=struct.unpack_from('<%dI'%ch,d,b+12); base_=b+12+4*ch
            for c in range(ch):
                end = base_+offs[c+1] if c+1<ch else b+sz
                out=[]; ea_audio.decode_eaxa_v2_frames(d, base_+offs[c], end, st[c], out); pcm[c]+=out[:n]
        elif tag==b'SCEl': break
        b+=sz
    return rate, ch, [x[:tot] for x in pcm]
rows=[]
for k in range(bank[5]):
    r = bank[12+5*k:17+5*k]
    rows.append((k, END.get(1<<r[2], r[2]), r[3], {0:'Complete',1:'Start',2:'End'}[r[4]], base + int.from_bytes(r[:2],'big')*2048))
for k,sc,tr,se,o in rows:
    f,_=hdr(o); print(k, sc, 'track', tr, se, hex(o), d[o:o+4], 'ch', f.get(0x82), '%.2f s' % (f[0x85]/f[0x84]))
for want in sys.argv[3:]:
    k,sc,tr,se,o = rows[int(want)]
    rate,ch,pcm = decode(o)
    print('== row', k, sc, se, 'rate', rate, 'ch', ch, 'len %.2f s' % (len(pcm[0])/rate))
    for s in range(0, len(pcm[0])//rate + 1):
        seg=[c[s*rate:(s+1)*rate] for c in pcm]
        print('  t=%2d s  ' % s + ' '.join('%5d' % int(math.sqrt(sum(x*x for x in c)/max(1,len(c)))) for c in seg))
