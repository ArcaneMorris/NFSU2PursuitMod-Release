// Diagnostics: hardware write breakpoints (debug registers) on up to four addresses on the game's main
// thread, recording which instructions write them. Used to find the U2 code that moves traffic cars.
#include <windows.h>
#include <stdio.h>
#include <intrin.h>
#include "watch.h"

void Log(const char* fmt, ...);
extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace watch {
namespace {

struct Hit { DWORD eip, caller, caller2; int slot; LONG count; };
Hit g_hits[64];
int g_numHits = 0;
DWORD g_mainThread = 0;
void* g_addrs[4] = {};
int g_numAddrs = 0;
bool g_armed = false;
double g_until = 0;
PVOID g_veh = nullptr;
DWORD g_selfLo = 0, g_selfHi = 0;

LONG CALLBACK Handler(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    DWORD dr6 = c->Dr6;
    if (!(dr6 & 0xF)) return EXCEPTION_CONTINUE_SEARCH;
    int slot = (dr6 & 1) ? 0 : (dr6 & 2) ? 1 : (dr6 & 4) ? 2 : 3;
    DWORD eip = c->Eip;
    if (eip < g_selfLo || eip >= g_selfHi) {
        DWORD caller = 0, caller2 = 0;
        __try {
            caller = *reinterpret_cast<DWORD*>(c->Esp);
            caller2 = *reinterpret_cast<DWORD*>(c->Ebp + 4);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        int i = 0;
        for (; i < g_numHits; ++i) if (g_hits[i].eip == eip && g_hits[i].slot == slot) break;
        if (i == g_numHits && g_numHits < 64) g_hits[g_numHits++] = {eip, caller, caller2, slot, 0};
        if (i < g_numHits) g_hits[i].count++;
    }
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

DWORD WINAPI SetRegs(LPVOID arm) {
    HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, g_mainThread);
    if (!t) return 0;
    SuspendThread(t);
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(t, &ctx)) {
        DWORD dr7 = 0;
        DWORD* drs[4] = {&ctx.Dr0, &ctx.Dr1, &ctx.Dr2, &ctx.Dr3};
        for (int i = 0; i < 4; ++i) {
            *drs[i] = arm && i < g_numAddrs ? reinterpret_cast<DWORD>(g_addrs[i]) : 0;
            if (arm && i < g_numAddrs) dr7 |= (1u << (i * 2)) | (1u << (16 + i * 4)) | (3u << (18 + i * 4));   // enable, write, 4 bytes
        }
        ctx.Dr7 = dr7;
        ctx.Dr6 = 0;
        SetThreadContext(t, &ctx);
    }
    ResumeThread(t);
    CloseHandle(t);
    return 0;
}

void Apply(bool arm) {
    HANDLE h = CreateThread(nullptr, 0, SetRegs, reinterpret_cast<LPVOID>(arm ? 1 : 0), 0, nullptr);
    if (h) CloseHandle(h);   // runs while the main thread carries on; it suspends it briefly
}

}  // namespace

void SetMainThread() { g_mainThread = GetCurrentThreadId(); }

bool Arm(void* const* addrs, int n, double now, double seconds, const char* what) {
    if (g_armed || !g_mainThread) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<BYTE*>(&__ImageBase) + __ImageBase.e_lfanew);
    g_selfLo = reinterpret_cast<DWORD>(&__ImageBase);
    g_selfHi = g_selfLo + nt->OptionalHeader.SizeOfImage;
    if (!g_veh) g_veh = AddVectoredExceptionHandler(1, Handler);
    g_numAddrs = n > 4 ? 4 : n;
    for (int i = 0; i < g_numAddrs; ++i) g_addrs[i] = addrs[i];
    g_numHits = 0;
    g_armed = true;
    g_until = now + seconds;
    Apply(true);
    Log("watch: armed %d address(es) for %.0f s (%s)", g_numAddrs, seconds, what);
    return true;
}

void Tick(double now) {
    if (!g_armed || now < g_until) return;
    g_armed = false;
    Apply(false);
    Log("watch: %d writer(s)", g_numHits);
    for (int i = 0; i < g_numHits; ++i)
        Log("watch:   slot %d eip %08X x%ld  [esp] %08X  [ebp+4] %08X", g_hits[i].slot, g_hits[i].eip, g_hits[i].count, g_hits[i].caller,
            g_hits[i].caller2);
}

}  // namespace watch

namespace models {
namespace {
constexpr DWORD kModelList = 0x82DBC0;   // eModel list head: +0 next, +4 prev; model +8 hash, +0xC solid
struct Seen { DWORD hash, caller; };
Seen g_seen[8192];
int g_count = 0;
DWORD g_orig = 0;
}  // namespace

unsigned long* InitOriginal() { return &g_orig; }

void __fastcall InitHook(void* model, void* edx, unsigned long hash) {
    DWORD caller = DWORD(_ReturnAddress());
    if (hash) {
        DWORD i = hash & 8191;
        for (int n = 0; n < 8192 && g_seen[i].hash && g_seen[i].hash != hash; ++n) i = (i + 1) & 8191;
        if (!g_seen[i].hash && g_count < 8000) { g_seen[i] = {hash, caller}; ++g_count; }
    }
    reinterpret_cast<void(__fastcall*)(void*, void*, unsigned long)>(g_orig)(model, edx, hash);
}

void Dump(const char* path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "w") || !f) return;
    for (auto& s : g_seen) if (s.hash) fprintf(f, "init %08lX from %06lX\n", s.hash, s.caller);
    __try {
        BYTE* head = reinterpret_cast<BYTE*>(kModelList);
        int n = 0;
        for (BYTE* m = *reinterpret_cast<BYTE**>(head); m && m != head && n < 20000; m = *reinterpret_cast<BYTE**>(m), ++n)
            if (!*reinterpret_cast<DWORD*>(m + 0xC)) fprintf(f, "nosolid %08lX\n", *reinterpret_cast<DWORD*>(m + 8));
    } __except (EXCEPTION_EXECUTE_HANDLER) { fprintf(f, "list walk failed\n"); }
    fclose(f);
}

}  // namespace models
