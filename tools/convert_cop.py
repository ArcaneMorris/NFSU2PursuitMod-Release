"""Port a Most Wanted cop car model into an Underground 2 traffic car slot.

usage: python convert_cop.py <MW car dir> <MW name> <U2 traffic car dir> <out dir> [<MW front axle> <MW rear axle>]
                             [--stretch [<U2 front> <U2 rear>]]
                             [--u2-tires]  # explicit legacy low-detail wheel fallback
  e.g. convert_cop.py ".../MW/CARS/COPMIDSIZE" COPMIDSIZE ".../U2/CARS/4DR_SEDAN02" out/4DR_SEDAN02

The U2 car's own GEOMETRY.BIN is the template: list header, solid headers, position markers
(light/exhaust FX points), mesh descriptors and the collision block are kept, and every mesh is
replaced with MW's. MW splits a car into parts (body, doors, hood, bumpers, light bar, driver...)
per LOD; U2 traffic cars use one BODY solid per LOD. B28/NF1: the body solid keeps MW's intact body and driver; each MW
damage part (DAMAGE0 and DAMAGE1) is a solid of its own, swapped at runtime by src/copdamage.cpp (--merged: the old
single merged body).
MW's TEXTURES.BIN is copied as-is: both games use TPK v5 with identical texture headers.
"""
import os
import re
import shutil
import struct
import sys

import cop_skin
from nfsgeom import bhash, chunks, data_start, read_mw

U2_LIGHTMATS = {  # light materials every U2 traffic car uses (present in U2's material library)
    'TRAFFIC': 0x19E0ECBE, 'MOLDINGS': 0x12C9453C, 'PLAINNOTHING': 0x010CB64A,
    'BOTTOM': 0x52BF4C34, 'TRAFFICWINDOWS': 0x1FF8C329,
    'RUBBER': 0x78743CA1,
    'DECAL': 0x02A05578,   # B50: U2's car decal light material (GLOBALB library), for MW's BADGING decal polygons
    'DULLPLASTIC': 0x0FEDEE40,   # B50: U2's dull plastic light material (GLOBALB library), for MW's *_DULL_PLASTIC
    'INTERIOR': 0x2787EDAB,      # B93: U2's interior light material (GLOBALB library chunk 0x135200), for MW's INTERIOR
    'DRIVER': 0x5799E60B,        # B93: U2's driver light material (same library), for MW's DRIVER_COP
    # B93 glass: MW's own window light materials, all three present under the same names in U2's GLOBALB library
    # (U2's racers use WINDSHIELD / CLEARPLASTIC on their glass)
    'WINDSHIELD': 0x471A1DCA, 'WINDOWMASK': 0x3ED70C43, 'CLEARPLASTIC': 0x33A26CB6,
}
assert all(U2_LIGHTMATS[n] == bhash(n) for n in ('WINDSHIELD', 'WINDOWMASK', 'CLEARPLASTIC'))
MW_GLASS = {bhash(n): n for n in ('WINDSHIELD', 'WINDOWMASK', 'CLEARPLASTIC')}
# B101 guard: U2's light material library (GLOBAL\GLOBALB.BUN, one chunk 0x135200 per material: +0xC name hash, +0x14
# name), read by main(); MW light materials it holds are kept by classify()'s default. --u2lib=<path> for another install.
U2_LIBRARY_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'Need for Speed - Underground 2',
                               'GLOBAL', 'GLOBALB.BUN')
U2_LIBRARY = {}
FALLBACKS = []
# Group flag values U2's own cars use (all non-cop CARS\*\GEOMETRY.BIN, 2026-11-30).
U2_FLAGS = {0x4080, 0x4180, 0x14080, 0x14180, 0x1C180, 0xC080, 0xC180, 0x1DD80, 0xDD80}
# Checked exceptions that stay PLAINNOTHING (each needs its reason; the guard lists everything else):
KEEP_PLAIN = {}
PLAIN_FALLBACK = ALLOW_PLAIN = False


def read_u2_library(path):
    if not os.path.isfile(path):
        sys.exit('U2 light material library not found: %s (pass --u2lib=<GLOBALB.BUN>)' % path)
    d, o, lib = open(path, 'rb').read(), 0, {}
    while o + 8 <= len(d):
        cid, size = struct.unpack_from('<II', d, o)
        if cid == 0x135200 and size >= 0x34:
            h = struct.unpack_from('<I', d, o + 8 + 0xC)[0]
            name = d[o + 8 + 0x14:o + 8 + 0x34].split(b'\0')[0].decode('latin1')
            if bhash(name) == h:
                lib[h] = name
        o += 8 + size
    if not lib:
        sys.exit('no light materials read from %s' % path)
    return lib


# B101: MW's lamp light materials (GLOBALB library, same names in U2's)
MW_LAMP = {bhash(n): n for n in ('HEADLIGHTREFLECTOR', 'BRAKELIGHT', 'HEADLIGHTGLASS')}
U2_LIGHTMATS.update({n: h for h, n in MW_LAMP.items()})
# B101 head lamps (live59: U2's HEADLIGHTREFLECTOR is a mirror bowl): the head lamp materials name the mod's cop-only
# copies with MW's values (gen_lightmats.py COPIES, registered by copdamage.cpp's loader hook). BRAKELIGHT keeps U2's
# (tail lamps user-confirmed live59).
from gen_lightmats import CARSKIN, COP_PAINT, COPIES as COP_COPIES, COP_COPY_PREFIX  # noqa: E402  (one list for both tools)
for _n in COP_COPIES:
    U2_LIGHTMATS[COP_COPY_PREFIX + _n] = bhash(COP_COPY_PREFIX + _n)
