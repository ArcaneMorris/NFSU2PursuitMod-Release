"""MW cop cars' body, engine and gearbox for their U2 car types (carpool.cpp FillCopType), from attributes.bin.

usage: python gen_copcars.py <MW>/GLOBAL/attributes.bin <out.h>

Cars: every vehicle of the pursuit heat rosters (pursuitescalation, as in gen_tables.py) except the helicopter, plus
MW's roadblock SUVs. Per car, as MW resolves them: pvehicle/<car> MASS, TENSOR_SCALE; engine and transmission from
the collection named after the car, else 'cops', else 'default' (gen_copphysics.py); aivehicle/<car>
AccelerationMultiplier (default 1); induction (the pvehicle's reference, else as engine): the boost at each torque
point's rpm (0x66BCC0 at full throttle, gen_copphysics.boost). MW's engine (0x678CE0) drives with
TORQUE (lb-ft) x 1.3558 x (1 + boost). tires = the pvehicle's reference (else as engine): per axle the grip
relative to MW's default tyres, STATIC_GRIP x GRIP_SCALE / (tires/default STATIC_GRIP x GRIP_SCALE).
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dump_vault as dv  # noqa: E402
from vlt import hash32  # noqa: E402
from gen_copphysics import boost  # noqa: E402

CARS = ['copmidsize', 'copghost', 'copgto', 'copgtoghost', 'copsporthench', 'copsportghost', 'copsuvpatrol',
        'copcross', 'copsuv', 'copsuvl', 'copmidsize_nis']
# NF10: copcross (Sergeant Cross, MODEL COPSPORT) takes the COPSPORT row: he is the only user of that model in the mod (U2
# adaptation: one row per U2 car type; MW's plain copsport only drives in the unused heat_10 roster). His own damagespecs
# and collisionreactions, everything else equal to copsport's.
# B100: copmidsize_nis is the arrest scene's cop1 (NISActivity::PrepareVehicles, MODEL COPMIDSIZEINT); its row and U2 car
# type take the model's name. Models a pvehicle can name besides the CARS themselves:
MODELS = CARS + ['copmidsizeint', 'copsport']


def collections(v):
    out = {}
    for (ck, kk), c in v.collections.items():
        out[(v.name(ck), c['name'])] = c
    return out


def floats(x, n):
    if isinstance(x, (list, tuple)):
        return [float(a) for a in x][:n]
    if isinstance(x, str):   # vectors are stored as hex
        b = bytes.fromhex(x)
        return list(struct.unpack('<%df' % (len(b) // 4), b))[:n]
    return [float(x)] * n


def body_box(car_dir, name):
    """min / max corner of the MW body as convert_cop.py builds it (LOD A DAMAGE0 parts + driver, transformed)."""
    import re
    from nfsgeom import read_mw
    import convert_cop
    path = os.path.join(car_dir, 'GEOMETRY.BIN')
    if not os.path.exists(path):
        return [0.0] * 6
    g = convert_cop.Merged()
    solids = read_mw(path)
    # B100: COPMIDSIZEINT names its body KIT00_BODY (no KIT00_DAMAGE0_BODY); as convert_cop.py, it counts as that part
    body = 'BODY' if not any(re.match(r'%s_KIT00_DAMAGE0_BODY_A$' % name, s.name) for s in solids) else 'DAMAGE0_BODY'
    for s in solids:
        m = re.match(r'%s_KIT00_(DAMAGE0_.+|DRIVER|%s)_A$' % (name, body), s.name)
        if m and not m.group(1).endswith('_E'):
            g.add(s)
    return list(g.bmin) + list(g.bmax)


def main():
    v = dv.Vault(sys.argv[1])
    out = sys.argv[2]
    cols = collections(v)

    def get(cls, name):
        c = cols.get((cls, name))
        return v.values(c) if c else None

    def phys(cls, car):
        for name in (car, 'cops', 'default'):
            c = get(cls, name)
            if c:
                return c, name
        raise SystemExit('no %s collection for %s' % (cls, car))

    rows = []
    for car in CARS:
        pv = get('pvehicle', car)
        if not pv:
            print('%s: no pvehicle' % car)
            continue
        engine, en = phys('engine', car)
        trans, trn = phys('transmission', car)
        ai = get('aivehicle', car) or {}
        iref = pv.get('induction')
        iname = (iref[0] if isinstance(iref, list) and iref else str(iref or '')).split('/')[-1]
        induction = get('induction', iname) if iname else None
        if not induction:
            induction, iname = phys('induction', car)
        step = (float(engine['MAX_RPM']) - float(engine['IDLE'])) / 8.0
        boosts = [boost(engine, induction, float(engine['IDLE']) + k * step) for k in range(9)]
        tref = pv.get('tires')
        tname = (tref[0] if isinstance(tref, list) and tref else str(tref or '')).split('/')[-1]
        tires = get('tires', tname) if tname else None
        if not tires:
            tires, tname = phys('tires', car)
        base = get('tires', 'default')
        grip = [floats(tires['STATIC_GRIP'], 2)[a] * floats(tires['GRIP_SCALE'], 2)[a] /
                (floats(base['STATIC_GRIP'], 2)[a] * floats(base['GRIP_SCALE'], 2)[a]) for a in range(2)]
        # own chassis (HANDOVER 3b 1): tires/<ref> STATIC_GRIP / DYNAMIC_GRIP x GRIP_SCALE (U2 keeps the same grip
        # coefficient: U2 GTO 1.67 / 1.525 vs MW gto 1.8 / 1.6) and chassis/<ref> suspension in raw MW units
        # (lb/in, in; MW SuspensionRacer 0x6AA020 converts with 175.1268 and 0.0254)
        gscale = floats(tires['GRIP_SCALE'], 2)
        tgrip = [floats(tires['STATIC_GRIP'], 2)[a] * gscale[a] for a in range(2)] + \
                [floats(tires['DYNAMIC_GRIP'], 2)[a] * gscale[a] for a in range(2)]
        cref = pv.get('chassis')
        cname = (cref[0] if isinstance(cref, list) and cref else str(cref or '')).split('/')[-1]
        chassis = get('chassis', cname) if cname else None
        if not chassis:
            chassis, cname = phys('chassis', car)
        susp = [x for k in ('SPRING_PROGRESSION', 'SPRING_STIFFNESS', 'SHOCK_STIFFNESS', 'SHOCK_EXT_STIFFNESS',
                            'SWAYBAR_STIFFNESS', 'TRAVEL', 'RIDE_HEIGHT', 'TRACK_WIDTH') for x in floats(chassis[k], 2)]
        axles = [float(chassis['FRONT_AXLE']), float(chassis['WHEEL_BASE'])]
        # own model (step B): ecar/<car> TireOffsets (per wheel vec4: 0, radius, x, y; FL, FR, RR, RL) and the body's
        # box (the converted LOD A parts, as convert_cop.py merges them; MW's frame = the converted car's)
        # the model: pvehicle/<car> MODEL (key = hash of the model's name; copsuvpatrol drives MW's COPSUV)
        model = car
        mref = pv.get('MODEL')
        if isinstance(mref, str) and len(mref) >= 24:
            mkey = struct.unpack('<I', bytes.fromhex(mref)[8:12])[0]
            model = next((m for m in MODELS if hash32(m.upper()) == mkey), car)
        ecar = get('ecar', model) or get('ecar', car) or {}
        wheels = []
        for w in (ecar.get('TireOffsets') or [])[:4]:
            o = floats(w, 4)
            wheels += [o[2], o[3], o[1]]
        wheels = (wheels + [0.0] * 12)[:12]
        skid = ecar.get('TireSkidWidth') or [0.0]
        wheels.append(float(skid[0] if isinstance(skid, list) else skid))   # tyre (tread) width, m
        box = body_box(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(sys.argv[1]))), 'CARS',
                                    model.upper()), model.upper())
        # MW damage (0x69C030): damagespecs/<pvehicle ref> HIT_POINTS, HP_THRESHOLD, FORCE (x1000 = the impulse that
        # makes 1), SUPPRESS_DIST; the zone pairs (visual, hit points) in MW's zone order (0x68CAB0): FRONT, REAR, LEFT,
        # RIGHT, LFRONT, RFRONT, LREAR, RREAR, TOP, BOTTOM
        dref = pv.get('damagespecs')
        dname = (dref[0] if isinstance(dref, list) and dref else str(dref or '')).split('/')[-1]
        dspec = get('damagespecs', dname) if dname else None
        if not dspec:
            dspec, dname = phys('damagespecs', car)
        dmg = [float(dspec.get(k, 0.0)) for k in ('HIT_POINTS', 'HP_THRESHOLD', 'FORCE', 'SUPPRESS_DIST')]
        zones = [x for z in ('FRONT', 'REAR', 'LEFT', 'RIGHT', 'LFRONT', 'RFRONT', 'LREAR', 'RREAR', 'TOP', 'BOTTOM')
                 for x in floats(dspec.get('DZ_' + z, '0000000000000000'), 2)]
        # MW collision reactions with the player (0x422480 -> 0x69ABF0): aivehicle/<car> PlayerCollisionsDefault, and
        # its PlayerCollisions entry for AIGoalPit (0xEC619CB2); per zone REARSIDE, FRONTSIDE, FRONT, REAR the first
        # four floats of the record (r0 friction-like +0x10C, r1 / r2 centre-of-mass offset up / forward, r3 mass and
        # inertia scale)
        def reaction(ref):
            name = (ref[0] if isinstance(ref, list) and ref else str(ref or '')).split('/')[-1]
            rc = get('collisionreactions', name) if name else None
            return [x for z in ('REARSIDE', 'FRONTSIDE', 'FRONT', 'REAR')
                    for x in floats((rc or {}).get(z + '_REACTION', '00' * 24), 6)[:4]]
        react = reaction(ai.get('PlayerCollisionsDefault'))
        pit = react
        for e in ai.get('PlayerCollisions') or []:
            w = struct.unpack('<4I', bytes.fromhex(e))
            if w[0] == hash32('AIGoalPit'):
                pit = reaction(v.name(w[2]))
        torque = floats(engine['TORQUE'], 9)
        gears = (floats(trans['GEAR_RATIO'], 8) + [0.0] * 8)[:8]
        tensor = (floats(pv.get('TENSOR_SCALE', '0000803f0000803f0000803f'), 3) + [1.0] * 3)[:3]
        rows.append(((model if car.endswith('_nis') or car == 'copcross' else car).upper(), float(pv['MASS']), tensor, torque, float(engine['IDLE']), float(engine['RED_LINE']),
                     float(engine['MAX_RPM']), float(trans['FINAL_GEAR']), float(trans['TORQUE_SPLIT']), gears,
                     float(ai.get('AccelerationMultiplier', 1.0)), en, trn, boosts, iname, grip, tname,
                     tgrip, susp, axles, cname, wheels, box, dmg, zones, dname, react, pit,
                     float(ai.get('MAXIMUM_AI_SPEED', 200.0)), float(ai.get('TopSpeedMultiplier', 1.0))))
        print(rows[-1])

    def fl(x):   # a C++ float literal
        t = '%g' % x
        return t + ('f' if '.' in t or 'e' in t else '.0f')

    def f3(xs):
        return ', '.join(fl(x) for x in xs)
    with open(out, 'w') as f:
        f.write('// Generated by tools/gen_copcars.py from MW GLOBAL/attributes.bin. Do not edit.\n'
                '// pvehicle/<car> MASS (kg), TENSOR_SCALE; engine/<car|cops> TORQUE (9 points), IDLE, RED_LINE, MAX_RPM;\n'
                '// transmission/<car|cops> FINAL_GEAR, TORQUE_SPLIT, GEAR_RATIO[8]; aivehicle/<car> AccelerationMultiplier;\n'
                '// induction/<ref> boost at each torque point (TORQUE is lb-ft: MW drives with x 1.3558 x (1 + boost));\n'
                '// tires/<ref> grip (front, rear) relative to tires/default: STATIC_GRIP x GRIP_SCALE.\n'
                '// Own chassis: tireGrip = tires/<ref> STATIC_GRIP x GRIP_SCALE (front, rear), DYNAMIC_GRIP x GRIP_SCALE\n'
                '// (front, rear); susp = chassis/<ref> (front, rear each) SPRING_PROGRESSION, SPRING_STIFFNESS (lb/in),\n'
                '// SHOCK_STIFFNESS, SHOCK_EXT_STIFFNESS, SWAYBAR_STIFFNESS (lb/in), TRAVEL, RIDE_HEIGHT (in), TRACK_WIDTH (m);\n'
                '// axles = chassis FRONT_AXLE, WHEEL_BASE (m); wheels = ecar/<car> TireOffsets x, y, radius (FL, FR, RR, RL),\n'
                '// then TireSkidWidth (m);\n'
                '// box = the MW body (LOD A DAMAGE0 parts + driver, as convert_cop.py merges them) min x y z, max x y z;\n'
                '// damage = damagespecs/<ref> HIT_POINTS, HP_THRESHOLD, FORCE, SUPPRESS_DIST; zones = DZ_* (visual, hit points)\n'
                '// in MW zone order FRONT, REAR, LEFT, RIGHT, LFRONT, RFRONT, LREAR, RREAR, TOP, BOTTOM;\n'
                '// react / pitReact = collisionreactions (aivehicle PlayerCollisionsDefault / its AIGoalPit entry), zones\n'
                '// REARSIDE, FRONTSIDE, FRONT, REAR, each r0..r3 (r3 = mass and inertia scale, r1 / r2 = centre-of-mass offset);\n'
                '// maxAiSpeed = aivehicle/<car> MAXIMUM_AI_SPEED (km/h), topSpeedMult = aivehicle/<car> TopSpeedMultiplier.\n'
                '#pragma once\nnamespace mwcars {\n'
                'struct CopCar { const char* name; float mass; float tensorScale[3]; float torque[9]; float idle, redLine, '
                'maxRpm, finalGear, torqueSplit; float gears[8]; float accelMult; float boost[9]; float grip[2]; '
                'float tireGrip[4]; float susp[16]; float axles[2]; float wheels[13]; float box[6]; float damage[4]; '
                'float zones[20]; float react[16]; float pitReact[16]; float maxAiSpeed, topSpeedMult; };\n'
                'inline const CopCar kCopCars[] = {\n')
        for r in rows:
            f.write('    {"%s", %s, {%s}, {%s}, %s, {%s}, %s, {%s}, {%s}, {%s}, {%s}, {%s}, {%s}, {%s}, {%s}, {%s}, {%s}, '
                    '{%s}, %s, %s},   // engine/%s, transmission/%s, induction/%s, tires/%s, chassis/%s, damagespecs/%s\n'
                    % (r[0], fl(r[1]), f3(r[2]), f3(r[3]), f3(r[4:9]), f3(r[9]), fl(r[10]), f3(r[13]), f3(r[15]),
                       f3(r[17]), f3(r[18]), f3(r[19]), f3(r[21]), f3(r[22]), f3(r[23]), f3(r[24]), f3(r[26]),
                       f3(r[27]), fl(r[28]), fl(r[29]), r[11], r[12], r[14], r[16], r[20], r[25]))
        f.write('};\n}  // namespace mwcars\n')


if __name__ == '__main__':
    main()
