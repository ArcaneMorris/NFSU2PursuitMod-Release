"""MW cop car drivetrain / tyre / chassis attributes for the B91 port of MW's racer physics to the U2 cop cars.

usage: python gen_copdrivetrain.py <MW>/GLOBAL/attributes.bin <out.h>

For every cop model of gen_copcars.py (same order as gen_copphysics.py's kCopPlanners) it writes the attribute values
MW's EngineRacer, SuspensionRacer and Chassis read (nfsmw Physics/Behaviors/*.cpp), resolved the way MW resolves them
for a vehicle: the pvehicle's own references (engine(0), transmission(0), tires(0), brakes(0), chassis(0), induction(0),
rigidbodyspecs), else the collection named after the car, else 'cops', else 'default'. Values are stored in MW's own
units (lb-ft, inches, rpm, ...); the port converts them exactly where MW does (FTLB2NM, INCH2METERS, ...).
Derived values computed here with MW's own formulas:
  radius[axle]  Physics::Info::WheelDiameter / 2 (PhysicsInfo.cpp:141)
  peakTorqueRpm Physics::Info::MaxInductedTorque's rpm (PC 0x66C180, as gen_copphysics.peak_rpm)
  shiftUp/Down  Physics::Info::ShiftPoints (PhysicsInfo.cpp:155, including its swapped rpm / spool arguments)
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dump_vault as dv  # noqa: E402
from gen_copphysics import CARS, collection, ref_name, peak_rpm  # noqa: E402


def axle(raw):
    return list(struct.unpack('<2f', bytes.fromhex(raw)))


def lst(x):
    return list(x) if isinstance(x, list) else [x]


def resolve(v, pv, car, cls, key):
    n = ref_name(pv, key)
    for name in ([n] if n else []) + [car, 'cops', 'default']:
        c = collection(v, cls, name)
        if c:
            return c, name
    raise SystemExit('no %s collection for %s' % (cls, car))


def ramp(a, lo, hi):   # UMath::Ramp
    r = hi - lo
    return max(0.0, min((a - lo) / r, 1.0)) if r > 1e-6 else 0.0


def torque(engine, rpm):   # Physics::Info::Torque
    lo, hi = engine['IDLE'], engine['MAX_RPM']
    rpm = min(max(rpm, engine['IDLE']), engine['RED_LINE'])
    tq = lst(engine['TORQUE'])
    n = len(tq)
    if n <= 1:
        return 0.0
    ratio = (n - 1) * (rpm - lo) / (hi - lo)
    i = int(ratio)
    ratio -= i
    j = min(n - 1, i + 1)
    return tq[i] + (tq[j] - tq[i]) * ratio


def induction_boost(engine, ind, rpm, spool):   # Physics::Info::InductionBoost (no tunings)
    spool = min(max(spool, 0.0), 1.0)
    lo, red = engine['IDLE'], engine['RED_LINE']
    spool_rpm = ind['SPOOL'] * (red - lo) + lo
    high, low, drag = ind['HIGH_BOOST'], ind['LOW_BOOST'], ind['VACUUM']
    b = 0.0
    if high > 0 or low > 0:
        if rpm >= spool_rpm:
            t = ramp(rpm, spool_rpm, red)
            b = t * high + (1 - t) * low
        elif drag < 0:
            b = ramp(rpm, lo, spool_rpm) * drag
    return b * spool


def shift_points(trans, engine, ind, numpts=10):   # Physics::Info::ShiftPoints
    up, down = [0.0] * numpts, [0.0] * numpts
    g = lst(trans['GEAR_RATIO'])
    top = len(g) - 1
    red = engine['RED_LINE']
    for j in range(2, top):
        g1, g2 = g[j], g[j + 1]
        mx = (red + engine['IDLE']) * 0.5
        flag = 0
        if mx < red:
            while not flag:
                cur = torque(engine, mx) * (induction_boost(engine, ind, 1.0, mx) + 1.0)   # (rpm, spool) swapped as MW
                if abs(g1) > 1e-5:
                    nxt = g2 / g1 * mx
                    sup = torque(engine, nxt) * (induction_boost(engine, ind, 1.0, nxt) + 1.0) * g2 / g1
                else:
                    sup = 0.0
                if sup > cur:
                    break
                mx += 50.0
                flag = int(not (mx < red))
            if not flag:
                up[j] = mx
        else:
            flag = 1
        if flag:
            up[j] = red - 100.0
        down[j + 1] = (g2 / g1) * up[j] if abs(g1) > 1e-5 else 0.0
    up[top] = red
    return up, down


def row(v, car):
    pv = collection(v, 'pvehicle', car)
    if not pv:
        return None
    tires, tn = resolve(v, pv, car, 'tires', 'tires')
    brakes, bn = resolve(v, pv, car, 'brakes', 'brakes')
    chassis, cn = resolve(v, pv, car, 'chassis', 'chassis')
    engine, en = resolve(v, pv, car, 'engine', 'engine')
    trans, trn = resolve(v, pv, car, 'transmission', 'transmission')
    ind, inn = resolve(v, pv, car, 'induction', 'induction')
    rbs, rn = resolve(v, pv, car, 'rigidbodyspecs', 'rigidbodyspecs')
    nos, nn = resolve(v, pv, car, 'nos', 'nos')
    rim, sec, asp = axle(tires['RIM_SIZE']), axle(tires['SECTION_WIDTH']), axle(tires['ASPECT_RATIO'])
    radius = [(rim[i] * 0.0254 + sec[i] * 0.001 * 2.0 * asp[i] * 0.01) * 0.5 for i in (0, 1)]
    up, down = shift_points(trans, engine, ind)
    src = 'tires/%s brakes/%s chassis/%s engine/%s transmission/%s induction/%s rigidbodyspecs/%s nos/%s' % (tn, bn, cn, en, trn, inn, rn, nn)
    return dict(
        name=car, src=src, mass=pv['MASS'], gravity=rbs['GRAVITY'],
        staticGrip=axle(tires['STATIC_GRIP']), dynamicGrip=axle(tires['DYNAMIC_GRIP']), gripScale=axle(tires['GRIP_SCALE']),
        radius=radius, yawSpeed=tires['YAW_SPEED'], steering=tires['STEERING'], yawControl=lst(tires['YAW_CONTROL']),
        brakes=axle(brakes['BRAKES']), ebrake=brakes['EBRAKE'], brakeLock=axle(brakes['BRAKE_LOCK']),
        dragCoef=chassis['DRAG_COEFFICIENT'], aeroCoef=chassis['AERO_COEFFICIENT'], aeroCG=chassis['AERO_CG'],
        frontAxle=chassis['FRONT_AXLE'], wheelBase=chassis['WHEEL_BASE'], trackWidth=axle(chassis['TRACK_WIDTH']),
        frontWeightBias=chassis['FRONT_WEIGHT_BIAS'],
        torque=lst(engine['TORQUE']), idle=engine['IDLE'], redLine=engine['RED_LINE'], maxRpm=engine['MAX_RPM'],
        flywheelMass=engine['FLYWHEEL_MASS'], engineBraking=lst(engine['ENGINE_BRAKING']),
        speedLimiter=lst(engine.get('SPEED_LIMITER', [])),
        gearRatio=lst(trans['GEAR_RATIO']), gearEff=lst(trans['GEAR_EFFICIENCY']), finalGear=trans['FINAL_GEAR'],
        diff=lst(trans['DIFFERENTIAL']), torqueSplit=trans['TORQUE_SPLIT'], torqueConverter=trans['TORQUE_CONVERTER'],
        clutchSlip=trans['CLUTCH_SLIP'], shiftSpeed=trans['SHIFT_SPEED'],
        highBoost=ind['HIGH_BOOST'], lowBoost=ind['LOW_BOOST'], spool=ind['SPOOL'], psi=ind['PSI'], vacuum=ind['VACUUM'],
        spoolUp=ind['SPOOL_TIME_UP'], spoolDown=ind['SPOOL_TIME_DOWN'],
        peakTorqueRpm=peak_rpm(engine, ind), shiftUp=up, shiftDown=down,
        nosCapacity=nos['NOS_CAPACITY'], nosTorqueBoost=nos['TORQUE_BOOST'], nosDisengage=nos['NOS_DISENGAGE'],
        nosRechargeMin=nos['RECHARGE_MIN'], nosRechargeMax=nos['RECHARGE_MAX'],
        nosRechargeMinSpeed=nos['RECHARGE_MIN_SPEED'], nosRechargeMaxSpeed=nos['RECHARGE_MAX_SPEED'])


def f(x):
    return '%.6ff' % x


def arr(xs, n):
    xs = list(xs)[:n]
    return '{%s}' % ', '.join(f(x) for x in xs + [0.0] * (n - len(xs)))


def main():
    v = dv.Vault(sys.argv[1])
    rows = [r for r in (row(v, c) for c in CARS) if r]
    with open(sys.argv[2], 'w', newline='\r\n') as o:
        o.write('// Generated by tools/gen_copdrivetrain.py from MW GLOBAL/attributes.bin. Do not edit.\n')
        o.write('// MW cop car attributes for the port of MW\'s racer physics (EngineRacer / SuspensionRacer / Chassis), MW units.\n')
        o.write('#pragma once\nnamespace mwdrive {\n')
        o.write('struct CopDrivetrain {\n'
                '    const char* name;\n'
                '    float mass, gravity;                                   // pvehicle MASS (kg), rigidbodyspecs GRAVITY\n'
                '    float staticGrip[2], dynamicGrip[2], gripScale[2];     // tires (front, rear)\n'
                '    float radius[2];                                       // WheelDiameter / 2 (m)\n'
                '    float yawSpeed, steering; int numYawControl; float yawControl[8];\n'
                '    float brakes[2], ebrake, brakeLock[2];                 // brakes (lb-ft)\n'
                '    float dragCoef, aeroCoef, aeroCG, frontAxle, wheelBase, trackWidth[2], frontWeightBias;   // chassis\n'
                '    int numTorque; float torque[16];                       // engine TORQUE (lb-ft) over IDLE..MAX_RPM\n'
                '    float idle, redLine, maxRpm, flywheelMass;\n'
                '    int numEngineBraking; float engineBraking[8];\n'
                '    int numSpeedLimiter; float speedLimiter[2];            // mph\n'
                '    int numGears; float gearRatio[10], gearEff[10];        // [0] reverse, [1] neutral, [2..] forward\n'
                '    float finalGear, diff[3], torqueSplit, torqueConverter, clutchSlip, shiftSpeed;\n'
                '    float highBoost, lowBoost, spool, psi, vacuum, spoolUp, spoolDown;   // induction\n'
                '    float peakTorqueRpm, shiftUp[10], shiftDown[10];       // derived (see the generator)\n'
                '    float nosCapacity, nosTorqueBoost, nosDisengage;       // nos: NOS_CAPACITY / NOS_DISENGAGE (s), TORQUE_BOOST\n'
                '    float nosRechargeMin, nosRechargeMax, nosRechargeMinSpeed, nosRechargeMaxSpeed;   // RECHARGE_* (s, mph)\n'
                '};\n')
        o.write('constexpr CopDrivetrain kCopDrivetrains[] = {\n')
        for r in rows:
            o.write('    // %s\n' % r['src'])
            o.write('    {"%s", %s, %s, %s, %s, %s, %s, %s, %s, %d, %s,\n' % (
                r['name'], f(r['mass']), f(r['gravity']), arr(r['staticGrip'], 2), arr(r['dynamicGrip'], 2), arr(r['gripScale'], 2),
                arr(r['radius'], 2), f(r['yawSpeed']), f(r['steering']), len(r['yawControl']), arr(r['yawControl'], 8)))
            o.write('     %s, %s, %s, %s, %s, %s, %s, %s, %s, %s,\n' % (
                arr(r['brakes'], 2), f(r['ebrake']), arr(r['brakeLock'], 2), f(r['dragCoef']), f(r['aeroCoef']), f(r['aeroCG']),
                f(r['frontAxle']), f(r['wheelBase']), arr(r['trackWidth'], 2), f(r['frontWeightBias'])))
            o.write('     %d, %s, %s, %s, %s, %s, %d, %s, %d, %s,\n' % (
                len(r['torque']), arr(r['torque'], 16), f(r['idle']), f(r['redLine']), f(r['maxRpm']), f(r['flywheelMass']),
                len(r['engineBraking']), arr(r['engineBraking'], 8), len(r['speedLimiter']), arr(r['speedLimiter'], 2)))
            o.write('     %d, %s, %s, %s, %s, %s, %s, %s, %s,\n' % (
                len(r['gearRatio']), arr(r['gearRatio'], 10), arr(r['gearEff'], 10), f(r['finalGear']), arr(r['diff'], 3),
                f(r['torqueSplit']), f(r['torqueConverter']), f(r['clutchSlip']), f(r['shiftSpeed'])))
            o.write('     %s, %s, %s, %s, %s, %s, %s, %s, %s, %s,\n' % (
                f(r['highBoost']), f(r['lowBoost']), f(r['spool']), f(r['psi']), f(r['vacuum']), f(r['spoolUp']), f(r['spoolDown']),
                f(r['peakTorqueRpm']), arr(r['shiftUp'], 10), arr(r['shiftDown'], 10)))
            o.write('     %s, %s, %s, %s, %s, %s, %s},\n' % (
                f(r['nosCapacity']), f(r['nosTorqueBoost']), f(r['nosDisengage']), f(r['nosRechargeMin']), f(r['nosRechargeMax']),
                f(r['nosRechargeMinSpeed']), f(r['nosRechargeMaxSpeed'])))
            print('%s: mass %.0f, radius %.4f/%.4f, gears %s, final %.2f, split %.2f, shift up %s, peak %.0f rpm (%s)' % (
                r['name'], r['mass'], r['radius'][0], r['radius'][1], r['gearRatio'], r['finalGear'], r['torqueSplit'],
                ['%.0f' % x for x in r['shiftUp'][:len(r['gearRatio'])]], r['peakTorqueRpm'], r['src']))
        o.write('};\n}  // namespace mwdrive\n')


if __name__ == '__main__':
    main()
