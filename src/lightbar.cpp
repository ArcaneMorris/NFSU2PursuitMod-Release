// Most Wanted's cop light bar, drawn by U2's own light flare renderer.
//  - U2's car render info (this = CarRenderInfo: +0 car, +4 RideInfo, +0x10/+0x20 bounds, +0x30 centre) keeps a list
//    of light flares at +0x3F0 (tail +0x3F4), built from the body's position markers by 0x6204D0 (headlights and
//    brake lights only) and drawn by 0x615630 through eRenderLightFlare 0x490920. A flare node is 0x30 bytes, as in
//    MW: +8 marker hash, +0x10 position, +0x1C ground height (0), +0x20 marker row, +0x2C type, +0x2D flags.
//  - U2 has no cop flares, so a cop type's render info gets its MW car's light bar flares (mw_lightbar.h: COPLIGHTRED,
//    COPLIGHTBLUE and the white flares of that MW car's body, MW types 5/6/7), and U2's flare type table
//    (0x7F3CC8, 15 types, read only at 0x491231) is extended with MW's looks for them as types 15/16/17.
//  - Every frame the flares of a pursuing unit are drawn with MW's intensities (CarRenderInfo render 0x742950; MW
//    turns the red, blue and white lights on when the cop's AIVehiclePursuit starts and off when it ends), after U2
//    has drawn the car's own flares, with the same checks and arguments 0x615630 uses for them.
#include <windows.h>
#include <math.h>

#include "carpool.h"
#include "copdamage.h"
#include "config.h"
#include "mw_lightbar.h"
#include "pursuit.h"
#include "photomode.h"
#include <vector>
#include <algorithm>

void Log(const char* fmt, ...);
extern Config g_cfg;

