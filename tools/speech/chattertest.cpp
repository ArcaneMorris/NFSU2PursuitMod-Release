// Offline check of src/chatter.cpp: fires every event and logs what plays.
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include "../../src/chatter.h"
void Log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); printf("\n"); fflush(stdout); }
int main(int argc, char** argv) {
    if (!chatter::Init(argv[1], 0.0f)) return 1;   // volume 0: silent test
    for (int e = 0; e < chatter::EVENT_COUNT; ++e) {
        DWORD t = GetTickCount();
        bool ok = chatter::Say(chatter::Event(e), e == chatter::HEAT_UP ? 4 : 0);
        Sleep(50);
        while (chatter::Busy() && GetTickCount() - t < 20000) Sleep(20);
        printf("event %d said %d, %.1fs\n", e, ok, (GetTickCount() - t) / 1000.0);
        Sleep(2600);
    }
    chatter::Shutdown();
}
