"""MW breaker pieces (NF11 1d/1e): what each breaker model comes apart into, read from MW's data (used by
gen_breakermodels.py; research in logs/2026-11-01-nf11-pieces-research.md).

- Hierarchy (TRACKS/L2RA.BUN 0x8003410B / 0x3410C, MW World/Scenery.hpp ModelHeirarchy): {name hash, u8 node count,
  u8 flags, pad} + 16-byte nodes {node name (vlt hash32 "ROOT" / "FRAGnn"), model hash, -, u8 flags, u8 parent,
  u8 children, u8 first child}. The root's direct children are the pieces; their meshes are in the root's frame.
- Script (L2RA.BUN 0x8003B810, CARP): ESpawnFragment (0x2554C48A) static data {id, part, collision, attribute (smackable
  collection hash32), joint, dupes, inherit velocity, hide parent, hide part, hidden spawn, no physics, simple}.
- Collision bounds (L2RA.BUN 0x8003B900 / 0x3B901 after 0x11 filler, MW Physics/Bounds.h): BoundsHeader {hash32 of MW's
  mixed-case scenery name, count, ...} + 0x30-byte Bounds {q /32767, position /1000, flags, half dims /1000, children,
  pcloud, pivot /1000, first child, radius, surface, name, -}; MW y-up: model = (z, -x, y). The pivot is the box centre in
  the object's frame.
- Smackable (attributes.bin): MASS, MOMENT, rigidbodyspecs, DETACH_FORCE. Smackable ctor (PC 0x688660): half dims = the
  node's bounds half dims, each at least 0.025; inertia_x = ((2hz)^2 + (2hy)^2) / 12 x MASS x 2 (y, z likewise), times
  MOMENT where MOMENT > 0. RigidBody::DistributeMass: COG = volume-weighted centre of the PrimVsObjects boxes.
"""
import itertools
import math
import re
import struct
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nfsgeom
from vlt import hash32

E_SPAWN_FRAGMENT = 0x2554C48A
F_BOX, F_VSWORLD, F_VSOBJ, F_VSGROUND = 0x40, 0x2, 0x4, 0x8

# MW script of each part model that is a smackable of its own (the part -> smackable link isn't in MW's data; by name)
PART_SCRIPT = {'XO_DONUTSHOPPOST_MD_00': 'donutshoproofsupport_seq', 'GAZEBOSUPPORT_1B_00': 'gazeboroofsupport_seq',
               'XO_BEACHSCAFFOLD_1B_00': 'woodenscaffold_seq', 'XO_SAILBOATCMAST_1B_00': 'sailboatmast_seq',
               'XB_ROLLINGDONUT_1B_BK_00': 'donut_seq', 'XO_RADIOTOWERHIGHER_1B_LB_00': 'radiotower_seq',
               'XB_CT_TIRESHOPPOST_1B_00': 'donutshoproofsupport_seq', 'XO_ROLLINGTIRE_1B_BK_00': 'donut_seq'}


def chunks(d, o, end):
    while o + 8 <= end:
        cid, size = struct.unpack_from('<II', d, o)
        yield o, cid, size
        o += 8 + size


def hierarchies(l2ra):
    """{root model bhash: [(node name hash, model hash, flags, parent, children, first)]}"""
    out = {}
    for o, cid, size in chunks(l2ra, 0, len(l2ra)):
        if cid != 0x8003410B:
            continue
        for so, sid, ss in chunks(l2ra, o + 8, o + 8 + size):
            if sid != 0x3410C:
                continue
            nn = l2ra[so + 12]
            nodes = [struct.unpack_from('<II4xBBBB', l2ra, so + 16 + 16 * i) for i in range(nn)]
            if nodes:
                out.setdefault(nodes[0][1], nodes)
    return out


def bounds_collections(l2ra):
    """{collection name hash32: [bounds dict]}"""
    out = {}
    for o, cid, size in chunks(l2ra, 0, len(l2ra)):
        if cid != 0x8003B900:
            continue
        for so, sid, ss in chunks(l2ra, o + 8, o + 8 + size):
            p = so + 8
            while l2ra[p] == 0x11:
                p += 1
            nh, nb = struct.unpack_from('<Ii', l2ra, p)
            lst = []
            for b in range(nb):
                r = p + 16 + 0x30 * b
                lst.append(dict(q=[x / 32767.0 for x in struct.unpack_from('<4h', l2ra, r)],
                                flags=struct.unpack_from('<H', l2ra, r + 0xE)[0],
                                half=[x / 1000.0 for x in struct.unpack_from('<3h', l2ra, r + 0x10)],
                                nch=l2ra[r + 0x16], pivot=[x / 1000.0 for x in struct.unpack_from('<3h', l2ra, r + 0x18)],
                                pos=[x / 1000.0 for x in struct.unpack_from('<3h', l2ra, r + 0x8)],
                                first=struct.unpack_from('<h', l2ra, r + 0x1E)[0],
                                radius=struct.unpack_from('<f', l2ra, r + 0x20)[0],
                                name=struct.unpack_from('<I', l2ra, r + 0x28)[0]))
            out[nh] = lst
    return out


