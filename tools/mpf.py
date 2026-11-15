"""EA PathFinder v5 interactive music map (.mpf) as used by Need for Speed: Most Wanted.

Layout from xan1242's MPFmaster (PathFinderStructs.h, MIT): a 0x48-byte header with counts and
section offsets; nodes (each = one audio segment of the .mus plus conditional branches to other
nodes); events (lists of 12-byte actions: conditions, set value, branch to node...); named variables.
MSVC bit-fields: the first declared field takes the lowest bits.
"""
import struct
import sys


def bits(v, lo, n):
    x = (v >> lo) & ((1 << n) - 1)
    return x


def sbits(v, lo, n):
    x = bits(v, lo, n)
    return x - (1 << n) if x & (1 << (n - 1)) else x


class Mpf:
    def __init__(self, path):
        d = self.d = open(path, 'rb').read()
        assert d[:4] == b'xDFP' and d[4] == 5, 'not a PathFinder v5 file'
        (self.numtracks, self.numsections, self.numevents, self.numrouters, self.numvars,
         self.numnodes) = struct.unpack_from('<BBBBBH', d, 0x0D)
        (self.o_nodeoffsets, self.o_nodedata, self.o_eventoffsets, self.o_eventdata, self.o_vars,
         self.o_routers, self.o_trackoffsets, self.o_trackinfos, self.o_samples,
         self.filelen) = struct.unpack_from('<10I', d, 0x14)
        self.vars = []
        for i in range(self.numvars):
            o = self.o_vars + 0x14 * i
            self.vars.append((d[o:o + 16].split(b'\0')[0].decode('latin1'), struct.unpack_from('<i', d, o + 16)[0]))
        n_samples = (self.filelen - self.o_samples) // 8
        self.samples = [struct.unpack_from('<II', d, self.o_samples + 8 * i) for i in range(n_samples)]
        self.nodes = [self._node(i) for i in range(self.numnodes)]
        self.events = [self._event(i) for i in range(self.numevents)]

    def _node(self, i):
        d = self.d
        off = struct.unpack_from('<H', d, self.o_nodeoffsets + 2 * i)[0] * 4   # absolute file offset / 4
        w0, w1, w2 = struct.unpack_from('<III', d, off)
        n = {
            'id': i, 'at': off,
            'sample': sbits(w0, 0, 16), 'track': bits(w0, 16, 5), 'section': bits(w0, 21, 6), 'repeat': sbits(w0, 27, 5),
            'router': bits(w1, 0, 12), 'numbranches': bits(w1, 12, 5), 'controller': bits(w1, 17, 3),
            'beats': bits(w1, 20, 4), 'bars': bits(w1, 24, 8),
            'part': bits(w2, 0, 16), 'synchevery': bits(w2, 16, 4), 'synchoffset': bits(w2, 20, 4),
            'notes': bits(w2, 24, 4), 'synch': bits(w2, 28, 2), 'channelbranching': bits(w2, 30, 1),
        }
        o = off + 12
        n['extra'] = struct.unpack_from('<I', d, o)[0]   # event id when sample == -3, else unused
        o += 4
        n['branches'] = [struct.unpack_from('<bbH', d, o + 4 * k) for k in range(n['numbranches'])]
        return n

    def _event(self, i):
        d = self.d
        off = struct.unpack_from('<H', d, self.o_eventoffsets + 2 * i)[0] * 4
        q, exp, last, w3, w4 = struct.unpack_from('<IIIII', d, off)
        e = {'id': bits(w3, 0, 24), 'numactions': bits(w3, 24, 8), 'priority': sbits(w4, 12, 4), 'at': off, 'actions': []}
        o = off + 0x14
        for k in range(e['numactions']):
            track, w1, act = struct.unpack_from('<iII', d, o + 12 * k)
            e['actions'].append({
                'track': track, 'section': sbits(w1, 0, 8), 'type': bits(w1, 8, 7), 'lt': bits(w1, 16, 2),
                'rt': bits(w1, 18, 2), 'assess': bits(w1, 20, 3), 'cmp': bits(w1, 23, 3), 'indent': bits(w1, 26, 3),
                'act': act})
        return e


