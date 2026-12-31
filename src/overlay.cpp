#include "overlay.h"
#include <wincodec.h>
#include <stdint.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <vector>

void Log(const char* fmt, ...);

namespace overlay {
namespace {

struct Vertex { float x, y, z, rhw; DWORD color; float u, v, u2, v2; };
constexpr DWORD kFVF = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX2;

// Draw commands: runs of triangles sharing the same textures and blend mode.
struct Command { int tex, mask; bool additive; size_t first, count; };
std::vector<Vertex> g_verts;
std::vector<Command> g_cmds;
struct WorldVertex { float x, y, z; DWORD color; float u, v; };
struct WorldCommand { int tex; size_t first, count; int blend; };   // blend: 0 opaque, MW TEXBLEND 1 blend / 2 additive
std::vector<WorldVertex> g_world;
std::vector<WorldCommand> g_worldCmds;
D3DMATRIX g_view, g_proj;

struct Texture { int w, h; TexFormat fmt; std::vector<BYTE> data; IDirect3DTexture9* d3d; bool failed; };
std::vector<Texture> g_textures;   // id = index + 1
IDirect3DDevice9* g_texDevice = nullptr;
float g_w = 1280, g_h = 720;
DrawCallback g_callback = nullptr;

using PresentFn = HRESULT(__stdcall*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
PresentFn g_origPresent = nullptr;
void** g_patchedVtable = nullptr;

// Classic 5x8 column font for ASCII 0x20-0x5F; bit 0 is the top row.
const unsigned char kFont[64][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x56,0x20,0x50},{0x00,0x08,0x07,0x03,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x2A,0x1C,0x7F,0x1C,0x2A},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x80,0x70,0x30,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x00,0x60,0x60,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x72,0x49,0x49,0x49,0x46},{0x21,0x41,0x49,0x4D,0x33},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x31},{0x41,0x21,0x11,0x09,0x07},
    {0x36,0x49,0x49,0x49,0x36},{0x46,0x49,0x49,0x29,0x1E},{0x00,0x00,0x14,0x00,0x00},{0x00,0x40,0x34,0x00,0x00},
    {0x00,0x08,0x14,0x22,0x41},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x59,0x09,0x06},
    {0x3E,0x41,0x5D,0x59,0x4E},{0x7C,0x12,0x11,0x12,0x7C},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x41,0x3E},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x41,0x51,0x73},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x1C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x26,0x49,0x49,0x49,0x32},
    {0x03,0x01,0x7F,0x01,0x03},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x03,0x04,0x78,0x04,0x03},{0x61,0x59,0x49,0x4D,0x43},{0x00,0x7F,0x41,0x41,0x41},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x41,0x7F},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
};

void Begin(int tex, int mask, bool additive) {
    if (g_cmds.empty() || g_cmds.back().tex != tex || g_cmds.back().mask != mask || g_cmds.back().additive != additive)
        g_cmds.push_back({tex, mask, additive, g_verts.size(), 0});
}
void Push(float x, float y, DWORD c, float u = 0, float v = 0, float u2 = 0, float v2 = 0) {
    g_verts.push_back({x - 0.5f, y - 0.5f, 0.0f, 1.0f, c, u, v, u2, v2});
    g_cmds.back().count++;
}

IDirect3DTexture9* DeviceTexture(IDirect3DDevice9* dev, int id) {
    if (id <= 0 || id > int(g_textures.size())) return nullptr;
    Texture& t = g_textures[id - 1];
    if (t.d3d || t.failed) return t.d3d;
    static const D3DFORMAT kFormats[] = {D3DFMT_A8R8G8B8, D3DFMT_DXT1, D3DFMT_DXT3, D3DFMT_DXT5};
    if (FAILED(dev->CreateTexture(t.w, t.h, 1, 0, kFormats[t.fmt], D3DPOOL_MANAGED, &t.d3d, nullptr)) || !t.d3d) {
        t.failed = true;
        Log("overlay: could not create a %dx%d texture (format %d)", t.w, t.h, int(t.fmt));
        return nullptr;
    }
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(t.d3d->LockRect(0, &lr, nullptr, 0))) {
        int rows = t.fmt == TEX_ARGB8 ? t.h : (t.h + 3) / 4;
        int rowBytes = t.fmt == TEX_ARGB8 ? t.w * 4 : ((t.w + 3) / 4) * (t.fmt == TEX_DXT1 ? 8 : 16);
        for (int r = 0; r < rows; ++r)
            memcpy(static_cast<BYTE*>(lr.pBits) + r * lr.Pitch, t.data.data() + size_t(r) * rowBytes, rowBytes);
        t.d3d->UnlockRect(0);
    }
    return t.d3d;
}

