#pragma once
// NF22: AI-upscaled copies of U2's HUD, menu and map textures (tools/ui_upscale.py -> scripts\NFSU2UI\<hash>.dds),
// swapped in when U2 creates each texture's D3D texture (0x5CE170). [HUD] UpscaledUI = 0 keeps U2's own.
namespace uitextures {
void Init(const char* modDir);            // lists scripts\NFSU2UI\*.dds
void __fastcall CreateHook(unsigned char* info);
unsigned long* CreateOriginal();
}
