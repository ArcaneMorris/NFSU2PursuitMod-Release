#pragma once
// B91 (user 2026-11-21: "A+, always go for the better options"): Most Wanted's racer physics for the cop cars.
// MW's SuspensionRacer tyres / drive forces, EngineRacer and Chassis aerodynamics replace U2's tyre pass 0x5A38E0 and
// U2's aerodynamics 0x59E620 on cop rigid bodies. See mwchassis.cpp for the port and its named U2 adaptations.
namespace mwdrive { struct CopDrivetrain; }

namespace mwchassis {

bool On();   // off with [Pursuit] MWCopPhysics = 0 or -u2tyres (U2's own tyre pass and aerodynamics on the cops)
// U2 tyre pass replacement for a cop body: wheels = U2's wheel system (fastcall argument of 0x5A38E0; +0x14 rigid body),
// nav = the car's navigator (controls), d = the car's MW attributes. Returns false when it did nothing (U2's pass runs).
bool TyrePass(unsigned char* wheels, unsigned char* nav, const mwdrive::CopDrivetrain& d);
// Chassis::DoAerodynamics for a cop body, called instead of U2's 0x59E620 (aero object: +4 rigid body).
void Aerodynamics(unsigned char* body, const mwdrive::CopDrivetrain& d);
void Forget(const unsigned char* body);   // a body left the cop list
// P13: IInput::SetControlNOS for a cop body (EngineRacer::DoNos reads it each step)
void SetNosRequest(const unsigned char* body, bool on);
// EngineRacer GetNOSCapacity / IsNOSEngaged; false when the body has no MW NOS (HasNOS)
bool NosState(const unsigned char* body, float* capacity, bool* engaged);
// The unit's MW nos attributes (NOS_CAPACITY s, TORQUE_BOOST): AIActionRace's NosTor for the cop (P13).
bool NosAttributes(const unsigned char* body, float* capacitySecs, float* torqueBoost);
// after the tyre pass and the mod's YAW_SPEED counter-yaw: the drift damper's torque (MW resolves it separately)
void AfterYaw(unsigned char* body);
// -stepprobe: one line of the body's MW state (engine, gear, wheels)
void ProbeLog(const unsigned char* body);

}  // namespace mwchassis
