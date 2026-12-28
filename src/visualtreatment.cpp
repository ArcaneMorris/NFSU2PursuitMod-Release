// P16 / NF3 / NF14: Most Wanted's VisualTreatment (see visualtreatment.h). Sources: nfsmw World/VisualTreatment.cpp
// (IVisualTreatment, VisualLookEffect, VisualLookEffectTarget: ported as they are), MW PC speed.exe for the renderer:
//   0x6D4EF0  per-frame effect setter (technique 0 path, [0x8F9B5D] = 1): BlackBloomIntensity = (look, 1 - look),
//             ColourBloomIntensity = look x [0x901914] 1, ColourBloomTint = look tint (debug blend [0x982C78] = 0),
//             Desaturation = (d, 1 - d), VisualEffectBrightness = PulseBrightness + 1, VisualEffectVignette =
//             PursuitBreakerBlend; textures DiffuseMap = scene copy [0x93DEF8], DIFFUSETEX = [0x982964], GAINMAP =
//             UVESVIGNETTE (0x6DC350), SPLINE = [0x982900].
//   0x6C3B20  SPLINE: 256 x 1 (width [0x8F9B08]), texel i at x = i / 255: R / G / B = BlackBloom / ColourBloom /
//             DetailMap curve (0x73DAB0 = GetValueFromSpline), clamped 0..1, x 255 truncated, alpha 255.
//   0x6DBEC0 / 0x6DBFE0  DIFFUSETEX: the scene copied ([0x982A28] -> [0x93DE60]), FILTER_FX pass 4 (mode 2: 4 taps
//             0x8F9560, luminance into alpha) to W/4 x H/4 ([0x982964], made in 0x6C2E60), then [0x8F9474] = 2 times
//             pass 3 with taps 0x8F9530 (horizontal, into [0x982968]) and 0x8F9500 (vertical, back).
//   0x6D2CD0  the filter draw: tap i's coordinates = the quad's + (dx / source width, dy / source height), weight
//             FilterWeights[i]; COLORWRITEMODE 0xF.
//   0x6DBB20  radial blur (MW's motion blur pass, before the VT pass): e eases toward RadialBlur x 0.2 by +0.02 /
//             -0.01 a frame when more than 1/255 away; drawn only while the camera moves faster than 25 m/s;
//             amount = min(0.65, ramp(25..125 m/s) + 1.1 e); taps (0x6D2840, FILTER_FX pass 3, weights 0.25): tap k
//             samples (-k p0, -k p1)-(1 - k p2, 1 - k p3), p = (nx + nz, ny + nz, nx - nz, ny - nz) x (1 + e / 2) x
//             amount x 0.00625 x 1.1 (n = the camera's view-space velocity, normalised), then again with p x 4;
//             the result is blended onto the back buffer with D3DRS_BLENDFACTOR = amount.
// U2 adaptations (named): MW's effects run at U2's frame tail 0x5CBADC on a copy of U2's back buffer; U2's image has
// no MW look, so the VT pass adds only MW's change from its default look (scene + VT(now) - VT(default look,
// brightness 1, vignette 0)); the radial blur blends only what MW's VT term adds to MW's motion-blur amount
// (min(0.65, ramp + 1.1 e) - min(0.65, ramp); U2 keeps its own motion blur); the camera velocity is U2's camera
// position change per real second; U2 has no MW time of day: the midday look (collection default) is used.
// Not ported: NosRadialBlur and CameraFlash (not part of these items), COPCAM_LOOK (caller not found, 2026-10-31),
// gCinematicMomementCamera (writer not found), the ps_1_1 technique.
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "visualtreatment.h"
#include "mw_visualtreatment.h"
#include "game.h"
#include "config.h"
#include "bgtest.h"
#include "overlay.h"
#include "pursuit.h"
#include "speedbreaker.h"

extern Config g_cfg;
void Log(const char* fmt, ...);

