// Diagnostics: hardware write breakpoints on the game's main thread (see watch.cpp).
#pragma once

namespace watch {

void SetMainThread();   // call from the game's main thread
bool Arm(void* const* addrs, int n, double now, double seconds, const char* what);
void Tick(double now);  // disarms and logs the writers once the time is up

}  // namespace watch

namespace models {

// Diagnostics ([Test] LogModels): every model hash U2 asks eModel::Init (0x493600) for, with its caller, and
// the models still without a solid, written to scripts\models.log (reverse the hashes offline).
unsigned long* InitOriginal();
void __fastcall InitHook(void* model, void* edx, unsigned long hash);
void Dump(const char* path);

}  // namespace models
