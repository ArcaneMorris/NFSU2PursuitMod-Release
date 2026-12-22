"""Generate src/mw_breakermodels.h: MW pursuit breaker meshes (intact models) from Most Wanted's TRACKS/STREAML2RA.BUN.

usage: python tools/gen_breakermodels.py "<MW>/TRACKS/STREAML2RA.BUN" src/mw_breakermodels.h

Each model is a scenery solid (chunk 0x80134010 in a 0x80134000 list; nfsgeom.read_mw). Vertex positions are the
first 12 bytes of each stream vertex (stride = stream bytes / its materials' vertex count); indices are uint16 per
material, relative to the material's stream. Output: one triangle list per model in model space (MW z up, metres) with
per-face normals; the mod lights and places it (stage 2 prototype: untextured). Supports = clusters of vertices within
0.6 m of the base (the legs / posts MW models as separate support smackables), the mod's collision circles.
Textures: each material's diffuse texture (solid texture list [material diffuse index]) is looked up in the TPKs of
STREAML2RA.BUN (plain packs: 0x33310004 info -> hash +0x24, data offset +0x30, size +0x44, bits +0x4A; 0x33310005
format: fourcc +0x14); the header records its file offset and format, and the mod reads the top mip from the MW install
at runtime. Vertex layout (36-byte stream): position, normal, colour (BGRA, baked light), uv.
Which solid belongs to which breaker script: the models are root models of MW's compound smackables (L2RA.BUN
container 0x8003410B, one 0x3410C record per compound: {root solid hash, node count, ...} then 16-byte nodes with the
frag solid hashes). Water tower = XO_ROSEWATERTOWERB_1B_DW_00 (frags RWTOWERB_FRAG*, watertowersupport_seq); scaffold
wall XS_SCAFFOLD_2B_LR_00 (SCAFFOLD_2B_FRAG*) and beach scaffold XO_BEACHSCAFFOLD_1B_00 (BEACHSCAFFOLD_FRAG*) for
scaffoldsupport_seq / woodenscaffold_seq. 2026-10-31 (all standing breakers): radio tower (removed 2026-11-03, below), greenhouse XB_GREENHOUSEA_1B_CK_00,
gazebo XO_OBJ_GAZEBO_1B_00, Hinkley sign XS_HICKLEY_SIGNLOWER_1B_00 (hinkleybase_seq; 2026-12-21: was the upper sign,
which MW places 18.5 m above the lower one, now its part), sailboat XO_SAILBOATC_CK_1B_00,
rolling donut XB_ROLLINGDONUT_1B_BK_00 (donut_seq; next to the donut shop roof in MW's world). The pairing of a script
to its model is by name (the smackable -> script link is data: vault smackable EventSequencer RefSpec, third dword =
the script's hash; the model -> smackable link is not decoded). Not imported: gasstationroof and the drive-in screen (model starts 2.7 m up, its posts
are the drivein smackable): their support layout is not decoded.
2026-11-03 (live11/12: the radio tower never fell): XO_CP_RADIOTOWERRED_1B_LB_00 was MW's decorative tower (no
hierarchy: one immobile radiotowersupport body). MW's breakable tower is two placements: XO_RADIOTOWERLOWER_1B_LB_00
(frags RADIOTOWERLOWER_FRAG*, radiotowersupport_seq) with XO_RADIOTOWERHIGHER_1B_LB_00 (RADIOTOWERHIGHER_1B_FRAG*,
radiotower_seq) 34.3 m above it (instances at 1855 2172, 1147 -83, 4316 498); radiotower_seq alone = the higher part.
Removed the same day (every piece is radiotowersupport_frag, DETACH 0, IMMOBILE_OBJECT_COLLISIONS: nothing knocked them
loose) and restored 2026-11-10 with MW's explosion (ESpawnExplosion, kBreakerExplosions below): IMMOBILE_OBJECT_COLLISIONS
only holds a body in object collisions; the script's explosions push the pieces (Smackable::OnExplosion 0x677100).
kBreakerExplosions (2026-11-10): each model's script ESpawnExplosion static data {fPosition, fSpeed, fRadius,
fStartRadius, fEffectThis, fDoesDamage, fIncludePlayers, fExcludeVehicles, fExcludeSmackables} (nfsmw
ESpawnExplosion.hpp); fPosition = the name of a marker node (flags 0x60) in the model's collision bounds, its centre in
the model frame. Part models' scripts (e.g. woodenscaffold_seq) aren't included; markers outside the model's own
bounds and its parts' bounds are skipped, as MW's handler 0x63B120 fires none (water tower, concrete slab: those markers
are in other objects' bounds; the Hinkley marker is in the lower sign, now the root).
"""
import os
import struct
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nfsgeom
import tpk