void Flush(IDirect3DDevice9* dev) {
    if (g_verts.empty()) return;
    if (g_texDevice != dev) {   // a new device: textures are recreated on it
        for (auto& t : g_textures) { if (t.d3d) t.d3d->Release(); t.d3d = nullptr; t.failed = false; }
        g_texDevice = dev;
    }
    dev->SetVertexShader(nullptr);
    dev->SetPixelShader(nullptr);
    dev->SetFVF(kFVF);
    dev->SetTexture(0, nullptr);
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    for (DWORD st = 0; st < 2; ++st) {
        dev->SetSamplerState(st, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(st, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(st, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        // the mask (stage 1) is transparent outside its texture: MW rotates it to sweep a meter
        dev->SetSamplerState(st, D3DSAMP_ADDRESSU, st ? D3DTADDRESS_BORDER : D3DTADDRESS_CLAMP);
        dev->SetSamplerState(st, D3DSAMP_ADDRESSV, st ? D3DTADDRESS_BORDER : D3DTADDRESS_CLAMP);
        dev->SetSamplerState(st, D3DSAMP_BORDERCOLOR, 0x00000000);
        dev->SetSamplerState(st, D3DSAMP_SRGBTEXTURE, FALSE);
        dev->SetTextureStageState(st, D3DTSS_TEXCOORDINDEX, st);
        dev->SetTextureStageState(st, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    }
    D3DVIEWPORT9 vp = {0, 0, DWORD(g_w), DWORD(g_h), 0.0f, 1.0f};
    dev->SetViewport(&vp);
    for (const Command& c : g_cmds) {
        if (!c.count) continue;
        IDirect3DTexture9* tex = DeviceTexture(dev, c.tex);
        IDirect3DTexture9* mask = tex ? DeviceTexture(dev, c.mask) : nullptr;
        dev->SetTexture(0, tex);
        dev->SetTexture(1, mask);
        dev->SetTextureStageState(0, D3DTSS_COLOROP, tex ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, tex ? D3DTA_TEXTURE : D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, D3DTSS_ALPHAOP, tex ? D3DTOP_MODULATE : D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, tex ? D3DTA_TEXTURE : D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
        if (mask) {   // stage 1 keeps the colour and multiplies the alpha by the mask
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            dev->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
            dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
            dev->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            dev->SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
            dev->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
            dev->SetTextureStageState(2, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        } else {
            dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        }
        dev->SetRenderState(D3DRS_DESTBLEND, c.additive ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
        // DrawPrimitiveUP caps out well above this, but stay in comfortable chunks.
        const size_t kChunk = 3 * 20000;
        for (size_t i = 0; i < c.count; i += kChunk) {
            size_t n = c.count - i < kChunk ? c.count - i : kChunk;
            dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(n / 3), &g_verts[c.first + i], sizeof(Vertex));
        }
    }
    dev->SetTexture(0, nullptr);
    dev->SetTexture(1, nullptr);
    g_verts.clear();
    g_cmds.clear();
}

void FlushWorld(IDirect3DDevice9* dev) {
    if (g_world.empty()) return;
    D3DMATRIX id = {};
    id._11 = id._22 = id._33 = id._44 = 1.0f;
    dev->SetTransform(D3DTS_WORLD, &id);
    dev->SetTransform(D3DTS_VIEW, &g_view);
    dev->SetTransform(D3DTS_PROJECTION, &g_proj);
    dev->SetVertexShader(nullptr);
    dev->SetPixelShader(nullptr);
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    dev->SetTexture(0, nullptr);
    dev->SetTexture(1, nullptr);
    if (g_texDevice != dev) {   // a new device: textures are recreated on it
        for (auto& t : g_textures) { if (t.d3d) t.d3d->Release(); t.d3d = nullptr; t.failed = false; }
        g_texDevice = dev;
    }
    dev->SetRenderState(D3DRS_ZENABLE, TRUE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    dev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
    dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    // alpha test for cut-out textures (rails, lattices): DXT1 1-bit / DXT3 alpha below half is not drawn
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    dev->SetRenderState(D3DRS_ALPHAREF, 0x80);
    dev->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    D3DVIEWPORT9 vp = {0, 0, DWORD(g_w), DWORD(g_h), 0.0f, 1.0f};
    dev->SetViewport(&vp);
    for (int pass = 0; pass < 2; ++pass)
    for (const WorldCommand& c : g_worldCmds) {
        if (!c.count || (c.blend != 0) != (pass == 1)) continue;
        // pass 1: blended world triangles after the opaque models, depth test without depth write, no alpha test; the
        // MW texture's AlphaBlendType (TextureInfo +0x56): 1 TEXBLEND_BLEND (src alpha, inv src alpha: the GIcon
        // particle textures), 2 TEXBLEND_ADDATIVE (src alpha, one: OBJ_CHECKPOINT_SCROLL, the hiding ring)
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, pass == 1);
        dev->SetRenderState(D3DRS_ZWRITEENABLE, pass == 0);
        dev->SetRenderState(D3DRS_ALPHATESTENABLE, pass == 0);
        if (pass == 1) {
            dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            dev->SetRenderState(D3DRS_DESTBLEND, c.blend == 2 ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
        }
        IDirect3DTexture9* tex = DeviceTexture(dev, c.tex);
        dev->SetTexture(0, tex);
        // blended MW effects: colour x2 (EA's vertex colour 0x80 = 1.0 convention; confirmed for particles by MW's
        // IDI_PARTICLES_FX shader, see the alpha op below)
        dev->SetTextureStageState(0, D3DTSS_COLOROP, tex ? (c.blend ? D3DTOP_MODULATE2X : D3DTOP_MODULATE) : D3DTOP_SELECTARG1);
        dev->SetTextureStageState(0, D3DTSS_COLORARG1, tex ? D3DTA_TEXTURE : D3DTA_DIFFUSE);
        dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
        // blended sprites fade by their vertex alpha (texture alpha x diffuse alpha); blend 3 = MW's particle shader
        // (speed.exe resource IDI_PARTICLES_FX: ps_1_1 "mul_x2 r0, t0, v0", ps_2_0 "mul r0, r0, v0; add r0, r0, r0"),
        // which doubles the alpha as well as the colour
        dev->SetTextureStageState(0, D3DTSS_ALPHAOP, tex ? (c.blend == 3 ? D3DTOP_MODULATE2X : c.blend ? D3DTOP_MODULATE : D3DTOP_SELECTARG1) : D3DTOP_SELECTARG2);
        dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, UINT(c.count / 3), &g_world[c.first], sizeof(WorldVertex));
    }
    dev->SetTexture(0, nullptr);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    g_world.clear();
    g_worldCmds.clear();
}

void RenderOverlay(IDirect3DDevice9* dev) {
    IDirect3DSurface9* backBuffer = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer)) || !backBuffer) return;
    D3DSURFACE_DESC desc;
    backBuffer->GetDesc(&desc);
    g_w = float(desc.Width);
    g_h = float(desc.Height);

    IDirect3DStateBlock9* saved = nullptr;
    IDirect3DSurface9* oldTarget = nullptr;
    dev->CreateStateBlock(D3DSBT_ALL, &saved);
    dev->GetRenderTarget(0, &oldTarget);
    dev->SetRenderTarget(0, backBuffer);

    g_verts.clear();
    g_cmds.clear();
    g_world.clear();
    g_worldCmds.clear();
    g_callback();
    if ((!g_verts.empty() || !g_world.empty()) && SUCCEEDED(dev->BeginScene())) {
        FlushWorld(dev);
        Flush(dev);
        dev->EndScene();
    }
    g_verts.clear();
    g_cmds.clear();
    g_world.clear();
    g_worldCmds.clear();

    if (oldTarget) { dev->SetRenderTarget(0, oldTarget); oldTarget->Release(); }
    if (saved) { saved->Apply(); saved->Release(); }
    backBuffer->Release();
}

DWORD g_lastFaultCode = 0;
void* g_lastFaultAddr = nullptr;

int RenderFilter(EXCEPTION_POINTERS* ep) {
    g_lastFaultCode = ep->ExceptionRecord->ExceptionCode;
    g_lastFaultAddr = ep->ExceptionRecord->ExceptionAddress;
    return EXCEPTION_EXECUTE_HANDLER;
}

bool SafeRender(IDirect3DDevice9* dev) {
    __try {
        RenderOverlay(dev);
        return true;
    } __except (RenderFilter(GetExceptionInformation())) {
        g_verts.clear();
        g_cmds.clear();
        g_world.clear();
        g_worldCmds.clear();
        return false;
    }
}

// The world pass inside U2's own scene (already between its BeginScene / EndScene, on its back buffer): the callback's
// world triangles are drawn at once, before U2's later passes (NF11: breakers under U2's HUD). U2's frame tail has no
// depth surface bound (live12: breakers through walls; logs/2026-11-03-bg-nf11-depth.log), so `depth` (the world's
// depth surface) is bound for the draw and the previous one put back.
bool WorldInScene(IDirect3DDevice9* dev, DrawCallback cb, IDirect3DSurface9* depth) {
    __try {
        IDirect3DSurface9* backBuffer = nullptr;
        if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &backBuffer)) || !backBuffer) return false;
        D3DSURFACE_DESC desc;
        backBuffer->GetDesc(&desc);
        g_w = float(desc.Width);
        g_h = float(desc.Height);
        IDirect3DStateBlock9* saved = nullptr;
        dev->CreateStateBlock(D3DSBT_ALL, &saved);
        IDirect3DSurface9* prevDepth = nullptr;
        dev->GetDepthStencilSurface(&prevDepth);
        if (depth && depth != prevDepth) dev->SetDepthStencilSurface(depth);
        g_world.clear();
        g_worldCmds.clear();
        cb();
        if (!g_world.empty()) FlushWorld(dev);
        g_world.clear();
        g_worldCmds.clear();
        if (depth && depth != prevDepth) dev->SetDepthStencilSurface(prevDepth);
        if (prevDepth) prevDepth->Release();
        if (saved) { saved->Apply(); saved->Release(); }
        backBuffer->Release();
        return true;
    } __except (RenderFilter(GetExceptionInformation())) {
        g_world.clear();
        g_worldCmds.clear();
        return false;
    }
}

