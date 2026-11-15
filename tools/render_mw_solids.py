"""NF11 reference renders: list_mw_solids.py <STREAML2RA.BUN> <regex> <out.pkl>, then render_mw_solids.py <pkl> <out.png> NAME..."""
import sys, pickle, struct
import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from mpl_toolkits.mplot3d.art3d import Poly3DCollection
import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nfsgeom

hits = pickle.load(open(sys.argv[1], 'rb'))
want = sys.argv[3:]
out = sys.argv[2]


def mesh(s):
    tris, cols = [], []
    idx = struct.unpack('<%dH' % (len(s.indices) // 2), s.indices)
    ip = 0
    voff = {}
    for m in s.materials:
        st = s.streams[min(m.stream, len(s.streams) - 1)]
        tot = sum(x.nverts for x in s.materials if x.stream == m.stream)
        stride = len(st) // max(tot, 1)
        base = voff.get(m.stream, 0)
        n = m.ntris * 3
        for t in range(m.ntris):
            a, b, c = idx[ip + 3 * t: ip + 3 * t + 3]
            pts = []
            ok = True
            for v in (a, b, c):
                o = v * stride
                if o + 12 > len(st): ok = False; break
                pts.append(struct.unpack_from('<3f', st, o))
            if ok: tris.append(pts)
        ip += n
        voff[m.stream] = base + m.nverts
    return np.array(tris)


views = [(20, -60), (20, 30), (60, -45)]
names = [n for n in want]
fig = plt.figure(figsize=(6 * len(views), 6 * len(names)))
k = 1
for name in names:
    s = next(x for x in hits if x.name == name)
    T = mesh(s)
    print(name, T.shape, 'stride', [len(st) // max(1, sum(m.nverts for m in s.materials if m.stream == i)) for i, st in enumerate(s.streams)])
    lo, hi = T.reshape(-1, 3).min(0), T.reshape(-1, 3).max(0)
    print('  size m', hi - lo)
    n = np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0])
    n /= np.linalg.norm(n, axis=1, keepdims=True) + 1e-9
    light = np.array([0.4, -0.5, 0.75]); light /= np.linalg.norm(light)
    shade = 0.35 + 0.65 * np.abs(n @ light)
    for el, az in views:
        ax = fig.add_subplot(len(names), len(views), k, projection='3d'); k += 1
        pc = Poly3DCollection(T, facecolors=np.c_[shade * 0.75, shade * 0.72, shade * 0.65], edgecolors=(0, 0, 0, 0.15), linewidths=0.2)
        ax.add_collection3d(pc)
        c = (lo + hi) / 2; r = (hi - lo).max() / 2
        ax.set_xlim(c[0] - r, c[0] + r); ax.set_ylim(c[1] - r, c[1] + r); ax.set_zlim(c[2] - r, c[2] + r)
        ax.view_init(el, az); ax.set_axis_off()
        ax.set_title('%s  (%.0f x %.0f x %.0f m)' % (name, *(hi - lo)), fontsize=9)
plt.tight_layout()
plt.savefig(out, dpi=90)
