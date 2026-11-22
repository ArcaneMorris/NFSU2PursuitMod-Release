"""EA audio from Need for Speed: Most Wanted: ABKC/BNKl sound banks and SCHl streams, EA-XA v2 ADPCM.

usage: python ea_audio.py bank <file.abk> <out dir>      -> one WAV per sound in the bank
       python ea_audio.py siren <MW root> <out dir>      -> the five siren loops the mod plays
       python ea_audio.py sirentable <MW root>           -> src/mw_siren.h (the siren module's DISTANCE table)
"""
import os
import struct
import sys
import wave

# EA-XA predictor pairs (coef1, coef2), indexed by the frame header's high nibble
EA_XA_COEFS = ((0, 0), (240, 0), (460, -208), (392, -220))


def parse_pt(d, o):
    """Parse an EA 'PT\\0\\0' patch header at o. Returns (fields dict, end offset)."""
    assert d[o:o + 4] == b'PT\0\0', 'no PT header at %#x' % o
    o += 4
    f = {}
    while True:
        tag = d[o]
        o += 1
        if tag == 0xFF:
            break
        if tag in (0xFC, 0xFD, 0xFE):      # sub-header markers carry no value
            continue
        n = d[o]
        o += 1
        f[tag] = int.from_bytes(d[o:o + n], 'big') if n else 0
        o += n
    return f, o