// NF17 photo mode: a ".png" path is written through Windows Imaging Component (24-bit PNG). False on any failure.
bool SavePng(const char* path, const BYTE* bits, UINT pitch, UINT w, UINT h) {
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // the render thread may already have COM
    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;
    wchar_t wpath[MAX_PATH];
    bool ok = MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH) > 0 &&
              SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory1, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
              SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(wpath, GENERIC_WRITE)) &&
              SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
              SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
              SUCCEEDED(encoder->CreateNewFrame(&frame, &props)) && SUCCEEDED(frame->Initialize(props)) &&
              SUCCEEDED(frame->SetSize(w, h));
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    ok = ok && SUCCEEDED(frame->SetPixelFormat(&fmt)) && IsEqualGUID(fmt, GUID_WICPixelFormat24bppBGR);
    if (ok) {
        std::vector<BYTE> row(w * 3);
        for (UINT y = 0; ok && y < h; ++y) {
            const BYTE* src = bits + y * pitch;
            for (UINT x = 0; x < w; ++x) { row[x * 3] = src[x * 4]; row[x * 3 + 1] = src[x * 4 + 1]; row[x * 3 + 2] = src[x * 4 + 2]; }
            ok = SUCCEEDED(frame->WritePixels(1, w * 3, w * 3, row.data()));
        }
    }
    ok = ok && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    if (props) props->Release();
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(co)) CoUninitialize();
    if (!ok) DeleteFileA(path);
    return ok;
}

