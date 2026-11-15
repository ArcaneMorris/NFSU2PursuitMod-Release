"""B28/NF1: MW's cop damage EventSequencer engine (the DZ_* systems DamageVehicle::OnImpact stimulates) -> src/mw_damageseq.h.

usage: python tools/gen_damageseq.py "<MW root>" [out.h]
The engine is a CARP block (sub-chunk 0x3B811 of chunk 0x8003B810 in TRACKS/L2RA.BUN; layout nfsmw
Libs/Support/Miscellaneous/CARP.h): a header index of {tag+index, size<<8|type, name hash, offset} entries ('Sc' strings,
'Ae' actions, 'Ee' engine, 'Se' systems, 'Te' states, 'le' event lists), then the items in header order, each on a
16-byte boundary. References inside items are tag+index words ('Ae' / 'Te' / 'le' + index).
EventSeqSystem {initial, default, n, state ids[n], 'Te' refs[n]}; EventSeqState {n stimuli, filter, stimuli[n],
responses[n] {end state, 'Ae' ref}}; EventSeqAction {name, n tags, n times, duration, tags[], times[], 'le' refs[]};
EventList {n, pad[3], {event id, size, data offset, pad}[n], data} (event data = Event::StaticData: id, then fields).
Names: hash32 (vlt.py) of strings in speed.exe and of MW's stimulus names.
"""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nfsgeom import chunks
from vlt import hash32

mw = sys.argv[1]
out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'mw_damageseq.h')
d = open(os.path.join(mw, 'TRACKS', 'L2RA.BUN'), 'rb').read()
exe = open(os.path.join(mw, 'speed.exe'), 'rb').read()
names = {}
for m in re.finditer(rb'[A-Za-z0-9_]{3,40}', exe):
    s = m.group().decode()
    names[hash32(s)] = s
for s in ['DAMAGE_%d' % i for i in range(1, 8)] + ['IMPACT_%d' % i for i in range(1, 8)] + [
        'RESET_DAMAGE', 'COLLISION', 'COLLISION_COP', 'COLLISION_PLAYER', 'COLLISION_VEHICLE', 'start', 'end',
        'LFDOOR_GLASS', 'RFDOOR_GLASS', 'LRDOOR_GLASS', 'RRDOOR_GLASS']:   # EPlayObjectEffect fPosition markers
    names[hash32(s)] = s
N = lambda v: names.get(v, '%08x' % v)

# the engine whose systems include DZ_FRONT and whose events include EDamageLights
blk = None
for co, cid, sz in chunks(d, 0, len(d)):
    if cid != 0x8003B810:
        continue
    for c2, cid2, sz2 in chunks(d, co + 8, co + 8 + sz):
        b = d[c2 + 8:c2 + 8 + sz2]
        if cid2 == 0x3B811 and struct.pack('<I', hash32('DZ_FRONT')) in b and struct.pack('<I', hash32('EDamageLights')) in b:
            blk, blk_at = b, c2
assert blk, 'damage sequencer engine not found'
u = lambda i: struct.unpack_from('<I', blk, i)[0]

i, ents = 0x38, []
while i + 16 <= len(blk):
    tg, st, h, off = struct.unpack_from('<IIII', blk, i)
    t = bytes([(tg >> 16) & 0xFF, (tg >> 24) & 0xFF]).decode('latin1')
    if t not in ('Sc', 'Ae', 'Ee', 'Se', 'Te', 'le'):
        break
    ents.append([t, tg & 0xFFFF, st >> 8, h])
    i += 16
items = {}
pos = blk.index(struct.pack('<I', [e for e in ents if e[0] == 'Ae'][0][3]), i)   # the first action's name word
for e in ents:
    if e[0] == 'Sc':
        continue
    items[(e[0], e[1])] = (pos, e[3])
    pos += e[2]
    pos += (-(blk_at + 8 + pos)) % 16   # next item on a 16-byte file boundary
counts = {t: sum(1 for e in ents if e[0] == t) for t in ('Ae', 'Se', 'Te', 'le')}

