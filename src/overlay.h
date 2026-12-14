// Minimal immediate-mode 2D overlay drawn from a hooked IDirect3DDevice9::Present.
#pragma once
#include <windows.h>
#include <d3d9.h>

namespace overlay {

enum Align { LEFT, CENTER, RIGHT };

inline DWORD RGBA(int r, int g, int b, int a = 255) {
    return (DWORD(a & 255) << 24) | (DWORD(r & 255) << 16) | (DWORD(g & 255) << 8) | DWORD(b & 255);
}
inline DWORD WithAlpha(DWORD c, float a) {
    int ai = int(((c >> 24) & 255) * (a < 0 ? 0 : a > 1 ? 1 : a));
    return (c & 0x00FFFFFF) | (DWORD(ai) << 24);
}

// Saves the next presented frame as a 32-bit BMP (works with the window off-screen).
void RequestShot(const char* path);

// Frame metrics, valid inside the draw callback.
float Width();
float Height();
float UiScale();  // Height() / 720

void Rect(float x, float y, float w, float h, DWORD color);
void Frame(float x, float y, float w, float h, float t, DWORD color);
void Tri(float x0, float y0, float x1, float y1, float x2, float y2, DWORD color);
void Disc(float cx, float cy, float r, DWORD color, int segments = 32);
void Ring(float cx, float cy, float r, float t, DWORD color, int segments = 48);
// Text in U2's UI font once LoadGameFont has read it (else a 5x8 bitmap font, lowercase drawn as uppercase); `px` is
// the size of one 5x8 font pixel: a capital stands 7 px tall in either.
bool LoadGameFont(const char* bundle);   // U2's GLOBAL\GLOBALA.BUN (FEng font chunk 0x30201 + its texture)
float TextWidth(const char* s, float px);
void Text(float x, float y, float px, DWORD color, Align align, const char* s, bool shadow = true);
void Textf(float x, float y, float px, DWORD color, Align align, const char* fmt, ...);

// Textures (created on the device when first drawn, D3DPOOL_MANAGED so they survive a reset). `data` is the top
// mip level: A8R8G8B8 rows, or DXT blocks. Returns an id > 0, or 0 on bad input.
enum TexFormat { TEX_ARGB8, TEX_DXT1, TEX_DXT3, TEX_DXT5 };
int CreateTexture(int w, int h, TexFormat fmt, const void* data, size_t size);
// The texture as created on the game's device (once the overlay has drawn on it), for handing to the game's own
// renderer (NF9 mirror); nullptr before that or on bad input.
IDirect3DTexture9* GameTexture(int id);
// A textured quad: corners in screen pixels (top-left, top-right, bottom-right, bottom-left) with their texture
// coordinates, tinted by `color`. `mask` (optional) multiplies the alpha by a second texture at `uv2`.
struct QuadUV { float u, v; };
void TexQuad(int tex, const float x[4], const float y[4], const QuadUV uv[4], DWORD color, int mask = 0,
             const QuadUV* uv2 = nullptr, bool additive = false);

// World-space triangles (NF11 breaker models), drawn before the 2D layer with depth test/write against the depth
// buffer bound at Present. view / proj: D3D row-vector matrices (v * M) set for the frame with SetWorldView.
void SetWorldView(const float view[16], const float proj[16]);
void WorldTri(const float a[3], const float b[3], const float c[3], DWORD color);
// A textured world triangle (tex from CreateTexture, wrapped UVs, modulated by the per-vertex colours).
void WorldTriTex(int tex, const float a[3], const float b[3], const float c[3], const float uv[6], const DWORD color[3]);
// The same, blended after the opaque world triangles (depth test, no depth write): MW effects. blendType = the MW texture's
// AlphaBlendType: 1 blend, 2 additive; 3 = blend through MW's particle shader (colour and alpha x2, IDI_PARTICLES_FX).
void WorldTriBlend(int tex, const float a[3], const float b[3], const float c[3], const float uv[6], const DWORD color[3],
                   int blendType = 1);

using DrawCallback = void (*)();
bool RenderWorldInScene(IDirect3DDevice9* dev, DrawCallback cb, IDirect3DSurface9* depth);   // world triangles only, inside U2's scene, depth bound
// Patches the device's Present slot. Safe to call every frame; does work once per device vtable.
bool InstallPresentHook(IDirect3DDevice9* device, DrawCallback cb);

}  // namespace overlay