namespace visualtreatment {
namespace {

// ---------------------------------------------------------------------------------------------------------------
// IVisualTreatment state (nfsmw VisualTreatment.cpp)

double g_worldTime = 1.0, g_realTime = 1.0;   // WorldTimer / RealTimer seconds (never 0: 0 = effect inactive)

float GetValueFromSpline(float t, const float y[4]) {
    const float tm1 = 1.0f - t;
    return tm1 * tm1 * tm1 * y[0] + 3.0f * t * tm1 * tm1 * y[1] + 3.0f * t * t * tm1 * y[2] + t * t * t * y[3];
}

struct Effect {   // VisualLookEffect
    const mw::VisualLookEffect* a;
    double start = 0;
    float length = 0;
    bool worldTime = true, stopIfHeatFalls = true, stopAfterLength = false;
    void Reset() { start = 0; length = 0; }
    void Trigger(float len, bool useWorld, bool stopHeat, bool stopAfter) {
        if (len == 0.0f) { len = a->length; if (len == 0.0f) return; }
        start = useWorld ? g_worldTime : g_realTime;
        length = len;
        worldTime = useWorld; stopIfHeatFalls = stopHeat; stopAfterLength = stopAfter;
    }
    float Update(float heat) {
        if (start == 0) return 0.0f;
        const float el = float((worldTime ? g_worldTime : g_realTime) - start);
        if (stopIfHeatFalls && heat < a->heattrigger) start = 0;
        if (stopAfterLength && el >= length) start = 0;
        if (el <= 0.0f) return a->graph[0] * a->magnitude;
        if (el >= length) return a->graph[3] * a->magnitude;
        return GetValueFromSpline(el / length, a->graph) * a->magnitude;
    }
};

struct EffectTarget {   // VisualLookEffectTarget (WorldTimeSeconds)
    const mw::VisualLookEffect* a;
    double start = 0;
    float current = 0, target = 0;
    void Reset() { target = current = 0; start = 0; }
    float Update() {
        if (start != 0) {
            const float el = float(g_worldTime - start);
            if (el > a->length) { start = 0; current = target; }
            else if (el >= 0.0f) {
                float v = el / a->length;
                if (current > target) v = 1.0f - v;
                current = GetValueFromSpline(v, a->graph);
            }
        }
        return current;
    }
    void SetTarget(float t) { if (target == t) return; target = t; start = g_worldTime; }
    void SetCurrent(float v) { current = target = v; start = 0; }
};

Effect g_uvesPulse{&mw::kUvesPulse}, g_uvesRadialBlur{&mw::kUvesRadialBlur}, g_uvesTransition{&mw::kUvesTransition};
EffectTarget g_pursuitBreaker{&mw::kPursuitBreaker};
float g_currentTarget = -1.0f;
int g_isBeingPursued = -1;
// outputs (IVisualTreatment members)
mw::VisualLook g_look = mw::kLookDefault;
float g_pulseBrightness = 0.0f, g_radialBlur = 0.0f, g_pursuitBreakerBlend = 0.0f, g_uves = 0.0f;
int g_triggers = 0;   // TriggerUves count (logs / test shots)
const char* g_lastTrigger = "";

void ResetState() {   // IVisualTreatment::Reset
    g_pulseBrightness = 1.0f;   // (MW resets it to 1; UpdateHeat overwrites it every frame)
    g_radialBlur = 0.0f;
    g_pursuitBreakerBlend = 0.0f;
    g_currentTarget = -1.0f;
    g_isBeingPursued = -1;
    g_pursuitBreaker.Reset();
    g_uvesPulse.Reset();
    g_uvesRadialBlur.Reset();
    g_uvesTransition.Reset();
}

void TriggerUves() {
    g_uvesTransition.Trigger(0.0f, true, true, false);
    g_uvesRadialBlur.Trigger(0.0f, true, true, false);
    g_uvesPulse.Trigger(0.0f, false, true, false);
    ++g_triggers;
}

void BlendLooks(float defaultUves, float uves) {   // BlendVisualLookAttribute, eTOD_MIDDAY branch
    const mw::VisualLook &d = mw::kLookDefault, &u = mw::kLookUves;
    for (int i = 0; i < 4; ++i) {
        g_look.black[i] = d.black[i] * defaultUves + u.black[i] * uves;
        g_look.colour[i] = d.colour[i] * defaultUves + u.colour[i] * uves;
        g_look.detail[i] = d.detail[i] * defaultUves + u.detail[i] * uves;
        g_look.tint[i] = d.tint[i] * defaultUves + u.tint[i] * uves;
    }
    g_look.colourIntensity = d.colourIntensity * defaultUves + u.colourIntensity * uves;
    g_look.desaturation = d.desaturation * defaultUves + u.desaturation * uves;
    g_look.detailIntensity = d.detailIntensity * defaultUves + u.detailIntensity * uves;
    g_look.blackIntensity = d.blackIntensity * defaultUves + u.blackIntensity * uves;
}

void UpdateHeat(float heat, bool pursued, bool nis) {
    const float target = float(int(heat));
    if (nis) {
        g_isBeingPursued = -1;
        g_currentTarget = -1.0f;
        g_uvesPulse.Reset();
        g_uvesTransition.Reset();
    }
    if ((target > g_currentTarget && g_currentTarget != -1.0f) || (!g_isBeingPursued && pursued)) {
        g_lastTrigger = !g_isBeingPursued && pursued ? "pursuit start" : "heat rise";
        Log("VT: TriggerUves (%s): heat %.2f (level %d -> %d), pursued %d", g_lastTrigger, heat, int(g_currentTarget),
            int(target), int(pursued));
        TriggerUves();
    }
    g_isBeingPursued = int(pursued);
    g_currentTarget = target;
    g_uves = g_uvesTransition.Update(target);
    g_uves *= g_cfg.screenFlash;   // GitHub issue 5 (mod option ScreenFlash; 1 = MW)
    BlendLooks(1.0f - g_uves, g_uves);
    g_pulseBrightness = g_cfg.screenFlash * g_uvesPulse.Update(g_currentTarget);   // + CameraFlash (not triggered by these items)
    const float uvesBlur = g_cfg.screenFlash * g_uvesRadialBlur.Update(g_currentTarget);
    g_pursuitBreakerBlend = g_pursuitBreaker.Update();
    float pbBlur = 0.0f;
    if (g_pursuitBreakerBlend > 0.0f) {
        pbBlur = g_pursuitBreakerBlend * mw::kPursuitBreaker.radialblurScale;
        pbBlur = pbBlur < 0.0f ? 0.0f : pbBlur > 1.0f ? 1.0f : pbBlur;
    }
    g_radialBlur = uvesBlur > pbBlur ? uvesBlur : pbBlur;   // (NosRadialBlur not ported)
}

// ---------------------------------------------------------------------------------------------------------------
// Renderer: MW's effects through MW's d3dx9_26 (raw COM vtables: the Windows SDK has no d3dx headers)

typedef HRESULT(WINAPI* CreateEffectFn)(IDirect3DDevice9*, const void*, UINT, const void*, void*, DWORD, void*, void**, void**);
typedef HRESULT(WINAPI* AssembleShaderFn)(const char*, UINT, const void*, void*, DWORD, void**, void**);
CreateEffectFn g_createEffect = nullptr;
AssembleShaderFn g_assemble = nullptr;
std::vector<BYTE> g_vtBlob, g_filterBlob, g_vignette;   // vignette: 256 x 256 A8R8G8B8 rows
int g_vignetteW = 0, g_vignetteH = 0;
bool g_ready = false, g_failed = false;

// ID3DXEffect (ID3DXBaseEffect + ID3DXEffect slots, as MW's own calls use them: SetFloat 0x78, SetVector 0x88,
// SetVectorArray 0x90, SetTexture 0xD0, Begin 0xFC, BeginPass 0x100, CommitChanges 0x104, EndPass 0x108, End 0x10C)
struct Fx {
    void* p = nullptr;
    void** vt() const { return *reinterpret_cast<void***>(p); }
    void Release() { if (p) reinterpret_cast<ULONG(__stdcall*)(void*)>(vt()[2])(p); p = nullptr; }
    const char* H(const char* name) const { return reinterpret_cast<const char*(__stdcall*)(void*, const char*, const char*)>(vt()[9])(p, nullptr, name); }
    void Technique(int i) const {
        const char* t = reinterpret_cast<const char*(__stdcall*)(void*, UINT)>(vt()[12])(p, UINT(i));
        reinterpret_cast<HRESULT(__stdcall*)(void*, const char*)>(vt()[58])(p, t);
    }
    void Int(const char* h, int v) const { if (h) reinterpret_cast<HRESULT(__stdcall*)(void*, const char*, int)>(vt()[26])(p, h, v); }
    void Float(const char* h, float v) const { if (h) reinterpret_cast<HRESULT(__stdcall*)(void*, const char*, float)>(vt()[30])(p, h, v); }
    void Vector(const char* h, const float* v) const { if (h) reinterpret_cast<HRESULT(__stdcall*)(void*, const char*, const float*)>(vt()[34])(p, h, v); }
    void VectorArray(const char* h, const float* v, UINT n) const { if (h) reinterpret_cast<HRESULT(__stdcall*)(void*, const char*, const float*, UINT)>(vt()[36])(p, h, v, n); }
    void Texture(const char* h, IDirect3DBaseTexture9* t) const { if (h) reinterpret_cast<HRESULT(__stdcall*)(void*, const char*, IDirect3DBaseTexture9*)>(vt()[52])(p, h, t); }
    UINT Begin() const { UINT n = 0; reinterpret_cast<HRESULT(__stdcall*)(void*, UINT*, DWORD)>(vt()[63])(p, &n, 0); return n; }
    void BeginPass(UINT i) const { reinterpret_cast<HRESULT(__stdcall*)(void*, UINT)>(vt()[64])(p, i); }
    void EndPass() const { reinterpret_cast<HRESULT(__stdcall*)(void*)>(vt()[66])(p); }
    void End() const { reinterpret_cast<HRESULT(__stdcall*)(void*)>(vt()[67])(p); }
    void LostDevice() const { if (p) reinterpret_cast<HRESULT(__stdcall*)(void*)>(vt()[69])(p); }
};

struct Device {
    IDirect3DDevice9* dev = nullptr;
    Fx vt, filter;
    const char *hTex0 = nullptr, *hTex1 = nullptr, *hTex2 = nullptr, *hSpline = nullptr, *hBBI = nullptr, *hCBI = nullptr,
               *hTint = nullptr, *hDesat = nullptr, *hBright = nullptr, *hVignette = nullptr, *hDetail = nullptr;
    const char *hFtex[4] = {}, *hWeights = nullptr, *hColorWrite = nullptr;
    IDirect3DPixelShader9* composite = nullptr;
    IDirect3DTexture9 *vignette = nullptr, *splineNow = nullptr, *splineDef = nullptr;   // managed
    // D3DPOOL_DEFAULT (released before U2's device Reset)
    UINT w = 0, h = 0;
    D3DFORMAT fmt = D3DFMT_UNKNOWN;
    IDirect3DTexture9 *scene = nullptr, *temp = nullptr, *now = nullptr, *def = nullptr, *q1 = nullptr, *q2 = nullptr;
} g_d;

void ReleaseTargets() {
    IDirect3DTexture9** t[] = {&g_d.scene, &g_d.temp, &g_d.now, &g_d.def, &g_d.q1, &g_d.q2};
    for (auto p : t) if (*p) { (*p)->Release(); *p = nullptr; }
    g_d.w = g_d.h = 0;
}

typedef HRESULT(__stdcall* ResetFn)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
ResetFn g_origReset = nullptr;
HRESULT __stdcall HookedReset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pp) {
    ReleaseTargets();
    g_d.vt.LostDevice();
    g_d.filter.LostDevice();
    const HRESULT hr = g_origReset(dev, pp);
    if (SUCCEEDED(hr)) {   // ID3DXEffect::OnResetDevice
        if (g_d.vt.p) reinterpret_cast<HRESULT(__stdcall*)(void*)>(g_d.vt.vt()[70])(g_d.vt.p);
        if (g_d.filter.p) reinterpret_cast<HRESULT(__stdcall*)(void*)>(g_d.filter.vt()[70])(g_d.filter.p);
    }
    return hr;
}
void HookReset(IDirect3DDevice9* dev) {
    void** vtable = *reinterpret_cast<void***>(dev);
    if (vtable[16] == reinterpret_cast<void*>(&HookedReset)) return;
    DWORD old;
    if (!VirtualProtect(&vtable[16], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return;
    g_origReset = reinterpret_cast<ResetFn>(vtable[16]);
    vtable[16] = reinterpret_cast<void*>(&HookedReset);
    VirtualProtect(&vtable[16], sizeof(void*), old, &old);
}

void FillSpline(IDirect3DTexture9* t, const mw::VisualLook& l);
bool SetupDevice(IDirect3DDevice9* dev) {
    if (g_d.dev == dev) return true;
    if (g_d.dev) return false;   // another device: not handled (U2 keeps one)
    g_d.dev = dev;
    void* err = nullptr;
    if (FAILED(g_createEffect(dev, g_vtBlob.data(), UINT(g_vtBlob.size()), nullptr, nullptr, 0, nullptr, &g_d.vt.p, &err)) || !g_d.vt.p ||
        FAILED(g_createEffect(dev, g_filterBlob.data(), UINT(g_filterBlob.size()), nullptr, nullptr, 0, nullptr, &g_d.filter.p, &err)) || !g_d.filter.p) {
        Log("VT: MW's effects did not load on U2's device; screen effects off");
        return false;
    }
    Fx& v = g_d.vt;
    v.Technique(0);   // "vt" pass p1 (ps_2_0)
    g_d.hTex0 = v.H("tex0"); g_d.hTex1 = v.H("tex1"); g_d.hTex2 = v.H("tex2"); g_d.hSpline = v.H("spline");
    g_d.hBBI = v.H("BlackBloomIntensity"); g_d.hCBI = v.H("ColourBloomIntensity"); g_d.hTint = v.H("ColourBloomTint");
    g_d.hDesat = v.H("Desaturation"); g_d.hBright = v.H("VisualEffectBrightness"); g_d.hVignette = v.H("VisualEffectVignette");
    g_d.hDetail = v.H("DetailMapIntensity");
    Fx& f = g_d.filter;
    f.Technique(0);
    for (int i = 0; i < 4; ++i) { char n[24]; sprintf_s(n, "FilterTexture%d", i); g_d.hFtex[i] = f.H(n); }
    g_d.hWeights = f.H("FilterWeights");
    g_d.hColorWrite = f.H("ColorWriteMode");
    // the U2 adaptation's composite: back buffer = scene + VT(now) - VT(default look)
    static const char kComposite[] =
        "ps_2_0\n dcl t0.xy\n dcl_2d s0\n dcl_2d s1\n dcl_2d s2\n texld r0, t0, s0\n texld r1, t0, s1\n texld r2, t0, s2\n"
        " add r0, r0, r1\n sub r0, r0, r2\n mov oC0, r0\n";
    void* code = nullptr;
    if (FAILED(g_assemble(kComposite, UINT(sizeof(kComposite) - 1), nullptr, nullptr, 0, &code, &err)) || !code) {
        Log("VT: composite shader did not assemble; screen effects off");
        return false;
    }
    void** bvt = *reinterpret_cast<void***>(code);
    const DWORD* fn = reinterpret_cast<const DWORD*(__stdcall*)(void*)>(bvt[3])(code);
    const HRESULT hr = dev->CreatePixelShader(fn, &g_d.composite);
    reinterpret_cast<ULONG(__stdcall*)(void*)>(bvt[2])(code);
    if (FAILED(hr)) { Log("VT: composite shader not created (0x%08X)", hr); return false; }
    if (FAILED(dev->CreateTexture(g_vignetteW, g_vignetteH, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_d.vignette, nullptr)) ||
        FAILED(dev->CreateTexture(256, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_d.splineNow, nullptr)) ||
        FAILED(dev->CreateTexture(256, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_d.splineDef, nullptr))) {
        Log("VT: textures not created; screen effects off");
        return false;
    }
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(g_d.vignette->LockRect(0, &lr, nullptr, 0))) {
        for (int y = 0; y < g_vignetteH; ++y)
            memcpy(static_cast<BYTE*>(lr.pBits) + y * lr.Pitch, g_vignette.data() + size_t(y) * g_vignetteW * 4, size_t(g_vignetteW) * 4);
        g_d.vignette->UnlockRect(0);
    }
    FillSpline(g_d.splineDef, mw::kLookDefault);   // the default look's curves never change
    HookReset(dev);
    Log("VT: MW's VisualTreatment and filter effects running on U2's device");
    return true;
}

bool EnsureTargets(IDirect3DDevice9* dev, IDirect3DSurface9* bb) {
    D3DSURFACE_DESC d;
    bb->GetDesc(&d);
    if (g_d.scene && d.Width == g_d.w && d.Height == g_d.h && d.Format == g_d.fmt) return true;
    ReleaseTargets();
    const UINT qw = d.Width / 4 ? d.Width / 4 : 1, qh = d.Height / 4 ? d.Height / 4 : 1;   // 0x6C2E60: W / 4 x H / 4
    if (FAILED(dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, d.Format, D3DPOOL_DEFAULT, &g_d.scene, nullptr)) ||
        FAILED(dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, d.Format, D3DPOOL_DEFAULT, &g_d.temp, nullptr)) ||
        FAILED(dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_d.now, nullptr)) ||
        FAILED(dev->CreateTexture(d.Width, d.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_d.def, nullptr)) ||
        FAILED(dev->CreateTexture(qw, qh, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_d.q1, nullptr)) ||
        FAILED(dev->CreateTexture(qw, qh, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_d.q2, nullptr))) {
        ReleaseTargets();
        static bool logged = false;
        if (!logged) { logged = true; Log("VT: render targets %ux%u (format %d) not created", d.Width, d.Height, int(d.Format)); }
        return false;
    }
    g_d.w = d.Width; g_d.h = d.Height; g_d.fmt = d.Format;
    Log("VT: render targets %ux%u, bloom %ux%u", d.Width, d.Height, qw, qh);
    return true;
}