namespace lightbar {
namespace {

constexpr DWORD kTypeTable = 0x7F3CC8, kTypeTableRef = 0x491234;   // lea eax, [edx*8 + 0x7F3CC8]
constexpr int kU2Types = 15, kFirstType = kU2Types;                  // MW types 5, 6, 7 -> 15, 16, 17
constexpr int kCopHeadlightType = kFirstType + 3;                    // 18: the cop's headlights (see below)
constexpr DWORD kMalloc = 0x575620;
constexpr DWORD kFlarePool = 0x82DA5C, kFlarePoolEnd = 0x82DA60;    // per-frame 0x40-byte matrices
constexpr DWORD kCopyMatrix = 0x4012B0, kPixelSize = 0x48ACB0, kInView = 0x48AC60, kRenderMode = 0x5B98A0;
constexpr DWORD kPixelScale = 0x7A6700, kRenderFlare = 0x490920, kSimClock = 0x86518C;
constexpr float kPi = 3.14159265f;

DWORD g_types[kU2Types + 4][2];
unsigned g_looks[3][11];
// Adaptation (U2 has no equivalent of MW's glow pass, 0x6DE820, which draws the cop flares again at 10x size when
// MW's visual treatment is on, so MW's light bar outshines the headlights at a distance): the cop's headlights use
// a copy of U2's headlight look (type 0, the same as MW's) whose size cap at a distance (clamp hi, 0.05) is lowered
// to [Pursuit] CopHeadlightFarScale. Close up the size is clamp lo, unchanged.
unsigned g_headLooks[2][11];
DWORD g_origBuild = 0, g_origDraw = 0;
bool g_ok = false;
// NF18: the cop cars U2 drew in view this frame and the last (MW CarRenderConn::TestVisibility: mLastVisibleFrame), and
// those drawn with the light bar on (MW CarRenderInfo::Render: NumCopsCherry++ for a cop with LIGHT_COPRED on).
std::vector<const void*> g_drawn[2], g_cherry[2];

// The light bar of the ride's own MW car (mw_lightbar.h kCars, by car type name); COPMIDSIZE's for any other cop type.
const mwlightbar::CarFlares& FlaresOf(BYTE* ri) {
    BYTE* ride = *reinterpret_cast<BYTE**>(ri + 4);
    const char* name = ride ? carpool::CopTypeName(*reinterpret_cast<int*>(ride)) : "";
    for (const auto& c : mwlightbar::kCars)
        if (!_stricmp(c.name, name)) return c;
    return mwlightbar::kCars[0];
}

bool IsCopInfo(BYTE* ri) {
    BYTE* ride = *reinterpret_cast<BYTE**>(ri + 4);
    return ride && carpool::IsCopType(*reinterpret_cast<int*>(ride));
}

// MW 0x742950: t = world time + the render info's random offset; red and blue flash in turns (cos(8t) gate), white
// lights pulse along the flare list (index i).
float Intensity(int type, int index, float t) {
    const float flash = sinf(2 * kPi / (kPi / 12) * t + kPi / 2);
    if (type == 7) {
        const float wave = sinf((index * 1.5f + t) * 12.0f + kPi / 2);
        return sinf(flash * flash * wave * 1.0f * 3.0f);
    }
    const float gate = sinf(2 * kPi / (kPi / 4) * t + (type == 6 ? kPi : 0.0f) + kPi / 2);
    return gate <= 0.2f ? 0.0f : flash * flash * 1.0f;
}

void __fastcall BuildHook(BYTE* ri) {
    reinterpret_cast<void(__fastcall*)(BYTE*)>(g_origBuild)(ri);
    if (!*reinterpret_cast<int*>(ri + 8) || !IsCopInfo(ri)) return;
    const float offset = float(rand()) / (float(RAND_MAX) + 1.0f);   // MW: bRandom(1.0) per render info
    const float* centre = reinterpret_cast<float*>(ri + 0x30);
    BYTE* head = ri + 0x3F0;
    for (BYTE* n = *reinterpret_cast<BYTE**>(head); n && n != head; n = *reinterpret_cast<BYTE**>(n))
        if (n[0x2C] == 0) n[0x2C] = kCopHeadlightType;   // U2's builder: type 0 = headlights
    const mwlightbar::CarFlares& car = FlaresOf(ri);
    for (int k = 0; k < car.count; ++k) {
        const mwlightbar::Flare& f = car.flares[k];
        BYTE* n = reinterpret_cast<BYTE*(__cdecl*)(size_t)>(kMalloc)(0x30);
        if (!n) return;
        memset(n, 0, 0x30);
        float* v = reinterpret_cast<float*>(n);
        *reinterpret_cast<unsigned*>(n + 8) = f.hash;
        v[3] = offset;                                   // +0xC: unused by U2's renderer
        for (int k = 0; k < 3; ++k) { v[4 + k] = f.pos[k] - centre[k]; v[8 + k] = f.row[k]; }
        n[0x2C] = BYTE(kFirstType + f.type - 5);
        n[0x2D] = 2;                                     // MW's flags for its cop flares
        n[0x2E] = BYTE(f.type);
        n[0x2F] = BYTE(f.index);
        BYTE** tail = reinterpret_cast<BYTE**>(ri + 0x3F4);
        *reinterpret_cast<BYTE**>(*tail) = n;
        reinterpret_cast<BYTE**>(n)[1] = *tail;
        *tail = n;
        reinterpret_cast<BYTE**>(n)[0] = ri + 0x3F0;
    }
}

// P15 (user report 2026-11-20, MW run 1: MW cop cars flash their headlights alternately in a pursuit): MW
// CarRenderInfo::RenderFlaresOnCar (nfsmw CarRender.cpp:2520-2670) sets flashHeadlights while LIGHT_COPWHITE is on and
// scales the LEFT_HEADLIGHT flare (0x9DB90133) by coplightflicker(Ftime, 0) = bCos(Ftime x copm 12) and the
// RIGHT_HEADLIGHT flare (0xD09091C6) by 1 - that, base headlight intensity 1; Ftime = Sim time + the render info's random
// time base (here the light bar flares' +0xC offset). U2 draws the car's headlights itself (0x615630, type 0 -> the cop
// headlight type 18), so while the light bar is on they are taken out of the list for U2's pass and drawn below with
// MW's intensity; a broken headlight (LIGHT_LHEAD 1 / LIGHT_RHEAD 2, copdamage::BrokenLights) stays dark.
constexpr unsigned kLeftHeadlight = 0x9DB90133u, kRightHeadlight = 0xD09091C6u;
float HeadlightIntensity(unsigned hash, float t) {
    const float flicker = cosf(t * 12.0f);   // coplightflicker(Ftime, 0): copt x 0 offset, copm 12
    if (hash == kLeftHeadlight) return flicker;
    if (hash == kRightHeadlight) return 1.0f - flicker;
    return 1.0f;
}

// B124: MW's flare pass (0x742950) sets the intensity of a broken light (render info +0x1624, VehicleFX bits; every bit
// once the car is destroyed, copdamage::BrokenLights) to 0: LHEAD 1, RHEAD 2, LBRAKE 8, RBRAKE 0x10, CBRAKE 0x20, by the
// flare's name (the same names in both games). U2's pass (0x615630) knows no broken lights, so a wreck kept its head
// and brake light flares: they are taken out of the list for U2's pass.
bool FlareBroken(unsigned hash, DWORD broken) {
    switch (hash) {
        case kLeftHeadlight: return (broken & 1) != 0;
        case kRightHeadlight: return (broken & 2) != 0;
        case 0x31A66786u: return (broken & 8) != 0;
        case 0xBF700A79u: return (broken & 0x10) != 0;
        case 0xA2A2FC7Cu: return (broken & 0x20) != 0;
    }
    return false;
}

void __fastcall DrawHook(BYTE* ri, void* edx, void* view, float* pos, float* rot, unsigned flags, int pass, float scale) {
    BYTE* pulled[16];
    int pulledN = 0;
    bool flashing = false;
    __try {   // P15: the flashing headlights leave U2's pass; B124: so do broken lights
        BYTE* car = g_cfg.enabled ? *reinterpret_cast<BYTE**>(ri) : nullptr;
        if (car && IsCopInfo(ri)) {
            flashing = g_cfg.lightBar && pursuit::HasLightBar(car);
            const DWORD broken = copdamage::BrokenLights(car);
            BYTE* head = ri + 0x3F0;
            for (BYTE* n = flashing || broken ? *reinterpret_cast<BYTE**>(head) : nullptr; n && n != head && pulledN < 16;) {
                BYTE* next = reinterpret_cast<BYTE**>(n)[0];
                if ((flashing && n[0x2C] == kCopHeadlightType) || FlareBroken(*reinterpret_cast<unsigned*>(n + 8), broken)) {
                    BYTE* prev = reinterpret_cast<BYTE**>(n)[1];
                    reinterpret_cast<BYTE**>(prev)[0] = next;
                    reinterpret_cast<BYTE**>(next)[1] = prev;
                    pulled[pulledN++] = n;
                }
                n = next;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    reinterpret_cast<void(__fastcall*)(BYTE*, void*, void*, float*, float*, unsigned, int, float)>(g_origDraw)(
        ri, edx, view, pos, rot, flags, pass, scale);
    __try {   // NF18: drawn in view (U2's bounding-box test, as for the flares below)
        BYTE* car = *reinterpret_cast<BYTE**>(ri);
        if (car && IsCopInfo(ri) && std::find(g_drawn[0].begin(), g_drawn[0].end(), car) == g_drawn[0].end()) {
            float mat[16];
            reinterpret_cast<void(__cdecl*)(float*, float*)>(kCopyMatrix)(mat, rot);
            mat[12] = pos[0]; mat[13] = pos[1]; mat[14] = pos[2]; mat[15] = 1.0f;
            if (reinterpret_cast<int(__thiscall*)(void*, void*, void*, float*)>(kInView)(view, ri + 0x10, ri + 0x20, mat)) {
                g_drawn[0].push_back(car);
                BYTE* ride = *reinterpret_cast<BYTE**>(ri + 4);
                BYTE* state = ride ? *reinterpret_cast<BYTE**>(ride + 0x8E4) : nullptr;
                const char c = state ? char(state[4]) : 'E';
                if (pursuit::HasLightBar(car) && c != 0xE && c != 0xF) g_cherry[0].push_back(car);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    if (pulledN && flashing) {
        static int s_logged = 0;
        if (s_logged < 2) { ++s_logged; Log("P15: cop headlights flash (MW coplightflicker): %d headlight flares of car render info %p drawn by the mod", pulledN, ri); }
    }
    for (int k = pulledN - 1; k >= 0; --k) {   // back in place (each kept its own next / prev)
        BYTE* n = pulled[k];
        reinterpret_cast<BYTE**>(reinterpret_cast<BYTE**>(n)[1])[0] = n;
        reinterpret_cast<BYTE**>(reinterpret_cast<BYTE**>(n)[0])[1] = n;
    }
    if (!g_cfg.enabled || !g_cfg.lightBar) return;
    __try {
        BYTE* car = *reinterpret_cast<BYTE**>(ri);
        if (!car || !IsCopInfo(ri) || !pursuit::HasLightBar(car)) return;
        DWORD m = *reinterpret_cast<DWORD*>(kFlarePool);
        if (!m || m + 0x40 >= *reinterpret_cast<DWORD*>(kFlarePoolEnd)) return;
        *reinterpret_cast<DWORD*>(kFlarePool) = m + 0x40;
        float* mat = reinterpret_cast<float*>(m);
        reinterpret_cast<void(__cdecl*)(float*, float*)>(kCopyMatrix)(mat, rot);
        mat[12] = pos[0]; mat[13] = pos[1]; mat[14] = pos[2]; mat[15] = 1.0f;
        int px = reinterpret_cast<int(__thiscall*)(void*, float*, float)>(kPixelSize)(view, pos, 3.0f);
        if (reinterpret_cast<int(__cdecl*)()>(kRenderMode)() == 3) px = int(px * *reinterpret_cast<float*>(kPixelScale));
        if (px < 4) return;
        if (!reinterpret_cast<int(__thiscall*)(void*, void*, void*, float*)>(kInView)(view, ri + 0x10, ri + 0x20, mat)) return;
        BYTE* ride = *reinterpret_cast<BYTE**>(ri + 4);
        BYTE* state = ride ? *reinterpret_cast<BYTE**>(ride + 0x8E4) : nullptr;
        char c = state ? char(state[4]) : 'E';
        const bool barOff = c == 0xE || c == 0xF;        // as U2 does for the car's brake lights (the bar flares only)
        float now = *reinterpret_cast<int*>(kSimClock) / 4000.0f;
        {   // NF17: the world clock stands still in photo mode; the bars keep flashing on real time (mod feature, not MW)
            static DWORD photoStart = 0;
            if (photomode::Active()) { if (!photoStart) photoStart = GetTickCount(); now += (GetTickCount() - photoStart) / 1000.0f; }
            else photoStart = 0;
        }
        // B28/NF1: MW CarRenderInfo::RenderFlaresOnCar: a broken LIGHT_COPRED / COPBLUE / COPWHITE (VehicleFX 0x1000 /
        // 0x2000 / 0x4000; MW types 5 / 6 / 7) draws at intensity 0 (DamageVehicle::IsLightDamaged, via EDamageLights)
        const DWORD broken = copdamage::BrokenLights(car);
        BYTE* head = ri + 0x3F0;
        float timebase = 0.0f;   // the render info's random time base (the light bar flares carry it at +0xC)
        for (BYTE* n = *reinterpret_cast<BYTE**>(head); n && n != head; n = *reinterpret_cast<BYTE**>(n))
            if (n[0x2C] >= kFirstType && n[0x2C] < kFirstType + 3) { timebase = reinterpret_cast<float*>(n)[3]; break; }
        for (BYTE* n = *reinterpret_cast<BYTE**>(head); n && n != head; n = *reinterpret_cast<BYTE**>(n)) {
            const bool headlight = n[0x2C] == kCopHeadlightType;
            if (headlight) {
                bool mine = false;
                for (int k = 0; k < pulledN; ++k) mine |= pulled[k] == n;
                if (!mine) continue;
                const unsigned hash = *reinterpret_cast<unsigned*>(n + 8);
                if ((hash == kLeftHeadlight && (broken & 1)) || (hash == kRightHeadlight && (broken & 2))) continue;
            } else {
                if (barOff || n[0x2C] < kFirstType || n[0x2C] >= kFirstType + 3) continue;
                if (broken & (0x1000u << (n[0x2C] - kFirstType))) continue;
            }
            const float* v = reinterpret_cast<float*>(n);
            float i = headlight ? HeadlightIntensity(*reinterpret_cast<unsigned*>(n + 8), now + timebase) : Intensity(n[0x2E], n[0x2F], now + v[3]);
            if (i <= 0.0f) continue;
            if (i > 1.0f) i = 1.0f;
            if (scale != 0.0f) i *= scale;
            float ground = 0.0f;
            int a5 = 0, a6 = 0;
            if (pass != 0) {                             // U2's arguments for its own flares in the other passes
                if (*reinterpret_cast<int*>(car + 0x424) > 2) {
                    ground = -v[6] * mat[10] + v[5] * mat[6] + v[4] * mat[2] + mat[14];
                    a5 = 2;
                } else {
                    a5 = 1;
                }
                a6 = 2;
            }
            reinterpret_cast<int(__cdecl*)(void*, BYTE*, float*, float, int, int, float, int)>(kRenderFlare)(
                view, n, mat, i, a5, a6, ground, 0);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

}  // namespace

bool Drawn(const void* car) {
    for (const auto& v : g_drawn) if (std::find(v.begin(), v.end(), car) != v.end()) return true;
    return false;
}
int CherryCount() { return int(std::max(g_cherry[0].size(), g_cherry[1].size())); }
void EndFrame() {
    g_drawn[1].swap(g_drawn[0]); g_drawn[0].clear();
    g_cherry[1].swap(g_cherry[0]); g_cherry[0].clear();
}

bool Install(bool (*detour)(DWORD, void*, int, DWORD*)) {
    if (!g_cfg.lightBar) {   // the draw hook alone: NF18's drawn-in-view record (the cop smoke) needs it without the bar
        g_ok = detour(0x615630, reinterpret_cast<void*>(&DrawHook), 9, &g_origDraw);
        Log(g_ok ? "lightbar: light bar off ([Pursuit] LightBar = 0); car draw hook in for the cop smoke"
                 : "lightbar: light bar off; car draw hook failed (no cop smoke)");
        return g_ok;
    }
    BYTE* ref = reinterpret_cast<BYTE*>(kTypeTableRef);
    if (*reinterpret_cast<DWORD*>(ref) != kTypeTable || ref[-3] != 0x8D) {
        Log("lightbar: flare renderer differs from U2 v1.2; light bar off");
        return false;
    }
    memcpy(g_types, reinterpret_cast<void*>(kTypeTable), kU2Types * 8);
    memcpy(g_looks, mwlightbar::kLooks, sizeof(g_looks));
    for (int k = 0; k < 3; ++k) { g_types[kFirstType + k][0] = DWORD(g_looks[k]); g_types[kFirstType + k][1] = 0; }
    for (int k = 0; k < 2; ++k) {
        const unsigned* layer = reinterpret_cast<const unsigned*>(g_types[0][k]);
        if (!layer) { g_types[kCopHeadlightType][k] = 0; continue; }
        memcpy(g_headLooks[k], layer, sizeof(g_headLooks[k]));
        float* f = reinterpret_cast<float*>(g_headLooks[k]);
        if (f[9] > g_cfg.copHeadlightFarScale) f[9] = f[8] > g_cfg.copHeadlightFarScale ? f[8] : g_cfg.copHeadlightFarScale;
        g_types[kCopHeadlightType][k] = DWORD(g_headLooks[k]);
    }
    DWORD prot;
    VirtualProtect(ref, 4, PAGE_EXECUTE_READWRITE, &prot);
    *reinterpret_cast<DWORD*>(ref) = DWORD(g_types);
    VirtualProtect(ref, 4, prot, &prot);
    g_ok = detour(0x6204D0, reinterpret_cast<void*>(&BuildHook), 6, &g_origBuild) &&
           detour(0x615630, reinterpret_cast<void*>(&DrawHook), 9, &g_origDraw);
    Log(g_ok ? "lightbar: MW light bar flares added to the cop types (%d cars, flare types %d-%d)"
             : "lightbar: hooks failed (%d cars, types %d-%d)", int(ARRAYSIZE(mwlightbar::kCars)), kFirstType, kFirstType + 2);
    return g_ok;
}

}  // namespace lightbar