def script_fragments(l2ra):
    """{script name: {FRAG node hash: (attribute smackable hash, hide parent)}}"""
    out = {}
    for o, cid, size in chunks(l2ra, 0, len(l2ra)):
        if cid != 0x8003B810:
            continue
        for so, sid, ss in chunks(l2ra, o + 8, o + 8 + size):
            if sid != 0x3B811:
                continue
            c = l2ra[so + 8:so + 8 + ss]
            seq = re.findall(rb"(?:(?<=Sc)|(?<![A-Za-z]))([a-z]+_seq)", c)
            if not seq:
                continue
            frags = out.setdefault(seq[-1].decode(), {})
            for m in re.finditer(re.escape(struct.pack('<I', E_SPAWN_FRAGMENT)), c):
                v = struct.unpack_from('<12I', c, m.start())
                if v[1] == v[2] and v[1] != 0x10 and v[3]:
                    frags.setdefault(v[1], (v[3], v[7]))
    return out


def script_fragments_by_key(l2ra, key):
    """{FRAG node hash: (attribute, hide parent)} of the script chunk whose header holds `key` (vlt hash32 of its name);
    for scripts with no '_seq' name string (NF6: the sawhorse's 'genericsmackable', key 0xF028F877)."""
    k = struct.pack('<I', key)
    for o, cid, size in chunks(l2ra, 0, len(l2ra)):
        if cid != 0x8003B810:
            continue
        for so, sid, ss in chunks(l2ra, o + 8, o + 8 + size):
            c = l2ra[so + 8:so + 8 + ss]
            if sid != 0x3B811 or k not in c[:256]:
                continue
            frags = {}
            for m in re.finditer(re.escape(struct.pack('<I', E_SPAWN_FRAGMENT)), c):
                v = struct.unpack_from('<12I', c, m.start())
                if v[1] == v[2] and v[1] != 0x10 and v[3]:
                    frags.setdefault(v[1], (v[3], v[7]))
            return frags
    return {}


def mixed_names(stream, solids):
    """{upper-case solid name: (MW's mixed-case scenery name, length taken from the DebugName)}: SceneryInfo DebugName
    is 24 bytes, so a longer name is cut; its rest comes from the upper-case solid name."""
    import mw_instances
    out = {}
    for infos, _ in mw_instances.sections(stream):
        for dbg, model in infos:
            for s in solids:
                if s not in out and s.upper().startswith(dbg.upper()) and nfsgeom.bhash(s) == model:
                    out[s] = (dbg + s[len(dbg):], len(dbg))
    return out


def collection_for(colls, name, mixed):
    """The bounds collection of a solid (name = hash32 of the mixed-case name); a cut name's rest is tried in both
    cases letter by letter."""
    base, cut = mixed.get(name, (name, len(name)))
    rest = name[cut:]
    letters = [i for i, ch in enumerate(rest) if ch.isalpha()][:8]
    for mask in itertools.product((0, 1), repeat=len(letters)):
        r = list(rest)
        for i, m in zip(letters, mask):
            r[i] = r[i].lower() if m else r[i].upper()
        cand = base[:cut] + ''.join(r)
        if hash32(cand) in colls:
            return colls[hash32(cand)]
    return None


def to_model(v):
    """MW y-up bounds vector -> model frame (z up)."""
    return (v[2], -v[0], v[1])