EV = {'EProcessStimulus': 'EV_PROCESS_STIMULUS', 'EDamageLights': 'EV_DAMAGE_LIGHTS', 'ESpawnFragment': 'EV_SPAWN_FRAGMENT',
      'EKillJoint': 'EV_KILL_JOINT', 'EPlayObjectEffect': 'EV_PLAY_OBJECT_EFFECT', 'EResetSequencer': 'EV_RESET_SEQUENCER',
      'EDestroyVehicle': 'EV_DESTROY_VEHICLE', 'EFireEventList': 'EV_FIRE_EVENT_LIST'}
# World/VehicleFX.h VehicleFX::ID, looked up by name (VehicleFX::LookupID)
LIGHTS = {'LIGHT_LHEAD': 1, 'LIGHT_RHEAD': 2, 'LIGHT_CHEAD': 4, 'LIGHT_HEADLIGHTS': 7, 'LIGHT_LBRAKE': 8, 'LIGHT_RBRAKE': 16,
          'LIGHT_CBRAKE': 32, 'LIGHT_BRAKELIGHTS': 56, 'LIGHT_LREVERSE': 64, 'LIGHT_RREVERSE': 128, 'LIGHT_REVERSE': 192,
          'LIGHT_COPRED': 4096, 'LIGHT_COPBLUE': 8192, 'LIGHT_COPWHITE': 16384, 'LIGHT_COPS': 28672}

# 'Sc' entries are the block's strings (header name hash = hash32 of the string); an event field holding 'Sc' + index
# is a const char* to it (EPlayObjectEffect fEffect)
blk_strings = {hash32(m.group().decode()): m.group().decode() for m in re.finditer(rb'[A-Za-z0-9_]{3,40}', blk)}
sc = {e[1]: blk_strings[e[3]] for e in ents if e[0] == 'Sc'}