IDirect3DSurface9* Surf(IDirect3DTexture9* t) { IDirect3DSurface9* s = nullptr; t->GetSurfaceLevel(0, &s); return s; }

void TexSize(IDirect3DTexture9* t, float& w, float& h) { D3DSURFACE_DESC d; t->GetLevelDesc(0, &d); w = float(d.Width); h = float(d.Height); }

// 0x6D2CD0 / 0x6D2840: FILTER_FX pass `pass` into dst from src; uv[k] = tap k's coordinates at the corners TL, TR,
// BR, BL (u, v pairs), weight[k] each.
struct FilterVertex { float x, y, z; DWORD c; float uv[4][2]; };
void FilterDraw(IDirect3DDevice9* dev, IDirect3DTexture9* dst, IDirect3DTexture9* src, int pass, const float weight[4],
                const float uv[4][4][2]) {
    IDirect3DSurface9* s = Surf(dst);
    dev->SetRenderTarget(0, s);
    float dw, dh;
    TexSize(dst, dw, dh);
    const float hx = 1.0f / dw, hy = 1.0f / dh;   // D3D9 half-pixel offset in clip space
    const float px[4] = {-1, 1, 1, -1}, py[4] = {1, 1, -1, -1};
    FilterVertex v[4];
    for (int c = 0; c < 4; ++c) {
        v[c].x = px[c] - hx; v[c].y = py[c] + hy; v[c].z = 0; v[c].c = 0xFFFFFFFF;
        for (int k = 0; k < 4; ++k) { v[c].uv[k][0] = uv[k][c][0]; v[c].uv[k][1] = uv[k][c][1]; }
    }
    const FilterVertex strip[4] = {v[0], v[1], v[3], v[2]};
    float wv[16];
    for (int k = 0; k < 4; ++k) wv[4 * k] = wv[4 * k + 1] = wv[4 * k + 2] = wv[4 * k + 3] = weight[k];
    const Fx& f = g_d.filter;
    for (int k = 0; k < 4; ++k) f.Texture(g_d.hFtex[k], src);
    f.VectorArray(g_d.hWeights, wv, 4);
    f.Int(g_d.hColorWrite, 0xF);
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX4);
    const UINT passes = f.Begin();
    if (UINT(pass) < passes) {
        f.BeginPass(UINT(pass));
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, strip, sizeof(FilterVertex));
        f.EndPass();
    }
    f.End();
    s->Release();
}