MODELS = (('XO_ROSEWATERTOWERB_1B_DW_00', 'watertowersupport_seq'),
          ('XS_SCAFFOLD_2B_LR_00', 'scaffoldsupport_seq'),
          ('XO_BEACHSCAFFOLD_1B_00', 'woodenscaffold_seq'),
          ('XO_RADIOTOWERLOWER_1B_LB_00', 'radiotowersupport_seq'),
          ('XO_RADIOTOWERHIGHER_1B_LB_00', 'radiotower_seq'),
          ('XB_GREENHOUSEA_1B_CK_00', 'greenhouse_seq'),
          ('XO_OBJ_GAZEBO_1B_00', 'gazebo_seq'),
          ('XS_HICKLEY_SIGNLOWER_1B_00', 'hinkleybase_seq'),
          ('XO_SAILBOATC_CK_1B_00', 'sailboat_seq'),
          ('XB_ROLLINGDONUT_1B_BK_00', 'donut_seq'),
          ('XO_DONUTSHOPROOF_MD_00', 'donutshoproof_seq'),
          ('XB_SEAFOODPLACEPATIOA_1B_00', 'seafoodpatio_seq'),
          ('XO_COLLASPEFLOOR_1B_00', 'heavyconcrete_seq'),
          ('XB_CT_TIRESHOPAWNING_1B_00', 'donutshoproof_seq'),
          ('XO_TC_LIGHTSUPPORTTOPMID_1B_00', 'radiotowersupport_seq'))

# 2026-12-21: the amphitheatre light truss is ported (WMAmphitheatre, radiotowersupport_seq #2): root = the middle truss
# top XO_TC_LIGHTSUPPORTTOPMID_1B_00, parts = MW's three bases (supports, ~24.4 m apart) and the two outer tops at MW's
# placement (761 218 / 774 197 / 788 177, tops 12 m up). Each base runs radiotowersupport_seq; its explosion markers are
# in its own bounds (resolved in the base's frame, 0x63B120) at the neighbouring post tops, and only the hit base fires
# its own (BreakerExplosion support). Not ported: the strip-mall "Rio" sign (XS_RIO*): its two bottoms are 15-16 m beams
# on the ground, which the support circles (8 of ~1.2 m) can't stand in for.
ROOT_SCRIPT, PART_SMACKABLE = {}, {}

# Separate parts MW places around a breaker's model (scenery instances, mw_instances.py): (part solid, count, support).
# The layout is the first MW placement of the model that has all its parts within 16 m; each part is baked into the
# model's mesh in the model's frame (MW instance rows = axes, world = v x R + position) and every support part gives one
# collision circle (the part's base vertices). User 2026-11-01: gazebo had one support, sailboat none.
# 2026-12-01 (user: the huge wheel): MW's tire shop = the donut shop's scripts on other models. STREAML2RA smackable
# placements (chunk 0x34027: smackable key, position) put woodroofsupport (donutshoproofsupport_seq) on the 4 x
# XB_CT_TIRESHOPPOST_1B_00 under XB_CT_TIRESHOPAWNING_1B_00 (woodroof, donutshoproof_seq), with XO_ROLLINGTIRE_1B_BK_00
# (bigrollingtorus, donut_seq) on the awning (MW placement 503 2588 174).
# Live11 (user): the rolling donut belongs on the donut shop roof (MW places XB_ROLLINGDONUT_1B_BK_00 3.1 m above the
# roof's origin); the concrete slab is part of the scaffolds: heavyconcrete_seq's slab (smackable heavyconcreteobject)
# stands on 5 x XO_BEACHSCAFFOLD_1B_00 (smackable woodenscaffolding) in MW's placements at 4798 694 / 4215 504 / 920 521.
PARTS = {'XO_OBJ_GAZEBO_1B_00': [('GAZEBOSUPPORT_1B_00', 7, True)],
         'XO_SAILBOATC_CK_1B_00': [('XO_BOATSUPPORT_A_CK_1B_00', 6, True), ('XO_SAILBOATCMAST_1B_00', 1, False)],
         'XO_DONUTSHOPROOF_MD_00': [('XO_DONUTSHOPPOST_MD_00', 4, True), ('XB_ROLLINGDONUT_1B_BK_00', 1, False)],
         'XB_SEAFOODPLACEPATIOA_1B_00': [('XB_SEAFOODPLACESUPPORT_1B_00', 3, True)],
         'XO_COLLASPEFLOOR_1B_00': [('XO_BEACHSCAFFOLD_1B_00', 5, True)],
         'XB_CT_TIRESHOPAWNING_1B_00': [('XB_CT_TIRESHOPPOST_1B_00', 4, True), ('XO_ROLLINGTIRE_1B_BK_00', 1, False)],
         'XO_RADIOTOWERLOWER_1B_LB_00': [('XO_RADIOTOWERHIGHER_1B_LB_00', 1, False, 40.0)],
         'XS_HICKLEY_SIGNLOWER_1B_00': [('XS_HICKLEY_SIGNUPPER_1B_0', 1, False, 20.0)],
         'XO_TC_LIGHTSUPPORTTOPMID_1B_00': [('XO_TC_LIGHTSUPPORTBASE_1B_00', 1, True, 30.0),
                                            ('XO_TC_LIGHTSUPPORTBASEL_1B_00', 1, True, 30.0),
                                            ('XO_TC_LIGHTSUPPORTBASER_1B_00', 1, True, 30.0),
                                            ('XO_TC_LIGHTSUPPORTTOPLEFT_1B_00', 1, False, 30.0),
                                            ('XO_TC_LIGHTSUPPORTTOPR_1B_00', 1, False, 30.0)]}