events, lists, frag_events, effect_events = [], [], [], []
for k in range(counts['le']):
    o = items[('le', k)][0]
    n = u(o)
    first = len(events)
    for e in range(n):
        q = o + 16 + 16 * e
        eid, esz, doff = u(q), u(q + 4), u(q + 8)
        f = [u(q + doff + 4 * j) for j in range(esz // 4)]
        kind = EV.get(N(eid), 'EV_OTHER')
        if kind == 'EV_DAMAGE_LIGHTS':
            args = (LIGHTS[N(f[1])], 0, 0)
        elif kind == 'EV_SPAWN_FRAGMENT':   # a = index in kFragmentEvents (the full static data)
            frag_events.append(f[1:12])
            args = (len(frag_events) - 1, f[1], 0)
        elif kind == 'EV_FIRE_EVENT_LIST':
            args = (f[1] & 0xFFFF, 0, 0)
        elif kind == 'EV_PLAY_OBJECT_EFFECT':   # a = index in kObjectEffects (the full static data)
            assert f[1] >> 16 == 0x6353 and esz == 0x20, 'EPlayObjectEffect static data'
            effect_events.append([sc[f[1] & 0xFFFF]] + f[2:7])
            args = (len(effect_events) - 1, f[2], 0)
            events.append((kind, args, 'EPlayObjectEffect("%s", %s)' % (effect_events[-1][0], N(f[2]))))
            continue
        else:
            args = tuple((f[1:4] + [0, 0, 0])[:3])
        events.append((kind, args, '%s(%s)' % (N(eid), ', '.join(N(x) for x in f[1:4]))))
    lists.append((first, n))
actions = []
for k in range(counts['Ae']):
    o, name = items[('Ae', k)]
    assert u(o) == name
    nt, ntm = u(o + 4), u(o + 8)
    dur = struct.unpack_from('<f', blk, o + 12)[0]
    assert ntm == 0, 'timed event lists not ported'
    tags = [u(o + 16 + 4 * j) for j in range(nt)]
    refs = [u(o + 16 + 4 * (nt + ntm) + 4 * j) & 0xFFFF for j in range(nt)]
    start = refs[tags.index(hash32('start'))] if hash32('start') in tags else -1
    end = refs[tags.index(hash32('end'))] if hash32('end') in tags else -1
    actions.append((name, dur, start, end))
states, responses = [], []
for k in range(counts['Te']):
    o, sid = items[('Te', k)]
    n, flt = u(o), u(o + 4)
    assert flt == 0, 'stimulus filters not ported'
    first = len(responses)
    for j in range(n):
        stim = u(o + 8 + 4 * j)
        end, act = u(o + 8 + 4 * n + 8 * j), u(o + 8 + 4 * n + 8 * j + 4)
        assert act >> 16 == 0x6541
        responses.append((stim, end, act & 0xFFFF))
    states.append((sid, first, n))
systems = []
for k in range(counts['Se']):
    o, name = items[('Se', k)]
    init, dflt, n = u(o), u(o + 4), u(o + 8)
    ids = [u(o + 12 + 4 * j) for j in range(n)]
    refs = [u(o + 12 + 4 * n + 4 * j) & 0xFFFF for j in range(n)]
    assert all(states[r][0] == s for r, s in zip(refs, ids))
    systems.append((name, init, dflt, refs))

L = ['// Generated by tools/gen_damageseq.py from MW TRACKS/L2RA.BUN (CARP block at 0x%X): MW\'s cop damage EventSequencer' % blk_at,
     '// engine (nfsmw Main/EventSequencer.h, Libs/Support/Miscellaneous/CARP.h). Do not edit.',
     '#pragma once', 'namespace mwdamageseq {',
     'enum EvType { EV_PROCESS_STIMULUS, EV_DAMAGE_LIGHTS, EV_SPAWN_FRAGMENT, EV_KILL_JOINT, EV_PLAY_OBJECT_EFFECT, EV_RESET_SEQUENCER,',
     '              EV_DESTROY_VEHICLE, EV_FIRE_EVENT_LIST, EV_OTHER };',
     '// a, b, c: EProcessStimulus fSystemName, fStimulus, fQueueMode; EDamageLights VehicleFX id of fName; ESpawnFragment',
     '// fPartName, fCollisionName, fAttributeName; EFireEventList list index; EPlayObjectEffect index in kObjectEffects,',
     '// fPosition; others their first static data words.',
     'struct Event { int type; unsigned a, b, c; };',
     'struct EventList { int first, count; };',
     'struct Action { unsigned name; float duration; int start, end; };   // start / end: event list of the tag, -1 none',
     'struct Response { unsigned stimulus, endState; int action; };',
     'struct State { unsigned id; int first, count; };',
     'struct System { unsigned id, initial, defaultState; int states[4]; int numStates; };',
     'inline const Event kEvents[] = {']
for kind, args, desc in events:
    L.append('    {%s, 0x%08X, 0x%08X, 0x%08X},   // %s' % ((kind,) + tuple(a & 0xFFFFFFFF for a in args) + (desc,)))
L.append('};')
L.append('inline const EventList kLists[] = {' + ', '.join('{%d, %d}' % x for x in lists) + '};')
L.append('inline const Action kActions[] = {')
for name, dur, s, e in actions:
    L.append('    {0x%08X, %.1ff, %d, %d},' % (name, dur, s, e))
L.append('};')
L.append('inline const Response kResponses[] = {')
for stim, end, act in responses:
    L.append('    {0x%08X, 0x%08X, %d},   // %s' % (stim, end, act, N(stim)))
L.append('};')
L.append('inline const State kStates[] = {' + ', '.join('{0x%08X, %d, %d}' % s for s in states) + '};')
L.append('inline const System kSystems[] = {')
for name, init, dflt, refs in systems:
    assert len(refs) <= 4
    L.append('    {0x%08X, 0x%08X, 0x%08X, {%s}, %d},   // %s' % (name, init, dflt, ', '.join(str(r) for r in (refs + [-1] * 4)[:4]), len(refs), N(name)))
L.append('};')
Z = ['DZ_FRONT', 'DZ_REAR', 'DZ_LEFT', 'DZ_RIGHT', 'DZ_LFRONT', 'DZ_RFRONT', 'DZ_LREAR', 'DZ_RREAR', 'DZ_TOP', 'DZ_BOTTOM']
L.append('// DamageZones.cpp DZSystemName[] (DamageZone::ID order), DZDamageStimulus[] / DZImpactStimulus[] (DAMAGE_1..7, IMPACT_1..7)')
L.append('inline const unsigned kZoneSystem[10] = {' + ', '.join('0x%08X' % hash32(z) for z in Z) + '};')
L.append('inline const unsigned kDamageStimulus[7] = {' + ', '.join('0x%08X' % hash32('DAMAGE_%d' % i) for i in range(1, 8)) + '};')
L.append('inline const unsigned kImpactStimulus[7] = {' + ', '.join('0x%08X' % hash32('IMPACT_%d' % i) for i in range(1, 8)) + '};')
L.append('constexpr unsigned kCollision = 0x%08X, kCollisionVehicle = 0x%08X, kCollisionCop = 0x%08X, kCollisionPlayer = 0x%08X;'
         % tuple(hash32(x) for x in ('COLLISION', 'COLLISION_VEHICLE', 'COLLISION_COP', 'COLLISION_PLAYER')))
L.append('// ESpawnFragment static data (nfsmw Generated/Events/ESpawnFragment.hpp): fPartName, fCollisionName, fAttributeName,')
L.append('// fJointName, fAllowDupes, fInheritVelocity, fHideParent, fHidePart, fAllowHiddenSpawn, fNoPhysics, fSimplePhysics')
L.append('struct FragmentEvent { unsigned part, collision, attribute, joint, allowDupes; float inheritVelocity; unsigned hideParent, hidePart, allowHiddenSpawn, noPhysics, simplePhysics; };')
L.append('inline const FragmentEvent kFragmentEvents[] = {')
for f in frag_events:
    inh = struct.unpack('<f', struct.pack('<I', f[5]))[0]
    L.append('    {0x%08X, 0x%08X, 0x%08X, 0x%08X, %d, %.2ff, %d, %d, %d, %d, %d},   // %s' % (f[0], f[1], f[2], f[3], f[4], inh, f[6], f[7], f[8], f[9], f[10], N(f[0])))
L.append('};')
L.append('// EPlayObjectEffect static data (nfsmw Generated/Events/EPlayObjectEffect.hpp): fEffect (effects collection name),')
L.append('// fPosition (a marker node of the model\'s collision bounds), fIntensity, fID, fTracking, fAllowHiddenSpawn')
L.append('struct ObjectEffect { const char* effect; unsigned position; float intensity; unsigned id, tracking, allowHiddenSpawn; const char* positionName; };')
L.append('inline const ObjectEffect kObjectEffects[] = {')
for f in effect_events:
    L.append('    {"%s", 0x%08X, %.2ff, 0x%08X, %d, %d, "%s"},' % (f[0], f[1], struct.unpack('<f', struct.pack('<I', f[2]))[0], f[3], f[4], f[5], N(f[1])))
L.append('};')
L.append('constexpr unsigned kStart = 0x%08X, kEnd = 0x%08X;   // tags gStartAction / gEndAction ("start", "end")' % (hash32('start'), hash32('end')))
L.append('}  // namespace mwdamageseq')
open(out, 'w', newline='\r\n').write('\n'.join(L) + '\n')
print('wrote %s: %d systems, %d states, %d actions, %d lists, %d events' % (out, len(systems), len(states), len(actions), len(lists), len(events)))

# ---- B28/NF1: each MW cop car's fragments -> src/mw_carfragments.h ----------------------------------------------------
# ESpawnFragment handler (speed.exe 0x63B320): IModel::SpawnModel(part, collision, attribute) needs the car's collision bound
# named `collision` (GetCollisionGeometry, else ReleaseModel); the Smackable takes that node's boxes and the smackable
# collection `attribute` (mass / inertia as the Smackable ctor 0x688660: tools/mw_pieces.py physics()). Bounds: GLOBAL/
# GLOBALB.BUN 0x8003B900 collections, keyed by hash32 of the car name. Body frame = the car model frame (as NF11's pieces:
# the part's vertices are in it), boxes and COG in it; MW's nodes for these parts are all axis-aligned (q = identity).
# Joint (0x6718F0): the node named fJointName with flag 0x400 in the car's bounds and the one with 0x800 under the fragment
# node; anchors = their positions (pivot), in the model frame; origin = the fragment node's pivot (MW's fragment body
# position, which 0x48AF30 rotates the body about). Limits (0x6718F0): each child of the car-side joint node with flag 0x100
# (type 2) / 0x200 (type 0) and the fragment-side joint node's child with 0x1000 of the same name: axes = rows of
# swap x mat(q_carlimit x q_carjoint) (swap 0x92C718 = rows (1,0,0), (0,0,-1), (0,1,0); EA row-vector quaternion matrix),
# vec = row 2 of swap x mat(q_fraglimit x q_fragjoint) x 2 half.y (fragment side), angle = atan2(half.x, 2 half.y) of the
# car-side node (degrees, both bounds); MW's y-up vectors put into the model frame (to_model). The joint nodes' own
# quaternions are identity in MW's data (asserted), so the product order does not matter.
import mw_pieces as mp
import dump_vault
import math


def swap_mat(q):
    """0x6718F0: swap (0x92C718) x the EA row-vector matrix of q (0x5CA910); rows = the limit frame's axes (MW y-up)."""
    x, y, z, w = q
    n = math.sqrt(x * x + y * y + z * z + w * w) or 1.0
    x, y, z, w = x / n, y / n, z / n, w / n
    m = [[1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)],
         [2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)],
         [2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)]]
    return [m[0], [-v for v in m[2]], m[1]]
