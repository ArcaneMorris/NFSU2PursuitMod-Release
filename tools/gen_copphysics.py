"""MW cop car figures for AIActionRace's speed model, computed with Most Wanted's own formulas from attributes.bin.

usage: python gen_copphysics.py <MW>/GLOBAL/attributes.bin <out.h>   (every cop model of gen_copcars.py)

speed.exe functions ported:
  0x413EE0  cornering grip:   a = min(tires STATIC_GRIP front, rear)
                              b = a * (GRAVITY - Vmax * AERO_COEFFICIENT * 2000 / MASS) / GRAVITY   (0x66BAE0: v*AERO*2000)
  0x673810  top speed and acceleration table (10 entries over 0..Vmax), from
            0x673120 (mean torque from the peak-torque rpm to the red line, with induction boost 0x66BCC0/0x66BC60,
            peak rpm 0x66C180), lb-ft -> Nm (x1.3558), rear tyre radius ((RIM*0.0254 + SECTION*0.01*ASPECT*0.002)/2),
            per forward gear: force = torque * FINAL_GEAR * ratio * efficiency / radius, speed at the red line
            = RED_LINE / (FINAL_GEAR * ratio) * radius * 2pi/60, acceleration = (force - DRAG_COEFFICIENT v^2) / MASS,
            the speed where it reaches 0 interpolated between gears; table = piecewise-linear graph (0x653790) of the
            gear points at i * Vmax / 9.
  brakes      SuspensionRacer::Tire::UpdateLoaded (nfsmw SuspensionRacer.cpp:684-699): brake torque per wheel
            = brake input x BRAKES[axle] (lb-ft -> Nm, FTLB2NM) x BrakingTorque 4; unlocked, the tyre's longitudinal force
            = torque / radius[axle] (:741), capped at load x STATIC_GRIP[axle] (:767). Written as the deceleration per unit
            of brake input (2 wheels per axle, / MASS) and its grip cap = min STATIC_GRIP x |GRAVITY| (as 0x413EE0's grip).
            Brake lock (CheckForBrakeLock :604, BRAKE_LOCK x torque x 1.2 > ground force x radius + |wheel AV| x 100)
            does not trigger at speed for cops (the AV term alone is ~9000 Nm at 30 m/s).
These are the cop side; MW's free-roam planner takes min(cop, player) (0x428450, B69: pursuit.cpp RacePotentialsNow).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dump_vault as dv  # noqa: E402


def collection(v, cls, name):
    for (ck, kk), c in v.collections.items():
        if v.name(ck) == cls and c['name'] == name:
            return v.values(c)
    return None


def axle(raw):   # AxlePair stored as hex of two floats
    import struct
    return struct.unpack('<2f', bytes.fromhex(raw))


def clamp01(x, lo, hi):   # 0x401AE0
    d = hi - lo
    if d <= 1e-6:
        return 0.0
    t = (x - lo) / d
    return min(max(t, 0.0), 1.0)


def boost(engine, induction, rpm):   # 0x66BCC0 (throttle 1, no upgrades), onset 0x66BC60
    idle, red = engine['IDLE'], engine['RED_LINE']
    spool = induction['SPOOL'] * (red - idle) + idle
    low, high, vac = induction['LOW_BOOST'], induction['HIGH_BOOST'], induction['VACUUM']
    if not (high > 0 or low > 0):
        return 0.0
    if rpm < spool:
        return clamp01(rpm, idle, spool) * vac if vac < 0 else 0.0
    t = clamp01(rpm, spool, red)
    return t * high + (1 - t) * low


def samples(engine):
    tq = engine['TORQUE']
    n = len(tq)
    step = (engine['MAX_RPM'] - engine['IDLE']) / (n - 1)
    return tq, n, step


def peak_rpm(engine, induction):   # 0x66C180
    tq, n, step = samples(engine)
    rpm, best, at = engine['IDLE'], 0.0, engine['IDLE']
    for k in range(n):
        val = (boost(engine, induction, rpm) + 1.0) * tq[k]
        if best < val:
            best, at = val, rpm
        rpm += step
    return min(max(min(at, engine['RED_LINE']), engine['IDLE']), engine['RED_LINE']) if at >= engine['IDLE'] else engine['IDLE']


def mean_torque(engine, induction, transmission):   # 0x673120(..., 1, 0)
    tq, n, step = samples(engine)
    peak = peak_rpm(engine, induction)
    conv = transmission.get('TORQUE_CONVERTER', 0.0)
    rpm, total, count = engine['IDLE'], 0.0, 0.0
    for k in range(n):
        if peak <= rpm:
            w = (1.0 - clamp01(rpm, engine['IDLE'], peak)) * conv + 1.0
            total += (boost(engine, induction, rpm) + 1.0) * tq[k] * w
            count += 1.0
        rpm += step
        if engine['RED_LINE'] <= rpm:
            break
    return total / count if count > 0 else 0.0


CARS = ['copmidsize', 'copghost', 'copgto', 'copgtoghost', 'copsporthench', 'copsportghost', 'copsuvpatrol',
        'copsport', 'copsuv', 'copsuvl']   # as gen_copcars.py


def ref_name(pv, key):
    r = pv.get(key)
    return (r[0] if isinstance(r, list) and r else str(r or '')).split('/')[-1]


def compute(v, car):
    """0x413EE0 grip pair, 0x673810 top speed and acceleration table of pvehicle/<car>. tires / chassis / induction /
    rigidbodyspecs = the pvehicle's references (MW GripTor: pvehicle.tires(0) / chassis(0) / rigidbodyspecs()), engine
    and transmission the collection named after the car, else 'cops', else 'default' (as gen_copcars.py)."""
    pv = collection(v, 'pvehicle', car)
    if not pv:
        return None

    def phys(cls):
        for name in (car, 'cops', 'default'):
            c = collection(v, cls, name)
            if c:
                return c, name
        raise SystemExit('no %s collection' % cls)

    def by_ref(cls, key):
        n = ref_name(pv, key)
        c = collection(v, cls, n) if n else None
        return (c, n) if c else phys(cls)
    tires, tn = by_ref('tires', 'tires')
    chassis, chn = by_ref('chassis', 'chassis')
    engine, en = phys('engine')
    trans, trn = phys('transmission')
    induction, inn = by_ref('induction', 'induction')
    rbs, rbs_ref = by_ref('rigidbodyspecs', 'rigidbodyspecs')
    brakes, brn = by_ref('brakes', 'brakes')
    mass = pv['MASS']

    torque = mean_torque(engine, induction, trans) * 1.3558
    rim = axle(tires['RIM_SIZE'])[1]
    aspect = axle(tires['ASPECT_RATIO'])[1]
    section = axle(tires['SECTION_WIDTH'])[1]
    radius = (rim * 0.0254 + section * 0.01 * aspect * 0.002) * 0.5
    ratios, eff = trans['GEAR_RATIO'], trans['GEAR_EFFICIENCY']
    final, drag, red = trans['FINAL_GEAR'], chassis['DRAG_COEFFICIENT'], engine['RED_LINE']
    pts, top, last_v, last_a = [], 0.0, 0.0, 0.0
    for g in range(2, len(ratios)):
        gr = final * ratios[g]
        if gr <= 0:
            break
        force = (1.0 / radius) * gr * (eff[g] if g < len(eff) else 0.0) * torque
        spd = (red / gr) * radius * 0.10471976
        acc = (force - spd * drag * spd) / mass
        if acc <= 0:
            if last_a <= 0:
                break
            spd = (spd - last_v) * (1.0 - last_a / (last_a - acc)) + last_v
            acc = 0.0
        last_v, last_a = spd, acc
        top = max(top, spd)
        pts.append((spd, acc))

    def graph(x):   # 0x653790
        if x <= pts[0][0]:
            return pts[0][1]
        if x >= pts[-1][0]:
            return pts[-1][1]
        for (x0, y0), (x1, y1) in zip(pts, pts[1:]):
            if x0 <= x < x1:
                return (x - x0) / (x1 - x0) * (y1 - y0) + y0
        return pts[0][1]
    table = [graph(i * top / 9.0) for i in range(10)]

    a = min(axle(tires['STATIC_GRIP']))
    gravity = rbs['GRAVITY']
    b = a * (gravity - top * chassis['AERO_COEFFICIENT'] * 2000.0 / mass) / gravity

    def axle_radius(i):
        return (axle(tires['RIM_SIZE'])[i] * 0.0254 + axle(tires['SECTION_WIDTH'])[i] * 0.01 * axle(tires['ASPECT_RATIO'])[i] * 0.002) * 0.5
    bt = axle(brakes['BRAKES'])
    brake_decel = sum(2.0 * bt[i] * 1.3558 * 4.0 / axle_radius(i) for i in (0, 1)) / mass
    brake_cap = a * abs(gravity)   # (rigidbodyspecs GRAVITY is negative)
    src = 'tires/%s chassis/%s engine/%s transmission/%s induction/%s rigidbodyspecs/%s brakes/%s' % (tn, chn, en, trn, inn, rbs_ref, brn)
    print('%s: a %.4f b %.4f top %.3f m/s, torque %.1f Nm, radius %.4f, accel %s, brake %.2f m/s2 per unit, cap %.2f (%s)' % (
        car, a, b, top, torque, radius, ['%.2f' % x for x in table], brake_decel, brake_cap, src))
    return a, b, top, table, src, brake_decel, brake_cap


def main():
    v = dv.Vault(sys.argv[1])
    out = sys.argv[2]
    rows = [(car, compute(v, car)) for car in CARS]
    rows = [(c, r) for c, r in rows if r]
    a, b, top, table, src, _, _ = dict(rows)['copmidsize']
    with open(out, 'w') as f:
        f.write('// Generated by tools/gen_copphysics.py from MW GLOBAL/attributes.bin. Do not edit.\n')
        f.write('#pragma once\nnamespace mwai {\n')
        f.write('// copmidsize (%s)\n' % src)
        f.write('constexpr float kCopGripA = %.6ff;      // 0x413EE0 [0]: grip at rest\n' % a)
        f.write('constexpr float kCopGripB = %.6ff;      // 0x413EE0 [1]: grip at top speed\n' % b)
        f.write('constexpr float kCopTopSpeed = %.6ff;   // 0x673810: m/s\n' % top)
        f.write('constexpr float kCopAccel[10] = {%s};   // 0x673810: m/s^2 at i * top / 9\n' % ', '.join('%.6ff' % x for x in table))
        f.write('// Every cop model of gen_copcars.py: AIActionRace planner figures (GripTor / SpeedTor / AccelTor, B69)\n')
        f.write('// brake: deceleration per unit of brake input (m/s2) and its grip cap (SuspensionRacer, see the generator)\n')
        f.write('struct CopPlanner { const char* name; float gripA, gripB, top; float accel[10]; float brakeDecel, brakeCap; };\n')
        f.write('constexpr CopPlanner kCopPlanners[] = {\n')
        for car, (a, b, top, table, src, bd, bc) in rows:
            f.write('    {"%s", %.6ff, %.6ff, %.6ff, {%s}, %.6ff, %.6ff},   // %s\n' % (car, a, b, top, ', '.join('%.6ff' % x for x in table), bd, bc, src))
        f.write('};\n}  // namespace mwai\n')


if __name__ == '__main__':
    main()