// Screenshot from inside the game (hidden tests: the window is off-screen, nothing is brought to the front): the back
// buffer through a system-memory copy into a 32-bit BMP (or a PNG for a ".png" path).
char g_shotPath[MAX_PATH] = "";
void SaveBackBuffer(IDirect3DDevice9* dev, const char* path) {
    IDirect3DSurface9 *bb = nullptr, *sys = nullptr;
    D3DSURFACE_DESC d = {};
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) { Log("shot: no back buffer"); return; }
    bb->GetDesc(&d);
    // (a multisampled back buffer can't be read back directly: resolved into a plain render target first)
    IDirect3DSurface9* rt = nullptr;
    HRESULT hr = dev->CreateRenderTarget(d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr);
    if (SUCCEEDED(hr)) hr = dev->StretchRect(bb, nullptr, rt, nullptr, D3DTEXF_NONE);
    if (SUCCEEDED(hr)) hr = dev->CreateOffscreenPlainSurface(d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr);
    if (SUCCEEDED(hr)) hr = dev->GetRenderTargetData(rt, sys);
    if (rt) rt->Release();
    D3DLOCKED_RECT lr = {};
    if (SUCCEEDED(hr) && (d.Format == D3DFMT_X8R8G8B8 || d.Format == D3DFMT_A8R8G8B8) &&
        SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
        const size_t n = strlen(path);
        if (n > 4 && !_stricmp(path + n - 4, ".png")) {
            const bool ok = SavePng(path, static_cast<const BYTE*>(lr.pBits), UINT(lr.Pitch), d.Width, d.Height);
            Log(ok ? "shot: %s (%ux%u, png)" : "shot: png failed: %s (%ux%u)", path, d.Width, d.Height);
            sys->UnlockRect();
            sys->Release();
            bb->Release();
            return;
        }
        BITMAPFILEHEADER fh = {};
        BITMAPINFOHEADER ih = {};
        ih.biSize = sizeof(ih);
        ih.biWidth = LONG(d.Width);
        ih.biHeight = -LONG(d.Height);   // top-down
        ih.biPlanes = 1;
        ih.biBitCount = 32;
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof(fh) + sizeof(ih);
        fh.bfSize = fh.bfOffBits + d.Width * d.Height * 4;
        if (FILE* f = fopen(path, "wb")) {
            fwrite(&fh, sizeof(fh), 1, f);
            fwrite(&ih, sizeof(ih), 1, f);
            for (UINT y = 0; y < d.Height; ++y) fwrite(static_cast<BYTE*>(lr.pBits) + y * lr.Pitch, 4, d.Width, f);
            fclose(f);
            Log("shot: %s (%ux%u)", path, d.Width, d.Height);
        }
        sys->UnlockRect();
    } else {
        Log("shot: failed (hr 0x%08X, format %d, multisample %d)", hr, int(d.Format), int(d.MultiSampleType));
    }
    if (sys) sys->Release();
    bb->Release();
}