glob = open(os.path.join(mw, 'GLOBAL', 'GLOBALB.BUN'), 'rb').read()
cols = mp.bounds_collections(glob)
vault = dump_vault.Vault(os.path.join(mw, 'GLOBAL', 'attributes.bin'))


class Ctx:
    pass


ctx = Ctx()
ctx.smack, ctx.specs = {}, {}
for (ck, kk), c in vault.collections.items():
    cls = vault.name(ck)
    if cls == 'smackable':
        ctx.smack[hash32(c['name'])] = (c['name'], vault.values(c))
    elif cls == 'rigidbodyspecs':
        ctx.specs[c['name']] = vault.values(c)
CARS = ['COPMIDSIZE', 'COPGHOST', 'COPGTO', 'COPGTOGHOST', 'COPSPORT', 'COPSPORTGHOST', 'COPSPORTHENCH', 'COPSUV', 'COPSUVL']
# MW World/CarPartID.h CARSLOTID_DAMAGE_* by the part name (CarPartNames.cpp)
SLOT = {'DAMAGE_FRONT_WINDOW': 1, 'DAMAGE_BODY': 2, 'DAMAGE_COP_LIGHTS': 3, 'DAMAGE_COP_SPOILER': 4, 'DAMAGE_LEFT_BRAKELIGHT': 6,
        'DAMAGE_RIGHT_BRAKELIGHT': 7, 'DAMAGE_LEFT_HEADLIGHT': 8, 'DAMAGE_RIGHT_HEADLIGHT': 9, 'DAMAGE_HOOD': 10,
        'DAMAGE_BUSHGUARD': 11, 'DAMAGE_FRONT_BUMPER': 12, 'DAMAGE_RIGHT_DOOR': 13, 'DAMAGE_RIGHT_REAR_DOOR': 14,
        'DAMAGE_TRUNK': 15, 'DAMAGE_REAR_BUMPER': 16, 'DAMAGE_LEFT_DOOR': 21, 'DAMAGE_LEFT_REAR_DOOR': 22}