def quat_axes(q):
    """Rows = the box's local axes in the model frame (MW quaternion x, y, z, w in the y-up frame)."""
    x, y, z, w = q
    n = math.sqrt(x * x + y * y + z * z + w * w) or 1.0
    x, y, z, w = x / n, y / n, z / n, w / n
    rc = [[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
          [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
          [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]   # column convention, y-up
    cols = [[rc[r][c] for r in range(3)] for c in range(3)]   # box local axis c in y-up coordinates
    # model axis k of the box = the y-up box axis mapped like a vector; model-frame box axes in model order (z, x, y)
    ax = [to_model(cols[2]), to_model([-a for a in cols[0]]), to_model(cols[1])]
    return [c for a in ax for c in a]


def subtree(lst, i):
    out = [i]
    b = lst[i]
    if b['nch'] and b['first'] >= 0:
        for k in range(b['nch']):
            out += subtree(lst, b['first'] + k)
    return out


def boxes_of(lst, i):
    """Collision boxes of bounds node i: its descendants with the box flag and a collision flag; the node itself when
    none of them has one (MW AddTo with parsechildren)."""
    sub = [k for k in subtree(lst, i)[1:] if lst[k]['flags'] & F_BOX and lst[k]['flags'] & (F_VSWORLD | F_VSOBJ | F_VSGROUND)]
    if not sub:
        sub = [i]
    return [lst[k] for k in sub]


def vec4(h):
    return list(struct.unpack('<4f', bytes.fromhex(h))) if isinstance(h, str) else list(h)


class Context:
    """MW data the pieces need: hierarchies, bounds, scripts, smackables and rigidbodyspecs."""

    def __init__(self, tracks, attributes, stream_bytes, solid_names):
        import dump_vault
        l2ra = open(os.path.join(tracks, 'L2RA.BUN'), 'rb').read()
        self.hier = hierarchies(l2ra)
        self.colls = bounds_collections(l2ra)
        self.scripts = script_fragments(l2ra)
        self.mixed = mixed_names(stream_bytes, solid_names)
        v = dump_vault.Vault(attributes)
        self.smack, self.specs = {}, {}
        for (ck, kk), c in v.collections.items():
            cls = v.name(ck)
            if cls == 'smackable':
                self.smack[hash32(c['name'])] = (c['name'], v.values(c))
            elif cls == 'rigidbodyspecs':
                self.specs[c['name']] = v.values(c)
        self.by_seq = {}
        for h, (n, val) in self.smack.items():
            es = val.get('EventSequencer')
            if isinstance(es, str) and len(es) >= 24:
                self.by_seq.setdefault(struct.unpack('<3I', bytes.fromhex(es[:24]))[2], (n, val))

    def frag_models(self, roots):
        """Model hashes of every root's direct children (the pieces)."""
        out = set()
        for r in roots:
            for n in self.hier.get(nfsgeom.bhash(r), [])[1:]:
                if n[3] == 0:
                    out.add(n[1])
        return out

    def seq_smackable(self, seq):
        """The smackable whose EventSequencer is the script (several share one: the one named after it first)."""
        if not seq:
            return None
        own = self.smack.get(hash32(seq[:-4]))
        return own if own and self.by_seq.get(hash32(seq)) else self.by_seq.get(hash32(seq))


def physics(ctx, smack, node, boxes):
    """MW body data of one piece: mass / inertia (Smackable ctor 0x688660), COG (DistributeMass), radius and specs."""
    name, val = smack
    mass = float(val.get('MASS', 1000.0))
    h = [max(x, 0.025) for x in node['half']]
    w = [2 * x for x in h]
    ib = [(w[2] ** 2 + w[1] ** 2) * (1 / 12.0) * mass * 2, (w[2] ** 2 + w[0] ** 2) * (1 / 12.0) * mass * 2,
          (w[1] ** 2 + w[0] ** 2) * (1 / 12.0) * mass * 2]
    m = val.get('MOMENT')
    mom = list(struct.unpack('<3f', bytes.fromhex(m[:24]))) if isinstance(m, str) and len(m) >= 24 else [0.0, 0.0, 0.0]
    ib = [ib[i] * mom[i] if mom[i] > 0 else ib[i] for i in range(3)]
    inertia = [ib[2], ib[0], ib[1]]   # y-up axes -> model (z, x, y); diagonal, so the x sign doesn't matter
    vol, cog = 0.0, [0.0, 0.0, 0.0]
    for b in boxes:
        if b['flags'] & F_VSOBJ:
            v = 8 * b['half'][0] * b['half'][1] * b['half'][2]
            c = to_model(b['pivot'])
            cog = [cog[i] + c[i] * v for i in range(3)]
            vol += v
    cog = [x / vol for x in cog] if vol > 0 else list(to_model(node['pivot']))
    spec = ctx.specs.get(str(val.get('rigidbodyspecs', 'rigidbodyspecs/smackable')).split('/')[-1], ctx.specs.get('smackable'))
    # RigidBody ctor: mDimension = the half dims, data.radius = their length
    return dict(smackable=name, mass=mass, inertia=inertia, cog=cog, radius=math.sqrt(sum(x * x for x in h)), half=(h[2], h[0], h[1]),
                detach=float(val.get('DETACH_FORCE', 0.0)),
                gravity=float(spec['GRAVITY']), gfric=list(spec['GROUND_FRICTION']), gel=vec4(spec['GROUND_ELASTICITY'])[:3],
                gms=vec4(spec['GROUND_MOMENT_SCALE'])[:3], drag=vec4(spec['DRAG'])[:3], adrag=vec4(spec['DRAG_ANGULAR'])[:3],
                ofric=list(spec['OBJ_FRICTION']), oel=vec4(spec['OBJ_ELASTICITY'])[:3], oms=vec4(spec['OBJ_MOMENT_SCALE'])[:3],
                sleep=float(spec['SLEEP_VELOCITY']), noground=bool(spec.get('NO_GROUND_COLLISIONS')),
                immobile=bool(spec.get('IMMOBILE_OBJECT_COLLISIONS')),
                wfric=list(spec['WALL_FRICTION']), wel=vec4(spec['WALL_ELASTICITY'])[:3],   # RigidBody::ResolveWorldCollision
                noworld=bool(spec.get('NO_WORLD_COLLISIONS')))


def box_flags(b):
    """MW BoundFlags of a collision box for RigidBody::AddCollisionPrimitive (kBounds_PrimVsWorld 0x2 / PrimVsObjects 0x4 /
    PrimVsGround 0x8, Disabled 0x1). A box with none of the three adds no primitive in MW, and a body left without any
    gets CreateGeometries' default box with flags 7 (all): that case keeps all three."""
    f = b['flags'] & 0xF
    if b['flags'] & 0x10:   # kBounds_MeshVsGround: MW grounds the box's mesh (point cloud); U2 adaptation: the box itself
        f |= 0x8
    return f if f & 0xE else (f | 0xE)


def box_rows(boxes, with_flags=False):
    rows = [(to_model(b['pivot']), (b['half'][2], b['half'][0], b['half'][1]), quat_axes(b['q'])) for b in boxes]
    return [r + (box_flags(b),) for r, b in zip(rows, boxes)] if with_flags else rows


def bodies_of(ctx, solid_name, script, fallback, solids_by_hash, solids_by_name):
    """The pieces one solid comes apart into: [(label, solid, boxes, physics)]. A solid with a hierarchy gives its
    root's direct children (the script's attribute per FRAG node, else the fallback smackable); one without stays one
    body (its collection's root and its boxes)."""
    nodes = ctx.hier.get(nfsgeom.bhash(solid_name), [])
    coll = collection_for(ctx.colls, solid_name, ctx.mixed) or []
    frags = ctx.scripts.get(script, {}) if script else {}
    out = []
    kids = [n for n in nodes[1:] if n[3] == 0]
    if kids:
        used = {}
        for n in kids:
            s = solids_by_hash.get(n[1])
            if s is None:
                continue
            # bounds node of this FRAG (same name; repeated names taken in order)
            cands = [i for i, b in enumerate(coll) if b['name'] == n[0]]
            k = used.get(n[0], 0)
            used[n[0]] = k + 1
            bi = cands[k] if k < len(cands) else (cands[0] if cands else None)
            attr = frags.get(n[0])
            smack = ctx.smack.get(attr[0]) if attr else None
            smack = smack or fallback
            if bi is None:
                node = mesh_node(s)
                boxes = [node]
            else:
                node = coll[bi]
                boxes = boxes_of(coll, bi)
            out.append((s.name, s, box_rows(boxes, True), physics(ctx, smack, node, boxes)))
        return out
    s = solids_by_name[solid_name]
    if coll:
        node = coll[0]
        boxes = [b for b in coll[1:] if b['flags'] & F_BOX and b['flags'] & (F_VSWORLD | F_VSOBJ | F_VSGROUND)] or [node]
    else:
        node = mesh_node(s)
        boxes = [node]
    return [(s.name, s, box_rows(boxes, True), physics(ctx, fallback, node, boxes))]


def mesh_node(s):
    """Stand-in bounds node from a solid's mesh box (only when MW has no collision bounds for it)."""
    import gen_breakermodels as g
    pts = [v[0] for _, t in g.triangles(s) for v in t]
    lo = [min(p[i] for p in pts) for i in range(3)]
    hi = [max(p[i] for p in pts) for i in range(3)]
    c = [(lo[i] + hi[i]) / 2 for i in range(3)]
    h = [(hi[i] - lo[i]) / 2 for i in range(3)]
    # model -> y-up: x_b = -y_m, y_b = z_m, z_b = x_m
    return dict(q=[0, 0, 0, 1], flags=F_BOX | F_VSWORLD | F_VSOBJ | F_VSGROUND, half=[h[1], h[2], h[0]],
                nch=0, pivot=[-c[1], c[2], c[0]], first=-1, radius=math.sqrt(sum(x * x for x in h)), name=0)
