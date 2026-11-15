// Offline check of mwfe's texture loading (overlay stubbed): fetex <MW dir\> <texture>...
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <initializer_list>
#include "../../src/mwfe.h"
#include "../../src/overlay.h"
void Log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); printf("\n"); }
namespace overlay {
static int n = 0;
float Width() { return 1920; } float Height() { return 1080; } float UiScale() { return 1.5f; }
void Rect(float, float, float, float, DWORD) {}
int CreateTexture(int w, int h, TexFormat fmt, const void*, size_t size) { printf("  CreateTexture %dx%d fmt %d size %zu\n", w, h, int(fmt), size); return ++n; }
void TexQuad(int, const float*, const float*, const QuadUV*, DWORD, int, const QuadUV*, bool) {}
}
int main(int argc, char** argv) {
    const char* pk[] = {"HUD_SingleRace.fng", "BUSTED_OVERLAY.fng", "PostRace_Pursuit.fng", "Infractions.fng"};
    for (const char* p : pk) printf("%s -> %d\n", p, mwfe::Load(argv[1], p));
    for (int i = 2; i < argc; ++i) printf("%s -> %d\n", argv[i], mwfe::LoadTexture(argv[1], argv[i]));
}