SLOT = {hash32(k): v for k, v in SLOT.items()}
fl = lambda x: ('%.6g' % x) + ('' if any(c in '%.6g' % x for c in '.e') else '.0') + 'f'
f3 = lambda v: '{%s}' % ', '.join(fl(x) for x in v)
W = ['// Generated by tools/gen_damageseq.py from MW GLOBAL/GLOBALB.BUN (collision bounds) and attributes.bin (smackable,',
     '// rigidbodyspecs): the fragments each MW cop car spawns for mw_damageseq.h kFragmentEvents. Do not edit.',
     '#pragma once', '#include "mw_breakermodels.h"', 'namespace mwcarfrag {',
     '// piece: body frame = the car model frame (x forward, y left, z up); joint anchors in that frame (car side flag 0x400,',
     '// fragment side 0x800); origin: the fragment node pivot (MW fragment body position); limits: see gen_damageseq.py.',
     'struct Limit { int type; float axes[9]; float vec[3]; float angle; };   // axes: rows, car model frame; vec: fragment frame',
     'struct Fragment { const char* car; int event; int mwSlot; mw::BreakerPiece piece; bool joint; float carAnchor[3], fragAnchor[3];',
     '                  float origin[3]; int limits; const Limit* limit; };']
rows = []
for car in CARS:
    lst = cols.get(hash32(car))
    if not lst:
        continue
    for ei, f in enumerate(frag_events):
        part, col, attr, joint = f[0], f[1], f[2], f[3]
        node_i = next((i for i, b in enumerate(lst) if b['name'] == col and b['flags'] & 0x40), None)
        if node_i is None:
            continue   # no bounds for this part: SpawnModel has no collision geometry -> released, nothing spawned
        node = lst[node_i]
        boxes = mp.boxes_of(lst, node_i)
        smack = ctx.smack.get(attr)
        assert smack, 'smackable %08x missing' % attr
        assert all(abs(a - b) < 1e-4 for a, b in zip(node['q'], [0, 0, 0, 1])), (car, N(col))
        ph = mp.physics(ctx, smack, node, boxes)
        br = mp.box_rows(boxes)
        bid = 'kBoxes%d' % len(rows)
        W.append('inline const float %s[] = {' % bid)
        W.extend('    ' + ', '.join('%.4ff' % x for x in list(c) + list(h) + list(ax)) + ',' for c, h, ax in br)
        W.append('};')
        has_joint, ca, fa, lim = False, [0, 0, 0], [0, 0, 0], []
        origin = mp.to_model(node['pivot'])
        if joint:
            cj = next((i for i, b in enumerate(lst) if b['name'] == joint and b['flags'] & 0x400), None)
            fj = next((i for i in mp.subtree(lst, node_i)[1:] if lst[i]['name'] == joint and lst[i]['flags'] & 0x800), None)
            if cj is not None and fj is not None:
                has_joint = True
                for ji in (cj, fj):
                    assert all(abs(a - b) < 1e-3 for a, b in zip(lst[ji]['q'], [0, 0, 0, 1])), (car, N(part), 'joint node q')
                ca, fa = mp.to_model(lst[cj]['pivot']), mp.to_model(lst[fj]['pivot'])
                for ci in mp.subtree(lst, cj)[1:]:
                    c = lst[ci]
                    if not c['flags'] & 0x300:
                        continue
                    for fi in mp.subtree(lst, fj)[1:]:
                        fn = lst[fi]
                        if fn['flags'] & 0x1000 and fn['name'] == c['name']:
                            lim.append((c, fn))
                            break
        lid = 'nullptr'
        if lim:
            lid = 'kLimits%d' % len(rows)
            W.append('inline const Limit %s[] = {' % lid)
            for c, fn in lim:
                typ = 2 if c['flags'] & 0x100 else 0
                axes = [mp.to_model(r) for r in swap_mat(c['q'])]
                vec = [x * 2 * fn['half'][1] for x in mp.to_model(swap_mat(fn['q'])[2])]
                ang = math.degrees(math.atan2(c['half'][0], 2 * c['half'][1]))
                W.append('    {%d, %s, %s, %s},' % (typ, '{%s}' % ', '.join(fl(x) for r in axes for x in r), f3(vec), fl(ang)))
            W.append('};')
        piece = ('{"%s", "%s", 0, nullptr, nullptr, nullptr, nullptr, {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f}, '
                 '%d, %s, %.1ff, %s, %s, %.3ff, %s, %.1ff, %.2ff, %s, %s, %s, %s, %s, %s, %s, %s, %.2ff, %s, %s, %s, %s, %s}') % (
            N(part), ph['smackable'], len(br), bid, ph['mass'], f3(ph['inertia']), f3(ph['cog']), ph['radius'], f3(ph['half']), ph['detach'],
            ph['gravity'], f3(ph['gfric']), f3(ph['gel']), f3(ph['gms']), f3(ph['drag']), f3(ph['adrag']), f3(ph['ofric']), f3(ph['oel']),
            f3(ph['oms']), ph['sleep'], 'true' if ph['noground'] else 'false', 'true' if ph['immobile'] else 'false', f3(ph['wfric']),
            f3(ph['wel']), 'true' if ph['noworld'] else 'false')
        rows.append('    {"%s", %d, %d, %s, %s, %s, %s, %s, %d, %s},   // %s' % (car, ei, SLOT.get(part, -1), piece, 'true' if has_joint else 'false',
                                                                        f3(ca), f3(fa), f3(origin), len(lim), lid, N(part)))
        print('  %-14s %-24s %-12s %6.1f kg, %d boxes%s' % (car, N(part), ph['smackable'], ph['mass'], len(br),
                                                        ', joint, %d limits' % len(lim) if has_joint else ''))