DRIVER_COP = 0xBF19330C   # MW's police driver texture (CARS\TEXTURES.BIN, B93)
FIX_SUV_DRIVER = '--mwsuvdriver' not in sys.argv
TRAFFIC_GLASS = False   # --trafficglass: every window on U2's TRAFFICWINDOWS (the build before 2026-11-25)
# MW texture hash -> U2 texture hash (U2 has no copy of these MW-global textures)
TEXTURE_REMAP = {
    # U2 resolves traffic skins through the slot's own <SLOT>_SKIN1..8 names (build_cop_textures.py
    # writes MW's skin atlas into them); the slot name is filled in by main().
    bhash('COPMIDSIZE_SKIN1'): None,
    # MW names its plate and driver textures differently; U2 ships its own equivalents.
    0x4C95C6F8: bhash('LICENSE_PLATE'),
    # DRIVER_COP (0xBF19330C) stays MW's: build_cop_textures.py adds MW's texture to CARS\TEXTURES.BIN (B93 driver,
    # 2026-11-25; mapping it to U2's DRIVER silhouette drew the driver grey). --u2driver = the old mapping.
    # MW renders lamp lenses with dynamic textures that don't exist on disk: use MW's glass.
    bhash('HEADLIGHT_LEFT'): bhash('WINDOW_FRONT'),
    bhash('HEADLIGHT_RIGHT'): bhash('WINDOW_FRONT'),
    bhash('BRAKELIGHT_LEFT'): bhash('WINDOW_FRONT'),
    bhash('BRAKELIGHT_RIGHT'): bhash('WINDOW_FRONT'),
    bhash('HEADLIGHT_GLASS_LEFT'): bhash('WINDOW_FRONT'),    # copgto, copsport*: also dynamic, not on disk
    bhash('HEADLIGHT_GLASS_RIGHT'): bhash('WINDOW_FRONT'),
    bhash('WINDOW_REAR'): bhash('WINDOW_FRONT'),             # copsporthench, copsportghost: not on disk either
}


# B28/NF1 U2 adaptation (set in main unless --merged): MW's lamp lenses (dynamic light textures) and WINDOW_REAR draw
# MW's glass through the name WINDOW_REAR instead of WINDOW_FRONT. MW's CarRenderInfo shows WINDOW_REAR as WINDOW_FRONT
# (replacement entry REPLACETEX_WINDOW_REAR) and its damage never swaps that entry, while WINDOW_FRONT turns into
# WINDOW_DAMAGE0 when the front window breaks: under WINDOW_FRONT the lenses would crack with the windscreen.
# B101 (2026-11-30): the lenses keep MW's names (MW's CarRenderInfo replaces them with the car's own
# <CAR>_KIT00_HEADLIGHT_ON / _BRAKELIGHT_OFF / _ON; the mod ports that, copdamage.cpp CopLightStates): drawn as glass they
# showed a see-through hole. --glasslenses = the old build (lenses as WINDOW_REAR).
LAMP_NAMES = ('HEADLIGHT_LEFT', 'HEADLIGHT_RIGHT', 'BRAKELIGHT_LEFT', 'BRAKELIGHT_RIGHT', 'HEADLIGHT_GLASS_LEFT',
              'HEADLIGHT_GLASS_RIGHT')
LENS_NAMES = LAMP_NAMES + ('WINDOW_REAR',)
LENS_ALIAS = {}


def classify(matname, mw_lightmat=0, mw_flags=0x4180):
    """(U2 light material, group flags) of an MW mesh. No cop mesh points to U2's PLAINNOTHING (user 2026-12-22): MW's own
    PLAINNOTHING meshes name the copy MW_PLAINNOTHING (gen_lightmats.py COPIES)."""
    lm, flags = classify_u2(matname, mw_lightmat, mw_flags)
    if PLAIN_FALLBACK or lm.startswith(COP_COPY_PREFIX):
        return lm, flags
    # NF5 (2026-12-31): MW's own light material of the mesh, as the cop copy with MW's values (U2's materials of the same
    # name reflect differently: U2's TRAFFIC paint, MOLDINGS for every metal). The rules above still pick the group flags,
    # and the material of the meshes MW itself gives PLAINNOTHING but that they move elsewhere (B50, RIM_KIT00_BLACK).
    own = COP_PAINT if mw_lightmat == CARSKIN else U2_LIBRARY.get(mw_lightmat)
    if own in COP_COPIES and own != 'PLAINNOTHING':
        lm = own
    return (COP_COPY_PREFIX + lm if lm in COP_COPIES else lm), flags