HRESULT __stdcall HookedPresent(IDirect3DDevice9* dev, const RECT* src, const RECT* dst, HWND wnd, const RGNDATA* dirty) {
    // A failed frame (for instance while the device comes back from a minimize) is logged and
    // skipped; the overlay only gives up after many failures in a row.
    static int failures = 0;
    if (g_callback && failures < 300 && dev->TestCooperativeLevel() == D3D_OK) {
        if (SafeRender(dev)) {
            failures = 0;
        } else if (++failures == 1 || failures == 300) {
            Log("overlay: exception 0x%08X at %p while drawing (%d in a row)%s", g_lastFaultCode, g_lastFaultAddr, failures,
                failures == 300 ? ", overlay disabled" : "");
        }
    }
    if (g_shotPath[0]) {   // after the mod's drawing, so its HUD / screens are in the picture
        __try { SaveBackBuffer(dev, g_shotPath); } __except (EXCEPTION_EXECUTE_HANDLER) { Log("shot: exception"); }
        g_shotPath[0] = 0;
    }
    return g_origPresent(dev, src, dst, wnd, dirty);
}

}  // namespace

bool RenderWorldInScene(IDirect3DDevice9* dev, DrawCallback cb, IDirect3DSurface9* depth) { return WorldInScene(dev, cb, depth); }

void SetWorldView(const float view[16], const float proj[16]) {
    memcpy(&g_view, view, sizeof(g_view));
    memcpy(&g_proj, proj, sizeof(g_proj));
}
void WorldTriTexMode(int tex, const float a[3], const float b[3], const float c[3], const float uv[6], const DWORD color[3],
                     int blend) {
    if (g_worldCmds.empty() || g_worldCmds.back().tex != tex || g_worldCmds.back().blend != blend)
        g_worldCmds.push_back({tex, g_world.size(), 0, blend});
    g_world.push_back({a[0], a[1], a[2], color[0], uv[0], uv[1]});
    g_world.push_back({b[0], b[1], b[2], color[1], uv[2], uv[3]});
    g_world.push_back({c[0], c[1], c[2], color[2], uv[4], uv[5]});
    g_worldCmds.back().count += 3;
}
void WorldTriTex(int tex, const float a[3], const float b[3], const float c[3], const float uv[6], const DWORD color[3]) {
    WorldTriTexMode(tex, a, b, c, uv, color, 0);
}
void WorldTriBlend(int tex, const float a[3], const float b[3], const float c[3], const float uv[6], const DWORD color[3],
                   int blendType) {
    WorldTriTexMode(tex, a, b, c, uv, color, blendType == 2 || blendType == 3 ? blendType : 1);
}
void WorldTri(const float a[3], const float b[3], const float c[3], DWORD color) {
    const float uv[6] = {};
    const DWORD col[3] = {color, color, color};
    WorldTriTex(0, a, b, c, uv, col);
}

