"""Texture packs (TPK v5) shared by NFS Underground 2 and Most Wanted.

Layout (both games):
  b3300000 { 00000000 pad, b3310000 { 33310001 info, 33310002 hash list (sorted),
             [33310003 compressed-block table | 33310004 texture infos + 33310005 formats] },
             00000000 pad, b3320000 { 33320001, 33320002 data (payload padded with 0x11) } }
A compressed block decompresses to: pixel data, then the 0x7C texture info, then the 0x20 format
record - exactly the pair an uncompressed pack stores in 33310004/33310005.
"""
import struct

import jdlz


# U2's own format record for 32-bit (A8R8G8B8) car textures
U2_ARGB_FORMAT = bytes.fromhex('00000000000000000000000005000000060000001500000000000000' + '00000000')


def _chunks(d, o, end):
    while o + 8 <= end:
        cid, sz = struct.unpack_from('<II', d, o)
        yield o, cid, sz
        o += 8 + sz


class Texture:
    """One texture as a ready-to-store compressed block."""

    def __init__(self, hash_, block, ulen, flags=0x100):
        self.hash = hash_
        self.block = block
        self.ulen = ulen
        self.flags = flags


def find_tpks(d):
    out = []

    def walk(o, end):
        for oo, cid, sz in _chunks(d, o, end):
            if cid == 0xB3300000:
                out.append((oo, sz))
            elif cid & 0x80000000:
                walk(oo + 8, oo + 8 + sz)
    walk(0, len(d))
    return out


