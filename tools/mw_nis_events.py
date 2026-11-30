"""B100: Most Wanted arrest scenes' event script (NIS bundle chunk 0x3B811): the cop car door events on their
timelines. Layout: entries {key "el"nnnn, flags, hash, offset from the entry} -> event list {count, 0, 0, 0}, then
count headers {event id, size, offset from the header to the data, 0}; timelines {hash, flags 0/1, count, length,
[flag 1: hash], count times, count list keys [flag 1: one more]}. Door event 0x3F56A04E (ENISCopCarDoors): {id, door
(0 front left, 1 front right, 2 rear right, 3 rear left), start amount, seconds, end amount}.

usage: python tools/mw_nis_events.py       (reads the sibling MW install; lists the scenes installed in U2/NIS)
"""
import glob, os, struct

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
MW = os.path.join(ROOT, "Need For Speed Most Wanted Black Edition")
U2 = os.path.join(ROOT, "Need for Speed - Underground 2")
DOORS = 0x3F56A04E


def chunk(d, want):
    o = 0
    while o + 8 <= len(d):
        cid, sz = struct.unpack_from("<II", d, o)
        if cid == want:
            return d[o + 8:o + 8 + sz]
        o += 8 + sz


def parse(b):
    n = len(b) // 4
    w = struct.unpack("<%dI" % n, b[:n * 4])
    f = lambda i: struct.unpack("<f", struct.pack("<I", w[i]))[0]
    lists = {}
    for i in range(n - 3):
        if w[i] >> 16 == 0x656C and (w[i] & 0xFFFF) < 64 and (w[i + 1] & 0xFF) == 3 and w[i] not in lists:
            t = (4 * i + w[i + 3]) // 4
            count, p, events = w[t], t + 4, []
            assert count < 32, (hex(w[i]), count)
            for k in range(count):                      # headers {id, size, offset from the header to the data, 0}
                ident, size, rel = w[p + 4 * k], w[p + 4 * k + 1], w[p + 4 * k + 2]
                q = p + 4 * k + rel // 4
                assert w[q] == ident, (hex(w[i]), k, hex(ident), hex(w[q]))
                events.append((ident, w[q:q + size // 4]))
            lists[w[i]] = events
    tracks = []
    for i in range(n - 5):                                   # {hash, flags, n, length, [flag 1: hash], times, lists}
        if w[i + 1] < 2 and 0 < w[i + 2] < 64 and w[i] >> 16 != 0x656C:
            c, s = w[i + 2], i + 4 + w[i + 1]
            if s + 2 * c <= n and all(w[s + c + k] in lists for k in range(c)):
                times = [f(s + k) for k in range(c)]
                if all(0 <= t < 60 for t in times) and times == sorted(times):
                    tracks.append((w[i], f(i + 3), [(times[k], w[s + c + k]) for k in range(c)]))
                    if w[i + 1] == 1 and s + 2 * c < n and w[s + 2 * c] in lists:
                        tracks.append((w[i] + 1, 0.0, [(-1.0, w[s + 2 * c])]))   # the extra list
    return w, lists, tracks


def door_events(scene):
    """[(time, door, start amount, seconds, end amount)] of an MW arrest scene (Scene_<scene>_BundleB.bun), time order.
    Only events placed on a timeline are kept (MW never fires the others)."""
    b = chunk(open(os.path.join(MW, "NIS", "Scene_%s_BundleB.bun" % scene), "rb").read(), 0x3B811)
    w, lists, tracks = parse(b)
    out = []
    for h, dur, items in tracks:
        for t, ref in items:
            for ident, data in lists[ref]:
                if ident == DOORS and t >= 0:
                    pos, length, end = (struct.unpack("<f", struct.pack("<I", v))[0] for v in data[2:5])
                    out.append((t, data[1], pos, length, end))
    return sorted(out, key=lambda e: e[0])


def main():
    for p in sorted(glob.glob(U2 + r"\NIS\Scene_Arrest*BundleB.bun")):
        name = os.path.basename(p)
        b = chunk(open(os.path.join(MW, "NIS", name), "rb").read(), 0x3B811)
        w, lists, tracks = parse(b)
        out = []
        unused = {k for k, e in lists.items() if any(x[0] == DOORS for x in e)}
        for h, dur, items in tracks:
            for t, ref in items:
                for ident, data in lists[ref]:
                    if ident == DOORS:
                        unused.discard(ref)
                        door = data[1]
                        pos, length, end = (struct.unpack("<f", struct.pack("<I", v))[0] for v in data[2:5])
                        out.append("[%08X %.0fs] t %.3f door %d pos %.3f len %.3f end %.3f" % (h, dur, t, door, pos, length, end))
        print(name.split("_")[1], "tracks", ["%08X:%d" % (h, len(i)) for h, _, i in tracks], "door lists unplaced", len(unused))
        for line in out:
            print("    " + line)


if __name__ == "__main__":
    main()