void RequestShot(const char* path) { lstrcpynA(g_shotPath, path, MAX_PATH); }
float Width() { return g_w; }
float Height() { return g_h; }
float UiScale() { return g_h / 720.0f; }

void Rect(float x, float y, float w, float h, DWORD c) {
    Begin(0, 0, false);
    Push(x, y, c); Push(x + w, y, c); Push(x, y + h, c);
    Push(x + w, y, c); Push(x + w, y + h, c); Push(x, y + h, c);
}

void Frame(float x, float y, float w, float h, float t, DWORD c) {
    Rect(x, y, w, t, c);
    Rect(x, y + h - t, w, t, c);
    Rect(x, y + t, t, h - 2 * t, c);
    Rect(x + w - t, y + t, t, h - 2 * t, c);
}

void Tri(float x0, float y0, float x1, float y1, float x2, float y2, DWORD c) {
    Begin(0, 0, false);
    Push(x0, y0, c); Push(x1, y1, c); Push(x2, y2, c);
}

void Disc(float cx, float cy, float r, DWORD c, int seg) {
    for (int i = 0; i < seg; ++i) {
        float a0 = 6.2831853f * i / seg, a1 = 6.2831853f * (i + 1) / seg;
        Tri(cx, cy, cx + cosf(a0) * r, cy + sinf(a0) * r, cx + cosf(a1) * r, cy + sinf(a1) * r, c);
    }
}

void Ring(float cx, float cy, float r, float t, DWORD c, int seg) {
    for (int i = 0; i < seg; ++i) {
        float a0 = 6.2831853f * i / seg, a1 = 6.2831853f * (i + 1) / seg;
        float ox0 = cosf(a0) * r, oy0 = sinf(a0) * r, ox1 = cosf(a1) * r, oy1 = sinf(a1) * r;
        float k = (r - t) / r;
        Tri(cx + ox0, cy + oy0, cx + ox1, cy + oy1, cx + ox0 * k, cy + oy0 * k, c);
        Tri(cx + ox1, cy + oy1, cx + ox1 * k, cy + oy1 * k, cx + ox0 * k, cy + oy0 * k, c);
    }
}

int CreateTexture(int w, int h, TexFormat fmt, const void* data, size_t size) {
    if (w <= 0 || h <= 0 || !data) return 0;
    size_t need = fmt == TEX_ARGB8 ? size_t(w) * h * 4 : size_t((w + 3) / 4) * ((h + 3) / 4) * (fmt == TEX_DXT1 ? 8 : 16);
    if (size < need) return 0;
    Texture t{w, h, fmt, std::vector<BYTE>(static_cast<const BYTE*>(data), static_cast<const BYTE*>(data) + need), nullptr, false};
    g_textures.push_back(std::move(t));
    return int(g_textures.size());
}

IDirect3DTexture9* GameTexture(int id) { return g_texDevice ? DeviceTexture(g_texDevice, id) : nullptr; }

void TexQuad(int tex, const float x[4], const float y[4], const QuadUV uv[4], DWORD color, int mask, const QuadUV* uv2,
             bool additive) {
    static const QuadUV kNone[4] = {};
    if (!uv2) { uv2 = kNone; mask = 0; }
    Begin(tex, mask, additive);
    const int order[6] = {0, 1, 2, 0, 2, 3};
    for (int k : order) Push(x[k], y[k], color, uv[k].u, uv[k].v, uv2[k].u, uv2[k].v);
}