# NF6 stage 2/3: MW's roadblock props (AICopManager::CreateRoadBlock, PC 0x43DD30: IPlaceableScenery::CreateInstance
# (solid, smackable key)). (solid, smackable, its EventSequencer script, MW's mixed-case name for the bounds lookup).
# sawhorse: smackable sawhorse (parent lightwoodenobject <- wood) whose EventSequencer RefSpec key 0xF028F877 is
# 'genericsmackable' (L2RA script chunk 0x10C080, no '_seq' name); its ESpawnFragment FRAG01..05 -> genericwood_frag.
# spike belt: smackable spikestrip (behaviour SpikeStrip, no script, no hierarchy): one body.
PROPS = (('XO_SAWHORSE_1B_00', 'sawhorse', 'genericsmackable', 'XO_Sawhorse_1b_00'),
         ('XO_SPIKEBELT_1B_DW_00', 'spikestrip', None, 'XO_SpikeBelt_1b_DW_00'))


def part_layout(bun, name):
    """[(part solid, support, R 9 floats, offset xyz in the model's frame)] for one MW placement of `name`."""
    import math
    import mw_instances
    d = open(bun, 'rb').read()
    inst = [i for sec in mw_instances.sections(d) for i in sec[1]]
    want = {nfsgeom.bhash(p[0]): p[:3] for p in PARTS[name]}
    reach = max([16.0] + [p[3] for p in PARTS[name] if len(p) > 3])   # optional 4th: search radius (radio tower 34 m)
    mh = nfsgeom.bhash(name)
    for _, pm, rm, model in inst:
        if model != mh:
            continue
        near = [(want[m2], p2, r2) for _, p2, r2, m2 in inst if m2 in want and math.dist(pm, p2) < reach]
        if reach > 16.0:   # wide search: only the nearest n of each part
            near = [x for p in PARTS[name] for x in sorted((y for y in near if y[0][0] == p[0]),
                                                           key=lambda y: math.dist(pm, y[1]))[:p[1]]]
        if all(sum(1 for w, _, _ in near if w[0] == p[0]) >= p[1] for p in PARTS[name]):
            out = []
            for (pn, _, sup), pp, rp in near:
                rel = [pp[i] - pm[i] for i in range(3)]
                off = [sum(rel[k] * rm[3 * a + k] for k in range(3)) for a in range(3)]   # (p - pm) x Rm^T
                rl = [sum(rp[3 * r + k] * rm[3 * c + k] for k in range(3)) for r in range(3) for c in range(3)]   # Rp x Rm^T
                out.append((pn, sup, rl, off))
            return out
    raise SystemExit('no complete placement of %s' % name)