ACTIONS = ['NONE', 'CONDITION', 'WAITTIME', 'WAITBEAT', 'BRANCHTO', 'FADE', 'DRYLEVELFADE', 'SFXFADE', 'SETVALUE',
           'EVENT', 'FILTER_ON', 'FILTER_OFF', 'FILTER_CLEAR', 'CALLBACK', 'CALC', 'PAUSE', 'LOADBANK', 'PITCHFADE',
           'STRETCHFADE']
SPECIAL = ['BAD', 'CONTROLLER', 'CURRENTNODE', 'CURRENTPART', 'CURRENTSECTION', 'EVENTEXPIRY', 'EVENTPRIORITY',
           'FXBUS', 'FXDRYLEVEL', 'FXSENDLEVEL', 'MAINVOICE', 'NEXTNODE', 'NOBRANCHING', 'NODEDURATION', 'PAUSE',
           'PITCHMULT', 'PLAYINGNODE', 'PLAYSTATUS', 'RANDOMSHORT', 'TIMENOW', 'TIMETONEXTBEAT', 'TIMETONEXTBAR',
           'TIMETONEXTNODE', 'VOLUME', 'TIMESTRETCH', 'BARDURATION', 'BEATDURATION', 'CURRENTCHANNELSET',
           'PLAYINGCHANNELSET']
CMP = ['?', '==', '!=', '>', '<', '>=', '<=']
ASSESS = ['', 'if', 'elif', 'else', 'endif']


def value(m, vtype, v):
    if vtype == 1:
        return SPECIAL[v] if 0 <= v < len(SPECIAL) else 'special%d' % v
    if vtype == 2:
        return m.vars[v][0] if 0 <= v < len(m.vars) else 'var%d' % v
    return str(v)


def action_text(m, a):
    t = ACTIONS[a['type']] if a['type'] < len(ACTIONS) else 'type%d' % a['type']
    v = a['act']
    if t == 'CONDITION':
        return '%s %s %s %s' % (ASSESS[a['assess']], value(m, a['lt'], sbits(v, 0, 16)), CMP[a['cmp']], value(m, a['rt'], sbits(v, 16, 16)))
    if t == 'SETVALUE':
        return 'set %s = %s' % (value(m, a['lt'], bits(v, 16, 8)), value(m, a['rt'], sbits(v, 0, 16)))
    if t == 'BRANCHTO':
        return 'branch to node %s (section %d%s)' % (value(m, a['rt'], sbits(v, 0, 16)), sbits(v, 16, 8), ', immediate' if bits(v, 24, 1) else '')
    if t == 'CALC':
        return 'calc op%d %s by %s' % (bits(v, 0, 8), value(m, a['lt'], bits(v, 24, 8)), value(m, a['rt'], sbits(v, 8, 16)))
    if t in ('WAITTIME', 'WAITBEAT'):
        return '%s %d ms (lowest %d)' % (t.lower(), bits(v, 0, 16), bits(v, 16, 16))
    if t in ('FADE', 'DRYLEVELFADE', 'SFXFADE'):
        return '%s target %d id %d dir %d dur %d' % (t.lower(), bits(v, 0, 8), bits(v, 8, 8), bits(v, 16, 4), bits(v, 20, 12))
    return '%s raw %08X' % (t, v)


def main():
    m = Mpf(sys.argv[1])
    print('tracks %d sections %d events %d routers %d vars %s nodes %d samples %d' % (
        m.numtracks, m.numsections, m.numevents, m.numrouters, m.vars, m.numnodes, len(m.samples)))
    import collections
    by_sec = collections.defaultdict(list)
    for n in m.nodes:
        by_sec[n['section']].append(n)
    for sec in sorted(by_sec):
        ns = by_sec[sec]
        smp = [n['sample'] for n in ns if 0 <= n['sample'] < len(m.samples)]
        dur = sum(m.samples[i][1] for i in set(smp)) / 1000
        print('section %d: %d nodes, %d distinct samples (%.0f s), parts %d..%d, controllers %s' % (
            sec, len(ns), len(set(smp)), dur, min(n['part'] for n in ns), max(n['part'] for n in ns),
            sorted(set(n['controller'] for n in ns))))
    if '-e' in sys.argv:
        for e in m.events:
            print('event %d id %d (%d actions)' % (m.events.index(e), e['id'], e['numactions']))
            for a in e['actions']:
                print('    ' + '  ' * a['indent'] + action_text(m, a) + '   [sec %d]' % a['section'])


if __name__ == '__main__':
    main()