// 0x6D2CD0 with a tap table {weight, dx, dy} x 4 (texels of the source)
void FilterTaps(IDirect3DDevice9* dev, IDirect3DTexture9* dst, IDirect3DTexture9* src, int pass, const float taps[4][3]) {
    float sw, sh;
    TexSize(src, sw, sh);
    const float cu[4] = {0, 1, 1, 0}, cv[4] = {0, 0, 1, 1};
    float uv[4][4][2], w[4];
    for (int k = 0; k < 4; ++k) {
        w[k] = taps[k][0];
        for (int c = 0; c < 4; ++c) { uv[k][c][0] = cu[c] + taps[k][1] / sw; uv[k][c][1] = cv[c] + taps[k][2] / sh; }
    }
    FilterDraw(dev, dst, src, pass, w, uv);
}

constexpr float kTapsDown[4][3] = {{0.25f, -0.5f, -0.5f}, {0.25f, 0.5f, -0.5f}, {0.25f, -0.5f, 0.5f}, {0.25f, 0.5f, 0.5f}};   // 0x8F9560
constexpr float kTapsH[4][3] = {{1 / 3.0f, 1.5f, 0}, {1 / 6.0f, 3.0f, 0}, {1 / 3.0f, -1.5f, 0}, {1 / 6.0f, -3.0f, 0}};       // 0x8F9530
constexpr float kTapsV[4][3] = {{1 / 3.0f, 0, 1.5f}, {1 / 6.0f, 0, 3.0f}, {1 / 3.0f, 0, -1.5f}, {1 / 6.0f, 0, -3.0f}};       // 0x8F9500
constexpr int kBlurPasses = 2;   // [0x8F9474]