W.append('inline const Fragment kFragments[] = {')
W.extend(rows)
W.append('};')
# EPlayObjectEffect's handler (speed.exe 0x63AA10) looks fPosition up among the children of the car's bounds root
# (0x620C60 -> 0x66A6A0: node +0x28 == the name) and plays nothing when there is none. Node: q = orientation (the effect
# points along its y axis, 0x5CA7B0), position 0x620B40.
W.append('// EPlayObjectEffect markers (mw_damageseq.h kObjectEffects fPosition) found among the children of each car\'s bounds')
W.append('// root, as speed.exe 0x66A6A0 searches them: position and direction (the node\'s y axis) in the car model frame.')
W.append('struct EffectMarker { const char* car; unsigned position; float pos[3]; float dir[3]; };')
markers = []
for car in CARS:
    lst = cols.get(hash32(car))
    if not lst:
        continue
    root = lst[0]
    kids = lst[root['first']:root['first'] + root['nch']] if root['first'] >= 0 else []
    for f in effect_events:
        for b in kids:
            if b['name'] == f[1]:
                x, y, z, w = b['q']
                up = [2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)]   # 0x5CA7B0
                markers.append('    {"%s", 0x%08X, %s, %s},   // %s' % (car, f[1], f3(mp.to_model(b['pivot'])), f3(mp.to_model(up)), N(f[1])))
        assert not any(b['name'] == f[1] for b in lst if b not in kids), 'marker below the root\'s children'
W.append('constexpr int kEffectMarkerCount = %d;   // MW\'s cop bounds hold none of the markers: the events play nothing' % len(markers))
W.append('inline const EffectMarker kEffectMarkers[] = {')
W.extend(markers)
W.append('    {nullptr, 0, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}},   // end')
W.append('};')
print('  EPlayObjectEffect: %d events, %d markers in the cop cars\' bounds' % (len(effect_events), len(markers)))
W.append('}  // namespace mwcarfrag')
outf = os.path.join(os.path.dirname(os.path.abspath(out)), 'mw_carfragments.h')
open(outf, 'w', newline='\r\n').write('\n'.join(W) + '\n')
print('wrote %s: %d fragments' % (outf, len(rows)))