def triangles(s):
    """[(material index, [(xyz, uv, bgra)] x 3)] in material order."""
    idx = struct.unpack('<%dH' % (len(s.indices) // 2), s.indices)
    out, ip = [], 0
    for mi, m in enumerate(s.materials):
        st = s.streams[min(m.stream, len(s.streams) - 1)]
        tot = sum(x.nverts for x in s.materials if x.stream == m.stream)
        stride = len(st) // max(tot, 1)
        for t in range(m.ntris):
            tri = []
            for v in idx[ip + 3 * t: ip + 3 * t + 3]:
                o = v * stride
                if o + 12 > len(st):
                    continue
                xyz = struct.unpack_from('<3f', st, o)
                uv = struct.unpack_from('<2f', st, o + 28) if stride >= 36 else (0.0, 0.0)
                col = struct.unpack_from('<I', st, o + 24)[0] if stride >= 28 else 0xFF808080
                tri.append((xyz, uv, col))
            if len(tri) == 3:
                out.append((mi, tri))
        ip += m.ntris * 3
    return out


def texture_table(bun_bytes, want):
    """{hash: (file offset of the top mip, width, height, fourcc)} for plain TPKs holding the wanted hashes."""
    found = {}
    d = bun_bytes
    for start, size in tpk.find_tpks(d):
        c = {}

        def walk(o, end):
            for oo, cid, sz in tpk._chunks(d, o, end):
                if cid in (0xB3310000, 0xB3320000):
                    walk(oo + 8, oo + 8 + sz)
                elif cid:
                    c[cid] = (oo, sz)
        walk(start + 8, start + 8 + size)
        if 0x33310004 not in c or 0x33310005 not in c or 0x33320002 not in c:
            continue
        io, isz = c[0x33310004]
        fo, _ = c[0x33310005]
        do, _ = c[0x33320002]
        base = do + 8 + 0x78
        for i in range(isz // 0x7C):
            info = d[io + 8 + 0x7C * i: io + 8 + 0x7C * (i + 1)]
            h = struct.unpack_from('<I', info, 0x24)[0]
            if h in want and h not in found:
                place = struct.unpack_from('<I', info, 0x30)[0]
                w, hh = struct.unpack_from('<HH', info, 0x44)
                fourcc = d[fo + 8 + 0x20 * i + 0x14: fo + 8 + 0x20 * i + 0x18].decode('latin1')
                found[h] = (base + place, w, hh, fourcc)
    return found


def main(bun, out):
    import mw_pieces
    want = {n for n, _ in MODELS} | {p[0] for parts in PARTS.values() for p in parts} | {p[0] for p in PROPS}
    tracks = os.path.dirname(os.path.abspath(bun))
    ctx = mw_pieces.Context(tracks, os.path.join(tracks, '..', 'GLOBAL', 'attributes.bin'), open(bun, 'rb').read(), want)
    from vlt import hash32
    l2ra = open(os.path.join(tracks, 'L2RA.BUN'), 'rb').read()
    for name, _, script, mixed in PROPS:
        ctx.mixed[name] = (mixed, len(mixed))   # MW's own spelling (CreateInstance argument): its bounds collection
        if script:
            ctx.scripts[script] = mw_pieces.script_fragments_by_key(l2ra, hash32(script))
    fragh = ctx.frag_models(want)
    solids, by_hash = {}, {}
    for s in nfsgeom.read_mw(bun):
        if s.name in want and s.name not in solids:   # first copy (some solids appear in several sections)
            solids[s.name] = s
        h = nfsgeom.bhash(s.name) if s.name else 0
        if h in fragh and h not in by_hash:
            by_hash[h] = s
            solids.setdefault(s.name, s)
    texwant = {s.textures[m.diffuse] for s in solids.values() for m in s.materials if m.diffuse < len(s.textures)}
    textab = texture_table(open(bun, 'rb').read(), texwant)
    texlist = sorted(textab)
    w = ['// Generated by tools/gen_breakermodels.py from Need for Speed Most Wanted TRACKS/STREAML2RA.BUN. Do not edit.',
         '#pragma once\n#include <cstring>\n\nnamespace mw {\n',
         '// MW breaker meshes (intact scenery solids), model space: MW z up, metres. Triangles as 9 floats each.',
         '// Textures: top mip in STREAML2RA.BUN at `offset` (DXT1 / DXT3). Per triangle: xyz (9 floats), uv (6), bgra (3),',
         '// material texture index (-1 none).',
         'struct BreakerTexture { unsigned hash, offset; int w, h, dxt; };',
         'struct BreakerModel { const char* solid; const char* sequencer; int tris; const float* xyz; float lo[3], hi[3];',
         '                      int supports; float support[8][3]; const float* uv; const unsigned* bgra; const signed char* tex;',
         '                      bool partSupports; int pieceFirst, pieces; };   // partSupports: supports = the MW separate support parts (PARTS); pieces: kBreakerPieces',
         '// NF11 1d/1e: the MW pieces a breaker comes apart into when it fires (tools/mw_pieces.py). Mesh in the body frame',
         '// (the piece solid own frame = its root or part model frame); frame = rows 3x3 + translation, body -> breaker model;',
         '// box = 15 floats each (centre, half sizes, rows = box axes) in the body frame; MW smackable / rigidbodyspecs values.',
         'struct BreakerPiece { const char* solid; const char* smackable; int tris; const float* xyz; const float* uv;',
         '                      const unsigned* bgra; const signed char* tex; float frame[12]; int boxes; const float* box;',
         '                      float mass, inertia[3], cog[3], radius, half[3], detach, gravity, groundFriction[2], groundElasticity[3],',
         '                      groundMomentScale[3], drag[3], dragAngular[3], objFriction[2], objElasticity[3], objMomentScale[3],',
         '                      sleepVelocity; bool noGround, immobile; float wallFriction[2], wallElasticity[3]; bool noWorld;',
         '                      const unsigned char* boxFlags = nullptr; };   // per box MW BoundFlags (0x2 world, 0x4 objects, 0x8 ground, 0x1 disabled); null: all',
         '']
    w.append('inline const BreakerTexture kBreakerTextures[%d] = {' % len(texlist))
    for h in texlist:
        off, tw, th, fcc = textab[h]
        w.append('    {0x%08X, 0x%X, %d, %d, %d},   // %s' % (h, off, tw, th, 3 if fcc == 'DXT3' else 5 if fcc == 'DXT5' else 1, fcc))
    w.append('};\nconstexpr int kBreakerTextureCount = %d;\n' % len(texlist))
    def texidx(so, mi):
        m = so.materials[mi]
        h = so.textures[m.diffuse] if m.diffuse < len(so.textures) else None
        return texlist.index(h) if h in textab else -1

    rows, emitted = [], set()
    piece_rows, piece_mesh, piece_of = [], set(), {}

    def emit_pieces(name, seq, layout, fb=None):
        """kBreakerPieces rows of one model (root pieces, then each part's), mesh arrays emitted once per solid."""
        rseq = seq
        if name in ROOT_SCRIPT:
            rseq, rsm = ROOT_SCRIPT[name]
            fb = fb or ctx.smack.get(hash32(rsm))
        fb = fb or ctx.seq_smackable(rseq) or (rseq, {})
        groups = [(mw_pieces.bodies_of(ctx, name, rseq, fb, by_hash, solids), [1, 0, 0, 0, 1, 0, 0, 0, 1], [0, 0, 0])]
        for pn, _, rl, off in layout:
            script = mw_pieces.PART_SCRIPT.get(pn)
            psm = ctx.smack.get(hash32(PART_SMACKABLE[pn])) if pn in PART_SMACKABLE else None
            groups.append((mw_pieces.bodies_of(ctx, pn, script, psm or ctx.seq_smackable(script) or fb, by_hash, solids), rl, off))
        first = len(piece_rows)
        fl = lambda x: ('%.6g' % x) + ('' if any(c in '%.6g' % x for c in '.e') else '.0') + 'f'
        f3 = lambda v: '{%s}' % ', '.join(fl(x) for x in v)
        for bodies, rl, off in groups:
            for label, so, boxes, ph in bodies:
                pid = 'kP' + ''.join(c for c in so.name.title() if c.isalnum())
                tr = triangles(so)
                if so.name not in piece_mesh:
                    piece_mesh.add(so.name)
                    w.append('inline const float %s[] = {' % pid)
                    w.extend('    ' + ', '.join('%.4ff' % c for v in t for c in v[0]) + ',' for _, t in tr)
                    w.append('};\ninline const float %sUv[] = {' % pid)
                    w.extend('    ' + ', '.join('%.5ff' % c for v in t for c in v[1]) + ',' for _, t in tr)
                    w.append('};\ninline const unsigned %sBgra[] = {' % pid)
                    w.extend('    ' + ', '.join('0x%08X' % v[2] for v in t) + ',' for _, t in tr)
                    w.append('};\ninline const signed char %sTex[] = {' % pid)
                    w.append('    ' + ', '.join(str(texidx(so, mi)) for mi, _ in tr) + ',')
                    w.append('};')
                bid = 'kPieceBoxes%d' % len(piece_rows)
                w.append('inline const float %s[] = {' % bid)
                w.extend('    ' + ', '.join('%.3ff' % x for x in list(c) + list(h) + list(ax)) + ',' for c, h, ax, _ in boxes)
                w.append('};')
                w.append('inline const unsigned char %sFlags[] = {%s};' % (bid, ', '.join('0x%X' % f for _, _, _, f in boxes)))
                piece_rows.append('    {"%s", "%s", %d, %s, %sUv, %sBgra, %sTex, %s, %d, %s, %.1ff, %s, %s, %.3ff, %s, %.1ff, %.2ff, %s, %s, %s, %s, %s, %s, %s, %s, %.2ff, %s, %s, %s, %s, %s, %s},' % (
                    so.name, ph['smackable'], len(tr), pid, pid, pid, pid, f3(list(rl) + list(off)), len(boxes), bid,
                    ph['mass'], f3(ph['inertia']), f3(ph['cog']), ph['radius'], f3(ph['half']), ph['detach'], ph['gravity'], f3(ph['gfric']),
                    f3(ph['gel']), f3(ph['gms']), f3(ph['drag']), f3(ph['adrag']), f3(ph['ofric']), f3(ph['oel']), f3(ph['oms']),
                    ph['sleep'], 'true' if ph['noground'] else 'false', 'true' if ph['immobile'] else 'false',
                    f3(ph['wfric']), f3(ph['wel']), 'true' if ph['noworld'] else 'false', bid + 'Flags'))
                print('   piece %-34s %-24s %7.0f kg, %d boxes' % (so.name, ph['smackable'], ph['mass'], len(boxes)))
        return first, len(piece_rows) - first

    for name, seq in MODELS:
        s_ = solids[name]
        full = [(s_, mi, t) for mi, t in triangles(s_)]
        part_sup = []
        layout = part_layout(bun, name) if name in PARTS else []
        if name not in piece_of:
            piece_of[name] = emit_pieces(name, seq, layout)
        if name in PARTS:
            for pn, sup, rl, off in layout:
                ps = solids[pn]
                moved = []
                for mi, t in triangles(ps):
                    moved.append((ps, mi, [(tuple(sum(v[0][k] * rl[3 * k + a] for k in range(3)) + off[a] for a in range(3)), v[1], v[2]) for v in t]))
                full += moved
                if sup:
                    pp = [v[0] for _, _, t in moved for v in t]
                    zb = min(q[2] for q in pp)
                    base = [q for q in pp if q[2] < zb + 0.6]
                    cx = sum(q[0] for q in base) / len(base); cy = sum(q[1] for q in base) / len(base)
                    part_sup.append((cx, cy, max(((q[0] - cx) ** 2 + (q[1] - cy) ** 2) ** 0.5 for q in base) + 0.15))
        tris = [[v[0] for v in t] for _, _, t in full]
        pts = [p for t in tris for p in t]
        lo = [min(p[i] for p in pts) for i in range(3)]
        hi = [max(p[i] for p in pts) for i in range(3)]
        ident = 'k' + ''.join(c for c in name.title() if c.isalnum())
        # supports: clusters of vertices within 0.6 m of the base (legs / posts), as circles in model x, y
        base = [p for p in pts if p[2] < lo[2] + 0.6]
        groups = []
        for p in base:
            for g in groups:
                if (g[0][0] - p[0]) ** 2 + (g[0][1] - p[1]) ** 2 < 1.44:
                    g.append(p); break
            else:
                groups.append([p])
        sup = []
        for g in groups[:8]:
            cx = sum(q[0] for q in g) / len(g); cy = sum(q[1] for q in g) / len(g)
            r = max(((q[0] - cx) ** 2 + (q[1] - cy) ** 2) ** 0.5 for q in g) + 0.15
            sup.append((cx, cy, r))
        if part_sup:
            sup = part_sup[:8]
        sups = ', '.join('{%.3ff, %.3ff, %.3ff}' % t for t in sup)
        rows.append('    {"%s", "%s", %d, %s, {%.3ff, %.3ff, %.3ff}, {%.3ff, %.3ff, %.3ff}, %d, {%s}, %sUv, %sBgra, %sTex, %s, %d, %d},' % (name, seq, len(tris), ident, *lo, *hi, len(sup), sups, ident, ident, ident, 'true' if part_sup else 'false', *piece_of[name]))
        if name in emitted:
            continue
        emitted.add(name)
        w.append('inline const float %s[] = {' % ident)
        for t in tris:
            w.append('    ' + ', '.join('%.4ff' % c for p in t for c in p) + ',')
        w.append('};')
        w.append('inline const float %sUv[] = {' % ident)
        for _, _, t in full:
            w.append('    ' + ', '.join('%.5ff' % c for v in t for c in v[1]) + ',')
        w.append('};')
        w.append('inline const unsigned %sBgra[] = {' % ident)
        for _, _, t in full:
            w.append('    ' + ', '.join('0x%08X' % v[2] for v in t) + ',')
        w.append('};')
        w.append('inline const signed char %sTex[] = {' % ident)
        w.append('    ' + ', '.join(str(texidx(so, mi)) for so, mi, _ in full) + ',')
        w.append('};')
        print(name, len(tris), 'tris, bbox', [round(x, 2) for x in lo], [round(x, 2) for x in hi], 'supports', [tuple(round(v, 2) for v in t) for t in sup])
    # NF6: roadblock props - intact mesh, the root bounds box (model frame; MW SpikeStrip takes its half dims around the
    # model origin, GetHalfDimensions), the smackable's DETACH_FORCE / MASS and the pieces its script spawns
    prop_rows = []
    for name, smack, script, _ in PROPS:
        sm = ctx.smack[hash32(smack)]
        first, count = emit_pieces(name, script, [], fb=sm)
        so = solids[name]
        tr = triangles(so)
        pid = 'kP' + ''.join(c for c in so.name.title() if c.isalnum())
        if so.name not in piece_mesh:
            piece_mesh.add(so.name)
            w.append('inline const float %s[] = {' % pid)
            w.extend('    ' + ', '.join('%.4ff' % c for v in t for c in v[0]) + ',' for _, t in tr)
            w.append('};\ninline const float %sUv[] = {' % pid)
            w.extend('    ' + ', '.join('%.5ff' % c for v in t for c in v[1]) + ',' for _, t in tr)
            w.append('};\ninline const unsigned %sBgra[] = {' % pid)
            w.extend('    ' + ', '.join('0x%08X' % v[2] for v in t) + ',' for _, t in tr)
            w.append('};\ninline const signed char %sTex[] = {' % pid)
            w.append('    ' + ', '.join(str(texidx(so, mi)) for mi, _ in tr) + ',')
            w.append('};')
        pts = [v[0] for _, t in tr for v in t]
        lo = [min(p[i] for p in pts) for i in range(3)]
        hi = [max(p[i] for p in pts) for i in range(3)]
        coll = mw_pieces.collection_for(ctx.colls, name, ctx.mixed)
        root = coll[0] if coll else mw_pieces.mesh_node(so)
        bc = mw_pieces.to_model(root['pivot'])
        bh = (root['half'][2], root['half'][0], root['half'][1])
        val = sm[1]
        prop_rows.append('    {"%s", "%s", %d, %s, %sUv, %sBgra, %sTex, {%.4ff, %.4ff, %.4ff}, {%.4ff, %.4ff, %.4ff}, {%.4ff, %.4ff, %.4ff}, '
                         '{%.4ff, %.4ff, %.4ff}, %.1ff, %.1ff, %d, %d},' % (
                             name, smack, len(tr), pid, pid, pid, pid, *lo, *hi, *bc, *bh, float(val.get('DETACH_FORCE', 0.0)),
                             float(val.get('MASS', 100.0)), first, count))
        print('prop', name, smack, len(tr), 'tris, box', [round(x, 3) for x in bc], [round(x, 3) for x in bh], 'pieces', count)
    w.append('\ninline const BreakerPiece kBreakerPieces[%d] = {' % len(piece_rows))
    w += piece_rows
    w.append('};\nconstexpr int kBreakerPieceCount = %d;' % len(piece_rows))
    w.append('\n// NF6: MW roadblock props (0x43DD30): type 2 sawhorse, type 3 spike belt (kRoadblockProps[type - 2]). Mesh in the')
    w.append('// model frame (x = the facing, z up); box = the root collision bounds (centre, half sizes) in that frame; detach /')
    w.append("// mass = the smackable's DETACH_FORCE / MASS; pieces = what its script spawns when it detaches (kBreakerPieces).")
    w.append('struct RoadblockProp { const char* solid; const char* smackable; int tris; const float* xyz; const float* uv;')
    w.append('                       const unsigned* bgra; const signed char* tex; float lo[3], hi[3], boxC[3], boxH[3];')
    w.append('                       float detach, mass; int pieceFirst, pieces; };')
    w.append('inline const RoadblockProp kRoadblockProps[%d] = {' % len(prop_rows))
    w += prop_rows
    w.append('};')
    # P12 (2026-12-21): smackable COST_TO_STATE (attributes.bin key 0x6DB7D192, parents inherited) of every piece and prop
    # smackable: MW AIPerpVehicle::OnCausedCollision 0x4299B0's smackable branch AddCostToState()s it (0x409410 ->
    # IPursuit::NotifyPropertyDamaged 0x433A10, mPropertyDamageValue +0x174).
    import re as _re0
    used = sorted({m.group(1) for r in piece_rows + prop_rows for m in [_re0.match(r'\s*\{"[^"]*", "([^"]*)"', r)] if m})
    cts = []
    for sname in used:
        sm = ctx.smack.get(hash32(sname))
        cts.append((sname, int(sm[1].get('COST_TO_STATE', 0) or 0) if sm else 0))
    w.append('\n// P12: MW smackable COST_TO_STATE (attributes.bin, parents inherited) of the smackables above: the cost to state')
    w.append("// MW's AIPerpVehicle::OnCausedCollision (0x4299B0) adds for the player's hit on one (mw::SmackableCostToState).")
    w.append('struct SmackableCost { const char* smackable; int cost; };')
    w.append('inline const SmackableCost kSmackableCosts[%d] = {' % len(cts))
    w += ['    {"%s", %d},' % c for c in cts]
    w.append('};')
    w.append('inline int SmackableCostToState(const char* s) {')
    w.append('    if (s) for (const SmackableCost& c : kSmackableCosts) if (!strcmp(c.smackable, s)) return c.cost;')
    w.append('    return 0;')
    w.append('}')
    print('smackable COST_TO_STATE:', cts)
    # MW explosions of each model's script (see the docstring)
    import re as _re
    EX = hash32('ESpawnExplosion')
    by_script = {}
    for o_, cid, size in mw_pieces.chunks(l2ra, 0, len(l2ra)):
        if cid != 0x8003B810:
            continue
        for so_, sid, ss in mw_pieces.chunks(l2ra, o_ + 8, o_ + 8 + size):
            if sid != 0x3B811:
                continue
            c = l2ra[so_ + 8:so_ + 8 + ss]
            seq = _re.findall(rb"(?:(?<=Sc)|(?<![A-Za-z]))([a-z]+_seq)", c)
            if not seq:
                continue
            for m in _re.finditer(_re.escape(struct.pack('<I', EX)), c):
                wv = struct.unpack_from('<10I', c, m.start())
                if wv[1] == 0x30:   # the script's event table entry {id, size, offset, 0}, not the data
                    continue
                fv = struct.unpack_from('<10f', c, m.start())
                by_script.setdefault(seq[-1].decode(), []).append((wv[1], fv[2], fv[3], fv[4], wv[5], wv[6], wv[7], wv[8], wv[9]))
    ex_rows = []

    def marker_spots(coll, posh):
        """model-frame centres (pivot unwrapped, see below) of the collection's nodes named posh"""
        out = []
        offs = [[b['pivot'][k] - b['pos'][k] for b in coll if 'pos' in b] for k in range(3)]
        med = [sorted(o2)[len(o2) // 2] if o2 else 0.0 for o2 in offs]
        for node in (b for b in coll if b['name'] == posh):
            pv = [min((node['pivot'][k] + w2 * 65.536 for w2 in (-1, 0, 1)), key=lambda x, k=k: abs(x - node['pos'][k] - med[k]))
                  for k in range(3)]
            out.append(mw_pieces.to_model(pv))
        return out

    for name, seq in MODELS:
        coll = mw_pieces.collection_for(ctx.colls, name, ctx.mixed) or []
        for (posh, spd, rad, start, eff, dmg, plr, exv, exs) in by_script.get(seq, []):
            node = next((b for b in coll if b['name'] == posh), None)
            if node is None and (name in ROOT_SCRIPT or name in PARTS):
                # 2026-12-01: a model whose root isn't the record's smackable (amphitheatre truss, Rio sign): the script's
                # marker is in its support parts' bounds; each part holding it gives one explosion at the part's
                # placement (U2 adaptation: the mod fires every support part's script at once with the breaker).
                # 2026-12-21: MW's ESpawnExplosion handler 0x63B120 looks fPosition up only in the firing object's own
                # bounds (owner vt+0x40 -> 0x620C60) and fires nothing when it isn't there, so a marker in neither the
                # model nor its parts is skipped as in MW (water tower, beach scaffold / slab, gazebo / donut-roof
                # extras, radio tower 3rd marker: their markers live in other objects' bounds, e.g. drive-in, truss).
                # 2026-12-21: a support part's explosion carries its support index (the order of the model's support
                # circles): the hit support fires only its own script's explosions, as MW's firing object (amphitheatre
                # truss: each base's markers sit at the neighbouring post tops). -1 = the model's own / a non-support part.
                found_in_part = False
                sup_i = -1
                for pn, psup, rl, off in part_layout(bun, name):
                    if psup:
                        sup_i += 1
                    for pm in marker_spots(mw_pieces.collection_for(ctx.colls, pn, ctx.mixed) or [], posh):
                        pm = [sum(pm[k] * rl[3 * k + a] for k in range(3)) + off[a] for a in range(3)]
                        ex_rows.append('    {"%s", {%.3ff, %.3ff, %.3ff}, %.2ff, %.2ff, %.2ff, %s, %s, %s, %s, %d},   // %s marker %08X (%s)' % (
                            name, *pm, spd, rad, start, 'true' if eff else 'false', 'true' if plr else 'false',
                            'true' if exv else 'false', 'true' if exs else 'false', sup_i if psup else -1, seq, posh, pn))
                        print('explosion', name, seq, pn, 'support', sup_i if psup else -1, [round(x, 2) for x in pm], spd, rad, start)
                        found_in_part = True
                if not found_in_part:
                    print('explosion', name, seq, 'marker %08x not in the model or its parts: skipped (MW 0x63B120 fires none)' % posh)
                continue
            if node is None:
                print('explosion', name, seq, 'marker %08x not in the bounds: skipped (MW 0x63B120 fires none)' % posh)
                continue
            # pivot = model-frame centre as shorts / 1000: past 32.767 m it wraps (radio tower top marker: pivot y -22.317,
            # pos 32.044 + the parent's 11.17 = 43.217). Unwrap by +-65.536 towards pos + the collection's usual
            # pivot - pos offset (pos = relative to the parent node).
            offs = [[b['pivot'][k] - b['pos'][k] for b in coll if 'pos' in b] for k in range(3)]
            med = [sorted(o2)[len(o2) // 2] if o2 else 0.0 for o2 in offs]
            pv = [min((node['pivot'][k] + w2 * 65.536 for w2 in (-1, 0, 1)), key=lambda x, k=k: abs(x - node['pos'][k] - med[k]))
                  for k in range(3)]
            pm = mw_pieces.to_model(pv)
            ex_rows.append('    {"%s", {%.3ff, %.3ff, %.3ff}, %.2ff, %.2ff, %.2ff, %s, %s, %s, %s, -1},   // %s marker %08X' % (
                name, *pm, spd, rad, start, 'true' if eff else 'false', 'true' if plr else 'false', 'true' if exv else 'false',
                'true' if exs else 'false', seq, posh))
            print('explosion', name, seq, [round(x, 2) for x in pm], spd, rad, start)
    # 2026-12-21: the parts' own scripts (mw_pieces.PART_SCRIPT, e.g. woodenscaffold_seq on the beach scaffolds): MW's
    # 0x63B120 resolves each ESpawnExplosion marker in the part's own bounds (the part is the firing object). A support
    # part's script fires with its support's hit (support index), another part's with the breaker (U2 adaptation: MW
    # fires it when that part detaches; the mod spawns every piece at once).
    for name, seq in MODELS:
        if name not in PARTS:
            continue
        sup_i = -1
        for pn, psup, rl, off in part_layout(bun, name):
            if psup:
                sup_i += 1
            pscript = mw_pieces.PART_SCRIPT.get(pn)
            if not pscript or pscript == seq:
                continue
            pcoll = mw_pieces.collection_for(ctx.colls, pn, ctx.mixed) or []
            for (posh, spd, rad, start, eff, dmg, plr, exv, exs) in by_script.get(pscript, []):
                spots = marker_spots(pcoll, posh)
                if not spots:
                    print('part explosion', name, pn, pscript, 'marker %08x not in the part: skipped (MW 0x63B120 fires none)' % posh)
                for pm in spots:
                    pm = [sum(pm[k] * rl[3 * k + a] for k in range(3)) + off[a] for a in range(3)]
                    ex_rows.append('    {"%s", {%.3ff, %.3ff, %.3ff}, %.2ff, %.2ff, %.2ff, %s, %s, %s, %s, %d},   // %s marker %08X (part %s)' % (
                        name, *pm, spd, rad, start, 'true' if eff else 'false', 'true' if plr else 'false',
                        'true' if exv else 'false', 'true' if exs else 'false', sup_i if psup else -1, pscript, posh, pn))
                    print('part explosion', name, pn, pscript, 'support', sup_i if psup else -1, [round(x, 2) for x in pm], spd, rad, start)
    w.append('\n// NF11: MW explosions (ESpawnExplosion) of each breaker model\'s script: marker position in the model frame, expansion')
    w.append('// speed (m/s), maximum and start radius (m), fEffectThis, fIncludePlayers, fExcludeVehicles, fExcludeSmackables;')
    w.append('// support: the support circle whose hit fires it (its part runs the script), -1 = any hit.')
    w.append('struct BreakerExplosion { const char* solid; float pos[3], speed, radius, start; bool effectThis, includePlayers,')
    w.append('                          excludeVehicles, excludeSmackables; int support; };')
    w.append('inline const BreakerExplosion kBreakerExplosions[%d] = {' % max(1, len(ex_rows)))
    w += ex_rows or ['    {"", {0, 0, 0}, 0, 0, 0, false, false, false, false, -1},']
    w.append('};\nconstexpr int kBreakerExplosionCount = %d;' % len(ex_rows))
    w.append('\ninline const BreakerModel kBreakerModels[%d] = {' % len(rows))
    w += rows
    w.append('};\nconstexpr int kBreakerModelCount = %d;\n\n}  // namespace mw' % len(rows))
    open(out, 'w', newline='\n').write('\n'.join(w) + '\n')


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2])
