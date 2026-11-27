// Bigger car pool: lifts U2's 22-car limit and gives the police their own cars on top of the traffic.
//  - The event's car-slot list (RaceParameters 0x89E7A0: slots at +0x70, count at +0x74) is a static 22-slot
//    buffer (0x890160, built at startup by 0x77EDxx, capped at 22 by 0x601600); the car manager's six 22-entry
//    arrays (0x89CCF8..0x89CF08) and CarLoadedRideInfoSlotPool (0x61C700) are sized the same. All move to / grow
//    to 32. The AI world's car array holds 25 (player + 16 traffic + 8 police fit).
//  - After U2 adds its traffic slots (0x4FE9F0), the mod appends police slots (traffic class, the cop model) up to
//    MW's cap of 8 units, so police no longer take over traffic cars.
#pragma once

namespace carpool {

bool PatchLimits();        // code patches; call once at startup
int AuditSkinLayers(const char* when, const unsigned char* skip);   // B55: layers with fewer users than loaded models using them
void LogLoaderRides();   // release soak: CarLoader entries (RideInfo pool use)
bool PatchNisMemory();     // big NIS scenes (MW arrest scenes) get their own memory, not the track streamer's
void OnFrame();            // finishes the slot-list move if U2 built its list before the patch
bool IsPoliceSlotId(int id);
int PoliceSlotCount();     // police slots added for the current world
int __fastcall TrafficHornHook(unsigned char* self);   // B63: 0x475B30, no traffic horn on cop cars
unsigned long* TrafficHornOriginal();
bool IsCopType(int typeIndex);   // one of the MW cop car types added after U2's 46
const char* CopTypeName(int type);        // a cop car type's name
int CopTypeByName(const char* vehicle);   // car type of an MW cop vehicle ("copgto"), -1 if not installed
bool RequestModel(int type);     // streams a cop car model in (as U2's traffic streamer does); true once requested
bool ModelReady(int type);       // the model is loaded
bool ReRide(void* car, int type);   // gives a traffic car that model (as U2 re-rides traffic at runtime); leaves it in
                                    // sim mode 0: place it with Car::Reset in physics afterwards
void __cdecl AddTrafficSlotsHook();
unsigned long* AddTrafficSlotsOriginal();
// U2's car audio (0x4690E0) hands traffic cars to a sound manager with room for 16: police cars stay out of it.
int __fastcall AudioAddCarHook(void* self, void* edx, void* car);
unsigned long* AudioAddCarOriginal();
}  // namespace carpool
