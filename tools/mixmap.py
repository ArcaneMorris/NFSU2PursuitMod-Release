# MW dynamic mixer map dump (NF3 / NF14): parses SOUND\MixMaps\MAPOUTPUT.mxb with the layout of the MW decompilation
# (nfsmw Dynamic_Mixer/NFSMixMap.cpp CalcAllocationParams, NFSMixerDefines.hpp) and names its parts from MAPOUTPUT.dyn
# (the design file: names in the same order). Prints every event control, then for each mixer trigger given, the
# volume master channels (type 0) its events reach, summed in dB along sub-channel inputs as MixMasterChannels does.
#   python -I tools/mixmap.py "<MW dir>\SOUND\MixMaps\MAPOUTPUT" 60000008 40000041
# Triggers: 0x40000041 = SFX_Common input 1 (pursuit-start camera MMiscSound(1)), 0x60000008 = SFXCTL_MasterVol input 8
# (SND_PURSUITBREAKER = Speedbreaker). Input ids: top nibble 3 = sub channel (state byte, index), A/B = event control,
# 9 = 3D control, others = curve controls. Channel types (MIXCHID >> 24 & 0xF): 0 volume, 1 pitch, 2 filter.
import re
import struct
import sys

base = sys.argv[1]
mxb = open(base + '.mxb', 'rb').read()
import os
dyn = open(base + '.dyn', 'rb').read() if os.path.exists(base + '.dyn') else b''   # U2 ships no .dyn: unnamed
I = lambda o: struct.unpack_from('<i', mxb, o)[0]
U = lambda o: struct.unpack_from('<I', mxb, o)[0]
mixmap_id, nstates, state_table, _ = struct.unpack_from('<4i', mxb, 0)   # stMixMapHeader

names, st, sec = {}, None, None
for m in re.finditer(rb'[ -~]{2,}', dyn):
    s = m.group().decode()
    if s.startswith('eMM_'):
        st = s
    elif s.startswith('---'):
        sec = s.strip('-')
    else:
        names.setdefault((st, sec), []).append(s)
statenames = list(dict.fromkeys(k[0] for k in names if k[0]))
sname = lambda n: statenames[n] if n < len(statenames) else 'state%d' % n

EV, SUB, MST = {}, {}, {}
for n in range(nstates):
    off = I(state_table + 4 * n)
    if off == -1:
        continue
    h = struct.unpack_from('<8i', mxb, off)   # stMixMapStateHdr
    if h[6] != -1:                            # OffsetEventCtlData: stMixEventHdr + stMixEvtParams (+ scale ids)
        e = off + h[6]
        p = e + 16
        for k in range(I(e)):
            evt, sw, trig, p0, p1, p2 = struct.unpack_from('<6I', mxb, p)
            nsc = (sw >> 16) & 0xF
            rec = dyn.find(struct.pack('<6I', evt, sw, trig, p0, p1, p2))   # .dyn: the same params, then name[32]
            nm = dyn[rec + 24:rec + 56].split(b'\0')[0].decode('latin1') if rec >= 0 else '?'
            EV[(n, evt & 0xFF)] = dict(id=evt, env=(evt >> 24) & 0xF, swing=struct.unpack('<h', struct.pack('<H', sw & 0xFFFF))[0],
                                       trig=trig, p=(p0, p1, p2), name=nm)
            p += 24 + 4 * nsc
    for ho, stride, secname, D in ((h[3], 2, 'SubChans', SUB), (h[4], 3, 'MsterChans', MST)):
        if ho == -1:
            continue
        lst, q = names.get((sname(n), secname), []), 0
        c = off + ho
        p = c + 16
        for k in range(I(c)):
            chid = U(p)
            ni = (chid >> 16) & 0xFF
            ins = [U(p + 4 * stride + 4 * j) for j in range(ni)]
            p += 4 * stride + 4 * ni
            D[(n, chid & 0xFF)] = dict(id=chid, type=(chid >> 24) & 0xF, ins=ins, name=lst[q] if q < len(lst) else '?')
            q += 1 + ni

stage = lambda v: '%.0f ms %s' % ((v & 0xFFF) * 16.66667, ['DWN_EQPWR', 'UP_EQPWR', 'DWN_EQPWR_SQ', 'UP_EQPWR_SQ', 'DWN_ONE_MIN_EQPWR',
                                                         'UP_ONE_MIN_EQPWR', 'DWN_ONE_MIN_EQPWR_SQ', 'UP_ONE_MIN_EQPWR_SQ',
                                                         'DWN_LINEAR', 'UP_LINEAR', '?', '?', '?', '?', '?', '?'][(v >> 12) & 0xF])
print('EVENT CONTROLS (state, index: name, envelope 0 AR / 1 ASR / 2 ATR, swing, trigger, stages)')
for (n, i), e in sorted(EV.items()):
    print('  %s %2d %-30s env %d %+7.2f dB trig %08x | %s | %d ms | %s' % (
        sname(n), i, e['name'], e['env'], e['swing'] / 100, e['trig'], stage(e['p'][0]), (e['p'][1] & 0xFFF) * 16.66667, stage(e['p'][2])))


def reach(ins, trigs, seen=()):
    total, parts = 0, []
    for x in ins:
        top, s, i = x >> 28, (x >> 16) & 0xFF, x & 0xFF
        if top in (0xA, 0xB) and (s, i) in EV and EV[(s, i)]['trig'] in trigs:
            total += EV[(s, i)]['swing']
            parts.append('"%s" %+.2f' % (EV[(s, i)]['name'], EV[(s, i)]['swing'] / 100))
        elif top == 3 and (s, i) in SUB and (s, i) not in seen:
            t, p = reach(SUB[(s, i)]['ins'], trigs, seen + ((s, i),))
            total += t
            if p:
                parts.append('[%s: %s]' % (SUB[(s, i)]['name'], ', '.join(p)))
    return total, parts


for t in sys.argv[2:]:
    trig = int(t, 16)
    print('\nTRIGGER %08x: volume master channels reached (dB at full)' % trig)
    for (n, i), ch in sorted(MST.items()):
        if ch['type'] != 0:
            continue
        total, parts = reach(ch['ins'], (trig,))
        if total:
            print('  %-16s %-28s %+7.2f  %s' % (sname(n), ch['name'], total / 100, ' '.join(parts)))
    for (n, i), ch in sorted(MST.items()):
        if ch['type'] == 0:
            continue
        total, parts = reach(ch['ins'], (trig,))
        if total:
            print('  (%s %s: %s channel %+7.2f  %s)' % (sname(n), ch['name'], 'pitch' if ch['type'] == 1 else 'filter',
                                                         total / 100, ' '.join(parts)))
