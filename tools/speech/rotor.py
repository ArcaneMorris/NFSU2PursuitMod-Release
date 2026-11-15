"""Helicopter detector for MW speech clips. MW's helicopter lines are recorded over rotor noise; ground units talk
over sirens and engines, so a loud background alone isn't enough. This compares the *shape* of each clip's
background (log spectrum of its quietest 50 ms frames, level removed) with the helicopter banks' backgrounds.
Writes rotor.tsv: clip, folder, background level (dB), voice-to-background (dB), similarity to rotor background.
"""
import glob, os, wave
import numpy as np

here = os.path.dirname(os.path.abspath(__file__))
out_dir = os.path.join(here, '..', 'out')
SR = 24000
HELI_BANKS = {254, 256, 257, 258, 259, 260, 261, 262, 263, 264, 444}
N = 1024                      # 43 ms frames
edges = np.geomspace(150, 8000, 25)
freqs = np.fft.rfftfreq(N, 1 / SR)
bins = [(freqs >= lo) & (freqs < hi) for lo, hi in zip(edges[:-1], edges[1:])]


def features(path):
    w = wave.open(path)
    a = np.frombuffer(w.readframes(w.getnframes()), dtype='<i2').astype(np.float64) / 32768
    n = len(a) // N
    if n < 8:
        return None
    fr = a[: n * N].reshape(n, N) * np.hanning(N)
    p = np.abs(np.fft.rfft(fr, axis=1)) ** 2
    bands = np.stack([p[:, b].mean(axis=1) for b in bins], axis=1) + 1e-12
    level = 10 * np.log10(bands.sum(axis=1))
    quiet = level <= np.percentile(level, 25)
    shape = 10 * np.log10(bands[quiet].mean(axis=0))
    shape -= shape.mean()
    return np.percentile(level, 20), np.percentile(level, 95) - np.percentile(level, 20), shape


rows = []
for sub in ('speech_ref', 'speech_all'):
    for p in sorted(glob.glob(os.path.join(out_dir, sub, '*.wav'))):
        f = features(p)
        if f: rows.append((os.path.basename(p)[:-4], sub, f[0], f[1], f[2]))
ref = np.array([r[4] for r in rows if r[1] == 'speech_ref' and int(r[0][1:4]) in HELI_BANKS])
centre = ref.mean(axis=0)
with open(os.path.join(here, 'rotor.tsv'), 'w') as fo:
    for name, sub, fl, snr, shape in rows:
        d = np.sqrt(((shape - centre) ** 2).mean())    # dB RMS difference from the rotor background
        fo.write('%s\t%s\t%.1f\t%.1f\t%.2f\n' % (name, sub, fl, snr, d))
print('done')
