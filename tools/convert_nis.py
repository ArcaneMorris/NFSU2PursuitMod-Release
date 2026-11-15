"""Convert an MW NIS scene bundle (NIS\\Scene_<name>_BundleB.bun) for U2's scene player (NF2, the arrest cinematic).

usage: python tools/convert_nis.py <MW bundle> <out bundle> [<MW GLOBAL\\InGameB.bun> <scene name>] [--moment]

1. U2's file loader 0x577AB0 hands every top-level chunk to the chunk handlers (0x570D70) and stops (__break 0x43BD50) on
   a chunk no handler takes. MW's arrest bundles carry one top-level chunk U2's scenes don't have: 0x0003B811 (MW's
   scene event script: actors car1 / cop1, triggers, BUSTED_OVERLAY). It is left out; the rest is copied unchanged.
2. With InGameB.bun and the scene name: the scene's camera tracks. MW keeps them in GLOBAL\\InGameB.bun, container
   0x8003B200, one 0x0003B210 record per scene (scene name hash h = h * 33 + c from -1, track count, tracks); U2 keeps
   its scene cameras in InGame*.bun container 0x8003B201 (camera set 0, handler 0x44A6C0, found by 0x44A620). The
   record is rebuilt in U2's layout as a 0x8003B201 chunk in its own file next to the bundle (Scene_<name>_Camera.bin):
   0x44A6C0 links the track headers into the camera entry and the camera mover keeps a pointer to its track, so the
   record must stay in memory like U2's resident InGame cameras; inside the scene bundle it was freed with the scene
   and the next scene faulted (AV 0x442B7E, second bust). The mod registers the file once (arrest.cpp). Layouts (U2 from its handler 0x44A6C0 and segment reader 0x442AE0 / 0x442B20, MW from the data):
     track header  U2 32 B: links 12, float (1.0), count byte, pad, name (14)
                   MW 40 B: links 12, float (0.0), duration, count byte, 2 pad, name (17)
     segment       U2 136 B: header 8, dword, start time +0x0C, two factors +0x10, eye start / end +0x18 / +0x24,
                             look-at start / end +0x30 / +0x3C, fov start / end +0x48, two 0.5 +0x50, 24 zero B,
                             16 flag B +0x70, 8 zero B
                   MW 132 B: header 8, two dwords, start time +0x10, two factors +0x14, eye +0x1C / +0x28,
                             look-at +0x34 / +0x40, roll pair +0x4C, fov +0x54, two 0.5 +0x5C, depth of field
                             +0x64.., 8 flag B +0x7C
   Kept from MW: start times, factors, eye / look-at / fov / the 0.5 pair. From U2's own segments: the header bytes
   12 00 01 01 03 03 00 00, the track float 1.0 and the flag bytes (MW's roll, depth of field and flags have no U2 field).
3. Geometry packs (0x80134000, the characters: FCOP01, PERP01, CUFFS01...): the texture packs (B3300000) are the same
   TPK v5 in both games and stay as they are, but MW's solids have their own layout and U2 drew garbage strip records
   (crash 0x5CEB38 from 0x5C5930 / 0x61D463). Each solid is rebuilt in U2's layout, measured on U2's own scene characters
   (Scene_EndingNis01 CROWD_FEMALE_02) and U2's strip reader 0x5C5930:
     solid header  U2 0xA4 B + name (0x1C): MW +0x00..+0x93 the same, U2 +0x94 / +0x98 = MW +0x98 / +0x9C, then 8 zero
                   B; MW 0xA0 B + name. Byte +0x18: U2 scene characters 0x18, MW 0x30 (kept U2's).
     descriptor    0x134900, U2 68 B (U2 template: +0x10 strips, +0x24 triangles, +0x34 vertices), MW 48 B.
     strips        0x134B02, U2 0x3C B: bounds min / max with the index count at +0x0C, texture byte +0x1C, light
                   material byte +0x20, bone palette +0x21 (19 B), start index +0x34, flags +0x38.
                   MW 0x68 B: bounds, texture bytes +0x18 (5: diffuse first), light material byte +0x1D, bone palette
                   +0x1E (18 B), flags +0x38, vertices +0x3C, triangles +0x40, start index +0x44, index count +0x5C.
     vertices      60 B in both (position, normal, colour, uv, 3 weights, 3 bone palette indices as floats): copied.
   Chunk order U2's (descriptor, vertices, strips, indices); MW's material names (0x134C02) left out.
   U2 adaptation: MW's character light materials (GLOBALB 0x135200: CHAR_SKIN, CHAR_CLOTH, ...; 168 B records with
   other parameters than U2's 160 B ones) are not in U2: they stand in as U2's CHAR_CROWD_SKIN / CHAR_CROWD_CLOTHES.
4. Scene record 0x00037030 (in 0x80037020): +0 hash, +4 name, +0x18..+0x27 the same in both games, then frames (1/30 s):
   MW 0x44E710: +0x28 start, +0x2C end (scene +0x28 / +0x2C), 16 more bytes, text +0x40.
   U2 0x437910: +0x28 end (scene +0x34), +0x2C race countdown frame (0 in U2's ending scenes), +0x30 end of play
   (scene +0x30: the scene tick 0x43ABC0 ends the scene there), text +0x34.
   Rebuilt as U2's: +0x28 = +0x30 = MW's end, +0x2C = 0 (without it the length was 0 and the scene clock stopped at
   its first tick). MW's start frame has no U2 field (0 in every MW arrest scene).
5. Car tracks (animation bank 0x00E34010): MW binds the scene's cars to tracks named <scene name> + "ZPM_Car1" + "_t" /
   "_q" (MW 0x44E750: "%s%s_t" with the scene record's name, car names at 0x8EC318); U2's port of it (0x43ACF0) hashes
   the fixed names "ZPM_Car1_t" / "_q" (set at 0x77AE80..). Unfound, the car's animation had no channels, evaluated to
   a zero matrix and U2 drove the player car (0x4309D0, sim mode 5) to the world origin. U2 adaptation: the scene
   prefix is cut from those names in the bank's string table (NUL-padded in place, offsets unchanged).
Top-level chunks keep their offset modulo 0x80 (zero chunks as padding), as in the MW file.
"""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nfsgeom import bhash, chunks, data_start  # noqa: E402
from convert_cop import aligned_chunk, chunk  # noqa: E402

