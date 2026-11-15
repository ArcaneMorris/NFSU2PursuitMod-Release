"""Speaker check for the chatter table: which of the chosen clips are Sgt. Cross or the helicopter crew.

Voiceprints (SpeechBrain ECAPA speaker embeddings) of every clip in tools/out/speech_all (the banks the mod uses)
are compared with reference voices: Cross's own banks and the helicopter banks (tools/out/speech_ref).
Writes speakers.tsv: clip, similarity to Cross, similarity to the helicopter crew.
Run with the venv in ~/Tools/whisper-venv (speechbrain, torch).
"""
import glob, os, wave
import numpy as np
import torch
from scipy.signal import resample_poly
from speechbrain.inference.speaker import EncoderClassifier

here = os.path.dirname(os.path.abspath(__file__))
out_dir = os.path.join(here, '..', 'out')
CROSS_BANKS = {193, 196, 236, 395, 548, 556}             # Cross's own lines ("This is Cross / 5-1 ...")
HELI_BANKS = {254, 256, 257, 258, 259, 260, 261, 262, 263, 264, 444}   # helicopter crew

enc = EncoderClassifier.from_hparams(source='speechbrain/spkrec-ecapa-voxceleb',
                                     savedir=os.path.join(here, '..', 'out', 'ecapa'), run_opts={'device': 'cpu'})


def embed(path):
    w = wave.open(path)
    a = np.frombuffer(w.readframes(w.getnframes()), dtype='<i2').astype(np.float32) / 32768
    a = resample_poly(a, 2, 3)   # 24 -> 16 kHz
    with torch.no_grad():
        e = enc.encode_batch(torch.from_numpy(a)[None])[0, 0].numpy()
    return e / np.linalg.norm(e)


def bank(path):
    return int(os.path.basename(path)[1:4])


refs = sorted(glob.glob(os.path.join(out_dir, 'speech_ref', '*.wav')))
used = sorted(glob.glob(os.path.join(out_dir, 'speech_all', '*.wav')))
cache = os.path.join(out_dir, 'voiceprints.npz')
if os.path.exists(cache):
    z = np.load(cache)
    E = dict(zip(z['names'], z['emb']))
else:
    E = {os.path.basename(p)[:-4] + ('r' if 'speech_ref' in p else ''): embed(p) for p in refs + used}
    np.savez(cache, names=np.array(list(E)), emb=np.array(list(E.values())))
cross = np.array([E[os.path.basename(p)[:-4] + 'r'] for p in refs if bank(p) in CROSS_BANKS])
heli = np.array([E[os.path.basename(p)[:-4] + 'r'] for p in refs if bank(p) in HELI_BANKS])
print('references: %d Cross, %d helicopter' % (len(cross), len(heli)))
# leave-one-out spread inside each reference set, for picking the cut-off
for name, r in (('cross', cross), ('heli', heli)):
    s = r @ r.T
    np.fill_diagonal(s, np.nan)
    top = np.sort(np.nan_to_num(s, nan=-1), axis=1)[:, -5:].mean(axis=1)
    print(name, 'self top-5 similarity: min %.2f p10 %.2f median %.2f' % (top.min(), np.percentile(top, 10), np.median(top)))

with open(os.path.join(here, 'speakers.tsv'), 'w') as f:
    for p in used:
        e = E[os.path.basename(p)[:-4]]
        c = np.sort(cross @ e)[-5:].mean()   # mean of the 5 closest reference clips
        h = np.sort(heli @ e)[-5:].mean()
        f.write('%s\t%.3f\t%.3f\n' % (os.path.basename(p)[:-4], c, h))
print('done')

# Voice clusters (average-linkage, cosine distance 0.55) over the used clips plus Cross's reference clips: every used
# clip that shares a cluster with any of Cross's own lines is his -> cross_clips.txt (make_banks.py leaves them out).
from scipy.cluster.hierarchy import linkage, fcluster
names = [n for n in E if not (n.endswith('r') and bank(n) in HELI_BANKS)]
lab = fcluster(linkage(np.array([E[n] for n in names]), 'average', metric='cosine'), 0.55, 'distance')
cross_clusters = {l for n, l in zip(names, lab) if n.endswith('r') and bank(n) in CROSS_BANKS}
cross_clips = sorted(n for n, l in zip(names, lab) if not n.endswith('r') and l in cross_clusters)
open(os.path.join(here, 'cross_clips.txt'), 'w').write('\n'.join(cross_clips) + '\n')
print('%d clips in Cross\'s voice' % len(cross_clips))
