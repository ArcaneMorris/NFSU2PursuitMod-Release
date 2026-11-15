// MW's sim task rates for code the mod runs once per drawn frame (U2 adaptation: U2 has no MW sim tick).
// MW (nfsmw Sim/Simulation.cpp): SimSystem::UpdateFrame runs every 1/60 s sim tick; SimTask::Run gives a
// TASK_FRAME_VARIABLE task `rate` per tick that saw a new render frame and runs it once the sum reaches 1. So a task of
// rate r runs at most 60 r times a second and at most once per drawn frame (B76). Examples: LocalPlayer's HUD task 1.0
// (LocalPlayer.cpp:64, 60 Hz), AIPursuit's simulate task 0.25 (AIPursuit.cpp:594, 15 Hz).
// Kept here with real time; the backlog is capped at one run, as MW's render-frame gate drops the rest.
#pragma once
#include <windows.h>
#include <algorithm>

struct SimTick {
    double owed = -1.0;
    LARGE_INTEGER last{};
    // Call once per drawn frame; true when MW's task of this rate (runs per second) would run on this frame.
    bool Step(double perSecond) {
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        const double period = 1.0 / perSecond;
        if (owed < 0.0) { owed = period; last = now; }
        owed += double(now.QuadPart - last.QuadPart) / double(freq.QuadPart);
        last = now;
        if (owed < period) return false;
        owed = std::min(owed - period, period);
        return true;
    }
};
