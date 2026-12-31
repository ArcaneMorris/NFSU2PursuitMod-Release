// Most Wanted's cop engine sound, played by U2's own AI racer engine code.
//  - MW's copmidsize uses engineaudio/for_mus_gt_a: bank CAR_70_ENG_MB_EE.abk (+ _SPU), GINSU accel
//    GIN_Mustang_GT_A.gin and decel GIN_Mustang_GT_A_DCL.gin (names checked against the vault's asset hashes). U2
//    reads the same ABKC banks and Gnsu20 GIN files; they are copied from MW's SOUND\ENGINE into U2's when missing.
//  - U2's engine records (0x7F0DE0, 43 x 0x4C) and decel records (0x7F1AA8, 37 x 0x34) are copied into larger tables
//    with MW's cop as engine 43 / decel 37, and every instruction addressing the tables is repointed.
//  - AI racer engines (car audio +0xB0, capacity 8): at world load U2 makes one engine object per racer slot
//    (0x476B50) and picks their banks (0x463F60, one bank per engine class 0/1/2, at most 6 objects). After that
//    pick, an object is added the same way for each police slot (up to the capacity), with MW's cop records and an
//    engine class no racer uses, so racers keep their own banks. Police cars then register with this manager
//    instead of U2's 16-car traffic sounds (carpool AudioAddCarHook), and leave it the same way (0x469160).
//  Engine record fields used (U2 CAR_12 = MW for_mus_a, matched value by value): +0x08 CarID, +0x0C GIN accel,
//  +0x10 GIN on, +0x14 decel record, +0x1C MaxRPM, +0x20 MinRPM, +0x2C AccelDeltaRPMThreshold, +0x30 AEMSMix_L_RPM,
//  +0x34 AEMSMix_S_RPM, +0x3C GINSUMix_S_RPM. Decel record: +4 DECEL_AEMSVol, +8 GinsuDecelVol, +0xC/+0x10 GINSU
//  decel min/max RPM, +0x14/+0x18 fade in/out, +0x1C DecelDeltaRPMThreshold, +0x20 DecelPitchOffset, +0x24/+0x28
//  DECEL_AEMSMix_L/S_RPM, +0x2C/+0x30 DECEL_GINSUMix_L/S_RPM. Adaptation: the record fields with no MW counterpart
//  (+0x18 sound set, +0x24/+0x28 volumes, +0x38, +0x40, +0x44, +0x48) keep U2's own Mustang (CAR_12) values.
#include <windows.h>
#include <string.h>
#include <unordered_map>

#include "carpool.h"
#include "config.h"

void Log(const char* fmt, ...);
extern Config g_cfg;