def decode_eaxa_v2(d, o, nsamples, channels=1):
    """Mono EA-XA v2: 0x0F-byte frames of 28 samples, or 0x3D-byte raw PCM frames (header 0xEE)."""
    assert channels == 1
    out = []
    h1 = h2 = 0
    while len(out) < nsamples:
        info = d[o]
        if info == 0xEE:
            h1, h2 = struct.unpack_from('>hh', d, o + 1)
            out += struct.unpack_from('>28h', d, o + 5)
            o += 0x3D
            continue
        c1, c2 = EA_XA_COEFS[info >> 4]
        shift = (info & 0x0F) + 8
        for i in range(28):
            b = d[o + 1 + i // 2]
            nib = (b >> 4) if i % 2 == 0 else (b & 0x0F)
            s = ((nib << 28) - ((nib & 8) << 29)) >> shift          # signed nibble in the top bits
            s = (s + c1 * h1 + c2 * h2) >> 8
            s = max(-32768, min(32767, s))
            out.append(s)
            h2, h1 = h1, s
        o += 0x0F
    return out[:nsamples]


def decode_eaxa_v2_frames(d, o, end, state, out):
    """Decode mono EA-XA v2 frames from d[o:end] (state = [hist1, hist2]) appending to out."""
    h1, h2 = state
    while o < end:
        info = d[o]
        if info == 0xEE:
            h1, h2 = struct.unpack_from('>hh', d, o + 1)
            out += struct.unpack_from('>28h', d, o + 5)
            o += 0x3D
            continue
        c1, c2 = EA_XA_COEFS[info >> 4]
        shift = (info & 0x0F) + 8
        for i in range(28):
            b = d[o + 1 + i // 2]
            nib = (b >> 4) if i % 2 == 0 else (b & 0x0F)
            s = ((nib << 28) - ((nib & 8) << 29)) >> shift
            s = (s + c1 * h1 + c2 * h2) >> 8
            s = max(-32768, min(32767, s))
            out.append(s)
            h2, h1 = h1, s
        o += 0x0F
    state[0], state[1] = h1, h2


def read_schl(d, o):
    """Decode one SCHl stream (GSTR/PT header, SCCl, SCDl blocks with big-endian sample count and
    per-channel offsets, SCEl). Returns (rate, channels, [per-channel sample lists], end offset)."""
    assert d[o:o + 4] == b'SCHl'
    hsize = struct.unpack_from('<I', d, o + 4)[0]
    p = o + 8 + 8 if d[o + 8:o + 12] == b'GSTR' else o + 8 + 4
    f = {}
    while p < o + hsize:
        t = d[p]; p += 1
        if t == 0xFF:
            break
        if t in (0xFC, 0xFD, 0xFE):
            continue
        n = d[p]; p += 1
        f[t] = int.from_bytes(d[p:p + n], 'big'); p += n
    rate, ch, total = f.get(0x84, 22050), f.get(0x82, 1), f.get(0x85, 0)
    pcm = [[] for _ in range(ch)]
    states = [[0, 0] for _ in range(ch)]
    b = o + hsize
    while b + 8 <= len(d):
        tag, size = d[b:b + 4], struct.unpack_from('<I', d, b + 4)[0]
        if tag == b'SCDl':
            n = struct.unpack_from('>I', d, b + 8)[0]
            offs = struct.unpack_from('>%dI' % ch, d, b + 12)
            base = b + 12 + 4 * ch
            for c in range(ch):
                end = base + offs[c + 1] if c + 1 < ch else b + size
                out = []
                decode_eaxa_v2_frames(d, base + offs[c], end, states[c], out)
                pcm[c] += out[:n]
        elif tag == b'SCEl':
            b += size
            break
        b += size
    return rate, ch, [x[:total] for x in pcm], b


def write_wav(path, samples, rate, channels=1):
    with wave.open(path, 'wb') as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(struct.pack('<%dh' % len(samples), *samples))


def read_bank(path):
    """Sounds of an ABKC bank's embedded BNKl: list of dicts (index, rate, samples, loop, pcm)."""
    d = open(path, 'rb').read()
    b = d.find(b'BNKl')
    assert b >= 0, 'no BNKl in bank'
    count = struct.unpack_from('<H', d, b + 6)[0]
    sounds = []
    for i in range(count):
        rel = struct.unpack_from('<I', d, b + 0x14 + 4 * i)[0]  # offset table at +0x14, entry-relative
        if not rel:
            continue
        pt = b + 0x14 + 4 * i + rel
        f, end = parse_pt(d, pt)
        rate = f.get(0x84, 22050)
        n = f.get(0x85, 0)
        codec = f.get(0xA0, 0x0A)            # v2 PC default: EA-XA
        data = b + f[0x88] if 0x88 in f else end      # BNKl v5: sample data offsets are bank-relative
        pcm = decode_eaxa_v2(d, data, n) if codec == 0x0A else None
        sounds.append({'index': i, 'rate': rate, 'samples': n, 'loop': (f.get(0x86), f.get(0x87)),
                       'codec': codec, 'fields': f, 'pcm': pcm, 'data': data})
    return sounds


# SIREN_MB.abk sound index -> file the mod loads (identified by their spectrograms: 1/2 yelp, 3/4 wail,
# the second of each pair being the distant recording; 5 is the short 'phaser' burst, the bank's only other sound, which
# the mod loops for SIREN_SCREAM)
SIREN_FILES = {1: 'siren_yelp.wav', 2: 'siren_yelp_far.wav', 3: 'siren_wail.wav', 4: 'siren_wail_far.wav',
               5: 'siren_scream.wav'}


def siren_table(mw):
    """The COP_SIREN AEMS module's only 200-entry table in SIREN_MB.abk: header {type 4, count 200, 0, range 0x400 (=
    Csis::SIREN SetDISTANCE's clamp), float}, then 200 Q15 ints (0x8098 at DISTANCE 0 down to 0x99 near 0x400)."""
    d = open(os.path.join(mw, 'SOUND', 'IG_GLOBAL', 'SIREN_MB.abk'), 'rb').read()
    o = d.find(struct.pack('<HHII', 4, 200, 0, 0x400))
    assert o >= 0 and d.find(struct.pack('<HHII', 4, 200, 0, 0x400), o + 1) < 0, 'table not found once'
    return o, struct.unpack_from('<200I', d, o + 16)


def main():
    if sys.argv[1] == 'siren':
        mw, out = sys.argv[2], sys.argv[3]
        os.makedirs(out, exist_ok=True)
        for s in read_bank(os.path.join(mw, 'SOUND', 'IG_GLOBAL', 'SIREN_MB.abk')):
            if s['index'] in SIREN_FILES:
                write_wav(os.path.join(out, SIREN_FILES[s['index']]), s['pcm'], s['rate'])
                print('wrote', SIREN_FILES[s['index']], '%.2f s' % (s['samples'] / s['rate']))
        return
    if sys.argv[1] == 'sirentable':
        o, v = siren_table(sys.argv[2])
        lines = ['// Generated by tools/ea_audio.py sirentable from MW SOUND/IG_GLOBAL/SIREN_MB.abk (+0x%X). Do not edit.' % o,
                 "// The COP_SIREN AEMS module's 200-entry table over Csis::SIREN DISTANCE 0..0x400 (DistanceToView x 12.8:",
                 "// 0..80 m), Q15 (0x8000 = 1). The mod uses it as the close recording's gain (siren.cpp).",
                 '#pragma once', '', 'namespace mwsiren {', '', 'const int kDistanceTable[200] = {']
        for i in range(0, 200, 16):
            lines.append('    ' + ', '.join('0x%X' % x for x in v[i:i + 16]) + ',')
        lines += ['};', '', '}  // namespace mwsiren', '']
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'mw_siren.h')
        open(path, 'w', newline='\n').write('\n'.join(lines))
        print('wrote', os.path.normpath(path))
        return
    if sys.argv[1] == 'bank':
        src, out = sys.argv[2], sys.argv[3]
        os.makedirs(out, exist_ok=True)
        base = os.path.splitext(os.path.basename(src))[0]
        for s in read_bank(src):
            if s['pcm'] is None:
                print('sound %d: codec %#x not supported' % (s['index'], s['codec']))
                continue
            p = os.path.join(out, '%s_%02d.wav' % (base, s['index']))
            write_wav(p, s['pcm'], s['rate'])
            peak = max(abs(x) for x in s['pcm'])
            rms = (sum(x * x for x in s['pcm']) / max(1, len(s['pcm']))) ** 0.5
            print('sound %d: %d Hz, %.2f s, loop %s, data @%#x, peak %d, rms %.0f -> %s' % (
                s['index'], s['rate'], s['samples'] / s['rate'], s['loop'], s['data'], peak, rms, p))


if __name__ == '__main__':
    main()