void FillSpline(IDirect3DTexture9* t, const mw::VisualLook& l) {   // 0x6C3B20
    D3DLOCKED_RECT lr;
    if (FAILED(t->LockRect(0, &lr, nullptr, 0))) return;
    DWORD* px = static_cast<DWORD*>(lr.pBits);
    auto ch = [](float v) { v = v > 1.0f ? 1.0f : v < 0.0f ? 0.0f : v; return DWORD(v * 255.0f) & 0xFF; };
    float x = 0.0f;
    for (int i = 0; i < 256; ++i, x += 1.0f / 255.0f)   // step [0x899DD0] = 1/255
        px[i] = 0xFF000000u | ch(GetValueFromSpline(x, l.black)) << 16 | ch(GetValueFromSpline(x, l.colour)) << 8 |
                ch(GetValueFromSpline(x, l.detail));
    t->UnlockRect(0);
}

struct ScreenVertex { float x, y, z; float u, v; };
void FullQuad(IDirect3DDevice9* dev, float w, float h) {   // clip-space quad (MW's VT vertex shader passes it through)
    const float hx = 1.0f / w, hy = 1.0f / h;
    const ScreenVertex q[4] = {{-1 - hx, 1 + hy, 0, 0, 0}, {1 - hx, 1 + hy, 0, 1, 0}, {-1 - hx, -1 + hy, 0, 0, 1}, {1 - hx, -1 + hy, 0, 1, 1}};
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(ScreenVertex));
}

// one VT pass (0x6D4EF0 + 0x6D53D0) into dst
void VtDraw(IDirect3DDevice9* dev, IDirect3DTexture9* dst, IDirect3DTexture9* spline, const mw::VisualLook& l, float brightness,
            float vignette) {
    IDirect3DSurface9* s = Surf(dst);
    dev->SetRenderTarget(0, s);
    const Fx& v = g_d.vt;
    const float bbi[4] = {l.blackIntensity, 1.0f - l.blackIntensity, 0, 0};
    const float desat[4] = {l.desaturation, 1.0f - l.desaturation, 0, 0};
    v.Vector(g_d.hBBI, bbi);
    v.Float(g_d.hCBI, l.colourIntensity * 1.0f);   // x [0x901914] = 1
    v.Vector(g_d.hTint, l.tint);
    v.Vector(g_d.hDesat, desat);
    v.Float(g_d.hDetail, l.detailIntensity);
    v.Float(g_d.hBright, brightness);
    v.Float(g_d.hVignette, vignette);
    v.Texture(g_d.hTex0, g_d.scene);
    v.Texture(g_d.hTex1, g_d.q1);
    v.Texture(g_d.hTex2, g_d.vignette);
    v.Texture(g_d.hSpline, spline);
    const UINT passes = v.Begin();
    if (passes) {
        v.BeginPass(0);
        FullQuad(dev, float(g_d.w), float(g_d.h));
        v.EndPass();
    }
    v.End();
    s->Release();
}

// radial blur state (0x6DBB20)
float g_blurEase = 0.0f;   // [0x982C6C]
float g_camPrev[3] = {};
bool g_camHave = false;
double g_camTime = 0;
float g_camSpeed = 0.0f, g_camView[3] = {};
float g_lastBlurAmount = 0.0f, g_lastBlurDelta = 0.0f;