namespace copengine {
namespace {

constexpr DWORD kEngines = 0x7F0DE0, kDecels = 0x7F1AA8, kSweets = 0x7F3040;
constexpr int kEngineSize = 0x4C, kDecelSize = 0x34, kSweetSize = 0xC, kU2Engines = 43, kU2Decels = 37;
constexpr int kCopEngine = kU2Engines, kCopDecel = kU2Decels, kTemplate = 12;   // U2 CAR_12 (Mustang)
// U2's engine picker (0x463F60) handles at most 6 engine objects, but the police objects are added after it runs
// (once, at world load), so they may fill the manager up to its capacity (8).
constexpr int kMaxEngineObjects = 8;
constexpr DWORD kAudioSlotsCount = 0x47AB12, kAudioSlots = 0x400;   // push 0x100 -> 0x400
// The cause of the crash: every engine voice (sub-sound, vtable 0x78AEE0) registers in a 6-entry array at 0x82AF90
// (counter [0x7ED440], ++ then store: 0x461060 / 0x461570; read 0x463D94, cleared 0x463DBF, reset 0x473C30). Player
// + 3 racers + 3 cops = 7 voices: the 7th store hit 0x82AFA8, the audio slot pool pointer, and the next message
// allocation returned null (0x461424). The array moves to a 16-entry one.
constexpr DWORD kVoices = 0x82AF90;
constexpr int kVoicesNew = 16;
const DWORD kVoiceRefs[] = {0x46106E, 0x46157E, 0x463D97, 0x463DC2, 0x473C36};
constexpr DWORD kVoiceClearCount = 0x473C31;   // mov ecx, 6 (rep stosd)
DWORD g_voices[kVoicesNew];
const DWORD kEngineRefs[] = {0x4594DB, 0x4642C3, 0x46431A, 0x469939, 0x469959, 0x476CD4, 0x4796A3};
const DWORD kDecelRefs[] = {0x459509, 0x459526};
// sweetener banks by engine id (43 x {name, two volumes}; 41/42 are U2's aliases of CAR_14/CAR_12)
const DWORD kSweetRefs[] = {0x45E6E4, 0x45E6F1, 0x45F735, 0x45F743};
constexpr DWORD kAddChild = 0x476990;            // thiscall(manager, 0, type)
constexpr DWORD kEngineType = 0x802D;
constexpr DWORD kRaceParams = 0x89E7A0;          // +0x70 slots, +0x74 count
constexpr int kSlotSize = 0x940;

BYTE g_engines[(kU2Engines + 1) * kEngineSize];
BYTE g_decels[(kU2Decels + 1) * kDecelSize];
BYTE g_sweets[(kU2Engines + 1) * kSweetSize];
char g_swtn[] = "SWTN_CAR_70_MB.abk";
char g_ee[] = "CAR_70_ENG_MB_EE.abk", g_spu[] = "CAR_70_ENG_MB_SPU.abk";
char g_gin[] = "GIN_Mustang_GT_A.gin", g_dcl[] = "GIN_Mustang_GT_A_DCL.gin";
DWORD g_origSetup = 0, g_origRemove = 0;
bool g_ok = false;

void SetI(BYTE* r, int off, int v) { *reinterpret_cast<int*>(r + off) = v; }
void SetF(BYTE* r, int off, float v) { *reinterpret_cast<float*>(r + off) = v; }

void BuildRecords() {
    memcpy(g_engines, reinterpret_cast<void*>(kEngines), kU2Engines * kEngineSize);
    memcpy(g_decels, reinterpret_cast<void*>(kDecels), kU2Decels * kDecelSize);
    BYTE* e = g_engines + kCopEngine * kEngineSize;
    memcpy(e, g_engines + kTemplate * kEngineSize, kEngineSize);
    // MW engineaudio/for_mus_gt_a. CarID (+8) stays the template's 12, as in U2's own alias entries 41/42: U2 uses it
    // as a sound car id clamped to 0-60 (0x461300); MW's 70 is out of U2's range.
    SetI(e, 0x00, int(g_ee)); SetI(e, 0x04, int(g_spu)); SetI(e, 0x0C, int(g_gin));
    memcpy(g_sweets, reinterpret_cast<void*>(kSweets), kU2Engines * kSweetSize);
    BYTE* s = g_sweets + kCopEngine * kSweetSize;
    memcpy(s, g_sweets + kTemplate * kSweetSize, kSweetSize);   // volumes: U2's CAR_12 (no MW counterpart found)
    SetI(s, 0, int(g_swtn));
    SetI(e, 0x10, 1); SetI(e, 0x14, kCopDecel);
    SetF(e, 0x1C, 6200.0f); SetF(e, 0x20, 1000.0f); SetF(e, 0x2C, 120.0f);
    SetF(e, 0x30, 0.5f); SetF(e, 0x34, 1.0f); SetF(e, 0x3C, 0.4f);
    BYTE* d = g_decels + kCopDecel * kDecelSize;
    SetI(d, 0x00, int(g_dcl)); SetI(d, 0x04, 28500); SetI(d, 0x08, 26500); SetI(d, 0x0C, 1750); SetI(d, 0x10, 5854);
    SetF(d, 0x14, 0.05f); SetF(d, 0x18, 0.25f); SetF(d, 0x1C, 100.0f); SetI(d, 0x20, 0);
    SetF(d, 0x24, 0.5f); SetF(d, 0x28, 0.9f); SetF(d, 0x2C, 1.0f); SetF(d, 0x30, 0.4f);
}

bool Repoint(DWORD at, DWORD from, DWORD to, bool dry) {
    if (*reinterpret_cast<DWORD*>(at) != from) { Log("copengine: unexpected code at 0x%06X", at); return false; }
    if (dry) return true;
    DWORD prot;
    VirtualProtect(reinterpret_cast<void*>(at), 4, PAGE_EXECUTE_READWRITE, &prot);
    *reinterpret_cast<DWORD*>(at) = to;
    VirtualProtect(reinterpret_cast<void*>(at), 4, prot, &prot);
    return true;
}

// Missing-data adaptation (release test 2026-11-25): engine 43's sound banks are MW's files, copied into U2's
// SOUND\ENGINE by CopyAssets (first frame, needs Most Wanted). Without them U2's world load waits for the banks forever
// (loading screen never ends). U2 opens them relative to its folder (the working directory), so check the same paths;
// when any is missing the police keep no engine sound (as when the racers use all three engine classes).
bool AssetsPresent() {
    static int logged = 0;
    const char* files[] = {g_ee, g_spu, g_gin, g_dcl, g_swtn};
    for (const char* f : files) {
        char p[MAX_PATH];
        wsprintfA(p, "SOUND\\ENGINE\\%s", f);
        if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) {
            if (!logged++) Log("copengine: SOUND\\ENGINE\\%s missing (Most Wanted not found?): police keep no engine sound", f);
            return false;
        }
    }
    return true;
}

// B122: NFSU2Unlimiter's sound tuner replaces the engine tables once the game starts (its own ids and bank car ids), and
// its other sound fixes put back each AI engine's own table row (call 0x476B9F) and count six loading engines (vtable
// 0x78A3C8). MW's cop record isn't in those tables, so the police get no engine object there: no engine sound.
bool TablesAreOurs() {
    bool ours = *reinterpret_cast<const DWORD*>(0x78A3C8) == 0x463D80 &&
                0x476B9F + 5 + *reinterpret_cast<const DWORD*>(0x476BA0) == 0x463F60;
    for (DWORD at : kEngineRefs) ours &= *reinterpret_cast<const DWORD*>(at) == DWORD(g_engines);
    for (DWORD at : kDecelRefs) ours &= *reinterpret_cast<const DWORD*>(at) == DWORD(g_decels);
    for (DWORD at : kSweetRefs) ours &= *reinterpret_cast<const DWORD*>(at) == DWORD(g_sweets);
    static bool logged = false;
    if (!ours && !logged) { logged = true; Log("copengine: another mod manages the engine sounds; police keep no engine sound"); }
    return ours;
}

// After U2 picked the racers' engines: one engine object per police slot, with MW's cop records.
BYTE* __fastcall SetupHook(BYTE* mgr) {
    BYTE* r = reinterpret_cast<BYTE*(__fastcall*)(BYTE*)>(g_origSetup)(mgr);
    if (!TablesAreOurs() || !AssetsPresent()) return r;
    __try {
        bool used[3] = {};
        for (BYTE* o = *reinterpret_cast<BYTE**>(mgr + 0x10); o; o = *reinterpret_cast<BYTE**>(o + 4)) {
            int c = *reinterpret_cast<int*>(o + 0xD0);
            if (c >= 0 && c < 3) used[c] = true;
        }
        int cls = 0;
        while (cls < 3 && used[cls]) ++cls;
        if (cls == 3) { Log("copengine: the racers use all 3 engine classes; police keep no engine this time"); return r; }
        BYTE* slots = *reinterpret_cast<BYTE**>(kRaceParams + 0x70);
        int n = *reinterpret_cast<int*>(kRaceParams + 0x74), added = 0;
        for (int i = 0; i < n; ++i) {
            BYTE* slot = slots + i * kSlotSize;
            if (!carpool::IsPoliceSlotId(slot[1])) continue;
            int count = *reinterpret_cast<int*>(mgr + 0x18);
            if (count >= *reinterpret_cast<int*>(mgr + 0x14) || count >= kMaxEngineObjects) break;
            BYTE* o = reinterpret_cast<BYTE*(__fastcall*)(BYTE*, void*, int, DWORD)>(kAddChild)(mgr, nullptr, 0, kEngineType);
            if (!o) break;
            void** vt = *reinterpret_cast<void***>(o);
            reinterpret_cast<void(__fastcall*)(BYTE*, void*, BYTE*)>(vt[0x28 / 4])(o, nullptr, slot);   // init from the slot
            if (g_cfg.copEngineTest == 1) {              // diagnostic: U2's own Mustang records instead of MW's
                SetI(o, 0x7C, kTemplate);
                SetI(o, 0x80, int(g_engines + kTemplate * kEngineSize));
                SetI(o, 0x78, 1);
                SetI(o, 0x84, int(g_decels + *reinterpret_cast<int*>(g_engines + kTemplate * kEngineSize + 0x14) * kDecelSize));
                SetI(o, 0xD0, cls);
                ++added;
                continue;
            }
            SetI(o, 0x7C, kCopEngine);
            SetI(o, 0x80, int(g_engines + kCopEngine * kEngineSize));
            SetI(o, 0x78, 1);
            SetI(o, 0x84, int(g_decels + kCopDecel * kDecelSize));
            SetI(o, 0xD0, cls);
            ++added;
        }
        Log("copengine: %d police engines (MW CAR_70 / GIN_Mustang_GT_A, engine class %d), %d of %d engine objects", added,
            cls, *reinterpret_cast<int*>(mgr + 0x18), *reinterpret_cast<int*>(mgr + 0x14));
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("copengine: exception adding police engines"); }
    return r;
}

bool IsPoliceCar(void* car) {
    BYTE* slot = *reinterpret_cast<BYTE**>(static_cast<BYTE*>(car) + 0x14);
    return slot && *reinterpret_cast<int*>(slot + 4) == 3 && carpool::IsPoliceSlotId(slot[1]);
}

void* AiEngines(void* audio) { return *reinterpret_cast<void**>(static_cast<BYTE*>(audio) + 0xB0); }

// Diagnostic: U2's 0x461300 (a sub-sound's method; owner engine object at +0x9C) allocates the audio message that
// came back null in the crash. Logs its first calls and every 200th, with the pool's live count.
DWORD g_origMsg = 0;
void __fastcall MessageHook(BYTE* self) {
    static int calls = 0;
    ++calls;
    if (calls <= 30 || calls % 200 == 0) {
        __try {
            BYTE* owner = *reinterpret_cast<BYTE**>(self + 0x9C);
            Log("copengine: msg #%d this 0x%08X vt 0x%08X owner 0x%08X (id %d slot 0x%X car 0x%08X) in use %d pool 0x%08X", calls,
                DWORD(self), *reinterpret_cast<DWORD*>(self), DWORD(owner), owner ? *reinterpret_cast<int*>(owner + 0x7C) : -1,
                owner && *reinterpret_cast<BYTE**>(owner + 0x74) ? (*reinterpret_cast<BYTE**>(owner + 0x74))[1] : 0,
                owner ? *reinterpret_cast<DWORD*>(owner + 0x30) : 0, *reinterpret_cast<int*>(0x82B968), *reinterpret_cast<DWORD*>(0x82AFA8));
        } __except (EXCEPTION_EXECUTE_HANDLER) { Log("copengine: msg #%d this 0x%08X (unreadable)", calls, DWORD(self)); }
    }
    reinterpret_cast<void(__fastcall*)(BYTE*)>(g_origMsg)(self);
}

int __fastcall RemoveHook(void* audio, void* edx, void* car) {
    __try {
        if (g_ok && car && IsPoliceCar(car) && AssetsPresent()) {
            void* m = AiEngines(audio);
            if (m) reinterpret_cast<void(__fastcall*)(void*, void*, void*)>((*reinterpret_cast<void***>(m))[0x28 / 4])(m, nullptr, car);
            return 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return reinterpret_cast<int(__fastcall*)(void*, void*, void*)>(g_origRemove)(audio, edx, car);
}

}  // namespace

bool Install(bool (*detour)(DWORD, void*, int, DWORD*)) {
    if (!g_cfg.copEngine || !g_cfg.carPool) return false;
    BuildRecords();
    bool ok = true;
    for (int pass = 0; pass < 2 && ok; ++pass) {
        for (DWORD at : kEngineRefs) ok &= Repoint(at, kEngines, DWORD(g_engines), pass == 0);
        for (DWORD at : kDecelRefs) ok &= Repoint(at, kDecels, DWORD(g_decels), pass == 0);
        for (DWORD at : kSweetRefs) ok &= Repoint(at, kSweets, DWORD(g_sweets), pass == 0);
    }
    // U2's audio message pool (AUD_Csis_SlotPools, 0x440DF0(slot size, 0x100, ...) at 0x47AB11, used by the audio
    // allocator 0x82C694 / 0x468EE0, live count at 0x82B968) ran out with the police engines (null message in
    // 0x461300): 256 slots -> 1024.
    for (int pass = 0; pass < 2 && ok; ++pass) {
        ok &= Repoint(kAudioSlotsCount, 0x100, kAudioSlots, pass == 0);
        for (DWORD at : kVoiceRefs) ok &= Repoint(at, kVoices, DWORD(g_voices), pass == 0);
        ok &= Repoint(kVoiceClearCount, 6, kVoicesNew, pass == 0);
    }
    if (!ok) { Log("copengine: engine tables differ from U2 v1.2; police keep no engine"); return false; }
    g_ok = detour(0x463F60, reinterpret_cast<void*>(&SetupHook), 8, &g_origSetup) &&
           detour(0x469160, reinterpret_cast<void*>(&RemoveHook), 5, &g_origRemove);
    if (g_ok && g_cfg.copEngineTest == 2) detour(0x461300, reinterpret_cast<void*>(&MessageHook), 7, &g_origMsg);
    Log("copengine: MW cop engine added as U2 engine %d (decel %d)%s", kCopEngine, kCopDecel, g_ok ? "" : ", hooks failed");
    return g_ok;
}

// U2's audio objects get their time step from 0x464C10 (this, dt: +0x38 = dt, +0x34 += dt), called on the audio tick
// (~57 Hz, measured) with the render frame's time. At 60 fps the two match; at ~180 fps every audio timer ran at a
// third of real time: the engine sound's shift glide (interpolator at audio object +0x6C, +0x140: 0.9 s, 0x46B100)
// took ~2.7 s, so after an upshift the sound and the rev needle (car +0x968 object +0x58, 0x4C68D0) lagged the engine's
// rpm (car +0x440) by ~2 s (task 3, live test 6, -telemetry + watchread). U2 fix: dt = the real time since that
// object's last step (the given dt on its first step and after a pause > 0.25 s).
DWORD g_origAudioStep = 0;
void __fastcall AudioStepHook(BYTE* self, void*, float dt) {
    static std::unordered_map<void*, LONGLONG> last;
    static LONGLONG freq = 0;
    if (!freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = f.QuadPart; }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    LONGLONG& prev = last[self];
    const float real = prev ? float(double(now.QuadPart - prev) / double(freq)) : -1.0f;
    prev = now.QuadPart;
    if (real > 0.0f && real < 0.25f) dt = real;
    reinterpret_cast<void(__thiscall*)(void*, float)>(g_origAudioStep)(self, dt);
}

// [Audio] EngineRpmFollow (user's request, not MW or U2 behaviour): besides the shift glide, the sound's rpm moves at
// most +999 per audio tick up ([0x78AAB0], also read at 0x48ABDF) and -60 down ([0x7885CC]) from its last value (vt+0x34,
// 0x46F7D0); the two operands (0x46F837, 0x46F850) point at a limit no change reaches.
void InstallRpmFollow(bool (*detour)(DWORD, void*, int, DWORD*)) {
    if (!g_cfg.enabled) return;
    const bool step = *reinterpret_cast<const BYTE*>(0x464C10) == 0xA1 &&
                      detour(0x464C10, reinterpret_cast<void*>(&AudioStepHook), 5, &g_origAudioStep);
    static float limit = 1.0e7f;
    bool follow = false;
    if (g_cfg.engineRpmFollow) {
        follow = Repoint(0x46F837, 0x7885CC, DWORD(&limit), true) && Repoint(0x46F850, 0x78AAB0, DWORD(&limit), true);
        if (follow) { Repoint(0x46F837, 0x7885CC, DWORD(&limit), false); Repoint(0x46F850, 0x78AAB0, DWORD(&limit), false); }
    }
    Log("copengine: audio time step %s; engine sound rate limit %s", step ? "real time" : "unchanged (code differs)",
        follow ? "lifted (EngineRpmFollow)" : "U2's");
}

void CopyAssets(const char* mwDir, const char* u2Dir) {
    if (!g_ok) return;
    const char* files[] = {g_ee, g_spu, g_gin, g_dcl, g_swtn};
    for (const char* f : files) {
        char from[MAX_PATH], to[MAX_PATH];
        wsprintfA(from, "%sSOUND\\ENGINE\\%s", mwDir, f);
        wsprintfA(to, "%sSOUND\\ENGINE\\%s", u2Dir, f);
        if (GetFileAttributesA(to) != INVALID_FILE_ATTRIBUTES) continue;
        Log(CopyFileA(from, to, TRUE) ? "copengine: copied %s from Most Wanted" : "copengine: could not copy %s", f);
    }
}

bool AddCar(void* audio, void* car) {
    if (!g_ok || !IsPoliceCar(car) || !AssetsPresent()) return false;
    void* m = AiEngines(audio);
    if (m) reinterpret_cast<int(__fastcall*)(void*, void*, void*)>((*reinterpret_cast<void***>(m))[0x10 / 4])(m, nullptr, car);
    return true;
}

}  // namespace copengine