// U2's UI font (user 2026-11-22: "change the font ... to the U2 font"): FEng font chunk 0x30201 'FNTF' in U2's
// GLOBAL\GLOBALA.BUN (conduitmditc_tt21i: 128 glyphs, line 32), the same format MW's HUD font uses (mwfe.cpp), over
// the texture named like the font (hash CONDUITMDITC_TT21I, 256x256 DXT3) from the bundle's texture pack. Text is
// scaled so a capital stands 7 font pixels tall, as in the 5x8 font, whose metrics callers lay text out with.
namespace {
struct GameGlyph { int w, h, u, v, xo, yo, adv; bool ok; };
GameGlyph g_gg[256];
int g_gameFont = 0;
float g_ggW = 256, g_ggH = 256, g_capTop = 6, g_capH = 20;

uint32_t Rd(const BYTE* p) { return *reinterpret_cast<const uint32_t*>(p); }
uint32_t HashUp(const char* s) { uint32_t h = 0xFFFFFFFF; for (; *s; ++s) h = h * 33 + uint32_t(toupper(uint8_t(*s))); return h; }
// every chunk (containers have the top bit set), depth first
template <class F> void WalkChunks(const BYTE* p, size_t n, F&& f) {
    for (size_t o = 0; o + 8 <= n;) {
        const uint32_t id = Rd(p + o), len = Rd(p + o + 4);
        if (o + 8 + len > n) break;
        f(id, p + o + 8, size_t(len));
        if (id & 0x80000000) WalkChunks(p + o + 8, len, f);
        o += 8 + len;
    }
}

float GameTextScale(float px) { return px * 7.0f / g_capH; }

}  // namespace

bool LoadGameFont(const char* bundle) {
    FILE* f = fopen(bundle, "rb");
    if (!f) { Log("overlay: U2 font: %s not found, 5x8 font kept", bundle); return false; }
    std::vector<BYTE> d;
    fseek(f, 0, SEEK_END); d.resize(size_t(ftell(f))); fseek(f, 0, SEEK_SET);
    const bool read = fread(d.data(), 1, d.size(), f) == d.size();
    fclose(f);
    if (!read) return false;
    uint32_t texHash = 0;
    int count = 0;
    const BYTE *infos = nullptr, *formats = nullptr, *pixels = nullptr;
    size_t nInfos = 0, nFormats = 0, nPixels = 0;
    WalkChunks(d.data(), d.size(), [&](uint32_t id, const BYTE* p, size_t n) {
        if (id == 0x30201 && !count && n > 0x40) {
            texHash = HashUp(reinterpret_cast<const char*>(p));   // the font's name = its texture's name
            for (size_t o = 0; o + 0x80 <= n; o += 4) {
                if (memcmp(p + o, "FNTF", 4)) continue;
                const uint32_t glyphs = Rd(p + o + 0x14);
                for (uint32_t i = 0; i < glyphs && o + 0x80 + 16 * (i + 1) <= n; ++i) {
                    const BYTE* g = p + o + 0x80 + 16 * i;
                    const int code = *reinterpret_cast<const uint16_t*>(g);
                    if (code < 0 || code > 255) continue;
                    g_gg[code] = {g[2], g[3], *reinterpret_cast<const uint16_t*>(g + 4), *reinterpret_cast<const uint16_t*>(g + 6),
                                  int(int8_t(g[9])), int(g[10]), *reinterpret_cast<const uint16_t*>(g + 14), true};
                    ++count;
                }
                break;
            }
        }
        if (id == 0x33310004) { infos = p; nInfos = n / 0x7C; }
        if (id == 0x33310005) { formats = p; nFormats = n / 0x20; }
        if (id == 0x33320002) { pixels = p + 0x78; nPixels = n > 0x78 ? n - 0x78 : 0; }
    });
    for (size_t i = 0; count && infos && pixels && i < nInfos; ++i) {
        const BYTE* r = infos + i * 0x7C;
        if (Rd(r + 0x24) != texHash) continue;
        const uint32_t off = Rd(r + 0x30), size = Rd(r + 0x38);
        const int w = *reinterpret_cast<const uint16_t*>(r + 0x44), h = *reinterpret_cast<const uint16_t*>(r + 0x46);
        // B121 (GitHub issue 7): the D3D format is at +0x14 of U2's 0x33310005 record (MW: +0x18); read at +0x18, a
        // replaced font stored as DXT5 was decoded as U2's own DXT3 and every letter became noise. Without a format
        // record the info's compression byte +0x4A tells (0x22 DXT1, 0x24 DXT3, 0x26 DXT5). Any other format: 5x8 font.
        char fmt[5] = "?";
        if (formats && i < nFormats) memcpy(fmt, formats + i * 0x20 + 0x14, 4);
        else if (r[0x4A] == 0x22 || r[0x4A] == 0x24 || r[0x4A] == 0x26) sprintf_s(fmt, "DXT%d", (r[0x4A] - 0x20) / 2 * 2 - 1);
        const bool known = !strcmp(fmt, "DXT1") || !strcmp(fmt, "DXT3") || !strcmp(fmt, "DXT5");
        Log("overlay: U2 font texture %dx%d, format %s (0x%08X, info byte 0x%02X), %u bytes", w, h, known ? fmt : "not supported",
            Rd(reinterpret_cast<const BYTE*>(fmt)), r[0x4A], size);
        if (!known || size > nPixels || off > nPixels - size) break;
        g_gameFont = CreateTexture(w, h, fmt[3] == '1' ? TEX_DXT1 : fmt[3] == '5' ? TEX_DXT5 : TEX_DXT3, pixels + off, size);
        g_ggW = float(w); g_ggH = float(h);
        break;
    }
    if (g_gg['A'].ok && g_gg['A'].h > 0) { g_capTop = float(g_gg['A'].yo); g_capH = float(g_gg['A'].h); }
    Log("overlay: U2 font %s: %d glyphs, texture %s", bundle, count, g_gameFont ? "ok" : "missing (5x8 font kept)");
    return g_gameFont != 0;
}

