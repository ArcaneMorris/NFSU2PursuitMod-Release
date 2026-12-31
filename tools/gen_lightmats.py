"""Generate src/mw_lightmats.h: MW light material values for U2 light materials of the same name.

usage: python tools/gen_lightmats.py [MW root] [U2 root]

Light materials are 0x135200 chunks in GLOBAL/GLOBALB.BUN. The record (chunk + 8) is the same in both games up to U2's
size 0xA0: +0x0C name hash, +0x10 version (3), +0x14 name[28], +0x30 eLightMaterialData (nfsmw Ecstasy/eLight.hpp:
DiffuseMinScale first); MW's loader 0x501A10 and U2's 0x48E070 run
the same setup (MW 0x6BE180/0x6BE1B0 = U2 0x5BB590/0x5BB5B0, same offsets +0x50/+0x54). MW's record is 0xA8: two more
floats at the end (MetallicScale, SpecularHotSpot), which U2's record has no room for (U2 adaptation: dropped).
B101 fix (2026-11-30): this read from +0x34 until then, one float late, so DiffuseMinScale kept U2's value (the head
lamp copy drew dark: MW 2.0, U2 0.0; DRIVER MW 0.8, U2 1.0).
B93 driver (2026-11-25): U2's DRIVER light material is a blank one (values of PLAINNOTHING; no U2 car uses it, U2's
drivers use PLAINNOTHING) and drew MW's cop driver black; MW's cops draw it with MW's DRIVER values.
"""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
WANTED = ['DRIVER']
# B101 head lamps (live59: "they look like mirrors of the world"): U2's HEADLIGHTREFLECTOR / HEADLIGHTGLASS share MW's
# names but not their values (U2's reflector has no diffuse and a strong envmap: a mirror bowl). U2's own cars use them,
# so instead of overwriting (as DRIVER above), the cops get copies "MW_<name>" with MW's values: the loader hook registers
# each copy next to U2's record, convert_cop.py names the copy (COP_COPY_PREFIX).
# PLAINNOTHING (user 2026-12-22: no cop model may point to it, after B1 / B50 / B93 / B101 all drew parts black through it):
# the meshes MW itself gives PLAINNOTHING (BODY_PLAINNOTHING wheel wells / underbody, TIRE_KIT00_BACK) name a copy with
# MW's values, so any PLAINNOTHING left in a cop model is an error (check_lightmats.py). MW draws them black too.
# NF5 reflections (2026-12-31): every light material MW's cop meshes use whose values differ from U2's (BOTTOM is the same in
# both, DRIVER is overwritten above; CALIPER / BRAKEDISC meshes aren't in the converted models). DRIVERHEAD is the cops'
# body paint: MW names those meshes CARSKIN (0xD6D6080A), which its CarRenderInfo (ctor 0x75F5D0, +0xD8) replaces with the
# car type's stock base paint: part 0x350429BC for all 11 cop types -> light material DRIVERHEAD.
# U2's pool for them holds 220 (0x5BB700); its own library takes 186.
COPIES = ['HEADLIGHTREFLECTOR', 'HEADLIGHTGLASS', 'PLAINNOTHING', 'DRIVERHEAD', 'ALUMINUM', 'BRAKELIGHT', 'CARBONFIBER',
          'CARBONFIBER2', 'CHROME', 'CLEARPLASTIC', 'DECAL', 'DIABLOHP', 'DULLPLASTIC', 'GRILL', 'INTERIOR', 'LICENSEPLATE',
          'MAGCHROME', 'MAGGUNMETAL', 'MAGSILVER', 'MOLDINGS', 'RUBBER', 'WINDOWMASK', 'WINDSHIELD']
CARSKIN = 0xD6D6080A
COP_PAINT = 'DRIVERHEAD'
# MW values -> U2's shader units (both games' IDI_CAR_FX disassembled, NF5):
# reflection: MW ps_2_0 = envmap x saturate(min + range x facing^power) x alpha x 0.5 (setter 0x6C76E0 x1.0; the
#   ps_1_1 technique x0.5 in the setter instead); U2 ps_1_1 = envmap x (min + range x facing^power) x alpha x 2 (setter
#   0x5BD4A0 x0.5, shader x2 x2): U2 value = MW x 0.25.
#   MW saturates (min 2.0 / 3.0 materials: glass, chrome), U2's shader doesn't: env_curve() writes the capped curve.
# alpha: MW's setter uses a quarter of the range (0x8910F0 = 0.25), U2's all of it.
# alpha by name: MW 0x6BE1B0 / U2 0x5BB5B0 set +0x50 / +0x54 of glass names when the record loads (same values in both
#   games); the copies have other names, so the values are written here.
ENV_SCALE, ALPHA_RANGE = 0.25, 0.25
ALPHA_BY_NAME = {'CLEARPLASTIC': (0.4, 0.8), 'HEADLIGHTGLASS': (0.4, 0.8), 'WINDOWMASK': (0.3, 1.0), 'MOLDINGS': (0.3, 1.0),
                 'WINDSHIELD': (0.3, 1.0)}
COP_COPY_PREFIX = 'MW_'
U2_SIZE, MW_SIZE, FLOATS_AT = 0xA0, 0xA8, 0x30


def records(path):
    d = open(path, 'rb').read()
    out = {}
    i = d.find(struct.pack('<I', 0x135200))
    while i >= 0:
        size = struct.unpack_from('<I', d, i + 4)[0]
        r = d[i + 8:i + 8 + size]
        if size in (U2_SIZE, MW_SIZE) and struct.unpack_from('<I', r, 0x10)[0] == 3:
            name = r[0x14:0x34].split(b'\0')[0].decode('latin1')
            out[name] = r
        i = d.find(struct.pack('<I', 0x135200), i + 4)
    return out