void UpdateCamera() {   // U2's camera position from its view matrix (row-vector D3D view) and its change per real second
    __try {
        if (!game::Read<BYTE>(game::kView1Active)) return;
        const float* m = game::Read<const float*>(game::kView1PlatInfo);
        if (!m) return;
        const float r[3] = {m[0], m[4], m[8]}, u[3] = {m[1], m[5], m[9]}, f[3] = {m[2], m[6], m[10]};
        float eye[3];
        for (int i = 0; i < 3; ++i) eye[i] = -(r[i] * m[12] + u[i] * m[13] + f[i] * m[14]);
        // a precise real clock (QueryPerformanceCounter); frames where U2 didn't move the camera are skipped, so the
        // velocity is the camera's displacement over the time since its last move
        LARGE_INTEGER qf, qc;
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&qc);
        const double t = double(qc.QuadPart) / double(qf.QuadPart);
        const bool moved = !g_camHave || eye[0] != g_camPrev[0] || eye[1] != g_camPrev[1] || eye[2] != g_camPrev[2];
        if (g_camHave && moved && t > g_camTime) {
            const float dt = float(t - g_camTime);
            float vel[3];
            for (int i = 0; i < 3; ++i) vel[i] = (eye[i] - g_camPrev[i]) / dt;
            g_camSpeed = sqrtf(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
            // D3DXVec4Transform(velocity, w 0, the camera's view matrix): view-space velocity
            g_camView[0] = vel[0] * r[0] + vel[1] * r[1] + vel[2] * r[2];
            g_camView[1] = vel[0] * u[0] + vel[1] * u[1] + vel[2] * u[2];
            g_camView[2] = vel[0] * f[0] + vel[1] * f[1] + vel[2] * f[2];
        } else if (g_camHave && t - g_camTime > 0.25) {
            g_camSpeed = 0.0f;   // the camera stands still
        }
        if (moved) { memcpy(g_camPrev, eye, sizeof(eye)); g_camTime = t; g_camHave = true; }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void RadialBlur(IDirect3DDevice9* dev, IDirect3DSurface9* bb) {
    const float target = g_radialBlur * 0.2f;   // [0x895074]
    if (fabsf(g_blurEase - target) > 1.0f / 255.0f) g_blurEase += target >= g_blurEase ? 0.02f : -0.01f;
    g_lastBlurAmount = g_lastBlurDelta = 0.0f;
    const float speed = g_camSpeed;
    if (!(speed > 25.0f)) return;   // [0x8F9B10]
    const float ramp = speed < 125.0f ? (speed - 25.0f) / (125.0f - 25.0f) : 1.0f;   // [0x8F9B14]
    float amount = ramp + g_blurEase * 1.1f;   // [0x8AFED0]
    if (amount > 0.65f) amount = 0.65f;        // [0x8F9B18]
    if (!(amount >= 1.0f / 255.0f)) return;
    const float delta = amount - (ramp < 0.65f ? ramp : 0.65f);   // U2 adaptation: MW's VT share only
    g_lastBlurAmount = amount;
    g_lastBlurDelta = delta;
    if (!(delta >= 1.0f / 255.0f)) return;
    float n[3] = {g_camView[0], g_camView[1], g_camView[2]};   // 0x45F590 normalise (speed > 1e-5 here)
    const float len = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len > 0.0f) for (float& c : n) c /= len;
    const float k = (1.0f + g_blurEase * 0.5f) * amount * 0.00625f * 1.1f;   // [0x8933D4], [0x8F9B1C], [0x8910C4]
    float p[4] = {(n[0] + n[2]) * k, (n[1] + n[2]) * k, (n[0] - n[2]) * k, (n[1] - n[2]) * k};
    IDirect3DSurface9* sceneS = Surf(g_d.scene);
    dev->StretchRect(bb, nullptr, sceneS, nullptr, D3DTEXF_NONE);
    sceneS->Release();
    const float weight[4] = {0.25f, 0.25f, 0.25f, 0.25f};
    for (int pass = 0; pass < 2; ++pass) {   // scene -> temp (p), temp -> scene (p x 4 = [0x897A40])
        float uv[4][4][2];
        for (int t = 0; t < 4; ++t) {
            const float l = -t * p[0], tp = -t * p[1], r = 1.0f - t * p[2], b = 1.0f - t * p[3];
            const float c[4][2] = {{l, tp}, {r, tp}, {r, b}, {l, b}};
            memcpy(uv[t], c, sizeof(c));
        }
        FilterDraw(dev, pass ? g_d.scene : g_d.temp, pass ? g_d.temp : g_d.scene, 3, weight, uv);
        for (float& c : p) c *= 4.0f;
    }
    // composite (0x6D3B80, blend 14 / 15): the blurred copy over the back buffer by BLENDFACTOR
    dev->SetRenderTarget(0, bb);
    dev->SetVertexShader(nullptr);
    dev->SetPixelShader(nullptr);
    dev->SetTexture(0, g_d.scene);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_BLENDFACTOR);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVBLENDFACTOR);
    const DWORD f = DWORD(delta * 255.0f) & 0xFF;
    dev->SetRenderState(D3DRS_BLENDFACTOR, f << 24 | f << 16 | f << 8 | f);
    struct V { float x, y, z, rhw, u, v; };
    const float w = float(g_d.w), h = float(g_d.h);
    const V q[4] = {{-0.5f, -0.5f, 0, 1, 0, 0}, {w - 0.5f, -0.5f, 0, 1, 1, 0}, {-0.5f, h - 0.5f, 0, 1, 0, 1}, {w - 0.5f, h - 0.5f, 0, 1, 1, 1}};
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V));
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
}

void VtPass(IDirect3DDevice9* dev, IDirect3DSurface9* bb) {
    IDirect3DSurface9* sceneS = Surf(g_d.scene);
    dev->StretchRect(bb, nullptr, sceneS, nullptr, D3DTEXF_NONE);   // 0x6DBEC0
    sceneS->Release();
    FilterTaps(dev, g_d.q1, g_d.scene, 4, kTapsDown);
    for (int i = 0; i < kBlurPasses; ++i) {   // 0x6DBFE0
        FilterTaps(dev, g_d.q2, g_d.q1, 3, kTapsH);
        FilterTaps(dev, g_d.q1, g_d.q2, 3, kTapsV);
    }
    FillSpline(g_d.splineNow, g_look);
    VtDraw(dev, g_d.now, g_d.splineNow, g_look, g_pulseBrightness + 1.0f, g_pursuitBreakerBlend);
    VtDraw(dev, g_d.def, g_d.splineDef, mw::kLookDefault, 1.0f, 0.0f);
    // composite: back buffer = scene + now - default
    dev->SetRenderTarget(0, bb);
    dev->SetVertexShader(nullptr);
    dev->SetPixelShader(g_d.composite);
    IDirect3DTexture9* tex[3] = {g_d.scene, g_d.now, g_d.def};
    for (int i = 0; i < 3; ++i) {
        dev->SetTexture(i, tex[i]);
        dev->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(i, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    }
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    struct V { float x, y, z, rhw, u, v; };
    const float w = float(g_d.w), h = float(g_d.h);
    const V q[4] = {{-0.5f, -0.5f, 0, 1, 0, 0}, {w - 0.5f, -0.5f, 0, 1, 1, 0}, {-0.5f, h - 0.5f, 0, 1, 0, 1}, {w - 0.5f, h - 0.5f, 0, 1, 1, 1}};
    dev->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V));
    dev->SetPixelShader(nullptr);
}

