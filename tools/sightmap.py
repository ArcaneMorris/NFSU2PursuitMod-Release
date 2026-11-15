"""Offline check of the mod's line-of-sight model (roads::LineClear): renders the "open" road corridor around a point
and the sight lines from the log's "sight:" entries, so it can be compared with U2's minimap.

usage: python sightmap.py <RoutesFreeRoam.bin> <NFSU2Pursuit.log> <out.png> [cx cy radius halfWidth]
"""
import re
import struct
import sys

import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

sys.path.insert(0, __file__.rsplit('\\', 1)[0].rsplit('/', 1)[0])
from roads import read_banks


def load(path):
    banks, _ = read_banks(path)
    pos, segs = [], []
    for b in banks:
        start = len(pos)
        for e in b['nodes']:
            x, y = struct.unpack_from('<2f', e)
            z = struct.unpack_from('<h', e, 0x12)[0] / 8.0
            pos.append((x, y, z))
        segs += [(i, i + 1) for i in range(start, len(pos) - 1)]
    return np.array(pos), segs


def main():
    routes, log, out = sys.argv[1:4]
    pos, segs = load(routes)
    events = []
    for line in open(log, encoding='latin1'):
        m = re.search(r'sight: unit (\d+) (SEES you|lost you) at (\d+) m \(cop (\S+) (\S+) (\S+), you (\S+) (\S+) (\S+)\)', line)
        if m:
            events.append((m.group(2) == 'SEES you',) + tuple(float(m.group(i)) for i in range(4, 10)))
    if len(sys.argv) > 6:
        cx, cy, r = map(float, sys.argv[4:7])
    elif events:
        cx, cy, r = events[-1][4], events[-1][5], 300.0
    else:
        cx, cy, r = 0.0, 0.0, 400.0
    hw = float(sys.argv[7]) if len(sys.argv) > 7 else 16.0
    # distance-to-road raster (2D only)
    step = 2.0
    xs = np.arange(cx - r, cx + r, step)
    ys = np.arange(cy - r, cy + r, step)
    X, Y = np.meshgrid(xs, ys)
    D = np.full(X.shape, 1e9)
    for a, b in segs:
        ax, ay = pos[a][:2]
        bx, by = pos[b][:2]
        if max(ax, bx) < cx - r - hw or min(ax, bx) > cx + r + hw or max(ay, by) < cy - r - hw or min(ay, by) > cy + r + hw:
            continue
        ex, ey = bx - ax, by - ay
        l2 = ex * ex + ey * ey or 1.0
        t = np.clip(((X - ax) * ex + (Y - ay) * ey) / l2, 0, 1)
        D = np.minimum(D, np.hypot(X - (ax + ex * t), Y - (ay + ey * t)))
    plt.figure(figsize=(9, 9))
    plt.imshow(D <= hw, origin='lower', extent=(xs[0], xs[-1], ys[0], ys[-1]), cmap='Greys', alpha=0.35)
    for sees, x0, y0, _, x1, y1, _ in events:
        plt.plot([x0, x1], [y0, y1], color='green' if sees else 'red', lw=1.5)
        plt.plot([x0], [y0], 'bo', ms=4)
        plt.plot([x1], [y1], 'k^', ms=5)
    plt.xlim(xs[0], xs[-1]); plt.ylim(ys[0], ys[-1])
    plt.title('grey = open road corridor (%.0f m); green = cop sees you, red = blocked' % hw)
    plt.savefig(out, dpi=80)


if __name__ == '__main__':
    main()