UNKNOWN_TO_U2 = {0x0003B811}
# U2 adaptation (no MW light material records in U2): MW character material -> U2 character material
LIGHTMAT_REMAP = {
    bhash('CHAR_SKIN'): bhash('CHAR_CROWD_SKIN'),
    bhash('CHAR_CLOTH'): bhash('CHAR_CROWD_CLOTHES'),
    bhash('CHAR_LEATHER'): bhash('CHAR_CROWD_CLOTHES'),
    bhash('CHAR_RUBBER'): bhash('CHAR_CROWD_CLOTHES'),
    bhash('CHAR_LATEX'): bhash('CHAR_CROWD_CLOTHES'),
}
# U2 scene character descriptor (CROWD_FEMALE_02, Scene_EndingNis01): counts filled in per solid
U2_DESC = bytes.fromhex('00000000000000001000000081400000') + bytes(0x34)
U2_SOLID_BYTE18 = 0x18


def convert_solid(d, o2, s2, start):
    """MW solid chunk 0x80134010 at d[o2] -> U2 solid at absolute output offset `start`."""
    sub = {}
    for o3, c3, s3 in chunks(d, o2 + 8, o2 + 8 + s2):
        if c3 == 0x80134100:
            for o4, c4, s4 in chunks(d, o3 + 8, o3 + 8 + s3):
                if c4 != 0x134C02:
                    sub[c4] = d[data_start(d, o4, s4, 0x80 if c4 == 0x134B01 else 16):o4 + 8 + s4]
        else:
            sub[c3] = d[data_start(d, o3, s3, 16) if c3 == 0x134011 else o3 + 8:o3 + 8 + s3]
    mh = sub[0x134011]
    name = mh[0xA0:].split(b'\0')[0]
    assert 0x134B01 in sub and len(sub[0x134B01]) % 60 == 0 and len(name) < 0x1C, name
    nverts = len(sub[0x134B01]) // 60
    mg = sub[0x134B02]
    groups, ntris = [], 0
    for k in range(len(mg) // 0x68):
        g = mg[0x68 * k:0x68 * k + 0x68]
        bounds = struct.unpack_from('<6f', g, 0)
        flags, _, tris, first, count = struct.unpack_from('<IIIII', g, 0x38)
        count2 = struct.unpack_from('<I', g, 0x5C)[0]
        assert count2 == tris * 3, (name, k)
        groups.append(struct.pack('<3fI3fI', *bounds[:3], count2, *bounds[3:], g[0x18]) + g[0x1D:0x1E] + g[0x1E:0x30]
                      + b'\0' + struct.pack('<II', first, flags))
        ntris += tris
    idx = struct.unpack('<%dH' % (len(sub[0x134B03]) // 2), sub[0x134B03])
    # an odd index count is padded with one index to 4 bytes (MCOP01: 10,035 used, 10,036 stored)
    assert len(idx) - ntris * 3 in (0, 1) and max(idx[:ntris * 3]) < nverts, name

    h = bytearray(mh[:0x94] + mh[0x98:0xA0] + bytes(8) + name.ljust(0x1C, b'\0'))
    if h[0x18] == 0x30:
        h[0x18] = U2_SOLID_BYTE18
    else:
        print('  %s: header byte +0x18 = %#x kept (no U2 match known)' % (name.decode(), h[0x18]))
    lms = sub[0x134013]
    lms = b''.join(struct.pack('<II', LIGHTMAT_REMAP.get(x, x), 0)
                   for x in struct.unpack('<%dI' % (len(lms) // 4), lms)[::2])
    desc = bytearray(U2_DESC)
    struct.pack_into('<I', desc, 0x10, len(groups))
    struct.pack_into('<I', desc, 0x24, ntris)
    struct.pack_into('<I', desc, 0x34, nverts)

    body = bytearray()

    def put(cid, payload, align=None):
        nonlocal body
        body += aligned_chunk(start + 8 + len(body), cid, payload, align) if align else chunk(cid, payload)
    put(0x134011, bytes(h), 16)
    put(0x134012, sub[0x134012])
    put(0x134013, lms)
    mesh = bytearray()
    mstart = start + 8 + len(body) + 8

    def mput(cid, payload, align):
        nonlocal mesh
        mesh += aligned_chunk(mstart + len(mesh), cid, payload, align)
    mput(0x134900, bytes(desc), 16)
    mput(0x134B01, sub[0x134B01], 0x80)
    mput(0x134B02, b''.join(groups), 16)
    mput(0x134B03, sub[0x134B03], 16)
    body += chunk(0x80134100, bytes(mesh))
    print('  solid %s: %d strips, %d vertices, %d triangles, light materials %s' % (
        name.decode(), len(groups), nverts, ntris, ' '.join('%08X' % x for x in struct.unpack('<%dI' % (len(lms) // 4), lms)[::2])))
    return chunk(0x80134010, bytes(body))


def convert_scene_info(d, o, sz, start):
    """MW 0x80037020 at d[o]: the 0x37030 scene record rewritten in U2's layout, the actor records kept. `start` = the
    container's offset in the output. Scene events (0x37040, U2 0x4377F0 -> 0x435E10: the event's data starts at the
    first 16-byte boundary after the chunk header, (chunk + 0x17) & ~0xF; its first dword is the event type for the
    factory 0x433020: 1 or 6, else null and a crash at 0x435FF7 in 0x435FC0) are re-padded at their new offset: the
    rebuilt record is 12 bytes shorter than MW's, which left U2 reading MW's 0x11 padding as the type."""
    body = bytearray()
    for o2, c2, s2 in chunks(d, o + 8, o + 8 + sz):
        if c2 == 0x37030:
            r = d[o2 + 8:o2 + 8 + s2]
            start, end = struct.unpack_from('<ii', r, 0x28)
            if start:
                print('  scene record: MW start frame %d dropped (no U2 field)' % start)
            text = r[0x40:].split(b'\0')[0] + b'\0'
            if MOMENT and struct.unpack_from('<i', r, 0x18)[0] == 0:
                # NF11 breaker moments (MW SceneType 0, MW's race-start kind): U2's type 0 is its race start (racers put
                # on the race grid at the start and reset there after the end, 0x409A30); U2 adaptation: type 2, the
                # path the arrest scenes take (car 1 = the player car bound to ZPM_Car1, no race handling).
                r = r[:0x18] + struct.pack('<i', 2) + r[0x1C:]
                print('  scene record: SceneType 0 -> 2 (moment)')
            u2 = r[:0x28] + struct.pack('<iii', end, 0, end) + text
            body += chunk(0x37030, u2 + bytes(-len(u2) % 4))
            print('  scene record %s: end frame %d (%.2f s)' % (r[4:0x18].split(b'\0')[0].decode(), end, end / 30.0))
        elif c2 == 0x37040:
            payload = d[(o2 + 0x17) & ~0xF:o2 + 8 + s2]   # MW file offsets keep MW's memory alignment (mod 0x80)
            body += aligned_chunk(start + 8 + len(body), 0x37040, payload, 16)
            print('  scene event type %d (%d bytes) re-aligned' % (struct.unpack_from('<I', payload, 0)[0], len(payload)))
        else:
            body += d[o2:o2 + 8 + s2]
    return chunk(0x80037020, bytes(body))


def convert_geometry(d, o, sz, start):
    """MW geometry pack 0x80134000 at d[o] -> U2 pack at absolute output offset `start` (list header kept)."""
    body = bytearray()
    for o2, c2, s2 in chunks(d, o + 8, o + 8 + sz):
        if c2 == 0x80134010:
            body += convert_solid(d, o2, s2, start + 8 + len(body))
        else:   # list header 0x80134001 and the zero chunk before it (both games)
            body += d[o2:o2 + 8 + s2]
    return chunk(0x80134000, bytes(body))
U2_SEG_HEADER = bytes.fromhex('1200010103030000')
U2_SEG_FLAGS = bytes.fromhex('25250000000080808080808000320032')


def name_hash(s):
    h = 0xFFFFFFFF
    for c in s.encode():
        h = (h * 33 + c) & 0xFFFFFFFF
    return h


def mw_camera_record(ingame, scene):
    d = open(ingame, 'rb').read()
    h = struct.pack('<I', name_hash(scene))
    i = d.find(struct.pack('<I', 0x8003B200))
    while i >= 0:
        size = struct.unpack_from('<I', d, i + 4)[0]
        j, end = i + 8, i + 8 + size
        while j + 8 <= end:
            cid, s = struct.unpack_from('<II', d, j)
            if cid == 0x0003B210 and d[j + 8:j + 12] == h:
                return d[j + 8:j + 8 + s]
            j += 8 + s
        i = d.find(struct.pack('<I', 0x8003B200), i + 4)
    return None


def to_u2(rec):
    scene_hash, tracks = struct.unpack_from('<II', rec, 0)
    out = bytearray(struct.pack('<II', scene_hash, tracks))
    o = 8
    for t in range(tracks):
        count = rec[o + 0x14]
        name = rec[o + 0x17:o + 0x28].split(b'\0')[0][:13]
        out += bytes(12) + struct.pack('<f', 1.0) + bytes([count, 0]) + name.ljust(14, b'\0')
        o += 40
        for k in range(count):
            s = rec[o:o + 132]
            start, f0, f1 = struct.unpack_from('<3f', s, 0x10)
            cam = s[0x1C:0x4C]                      # eye start, eye end, look-at start, look-at end (12 floats)
            fov = s[0x54:0x5C]                      # fov start, end
            half = s[0x5C:0x64]                     # the 0.5 pair
            seg = U2_SEG_HEADER + bytes(4) + struct.pack('<3f', start, f0, f1) + cam + fov + half + bytes(24) \
                + U2_SEG_FLAGS + bytes(8)
            assert len(seg) == 136, len(seg)
            out += seg
            o += 132
        print('track %d: %d segments, start times %s' % (t, count, ', '.join(
            '%.3f' % struct.unpack_from('<f', rec, o - 132 * (count - k) + 0x10)[0] for k in range(count))))
    return bytes(out)



def unprefix_car_tracks(c):
    """Animation bank chunk: '<scene>ZPM_<car>_<t|q|s>' -> 'ZPM_<car>_<t|q|s>' (section 5 of the docstring)."""
    def cut(m):
        print('  car track %s -> %s' % (m.group(0)[:-1].decode(), m.group(2).decode()))
        return m.group(2) + bytes(len(m.group(1))) + b'\0'
    return re.sub(rb'(?<=\0)([A-Za-z0-9]+)(ZPM_[A-Za-z]+[0-9]+_[tqs])\0', cut, c)

MOMENT = '--moment' in sys.argv
if MOMENT:
    sys.argv.remove('--moment')
src, dst = sys.argv[1], sys.argv[2]
d = open(src, 'rb').read()
out = bytearray()
i = 0
while i + 8 <= len(d):
    cid, size = struct.unpack_from('<II', d, i)
    if cid in UNKNOWN_TO_U2:
        print('dropped %08X (%d bytes)' % (cid, size))
    elif cid:
        gap = (i % 0x80 - len(out)) % 0x80   # same offset modulo 0x80 as in the MW file
        if gap:
            gap += 0x80 if gap < 8 else 0
            out += struct.pack('<II', 0, gap - 8) + bytes(gap - 8)
        if cid == 0x80134000:
            out += convert_geometry(d, i, size, len(out))
        elif cid == 0x80037020:
            out += convert_scene_info(d, i, size, len(out))
        elif cid == 0x00E34010:
            out += unprefix_car_tracks(d[i:i + 8 + size])
        else:
            out += d[i:i + 8 + size]
    i += 8 + size
if len(sys.argv) > 4:
    rec = mw_camera_record(sys.argv[3], sys.argv[4])
    if rec is None:
        print('no camera record for %s' % sys.argv[4])
    else:
        u2 = to_u2(rec)
        chunk = struct.pack('<II', 0x0003B210, len(u2)) + u2
        cam = dst.replace('_BundleB.bun', '_Camera.bin')
        assert cam != dst, dst
        open(cam, 'wb').write(struct.pack('<II', 0x8003B201, len(chunk)) + chunk)
        print('camera record %s: MW %d -> U2 %d bytes, 8003B201 in %s' % (sys.argv[4], len(rec), len(u2), cam))
open(dst, 'wb').write(out)
print('%s: %d -> %d bytes' % (dst, len(d), len(out)))
