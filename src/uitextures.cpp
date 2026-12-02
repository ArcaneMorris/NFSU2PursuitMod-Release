// NF22 (user 2026-12-02: "upscale the minimap, map, and other elements of the UI and HUD"; upscaler picked by the
// user: Real-ESRGAN). U2 makes a texture's D3D texture in 0x5CE170 (ecx = TextureInfo: +0 platform info whose +0x18
// holds the IDirect3DTexture9, +0x24 name hash, +0x44 / +0x46 width / height, +0x4E mip levels): CreateTexture
// (managed pool), then a copy of each level. After U2's own creation, a texture with a file
// scripts\NFSU2UI\<hash:08X>.dds (DXT5, full mip chain, x4 or x2 of U2's size; tools/ui_upscale.py) gets that one
// instead and U2's is released. The TextureInfo keeps U2's size: menus, HUD and map address textures in 0..1 units,
// so only the sharpness changes.
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <string.h>
#include <unordered_set>
#include <vector>
#include "uitextures.h"
#include "game.h"

void Log(const char* fmt, ...);

namespace uitextures {
namespace {
DWORD g_orig = 0;
char g_dir[MAX_PATH];
std::unordered_set<DWORD> g_have;
int g_swapped = 0;

IDirect3DTexture9* Load(DWORD hash) {
    char path[MAX_PATH];
    sprintf_s(path, "%s%08X.dds", g_dir, hash);
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") || !f) return nullptr;
    std::vector<BYTE> d;
    fseek(f, 0, SEEK_END);
    d.resize(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    const bool ok = fread(d.data(), 1, d.size(), f) == d.size();
    fclose(f);
    if (!ok || d.size() < 128 || memcmp(d.data(), "DDS ", 4) || memcmp(d.data() + 84, "DXT5", 4)) return nullptr;
    const UINT h = *reinterpret_cast<const DWORD*>(&d[12]), w = *reinterpret_cast<const DWORD*>(&d[16]);
    UINT levels = *reinterpret_cast<const DWORD*>(&d[28]);
    if (!levels) levels = 1;
    IDirect3DDevice9* dev = *reinterpret_cast<IDirect3DDevice9**>(game::kD3DDevice);
    IDirect3DTexture9* t = nullptr;
    if (!dev || FAILED(dev->CreateTexture(w, h, levels, 0, D3DFMT_DXT5, D3DPOOL_MANAGED, &t, nullptr)) || !t) return nullptr;
    size_t at = 128;
    for (UINT l = 0; l < levels; ++l) {
        const UINT lw = (w >> l) ? (w >> l) : 1u, lh = (h >> l) ? (h >> l) : 1u, bw = (lw + 3) / 4, bh = (lh + 3) / 4;
        const size_t row = size_t(bw) * 16;
        if (at + row * bh > d.size()) { t->Release(); return nullptr; }
        D3DLOCKED_RECT r;
        if (FAILED(t->LockRect(l, &r, nullptr, 0))) { t->Release(); return nullptr; }
        for (UINT y = 0; y < bh; ++y) memcpy(static_cast<BYTE*>(r.pBits) + size_t(y) * r.Pitch, &d[at + y * row], row);
        t->UnlockRect(l);
        at += row * bh;
    }
    return t;
}
}  // namespace

unsigned long* CreateOriginal() { return &g_orig; }

void Init(const char* modDir) {
    sprintf_s(g_dir, "%sNFSU2UI\\", modDir);
    char pat[MAX_PATH];
    sprintf_s(pat, "%s*.dds", g_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            DWORD v = 0;
            if (sscanf_s(fd.cFileName, "%8lx.dds", &v) == 1) g_have.insert(v);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    Log("NF22 UI textures: %u upscaled textures in %s", unsigned(g_have.size()), g_dir);
}

void __fastcall CreateHook(unsigned char* info) {
    reinterpret_cast<void(__fastcall*)(unsigned char*)>(g_orig)(info);
    __try {
        BYTE* plat = *reinterpret_cast<BYTE**>(info);
        if (!plat || g_have.empty()) return;
        const DWORD hash = *reinterpret_cast<DWORD*>(info + 0x24);
        IDirect3DTexture9** slot = reinterpret_cast<IDirect3DTexture9**>(plat + 0x18);
        if (!*slot || !g_have.count(hash)) return;
        if (IDirect3DTexture9* t = Load(hash)) {
            (*slot)->Release();
            *slot = t;
            if (++g_swapped <= 3 || g_swapped % 100 == 0)
                Log("NF22 UI textures: %08X (%dx%d) upscaled (%d so far)", hash, *reinterpret_cast<short*>(info + 0x44),
                    *reinterpret_cast<short*>(info + 0x46), g_swapped);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
}  // namespace uitextures
