"""usage: transcribe.py [shard nshards [clip dir under tools/out] [output prefix] [model]]
Transcribes decoded MW speech clips (tools/out/speech/*.wav) with faster-whisper (venv in ~/Tools/whisper-venv) -> transcripts.tsv"""
import glob, os, sys, wave
import numpy as np
from scipy.signal import resample_poly
from faster_whisper import WhisperModel

here = os.path.dirname(os.path.abspath(__file__))
src = os.path.join(here, '..', 'out', sys.argv[3] if len(sys.argv) > 3 else 'speech')
prefix = sys.argv[4] if len(sys.argv) > 4 else 'transcripts'
shard, nshards = (int(sys.argv[1]), int(sys.argv[2])) if len(sys.argv) > 2 else (0, 1)
dst = os.path.join(here, prefix + ('.tsv' if nshards == 1 else '_%d.tsv' % shard))
asr = WhisperModel(sys.argv[5] if len(sys.argv) > 5 else 'small.en', device='cpu', compute_type='int8', cpu_threads=2)
done = set()
for p in glob.glob(os.path.join(here, prefix + '*.tsv')):
    done |= {l.split('\t')[0] for l in open(p, encoding='utf-8')}
out = open(dst, 'a', encoding='utf-8')
for k, f in enumerate(sorted(glob.glob(os.path.join(src, '*.wav')))):
    if k % nshards != shard: continue
    name = os.path.basename(f)[:-4]
    if name in done: continue
    w = wave.open(f)
    a = np.frombuffer(w.readframes(w.getnframes()), dtype='<i2').astype(np.float32) / 32768
    a = resample_poly(a, 2, 3)  # 24 kHz -> 16 kHz
    t = ' '.join(x.text.strip() for x in asr.transcribe(a, language='en', beam_size=1, vad_filter=False)[0])
    out.write('%s\t%.2f\t%s\n' % (name, w.getnframes() / w.getframerate(), t)); out.flush()
    print(name, t, flush=True)