namespace {

void GameText(float x, float y, float px, DWORD color, const char* s) {
    const float k = GameTextScale(px);
    for (const char* p = s; *p; ++p) {
        int ch = uint8_t(*p);
        if (!g_gg[ch].ok) ch = '?';
        const GameGlyph& g = g_gg[ch];
        if (g.w && g.h) {
            const float gx = x + g.xo * k, gy = y + (g.yo - g_capTop) * k;
            const float xs[4] = {gx, gx + g.w * k, gx + g.w * k, gx}, ys[4] = {gy, gy, gy + g.h * k, gy + g.h * k};
            const float u0 = g.u / g_ggW, v0 = g.v / g_ggH, u1 = (g.u + g.w) / g_ggW, v1 = (g.v + g.h) / g_ggH;
            const QuadUV uv[4] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
            TexQuad(g_gameFont, xs, ys, uv, color);
        }
        x += g.adv * k;
    }
}

}  // namespace

float TextWidth(const char* s, float px) {
    if (g_gameFont) {
        float w = 0;
        for (const char* p = s; *p; ++p) { const int ch = uint8_t(*p); w += float(g_gg[ch].ok ? g_gg[ch].adv : g_gg['?'].adv); }
        return w * GameTextScale(px);
    }
    return float(strlen(s)) * 6.0f * px - px;
}

void Text(float x, float y, float px, DWORD color, Align align, const char* s, bool shadow) {
    float w = TextWidth(s, px);
    if (align == CENTER) x -= w * 0.5f;
    else if (align == RIGHT) x -= w;
    if (shadow) Text(x + px * 0.6f, y + px * 0.6f, px, WithAlpha(0xFF000000, ((color >> 24) & 255) / 255.0f * 0.7f), LEFT, s, false);
    if (g_gameFont) { GameText(x, y, px, color, s); return; }
    for (const char* p = s; *p; ++p, x += 6.0f * px) {
        int ch = (unsigned char)*p;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch < 0x20 || ch > 0x5F) ch = '?';
        const unsigned char* g = kFont[ch - 0x20];
        for (int col = 0; col < 5; ++col) {
            // Merge vertical runs into one quad to keep the vertex count down.
            int row = 0;
            while (row < 8) {
                if (!(g[col] & (1 << row))) { ++row; continue; }
                int start = row;
                while (row < 8 && (g[col] & (1 << row))) ++row;
                Rect(x + col * px, y + start * px, px, (row - start) * px, color);
            }
        }
    }
}

void Textf(float x, float y, float px, DWORD color, Align align, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    Text(x, y, px, color, align, buf);
}

bool InstallPresentHook(IDirect3DDevice9* device, DrawCallback cb) {
    if (!device) return false;
    void** vtable = *reinterpret_cast<void***>(device);
    if (vtable[17] == reinterpret_cast<void*>(&HookedPresent)) { g_patchedVtable = vtable; return true; }
    // Not ours (first time, or something re-patched Present after a device reset): (re)install.
    if (g_patchedVtable) Log("overlay: Present slot was replaced, re-hooking");
    DWORD old;
    if (!VirtualProtect(&vtable[17], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) return false;
    g_origPresent = reinterpret_cast<PresentFn>(vtable[17]);
    g_callback = cb;
    vtable[17] = reinterpret_cast<void*>(&HookedPresent);
    VirtualProtect(&vtable[17], sizeof(void*), old, &old);
    g_patchedVtable = vtable;
    return true;
}

}  // namespace overlay
