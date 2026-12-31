// Most Wanted's interactive pursuit music, played from MW's own SOUND/PFDATA/MW_Music.mpf + .mus.
// The .mpf is EA PathFinder v5: a graph of music segments where each segment picks the next one by an
// intensity controller (0..127); MW's events jump between a theme's pursuit, cooldown and ending parts
// (see tools/gen_music.py and mw_music.h). Plays on its own waveOut stream.
#pragma once

namespace music {

bool Init(const char* pfdataDir, float volume);   // pfdataDir ends with a backslash
void Shutdown();
// B59: MW's PFEATrax runs the music: Begin = its switch to interactive pursuit music (0x4DF1F2); the mood machine
// (nativespeech, MW perp +0x20C) posts the "Event" codes (0x4F0770, table 0x8EE7E8) and the "Control" value; the
// .mpf's own events (conditions, branches, variables, callbacks) run here as PathFinder runs them.
void Begin();
void NewWorld();                // B125: a world load; PFEATrax is made anew and draws its theme (0x4F8830)
void PostCode(int code);        // PFEATrax "Event" code 0..20 (10..13 moods -> MPF 49..52, 14 escape 53, 15 busted 54, 17 start 28)
void Swap();                    // PFEATrax "Swap" (0x4DFC40): code 18 -> MPF event 30
void SetIntensity(int value);   // 0..127: "Control" (0x4DFB80), the PathFinder controller the branches read
bool TakePart(int& index);      // PartUpdate (0x4B6360 -> 0x4B6310): the new part's index in codes 0..8 (-1 none)
bool TakeInteractiveDone();     // PathFinder CALLBACK 2 (0x4B6440): "InteractiveDone"
bool Audible();                 // music volume x master > 0 (0x4AEBB0 gate of the mood update)
void End(bool busted, bool deferArrest = false); // 0x60AC20 codes 0xE / 0xF; optionally wait for U2's arrest playback
void ReleaseArrestEnd(const char* reason);
bool ArrestEndPending();
void Mute(bool muted);          // game window lost focus etc.
void Freeze(bool frozen);       // pause menu: the stream stops in place and resumes there (MW 0x4B9080 "PauseMenu")
bool Playing();
void ArmOutcomeCut();   // B59: cut the graph where the mood-resetting part starts (MW 0x4E7570), see music.cpp
// NF14: low-pass cutoff on the music (MW's Speedbreaker sweep); 65535 or more = off
void SetLowPass(float hz);
bool PreviewBusted(int theme); // isolated MW event54 (busted) target node, never a pursuit/outcome trigger
void StopPreview();
void Stop(const char* why);   // leave gameplay (garage / shop): fade out and drop the pursuit graph
bool PreviewActive();

}  // namespace music