def bhash(s):
    h = 0xFFFFFFFF
    for c in s.encode('latin1'):
        h = (h * 33 + c) & 0xFFFFFFFF
    return h


def fl(x):
    t = '%.9g' % x
    return t + ('f' if '.' in t or 'e' in t else '.0f')


def env_curve(lo, hi, power):
    """(min, max, power) whose lo + (hi - lo) x f^power follows MW's saturate(lo + (hi - lo) x f^power) best (f = facing,
    0.01..1 as both vertex shaders clamp it), and the RMS error left."""
    if max(lo, hi) <= 1.0:
        return (lo, hi, power), 0.0
    if lo == hi:
        return (1.0, 1.0, power), 0.0
    fs = [0.01 + 0.99 * i / 198 for i in range(199)]
    mw = [min(1.0, max(0.0, lo + (hi - lo) * f ** power)) for f in fs]

    def err(a, b, q):
        return (sum((a + (b - a) * f ** q - m) ** 2 for f, m in zip(fs, mw)) / len(fs)) ** 0.5
    best = (err(lo, hi, power), lo, hi, power)          # MW's own numbers, when the cap hardly shows
    a, b = min(1.0, lo), min(1.0, hi)                   # the capped ends, and the power that fits between them
    for i in range(1, 400):
        best = min(best, (err(a, b, i * 0.05), a, b, i * 0.05))
    return best[1:], best[0]


def to_u2(name, vals):
    """MW's 28 floats (+0x30..) in U2's shader units (above)."""
    v = list(vals)
    lo, hi = ALPHA_BY_NAME.get(name, (v[8], v[9]))      # +0x50 / +0x54
    v[8], v[9] = lo, lo + (hi - lo) * ALPHA_RANGE
    (lo, hi, power), e = env_curve(v[20], v[24], v[19])  # +0x80 envmap min scale, +0x90 max scale, +0x7C power
    if (lo, hi, power) != (v[20], v[24], v[19]):
        print('  %-19s envmap %.2f..%.2f ^%.2f -> %.2f..%.2f ^%.2f (capped as MW, error %.2f)' % (
            name, v[20], v[24], v[19], lo, hi, power, e))
    v[19], v[20], v[24] = power, lo * ENV_SCALE, hi * ENV_SCALE
    return v


def main():
    mw =sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, '..', '..', 'Need For Speed Most Wanted Black Edition')
    u2 = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, '..', '..', 'Need for Speed - Underground 2')
    mwr = records(os.path.join(mw, 'GLOBAL', 'GLOBALB.BUN'))
    u2r = records(os.path.join(u2, 'GLOBAL', 'GLOBALB.BUN'))
    rows, copies = [], []
    for name in WANTED + COPIES:
        m, u = mwr[name], u2r[name]
        assert len(m) == MW_SIZE and len(u) == U2_SIZE, name
        h = bhash(name)
        assert struct.unpack_from('<I', m, 0x0C)[0] == h == struct.unpack_from('<I', u, 0x0C)[0], name
        assert COP_COPY_PREFIX + name not in u2r, name
        vals = to_u2(name, struct.unpack_from('<%df' % ((U2_SIZE - FLOATS_AT) // 4), m, FLOATS_AT))
        (rows if name in WANTED else copies).append((name, h, vals, struct.unpack_from('<2f', m, U2_SIZE)))
    out = os.path.join(HERE, '..', 'src', 'mw_lightmats.h')
    with open(out, 'w', newline='\n') as f:
        f.write('// Generated by tools/gen_lightmats.py from MW GLOBAL/GLOBALB.BUN. Do not edit.\n'
                '// MW light material values (eLightMaterialData, record +0x30..+0xA0, U2\'s record size) for U2 light\n'
                '// materials of the same name.\n'
                '#pragma once\nnamespace mwlightmats {\n'
                'struct LightMaterial { const char* name; unsigned int hash; float values[%d]; };\n'
                'inline const LightMaterial kLightMaterials[] = {\n' % ((U2_SIZE - FLOATS_AT) // 4))
        for name, h, vals, dropped in rows:
            f.write('    {"%s", 0x%08Xu, {%s}},   // MW +0xA0 %g %g dropped (U2 record 0xA0)\n' % (
                name, h, ', '.join(fl(v) for v in vals), *dropped))
        f.write('};\n'
                '// B101: cop-only copies: U2\'s record <source> registered again as <copy> with MW\'s values of <source>\n'
                '// (NF5: reflection and alpha in U2 shader units, gen_lightmats.py to_u2).\n'
                'struct CopyMaterial { const char* source; unsigned int sourceHash; const char* copy; unsigned int copyHash;'
                ' float values[%d]; };\n'
                'inline const CopyMaterial kCopMaterials[] = {\n' % ((U2_SIZE - FLOATS_AT) // 4))
        for name, h, vals, dropped in copies:
            f.write('    {"%s", 0x%08Xu, "%s%s", 0x%08Xu, {%s}},   // MW +0xA0 %g %g dropped\n' % (
                name, h, COP_COPY_PREFIX, name, bhash(COP_COPY_PREFIX + name), ', '.join(fl(v) for v in vals), *dropped))
        f.write('};\n}  // namespace mwlightmats\n')
    print('wrote', out, len(rows), 'light materials,', len(copies), 'cop copies')


if __name__ == '__main__':
    main()