def read_tpk(d, start, size):
    """Return (chunks dict, list of Texture) for a TPK at `start`."""
    c = {}

    def walk(o, end):
        for oo, cid, sz in _chunks(d, o, end):
            if cid in (0xB3310000, 0xB3320000):
                walk(oo + 8, oo + 8 + sz)
            elif cid:
                c[cid] = (oo, sz)
    walk(start + 8, start + 8 + size)
    o, sz = c[0x33310002]
    hashes = [struct.unpack_from('<I', d, o + 8 + 8 * i)[0] for i in range(sz // 8)]
    textures = []
    if 0x33310003 in c:
        o, sz = c[0x33310003]
        for i in range(sz // 24):
            h, off, clen, ulen, fl, _ = struct.unpack_from('<6I', d, o + 8 + 24 * i)
            textures.append(Texture(h, d[off:off + clen], ulen, fl))
    else:
        io, isz = c[0x33310004]
        fo, fsz = c[0x33310005]
        do, dsz = c[0x33320002]
        base = do + 8 + 0x78
        n = isz // 0x7C
        assert n == len(hashes) and fsz // 0x20 == n
        for i in range(n):
            info = bytearray(d[io + 8 + 0x7C * i:io + 8 + 0x7C * (i + 1)])
            fmt = d[fo + 8 + 0x20 * i:fo + 8 + 0x20 * (i + 1)]
            h = struct.unpack_from('<I', info, 0x24)[0]
            place, palplace, size_, palsize = struct.unpack_from('<IIII', info, 0x30)
            pixels = d[base + place:base + place + size_]
            if info[0x4A] == 8 and palsize:  # P8: U2's car pack has no palettised textures -> A8R8G8B8
                pal = d[base + palplace:base + palplace + palsize]
                pixels = b''.join(pal[4 * p:4 * p + 4] for p in pixels)
                w, hh = struct.unpack_from('<HH', info, 0x44)
                struct.pack_into('<IIII', info, 0x30, place, 0, len(pixels), 0)
                struct.pack_into('<I', info, 0x40, w * hh * 4)
                info[0x4A] = 0x20
                struct.pack_into('<H', info, 0x4C, 0)
                fmt = U2_ARGB_FORMAT
            raw = pixels + bytes(info) + fmt
            textures.append(Texture(h, jdlz.compress(raw), len(raw)))
    return c, textures


def merge_into(path_in, path_out, extra):
    """Write a copy of the compressed TPK file `path_in` with `extra` textures added (by hash)."""
    d = open(path_in, 'rb').read()
    (start, size), = find_tpks(d)[:1]
    c, textures = read_tpk(d, start, size)
    assert 0x33310003 in c, 'target pack must be compressed'
    by_hash = {t.hash: t for t in textures}
    added = 0
    for t in extra:
        if t.hash not in by_hash:
            by_hash[t.hash] = t
            added += 1
    order = sorted(by_hash)
    info = d[c[0x33310001][0] + 8:c[0x33310001][0] + 8 + c[0x33310001][1]]
    d1 = d[c[0x33320001][0] + 8:c[0x33320001][0] + 8 + c[0x33320001][1]]

    def ch(cid, payload):
        return struct.pack('<II', cid, len(payload)) + payload

    hashes = b''.join(struct.pack('<II', h, 0) for h in order)
    table_len = 8 + 24 * len(order)
    head = ch(0, b'\0' * 0x30)
    sect1_len = 8 + (8 + len(info)) + (8 + len(hashes)) + table_len
    pos = 8 + len(head) + sect1_len
    gap = (-(pos + 8)) % 0x80
    pad_chunk_len = 8 + gap
    pos += pad_chunk_len
    # b3320000 { 33320001, 33320002 }: payload of 33320002 starts on a 0x80 boundary
    d1_chunk = ch(0x33320001, d1)
    data_payload_at = pos + 8 + len(d1_chunk) + 8
    lead = (-data_payload_at) % 0x80
    data = bytearray(b'\x11' * lead)
    offsets = {}
    for h in order:
        t = by_hash[h]
        while (data_payload_at + len(data)) % 0x40:
            data += b'\0'
        offsets[h] = data_payload_at + len(data)
        data += t.block
    while len(data) % 0x10:
        data += b'\0'
    table = b''.join(struct.pack('<6I', h, offsets[h], len(by_hash[h].block), by_hash[h].ulen, by_hash[h].flags, 0)
                     for h in order)
    sect1 = ch(0xB3310000, ch(0x33310001, info) + ch(0x33310002, hashes) + ch(0x33310003, table))
    sect2 = ch(0xB3320000, d1_chunk + ch(0x33320002, bytes(data)))
    body = head + sect1 + ch(0, b'\0' * gap) + sect2
    out = ch(0xB3300000, body)
    assert len(head) + 8 + len(sect1) == pos - pad_chunk_len
    tail = d[start + 8 + size:]
    open(path_out, 'wb').write(out + tail)
    return added, len(order)


def merge_preserving(path_in, extra, replace=()):
    """Add textures to a compressed pack while keeping every original byte where it was relative to
    the data section (EA's load cache stores the pack header; nothing else may move unexpectedly).
    Returns (new file bytes, header size for the load cache, textures added)."""
    d = open(path_in, 'rb').read()
    (start, size), = find_tpks(d)[:1]
    assert start == 0
    c, textures = read_tpk(d, start, size)
    old = {t.hash: t for t in textures}
    new = [t for t in extra if t.hash not in old]
    repl = [t for t in replace if t.hash in old]  # same hash, new pixels: appended, table repointed
    s1o, s1s = next((o, s) for o, cid, s in _chunks(d, 8, 8 + size) if cid == 0xB3310000)
    s2o, s2s = next((o, s) for o, cid, s in _chunks(d, 8, 8 + size) if cid == 0xB3320000)
    head = d[8:s1o]                       # leading zero chunk, kept as is
    info = d[c[0x33310001][0] + 8:c[0x33310001][0] + 8 + c[0x33310001][1]]
    entries = {}
    o, sz = c[0x33310003]
    for i in range(sz // 24):
        e = list(struct.unpack_from('<6I', d, o + 8 + 24 * i))
        entries[e[0]] = e

    def ch(cid, payload):
        return struct.pack('<II', cid, len(payload)) + payload

    order = sorted(set(entries) | {t.hash for t in new})
    hashes = b''.join(struct.pack('<II', h, 0) for h in order)
    sect1_len = 8 + (8 + len(info)) + (8 + len(hashes)) + (8 + 24 * len(order))
    pos = 8 + len(head) + sect1_len           # where the zero pad chunk before b3320000 starts
    gap = (-(pos + 8)) % 0x80
    if gap < (s2o - (s1o + 8 + s1s) - 8) % 0x80:
        pass
    new_s2o = pos + 8 + gap
    shift = new_s2o - s2o
    assert shift % 0x80 == 0
    # data section: original bytes, then new blocks appended inside 33320002
    sect2 = bytearray(d[s2o:s2o + 8 + s2s])
    d2o = next(o for o, cid, s in _chunks(d, s2o + 8, s2o + 8 + s2s) if cid == 0x33320002)
    rel_d2 = d2o - s2o
    added = []
    for t in new + repl:
        while (new_s2o + len(sect2)) % 0x80:
            sect2 += b'\0'
        entries[t.hash] = [t.hash, new_s2o + len(sect2), len(t.block), t.ulen, t.flags, 0]
        sect2 += t.block
        added.append(t.hash)
    while len(sect2) % 0x10:
        sect2 += b'\0'
    struct.pack_into('<I', sect2, 4, len(sect2) - 8)                       # b3320000 size
    struct.pack_into('<I', sect2, rel_d2 + 4, len(sect2) - rel_d2 - 8)     # 33320002 size
    for h in order:
        if h not in added:
            entries[h][1] += shift
    table = b''.join(struct.pack('<6I', *entries[h]) for h in order)
    sect1 = ch(0xB3310000, ch(0x33310001, info) + ch(0x33310002, hashes) + ch(0x33310003, table))
    body = head + sect1 + ch(0, b'\0' * gap) + bytes(sect2)
    out = ch(0xB3300000, body) + d[8 + size:]
    header_size = 8 + len(head) + len(sect1) + 8   # through the pad chunk's own header, like EA's cache
    return out, header_size, len(added)


def patch_memory_file(path_in, path_out, file_hash, new_size, header_bytes):
    """Rewrite an EA *MemoryFile.bin load cache with one record's cached header replaced."""
    d = open(path_in, 'rb').read()
    n = struct.unpack_from('<I', d, 12)[0]
    recs = [list(struct.unpack_from('<5I', d, 0x10 + 20 * i)) for i in range(n)]
    blobs = [d[r[1]:r[1] + r[3]] for r in recs]
    hit = [i for i, r in enumerate(recs) if r[0] == file_hash]
    assert len(hit) == 1, 'record not found'
    i = hit[0]
    recs[i][2] = new_size
    recs[i][3] = len(header_bytes)
    blobs[i] = header_bytes
    out = bytearray(d[:recs[0][1]])   # header + record table (rewritten below) + any padding before blob 0
    pos = recs[0][1]
    for r, b in zip(recs, blobs):
        while len(out) % 0x10:
            out += b'\0'
        r[1] = len(out)
        out += b
    for k, r in enumerate(recs):
        struct.pack_into('<5I', out, 0x10 + 20 * k, *r)
    open(path_out, 'wb').write(out)