bool g_allowed = false;
int g_shakeSkipped = 0, g_shakeApplied = 0;   // NF14 camera shake calls (log per Speedbreaker)
DWORD g_lastFault = 0;

int Filter(EXCEPTION_POINTERS* ep) {
    if (GetTickCount() - g_lastFault > 5000) Log("VT: exception 0x%08X at %p while rendering", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress);
    g_lastFault = GetTickCount();
    return EXCEPTION_EXECUTE_HANDLER;
}

// hidden tests: -vtshots (frames after each TriggerUves and Speedbreaker start), -vtheatup N (heat + 1, N s into a pursuit)
struct ShotPlan { double at; char tag[32]; };
std::vector<ShotPlan> g_shots;
int g_shotN = 0;
void PlanShots(const char* what, const double* offsets, int n) {
    for (int i = 0; i < n; ++i) {
        ShotPlan s{g_realTime + offsets[i], ""};
        sprintf_s(s.tag, "%s_%dms", what, int(offsets[i] * 1000 + 0.5));
        g_shots.push_back(s);
    }
}

}  // namespace

bool Init(const char* mwDir) {
    if (!mwDir || !mwDir[0]) return false;
    char path[MAX_PATH];
    sprintf_s(path, "%sspeed.exe", mwDir);
    HMODULE exe = LoadLibraryExA(path, nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!exe) { Log("VT: %s not readable; screen effects off", path); return false; }
    auto res = [&](const char* name, std::vector<BYTE>& out) {
        HRSRC r = FindResourceA(exe, name, MAKEINTRESOURCEA(10));
        HGLOBAL g = r ? LoadResource(exe, r) : nullptr;
        const void* p = g ? LockResource(g) : nullptr;
        const DWORD n = r ? SizeofResource(exe, r) : 0;
        if (p && n) out.assign(static_cast<const BYTE*>(p), static_cast<const BYTE*>(p) + n);
        return !out.empty();
    };
    const bool fx = res("IDI_VISUALTREATMENT_FX", g_vtBlob) && res("IDI_FILTER_FX", g_filterBlob);
    FreeLibrary(exe);
    if (!fx) { Log("VT: MW's effect resources not found in %s; screen effects off", path); return false; }
    // MW imports d3dx9_26.dll; later D3DX 9 builds share these entry points
    const char* dlls[] = {"d3dx9_26.dll", "d3dx9_27.dll", "d3dx9_28.dll", "d3dx9_29.dll", "d3dx9_30.dll", "d3dx9_31.dll",
                          "d3dx9_32.dll", "d3dx9_33.dll", "d3dx9_34.dll", "d3dx9_35.dll", "d3dx9_36.dll", "d3dx9_43.dll"};
    HMODULE dx = nullptr;
    const char* used = nullptr;
    for (const char* d : dlls) if ((dx = LoadLibraryA(d))) { used = d; break; }
    if (!dx) { Log("VT: no D3DX 9 DLL (MW's d3dx9_26.dll) found; screen effects off"); return false; }
    g_createEffect = reinterpret_cast<CreateEffectFn>(GetProcAddress(dx, "D3DXCreateEffect"));
    g_assemble = reinterpret_cast<AssembleShaderFn>(GetProcAddress(dx, "D3DXAssembleShader"));
    if (!g_createEffect || !g_assemble) { Log("VT: %s lacks D3DXCreateEffect / D3DXAssembleShader; screen effects off", used); return false; }
    // GAINMAP: texture UVESVIGNETTE (bStringHash 0x968775E8) from GLOBAL\GLOBALB.BUN (0x6DC350)
    sprintf_s(path, "%sGLOBAL\\GLOBALB.BUN", mwDir);
    FILE* f = fopen(path, "rb");
    std::vector<BYTE> d;
    if (f) {
        fseek(f, 0, SEEK_END); d.resize(size_t(ftell(f))); fseek(f, 0, SEEK_SET);
        if (fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
        fclose(f);
    }
    const BYTE* info = nullptr;
    // chunks: TPK 0xB3300000 { 0xB3310000 { 0x33310004 infos (0x7C each, hash +0x24) } 0xB3320000 { 0x33320002 pixels } }
    size_t infoChunk = 0, pixelChunk = 0;
    struct Walk {
        static void Go(const std::vector<BYTE>& d, size_t p, size_t n, size_t& infoChunk, size_t& pixelChunk, const BYTE*& info) {
            for (size_t o = 0; o + 8 <= n;) {
                const DWORD id = *reinterpret_cast<const DWORD*>(d.data() + p + o), len = *reinterpret_cast<const DWORD*>(d.data() + p + o + 4);
                if (o + 8 + len > n) break;
                const size_t q = p + o + 8;
                if (id == 0x33310004 && !info)
                    for (size_t i = 0; i + 1 <= len / 0x7C; ++i)
                        if (*reinterpret_cast<const DWORD*>(d.data() + q + i * 0x7C + 0x24) == 0x968775E8) { info = d.data() + q + i * 0x7C; infoChunk = q; }
                if (id == 0x33320002 && info && !pixelChunk && q > infoChunk) pixelChunk = q;
                if (id & 0x80000000) Go(d, q, len, infoChunk, pixelChunk, info);
                o += 8 + len;
            }
        }
    };
    if (!d.empty()) Walk::Go(d, 0, d.size(), infoChunk, pixelChunk, info);
    if (info && pixelChunk) {
        const DWORD place = *reinterpret_cast<const DWORD*>(info + 0x30), size = *reinterpret_cast<const DWORD*>(info + 0x38);
        const int w = *reinterpret_cast<const WORD*>(info + 0x44), h = *reinterpret_cast<const WORD*>(info + 0x46);
        const size_t at = pixelChunk + 0x78 + place;
        if (w > 0 && h > 0 && size >= DWORD(w * h * 4) && at + size <= d.size()) {
            g_vignette.assign(d.begin() + at, d.begin() + at + size_t(w) * h * 4);
            g_vignetteW = w; g_vignetteH = h;
        }
    }
    if (g_vignette.empty()) { Log("VT: UVESVIGNETTE not found in %s; screen effects off", path); return false; }
    g_ready = true;
    Log("VT: MW VisualTreatment ready (effects %u / %u bytes from speed.exe, %s, UVESVIGNETTE %dx%d)", unsigned(g_vtBlob.size()),
        unsigned(g_filterBlob.size()), used, g_vignetteW, g_vignetteH);
    return true;
}

void Tick(bool allowed, bool nis, float heat, bool pursued, bool breaker, float realDt, bool paused) {
    allowed = allowed && g_ready && !g_failed;
    if (!allowed) {
        if (g_allowed) ResetState();
        g_allowed = false;
        g_blurEase = 0.0f;
        g_camHave = false;
        return;
    }
    g_allowed = true;
    if (!paused) g_realTime += realDt;
    g_worldTime = 1.0 + game::SimSeconds();   // WorldTimer: U2's sim clock (slowed by the Speedbreaker, frozen in a pause)
    // IVisualTreatment::Update
    if (nis) g_pursuitBreaker.SetCurrent(0.0f);
    else g_pursuitBreaker.SetTarget(breaker ? 1.0f : 0.0f);
    UpdateHeat(heat, pursued, nis);
    UpdateCamera();
    // hidden tests
    static const bool shots = bgtest::On() && strstr(GetCommandLineA(), "-vtshots");
    static int seenTriggers = 0;
    static bool sbWas = false;
    if (shots && g_triggers != seenTriggers) {
        seenTriggers = g_triggers;
        static const double kUves[] = {0.05, 0.2, 0.45, 1.5, 4.0, 9.0};
        PlanShots(g_lastTrigger[0] == 'p' ? "uves_start" : "uves_heat", kUves, 6);
    }
    if (sbWas && !breaker) {
        Log("VT: Speedbreaker over: camera shake calls skipped %d, applied %d", g_shakeSkipped, g_shakeApplied);
    }
    if (breaker && !sbWas) g_shakeSkipped = g_shakeApplied = 0;
    if (shots && breaker && !sbWas) { static const double kSb[] = {0.3, 1.0, 3.0}; PlanShots("speedbreaker", kSb, 3); }
    sbWas = breaker;
    static const char* up = bgtest::On() ? strstr(GetCommandLineA(), "-vtheatup ") : nullptr;
    static double pursuitAt = 0;
    static bool raised = false;
    if (up) {
        if (pursued && pursuitAt == 0) pursuitAt = g_realTime;
        if (!pursued) { pursuitAt = 0; raised = false; }
        const double n = atof(up + 10);
        static bool basePlanned = false;
        if (pursuitAt != 0 && !raised && !basePlanned && g_realTime - pursuitAt > n - 0.6 && shots) {
            basePlanned = true;
            static const double kBase[] = {0.0};
            PlanShots("baseline", kBase, 1);
        }
        if (pursuitAt != 0 && !raised && g_realTime - pursuitAt > n) {
            raised = true;
            Log("VT test: heat %d -> %d", int(heat), int(heat) + 1);
            pursuit::SetHeat(int(heat) + 1);
        }
    }
    if (!g_shots.empty() && g_realTime >= g_shots.front().at) {
        char path[96];
        sprintf_s(path, "scripts\\shot_vt_%02d_%s.bmp", g_shotN++, g_shots.front().tag);
        overlay::RequestShot(path);
        Log("VT shot %s: uves %.3f pulse %.3f radial %.3f (ease %.3f, cam %.1f m/s, blur %.3f / VT share %.3f) breaker blend %.3f, tint %.2f %.2f %.2f",
            path, g_uves, g_pulseBrightness, g_radialBlur, g_blurEase, g_camSpeed, g_lastBlurAmount, g_lastBlurDelta,
            g_pursuitBreakerBlend, g_look.tint[0], g_look.tint[1], g_look.tint[2]);
        g_shots.erase(g_shots.begin());
    }
}

void Render(IDirect3DDevice9* dev) {
    if (!g_allowed || g_failed || !dev) return;
    const bool vt = g_uves > 0.0f || g_pulseBrightness != 0.0f || g_pursuitBreakerBlend > 0.0f;
    const bool blur = g_radialBlur > 0.0f || g_blurEase > 1.0f / 255.0f;
    if (!vt && !blur) { g_blurEase = 0.0f; return; }
    __try {
        if (!SetupDevice(dev)) { g_failed = true; return; }
        IDirect3DSurface9* bb = nullptr;
        if (FAILED(dev->GetRenderTarget(0, &bb)) || !bb) return;
        if (!EnsureTargets(dev, bb)) { bb->Release(); return; }
        IDirect3DStateBlock9* saved = nullptr;
        dev->CreateStateBlock(D3DSBT_ALL, &saved);
        IDirect3DSurface9* depth = nullptr;
        dev->GetDepthStencilSurface(&depth);
        dev->SetDepthStencilSurface(nullptr);
        // U2's frame-tail states that MW's effects don't set themselves
        dev->SetRenderState(D3DRS_ZENABLE, FALSE);
        dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
        dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        if (blur) RadialBlur(dev, bb);   // MW: the motion-blur pass runs before the VT pass
        if (vt) VtPass(dev, bb);
        dev->SetRenderTarget(0, bb);
        dev->SetDepthStencilSurface(depth);
        if (depth) depth->Release();
        if (saved) { saved->Apply(); saved->Release(); }
        bb->Release();
    } __except (Filter(GetExceptionInformation())) {}
}

DWORD g_origShake = 0;
void __cdecl CameraShakeHook(int view, float* matrix) {
    // MW ApplyCameraShake (0x64C420): if (Sim::GetSpeed() < 1.0f) return; Sim speed = the mod's U2 sim speed
    if (speedbreaker::SimSpeed() < 1.0f) { ++g_shakeSkipped; return; }
    ++g_shakeApplied;
    reinterpret_cast<void(__cdecl*)(int, float*)>(g_origShake)(view, matrix);
}
unsigned long* CameraShakeOriginal() { return &g_origShake; }

}  // namespace visualtreatment