def classify_u2(matname, mw_lightmat=0, mw_flags=0x4180):
    n = matname.upper()
    # B101 lamps (playtest live58: lamps flat black): MW's lamp meshes (*_KIT00_BULB, GTO / sport *_KIT00_GLASS) use the
    # light materials HEADLIGHTREFLECTOR / BRAKELIGHT / HEADLIGHTGLASS, all three in U2's GLOBALB library under the same
    # names. PLAINNOTHING drew them black over the lamp textures. Keep MW's light material and group flags.
    if mw_lightmat in MW_LAMP and not PLAIN_FALLBACK:
        return MW_LAMP[mw_lightmat], mw_flags
    if 'LIGHT' in n and mw_lightmat == bhash('CLEARPLASTIC') and not PLAIN_FALLBACK:   # MW's broken lamp (DAMAGE1_*_BRAKELIGHT *_CLEAR_PLASTIC)
        return 'CLEARPLASTIC', mw_flags
    # B93 glass (2026-11-25): MW gives every cop window mesh WINDSHIELD (WINDOW_FRONT / _REAR / _REAR_DEFROST),
    # WINDOWMASK (WINDOW_*_MASK, the black border) or CLEARPLASTIC (door glass WINDOW_TOP), group flags 0x4180.
    # TRAFFICWINDOWS (U2's traffic glass, which has no cabin behind it) drew the panes dark, hiding the B93 cabin
    # and driver. Keep MW's light material and flags.
    if 'WINDOW' in n and mw_lightmat in MW_GLASS and not TRAFFIC_GLASS:
        return MW_GLASS[mw_lightmat], 0x4180
    # MW's painted body panels: BODY, and BODY_TOP/REAR/LEFT/RIGHT on copgto*/copsport* (B1: those fell through to
    # PLAINNOTHING and drew black without the livery)
    if n in ('BODY', 'BODY_TOP', 'BODY_REAR', 'BODY_LEFT', 'BODY_RIGHT', 'BODY_FRONT'):
        return 'TRAFFIC', 0x4180  # U2's traffic car paint shader, as on the original body
    if 'WINDOW' in n:
        return 'TRAFFICWINDOWS', 0xC180
    if n == 'BOTTOM':
        return 'BOTTOM', 0x4080
    # Direct MW light-material assignment: both tread and sidewall reference
    # RUBBER (0x78743CA1), also used by U2's original traffic tire tread.
    # The back face explicitly uses PLAINNOTHING in MW and retains that mapping.
    if n in ('TIRE_KIT00_TREAD', 'TIRE_KIT00_SIDEWALL'):
        return 'RUBBER', 0x4180
    # B50 U2 material adaptation: MW's decal polygons (POLICE lettering, badge, RPD, 9-1-1; <CAR>_BADGING texture,
    # DXT3 alpha) use U2's DECAL light material, as U2's own car decals do (group flags 0x4180 like theirs).
    # PLAINNOTHING drew them as flat black cut-outs on every cop model.
    if n.startswith('BADGING'):
        return 'DECAL', 0x4180
    # B43 U2 material adaptation: MW RIM_KIT00_* uses U2's metal shader.
    # PLAINNOTHING draws the ported rim black; preserve MW's mesh, UV and diffuse texture.
    if any(k in n for k in ('MOLDING', 'CHROME', 'ALUMINUM', 'GRILL', 'RIM_')):
        return 'MOLDINGS', 0x4180
    # B50 U2 material adaptation: MW's dull plastic (bumpers, cladding, mirrors, lamp housings) uses U2's DULLPLASTIC
    # light material of the same name; PLAINNOTHING drew it black where MW's is grey (MW texture and UVs kept).
    if n.endswith('DULL_PLASTIC'):
        return 'DULLPLASTIC', 0x4180
    # B93 U2 material adaptation (live48: "no interior, missing cop driver"): MW's cabin (INTERIOR, <CAR>_INTERIOR texture;
    # body and door solids) and driver (DRIVER_COP, <CAR>_DRIVER texture) use U2's INTERIOR / DRIVER light materials of
    # the same names, with MW's group flags (0x4080). PLAINNOTHING drew both black behind the tinted glass.
    if n == 'INTERIOR':
        return 'INTERIOR', 0x4080
    if n.startswith('DRIVER'):
        return 'DRIVER', 0x4080
    # B101 future-proofing (user 2026-11-30, after B1 / B50 / B93 / B101 all drew black): everything else keeps MW's own
    # light material and flags when U2's GLOBALB library has it (same hash = same name); PLAINNOTHING only where MW uses it
    # or where U2 lacks MW's (FALLBACKS: main() then refuses to write the model). --plainfallback = the old default.
    # MW's group flags are kept only when U2's own cars use that value (U2_FLAGS).
    if mw_lightmat in U2_LIBRARY and mw_flags in U2_FLAGS:
        U2_LIGHTMATS.setdefault(U2_LIBRARY[mw_lightmat], mw_lightmat)
        return U2_LIBRARY[mw_lightmat], mw_flags
    # U2 adaptation (B101 guard): DOORLINE is DIABLOHP 0x4180 on MW's copmidsize but 0xA24180 on the other cops, a
    # value no U2 car uses: MW's own copmidsize flags.
    if n == 'DOORLINE' and mw_lightmat in U2_LIBRARY:
        U2_LIGHTMATS.setdefault(U2_LIBRARY[mw_lightmat], mw_lightmat)
        return U2_LIBRARY[mw_lightmat], 0x4180
    if n in KEEP_PLAIN:
        return 'PLAINNOTHING', 0x4180
    if mw_lightmat and mw_lightmat != U2_LIGHTMATS['PLAINNOTHING'] and not PLAIN_FALLBACK:
        FALLBACKS.append((matname, mw_lightmat, mw_flags))
    return 'PLAINNOTHING', 0x4180


class Merged:
    """One U2 solid's worth of geometry built from several MW parts."""

    def __init__(self):
        self.verts = bytearray()
        self.indices = []
        self.textures = []
        self.lightmats = []
        self.groups = []  # (bmin, bmax, tex, lm, start, count, flags)
        self.bmin = [1e9] * 3
        self.bmax = [-1e9] * 3

    def _index(self, table, h):
        if h not in table:
            table.append(h)
        return table.index(h)

    def add(self, solid, fit=None):
        # B50: MW car parts store their vertices already in car space; a part's matrix (solid.transform) is not where
        # to put them. Mirror matrices sit on parts already on their own side (COPSUV right doors y -1.17..-0.71 with
        # y -> -y; COPGTO right door LODs C/D), 180-degree ones on COPSUVL's front left headlight; applying them moved
        # the right doors onto the left ones (the right side looked open, its decals gone) and that headlight under the
        # rear. So the matrices are no longer applied (until 2026-10-30 every vertex and normal went through it).
        stream_base = []
        for raw in solid.streams:
            stream_base.append(len(self.verts) // 36)
            count = sum(mm.nverts for mm in solid.materials if mm.stream == len(stream_base) - 1)
            stride = len(raw) // max(count, 1)
            for i in range(count):
                v = raw[i * stride:i * stride + 36] if stride >= 36 else (raw[i * stride:i * stride + 12] + struct.pack('<3f', 0, 0, 1) + raw[i * stride + 12:i * stride + 24])
                if fit:  # x' = a*x + b, lines MW's axles up with U2's wheel positions
                    x = struct.unpack_from('<f', v, 0)[0]
                    v = struct.pack('<f', fit[0] * x + fit[1]) + v[4:]
                self.verts += v
                x, y, z = struct.unpack_from('<3f', v, 0)
                for k, c in enumerate((x, y, z)):
                    self.bmin[k] = min(self.bmin[k], c)
                    self.bmax[k] = max(self.bmax[k], c)
        idx = struct.unpack('<%dH' % (len(solid.indices) // 2), solid.indices)
        pos = 0
        for mm in solid.materials:
            n = mm.ntris * 3
            part = idx[pos:pos + n]
            pos += n
            base = stream_base[mm.stream]
            start = len(self.indices)
            self.indices += [base + i for i in part]
            tex = solid.textures[mm.diffuse]
            tex = LENS_ALIAS.get(tex) or TEXTURE_REMAP.get(tex, tex)
            mmname = getattr(mm, 'name', '')
            # Mod change (user 2026-12-22, live83 "The SUV driver is a grey texture"; not MW's): MW's COPSUV draws its driver
            # with the body paint (COPSUV_SKIN1, material BODY). Same mesh and texture coordinates as the other cops' driver,
            # so he gets theirs: DRIVER_COP with the DRIVER light material. --mwsuvdriver = MW's.
            if FIX_SUV_DRIVER and re.match(r'COPSUV_KIT00_DRIVER_[A-E]$', solid.name):
                tex, mmname = DRIVER_COP, 'DRIVER_COP'
            lmname, flags = classify(mmname, solid.lightmats[mm.lightmat], getattr(mm, 'flags', 0x4180))
            self.groups.append((mm.bmin, mm.bmax, self._index(self.textures, tex),
                                self._index(self.lightmats, U2_LIGHTMATS[lmname]), start, n, flags))


def pad_to(buf, align, fill=b'\x11'):
    while len(buf) % align:
        buf += fill


def chunk(cid, payload):
    if len(payload) % 4:
        payload += b'\0' * (4 - len(payload) % 4)
    return struct.pack('<II', cid, len(payload)) + payload


def aligned_chunk(out_len, cid, payload, align):
    """Chunk whose payload starts on `align` (absolute file offset), padded with 0x11 like EA's tools."""
    lead = (-(out_len + 8)) % align
    return chunk(cid, b'\x11' * lead + payload)


def read_template(path):
    d = open(path, 'rb').read()
    sol = []
    tail = b''
    for o, cid, sz in chunks(d, 0, len(d)):
        if cid == 0x80134000:
            for o2, c2, s2 in chunks(d, o + 8, o + 8 + sz):
                if c2 == 0x80134001:
                    hdr = {c3: d[o3 + 8:o3 + 8 + s3] for o3, c3, s3 in chunks(d, o2 + 8, o2 + 8 + s2)}
                elif c2 == 0x80134010:
                    t = {'raw': d[o2:o2 + 8 + s2], 'raw_off': o2}
                    for o3, c3, s3 in chunks(d, o2 + 8, o2 + 8 + s2):
                        if c3 == 0x134011:
                            p = data_start(d, o3, s3, 16)
                            t['header'] = d[p:o3 + 8 + s3]
                        elif c3 == 0x13401A:
                            p = data_start(d, o3, s3, 16)
                            t['markers'] = d[p:o3 + 8 + s3]
                        elif c3 == 0x80134100:
                            for o4, c4, s4 in chunks(d, o3 + 8, o3 + 8 + s3):
                                if c4 == 0x134900:
                                    p = data_start(d, o4, s4, 16)
                                    t['desc'] = d[p:o4 + 8 + s4]
                    t['name'] = t['header'][0xA4:].split(b'\0')[0].decode()
                    sol.append(t)
        elif cid not in (0,):
            tail += d[o:o + 8 + sz]  # collision volumes etc.
    return hdr, sol, tail


# Name field sizes in U2's geometry: solid header name +0xA4..+0xC0, collision volume name (after its hash), solid
# list file path (0x134002 +0x10, then the 32-byte group name "DEFAULT"); measured on 4DR_SEDAN02.
SOLID_NAME, CV_NAME, LIST_PATH = 0x1C, 0x20, 0x38


def rename_named(blob, at, old, new, field):
    """Overwrites the NUL-terminated name at blob[at] with another one, in its field of `field` bytes."""
    b = bytearray(blob)
    assert len(new) < field and b[at + len(old)] == 0 and not any(b[at + len(old):at + field]), (old, new)
    b[at:at + field] = new.encode().ljust(field, b'\0')
    return b


def rename_template(hdr, sol, tail, template, slot):
    """Gives the template's solids and collision volume the slot's own names, so the converted car can
    load next to the template car without their solids colliding."""
    for t in sol:
        new = t['name'].replace(template, slot, 1)
        for key, name_at in (('header', 0xA4), ('raw', t['raw'].find(t['name'].encode() + b'\0'))):
            b = rename_named(t[key], name_at, t['name'], new, SOLID_NAME)
            hash_at = name_at - 0xA4 + 0x10
            assert struct.unpack_from('<I', b, hash_at)[0] == bhash(t['name']), (t['name'], key)
            struct.pack_into('<I', b, hash_at, bhash(new))
            t[key] = bytes(b)
        t['name'] = new
        # The template tire samples <template>_SKIN1, but U2 only draws a car's tire with that car's own
        # <car>_SKIN1 (the cop's wheels were missing): point it at the slot's skin.
        raw = bytearray(t['raw'])
        i = raw.find(struct.pack('<I', 0x134012))
        if i >= 0:
            for k in range(struct.unpack_from('<I', raw, i + 4)[0] // 8):
                if struct.unpack_from('<I', raw, i + 8 + k * 8)[0] == bhash('%s_SKIN1' % template):
                    struct.pack_into('<I', raw, i + 8 + k * 8, bhash('%s_SKIN1' % slot))
        t['raw'] = bytes(raw)
    i = tail.find(template.encode())
    old = tail[i:tail.index(b'\0', i)].decode()
    assert struct.unpack_from('<I', tail, i - 4)[0] == bhash(old), old
    tail = rename_named(tail, i, old, old.replace(template, slot, 1), CV_NAME)
    struct.pack_into('<I', tail, i - 4, bhash(old.replace(template, slot, 1)))
    info = hdr[0x134002]
    path = info[0x10:info.index(b'\0', 0x10)].decode()
    assert template in path, path
    hdr[0x134002] = bytes(rename_named(info, 0x10, path, path.replace(template, slot), LIST_PATH))
    return bytes(tail)


# Black spot in the cop skin atlas (SKIN1), measured on the 128x128 slot texture.
TREAD_UV = (0.7188, 0.0312)


def blacken_tread(raw, uv=TREAD_UV):
    """Template tire solid with its tread band's UVs pointed at a black spot of the cop skin.

    U2's tire keeps its own two textures (SKIN1 for the tread band, TIREBACK for the face): with any
    other texture the game doesn't draw traffic wheels at all. The tread samples the slot's skin, which
    now holds MW's cop atlas, so its UVs are moved to a black area of it."""
    out = bytearray(raw)

    def find(cid):
        i = out.find(struct.pack('<I', cid))
        assert i >= 0, '%x missing' % cid
        return i + 8, struct.unpack_from('<I', out, i + 4)[0]
    vo, vs = find(0x134b01)
    v0 = vo
    while out[v0] == 0x11:
        v0 += 1
    nverts = (vo + vs - v0) // 36
    go, gs = find(0x134b02)
    io, isz = find(0x134b03)
    idx = struct.unpack_from('<%dH' % (isz // 2), out, io)
    groups = [struct.unpack_from('<3fI3fIIIIIIII', out, go + 12 + 60 * k) for k in range((gs - 12) // 60)]
    tread = [g for g in groups if g[7] == 0]          # texture slot 0 = SKIN1
    assert tread, 'no tread group'
    for g in tread:
        for i in set(idx[g[13]:g[13] + g[3]]):
            assert i < nverts
            struct.pack_into('<2f', out, v0 + 36 * i + 28, *uv)
    return bytes(out)


def build_solid(start, t, g):
    """Serialise one U2 solid (0x80134010) at absolute offset `start`."""
    body = bytearray()

    def put(cid, payload, align=None):
        nonlocal body
        cur = start + 8 + len(body)
        body += aligned_chunk(cur, cid, payload, align) if align else chunk(cid, payload)

    h = bytearray(t['header'])
    struct.pack_into('<HH', h, 0x14, len(g.indices) // 3, len(g.verts) // 36)
    h[0x19] = len(g.textures)
    h[0x1A] = len(g.lightmats)
    struct.pack_into('<3f', h, 0x20, *g.bmin)
    struct.pack_into('<3f', h, 0x30, *g.bmax)
    put(0x134011, bytes(h), 16)
    put(0x134012, b''.join(struct.pack('<II', x, 0) for x in g.textures))
    put(0x134013, b''.join(struct.pack('<II', x, 0) for x in g.lightmats))
    if t.get('markers'):
        put(0x13401A, t['markers'], 16)

    mesh = bytearray()
    mstart = start + 8 + len(body) + 8

    def mput(cid, payload, align=None):
        nonlocal mesh
        cur = mstart + len(mesh)
        mesh += aligned_chunk(cur, cid, payload, align) if align else chunk(cid, payload)

    desc = bytearray(t['desc'])
    struct.pack_into('<I', desc, 0x10, len(g.groups))
    struct.pack_into('<I', desc, 0x24, len(g.indices) // 3)
    struct.pack_into('<I', desc, 0x34, len(g.verts) // 36)
    mput(0x134900, bytes(desc), 16)
    mput(0x134b01, bytes(g.verts), 0x80)
    grp = b''.join(struct.pack('<3fI3fIIIIIIII', *bmin, count, *bmax, tex, lm, 0, 0, 0, 0, st, fl)
                   for bmin, bmax, tex, lm, st, count, fl in g.groups)
    mput(0x134b02, grp, 16)
    mput(0x134b03, struct.pack('<%dH' % len(g.indices), *g.indices), 16)
    body += chunk(0x80134100, bytes(mesh))
    return chunk(0x80134010, bytes(body))


def fit_cv_length(tail, xmin, xmax):
    """The template's collision volume (chunk 0x80034020: 0x39201 = vertex records of 0x30 bytes, x y z at +0x10; a
    convex hull of the template sedan) stretched along x onto the MW body's length (own model, HANDOVER 3b 1): U2
    adaptation, MW's cop GEOMETRY.BIN has no collision volume. Width and height stay the template's (the MW box
    includes mirrors and the light bar)."""
    b = bytearray(tail)
    i = b.find(struct.pack('<I', 0x39201))
    assert i >= 0 and struct.unpack_from('<I', b, 0)[0] == 0x80034020
    n = struct.unpack_from('<I', b, i + 4)[0] // 0x30
    xs = [struct.unpack_from('<f', b, i + 8 + k * 0x30 + 0x10)[0] for k in range(n)]
    lo, hi = min(xs), max(xs)
    for k, x in enumerate(xs):
        struct.pack_into('<f', b, i + 8 + k * 0x30 + 0x10, xmin + (x - lo) * (xmax - xmin) / (hi - lo))
    print('collision volume: %d points, x %.2f..%.2f -> %.2f..%.2f' % (n, lo, hi, xmin, xmax))
    return bytes(b)


def own_markers(template, mw):
    """The body's FX position markers (chunk 0x13401A, 0x50 bytes each: name hash +0, rows, position +0x40; head /
    tail light points etc.) as MW's own body has them: MW's records whose name the template uses (both games use the
    same marker names and record layout). Without MW markers the template's stay."""
    if not mw:
        return template
    names = {struct.unpack_from('<I', template, o)[0] for o in range(0, len(template) - 0x4F, 0x50)}
    out = b''.join(mw[o:o + 0x50] for o in range(0, len(mw) - 0x4F, 0x50) if struct.unpack_from('<I', mw, o)[0] in names)
    return out or template


# B28/NF1: MW's damage part slots (World/CarPartID.h CARSLOTID_DAMAGE_*), by the part name in MW's cop solids
# (<CAR>_KIT00_DAMAGE<level>_<name>_<LOD>). The cop solid SPOILER is MW's DAMAGE_COP_SPOILER part.
MW_DAMAGE_SLOT = {
    'FRONT_WINDOW': 1, 'BODY': 2, 'COP_LIGHTS': 3, 'SPOILER': 4, 'LEFT_BRAKELIGHT': 6, 'RIGHT_BRAKELIGHT': 7,
    'LEFT_HEADLIGHT': 8, 'RIGHT_HEADLIGHT': 9, 'HOOD': 10, 'BUSHGUARD': 11, 'FRONT_BUMPER': 12, 'RIGHT_DOOR': 13,
    'RIGHT_REAR_DOOR': 14, 'TRUNK': 15, 'REAR_BUMPER': 16, 'REAR_LEFT_WINDOW': 17, 'FRONT_LEFT_WINDOW': 18,
    'FRONT_RIGHT_WINDOW': 19, 'REAR_RIGHT_WINDOW': 20, 'LEFT_DOOR': 21, 'LEFT_REAR_DOOR': 22,
}
# Slots outside VehiclePartDamageBehaviour::mSlotZoneMapList (VehiclePartDamage.cpp): MW never swaps them.
MW_UNZONED = {'SPOILER'}
# B103: MW's NIS cop car (IsNISCopCar: CARTYPE_COPMIDSIZEINT, nfsmw CarRender.cpp) draws CARSLOTID_DRIVER (43) only with
# NISCopCarDriverVisible (MW 0x9B0920, .bss = 0; read at 0x74EC64 in the car part draw, `and reg,[0x9B0920]` when type == 0x33). Its only
# writer, SetNISCopCarDriverVisible 0x737480, has no caller and no stored address, and no scene event sets it
# (ENISCopCarDoors only), so MW never draws that car's driver. U2 adaptation: U2 draws the body solid whole (the driver
# merged into it), so the driver is left out of this car's solids instead of skipped per part at draw time.
MW_NIS_COP = {'COPMIDSIZEINT'}


def body_only(name, mw_name):
    """B28/NF1: parts the body solid keeps when the zone parts are separate (the driver, DAMAGE0_BODY, unzoned parts)."""
    m = re.match(r'%s_KIT00_DAMAGE0_(.+)_[A-E]$' % mw_name, name)
    return not m or m.group(1) == 'BODY' or m.group(1) in MW_UNZONED or m.group(1) not in MW_DAMAGE_SLOT


def new_solid(body, name, markers):
    """B28/NF1: a solid header for an extra solid, copied from the template body's with its own name and hash."""
    h = rename_named(body['header'], 0xA4, body['name'], name, SOLID_NAME)
    struct.pack_into('<I', h, 0x10, bhash(name))
    t = {'header': bytes(h), 'desc': body['desc'], 'name': name}
    if markers:
        t['markers'] = markers
    return t


def main():
    # B43: port each MW car's actual wheel solids by default. Keep the old sedan cylinders
    # only as an explicit fallback. --mw-tires remains accepted for older rebuild commands.
    u2_tires = '--u2-tires' in sys.argv
    # B28/NF1: MW's damage parts as separate solids (default); --merged = the old single merged body.
    damage_parts = '--merged' not in sys.argv
    if damage_parts:
        if '--glasslenses' in sys.argv:
            LENS_ALIAS.update({bhash(n): bhash('WINDOW_REAR') for n in LENS_NAMES})
        else:   # B101: lamp lenses keep MW's names; WINDOW_REAR as before
            LENS_ALIAS[bhash('WINDOW_REAR')] = bhash('WINDOW_REAR')
            for n in LAMP_NAMES:
                TEXTURE_REMAP.pop(bhash(n), None)
    global TRAFFIC_GLASS
    TRAFFIC_GLASS = '--trafficglass' in sys.argv
    if '--u2driver' in sys.argv:
        TEXTURE_REMAP[0xBF19330C] = bhash('DRIVER')
    global PLAIN_FALLBACK, ALLOW_PLAIN
    PLAIN_FALLBACK = '--plainfallback' in sys.argv
    ALLOW_PLAIN = PLAIN_FALLBACK or '--allow-plainnothing' in sys.argv
    lib = next((x.split('=', 1)[1] for x in sys.argv if x.startswith('--u2lib=')), U2_LIBRARY_PATH)
    if not PLAIN_FALLBACK:
        U2_LIBRARY.update(read_u2_library(lib))
    sys.argv = [x for x in sys.argv if x not in ('--mwsuvdriver', '--mw-tires', '--u2-tires', '--merged', '--trafficglass', '--u2driver',
                                                 '--glasslenses', '--plainfallback', '--allow-plainnothing')
                and not x.startswith('--u2lib=')]
    mw_dir, mw_name, u2_dir, out_dir = sys.argv[1:5]
    # The car is named after the output folder; the U2 template car keeps its own names (e.g. a COPMIDSIZE car
    # type built on 4DR_SEDAN02's layout, loaded next to the real 4DR_SEDAN02).
    template = os.path.basename(os.path.normpath(u2_dir))
    slot = os.path.basename(os.path.normpath(out_dir))
    TEXTURE_REMAP[bhash('%s_SKIN1' % mw_name)] = bhash('%s_SKIN1' % slot)
    # The tread samples the slot's skin: COPMIDSIZE's black spot was measured by hand, other cars' are searched for.
    tread_uv = TREAD_UV
    if mw_name.upper() != 'COPMIDSIZE':
        tread_uv, level = cop_skin.dark_spot(cop_skin.load(mw_dir, mw_name)[0])
        print('tread spot %.4f %.4f (brightness %.0f%s)' % (tread_uv + (level, ', no black area' if level > 64 else '')))
    # Axle x positions: MW from ecar.TireOffsets. Own model (HANDOVER 3b 1 step B, default since 2026-10-25): the MW
    # body keeps its own length and the car type takes MW's wheel positions (carpool FillCopType). `--stretch` with
    # U2 axles (args 7-8, the template's wheel-arch centres) gives the old fit that lined MW's axles up with them.
    stretch = '--stretch' in sys.argv
    sys.argv = [x for x in sys.argv if x != '--stretch']
    mw_front, mw_rear = (float(x) for x in (sys.argv[5:7] or (1.75, -1.30)))
    fit = None
    if stretch:
        u2_front, u2_rear = (float(x) for x in (sys.argv[7:9] or (1.39, -1.37)))
        a = (u2_front - u2_rear) / (mw_front - mw_rear)
        fit = (a, u2_front - a * mw_front)
        print('wheelbase fit: x * %.3f %+.3f' % fit)
    mw = read_mw(os.path.join(mw_dir, 'GEOMETRY.BIN'))
    # B100: COPMIDSIZEINT (MW's arrest-scene cop car) names its intact body KIT00_BODY, not KIT00_DAMAGE0_BODY; it plays the
    # same part, so it takes that name here (its door parts are hinge-local: src/copdamage.cpp places them on its markers).
    if not any(re.match(r'%s_KIT00_DAMAGE0_BODY_[A-E]$' % mw_name, s.name) for s in mw):
        for s in mw:
            if re.match(r'%s_KIT00_BODY_[A-E]$' % mw_name, s.name):
                s.name = s.name.replace('_KIT00_BODY_', '_KIT00_DAMAGE0_BODY_')
    mw_markers = {re.match(r'.*_([A-E])$', s.name).group(1): s.markers for s in mw
                  if re.match(r'%s_KIT00_DAMAGE0_BODY_[A-E]$' % mw_name, s.name) and getattr(s, 'markers', None)}
    hdr, tsol, tail = read_template(os.path.join(u2_dir, 'GEOMETRY.BIN'))
    if slot != template:
        tail = rename_template(hdr, tsol, tail, template, slot)
    by_lod = {}
    for s in mw:
        m = re.match(r'%s_KIT00_(DAMAGE0_.+|DRIVER)_([A-E])$' % mw_name, s.name)
        if m and m.group(1) == 'DRIVER' and mw_name.upper() in MW_NIS_COP:
            print('B103: %s left out (MW never draws the NIS cop car\'s driver)' % s.name)
            continue
        if m and not m.group(1).endswith('_E'):
            by_lod.setdefault(m.group(2), []).append(s)
    tires = {re.match(r'.*_([A-E])$', s.name).group(1): s for s in mw if re.match(r'%s_KIT00_FRONT_TIRE_[A-E]$' % mw_name, s.name)}
    # B28/NF1: MW's damage parts, {(level, MW part name, LOD): solid} (KIT00_DAMAGE0_* intact, KIT00_DAMAGE1_* damaged).
    dmg = {}
    for s in mw:
        m = re.match(r'%s_KIT00_DAMAGE([01])_(.+)_([A-E])$' % mw_name, s.name)
        if m:
            dmg[(int(m.group(1)), m.group(2), m.group(3))] = s

    out = bytearray()
    built = []
    body_tmpl = {}
    for t in tsol:
        lod = t['name'][-1]
        g = Merged()
        if '_BODY_' in t['name']:
            src = by_lod.get(lod) or by_lod['A']
            if damage_parts:
                # B28/NF1: the body solid keeps only what MW never swaps: DAMAGE0_BODY, the driver and the parts outside
                # MW's zone map (COP_SPOILER). The zone parts become their own solids below.
                src = [s for s in src if body_only(s.name, mw_name)]
            for s in src:
                g.add(s, fit)
            if not stretch and t.get('markers'):
                t['markers'] = own_markers(t['markers'], mw_markers.get(lod) or mw_markers.get('A'))
            body_tmpl[lod] = (t, src)
        elif '_TIRE_' in t['name']:
            if not u2_tires:
                # U2 adaptation: retain the slot skin binding used by traffic rides while
                # keeping MW's wheel meshes, UVs and diffuse textures in the following slots.
                g._index(g.textures, bhash('%s_SKIN1' % slot))
            g.add(tires.get(lod) or tires['A'])
        else:
            raise SystemExit('unexpected template solid ' + t['name'])
        built.append((t, g))
        print('%-28s <- %d MW parts, %d verts, %d tris, %d materials' % (
            t['name'], len(by_lod.get(lod, [])) if '_BODY_' in t['name'] else 1, len(g.verts) // 36,
            len(g.indices) // 3, len(g.groups)))

    xmin, xmax = None, None
    if damage_parts:
        # B28/NF1: one solid per MW damage part, level and LOD (LODs as the template body has them), named
        # <SLOT>_DMG<level>_<MW CARSLOTID>_<LOD> (src/copdamage.cpp builds the same names). The damaged body
        # (level 1 of CARSLOTID_DAMAGE_BODY) keeps the driver, the unswapped parts and the body's markers; the intact
        # body is the template's <SLOT>_BODY_<LOD> above.
        for lod, (bt, body_src) in sorted(body_tmpl.items()):
            src_lod = lod if by_lod.get(lod) else 'A'   # the body's own LOD fallback (MW car without this LOD)
            for (level, part, plod), s in sorted(dmg.items(), key=lambda kv: (kv[0][1], kv[0][0])):
                if plod != src_lod or part not in MW_DAMAGE_SLOT or part in MW_UNZONED:
                    continue
                sid = MW_DAMAGE_SLOT[part]
                if part == 'BODY' and level == 0:
                    continue
                name = '%s_DMG%d_%d_%s' % (slot, level, sid, lod)
                g = Merged()
                if part == 'BODY':
                    g.add(s, fit)
                    for o in body_src:
                        if not re.match(r'%s_KIT00_DAMAGE0_BODY_' % mw_name, o.name):
                            g.add(o, fit)   # driver, COP_SPOILER
                    t = new_solid(bt, name, bt.get('markers'))
                else:
                    g.add(s, fit)
                    t = new_solid(bt, name, None)
                built.append((t, g))
                if level == 0 and lod == 'A':
                    xmin = g.bmin[0] if xmin is None else min(xmin, g.bmin[0])
                    xmax = g.bmax[0] if xmax is None else max(xmax, g.bmax[0])
                print('%-28s <- %s, %d verts, %d tris' % (name, s.name, len(g.verts) // 36, len(g.indices) // 3))

    if not stretch:
        body_a = next(g for t, g in built if t['name'].endswith('_BODY_A'))
        # B28/NF1: the hull still spans the whole intact car (body and its separate D0 parts), as the merged body did.
        lo = body_a.bmin[0] if xmin is None else min(xmin, body_a.bmin[0])
        hi = body_a.bmax[0] if xmax is None else max(xmax, body_a.bmax[0])
        tail = fit_cv_length(tail, lo, hi)

    # U2 finds a solid by binary search over the list header's name hashes, so the solids go in hash order. The
    # template's names happen to be sorted (4DR_SEDAN02_BODY_* < _TIRE_*); renamed, they may not be
    # (COPMIDSIZE_TIRE_* < _BODY_*), and the tires were never found: cops without wheels.
    built.sort(key=lambda tg: bhash(tg[0]['name']))
    # Layout: [zero chunk][0x80134001 list header][solids, each on a 0x80 boundary][tail].
    n = len(built)
    info = bytearray(hdr[0x134002])
    struct.pack_into('<I', info, 0xC, n)   # the list's solid count (the template's 5)
    info = bytes(info)
    h3 = b''.join(struct.pack('<II', bhash(t['name']), 0) for t, _ in built)

    def list_header(offsets):
        h4 = b''.join(struct.pack('<IIIIII', bhash(t['name']), o, sz, sz, 0, 0) for (t, _), (o, sz) in zip(built, offsets))
        return chunk(0x80134001, chunk(0x134002, info) + chunk(0x134003, h3) + chunk(0x134004, h4) + chunk(0x80134008, b''))

    body = bytearray(chunk(0, b''))
    lh_at = len(body)
    body += list_header([(0, 0)] * n)  # placeholder, same size as the final one
    offsets, pos = [], 8 + len(body)
    for t, g in built:
        if pos % 0x80:
            gap = (-(pos + 8)) % 0x80
            body += chunk(0, b'\0' * gap)
            pos += 8 + gap
        if u2_tires and '_TIRE_' in t['name']:
            assert pos % 0x80 == t['raw_off'] % 0x80, 'template solid alignment differs'
            blob = blacken_tread(t['raw'], tread_uv)
        else:
            blob = build_solid(pos, t, g)
        offsets.append((pos, len(blob)))
        body += blob
        pos += len(blob)
    final = list_header(offsets)
    body[lh_at:lh_at + len(final)] = final
    out += chunk(0x80134000, bytes(body))
    if len(out) % 0x80:
        out += chunk(0, b'\0' * ((-(len(out) + 8)) % 0x80))
    out += tail
    for (t, g) in built:
        assert len(g.verts) // 36 < 65536, t['name']

    if FALLBACKS:   # B101 guard: never write a model with a silent PLAINNOTHING substitution
        print('PLAINNOTHING GUARD: MW light materials missing from U2\'s library (mesh material, MW hash):')
        for name, h, f in sorted(set(FALLBACKS)):
            print('  %s light material %08X%s, flags 0x%X%s' % (name, h, '' if h in U2_LIBRARY else ' (not in U2)', f,
                                                             '' if f in U2_FLAGS else ' (not a U2 value)'))
        if not ALLOW_PLAIN:
            sys.exit('not written: map these in classify() (or pass --allow-plainnothing after checking them)')
    os.makedirs(out_dir, exist_ok=True)
    open(os.path.join(out_dir, 'GEOMETRY.BIN'), 'wb').write(out)
    # Textures go into U2's shared CARS/TEXTURES.BIN (build_textures.py); the slot's own pack stays empty.
    open(os.path.join(out_dir, 'TEXTURES.BIN'), 'wb').close()
    print('wrote', out_dir, len(out), 'bytes geometry')


if __name__ == '__main__':
    main()
