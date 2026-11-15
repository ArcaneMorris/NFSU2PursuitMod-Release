// Most Wanted's police radio chatter, played from MW's own SOUND\SPEECH\copspeech.big (MicroTalk clips, see
// mtalk.h). copspeech.idx lists 579 banks (record i at 0x58 + 16*i, big-file offset at +12); each bank holds
// one kind of line spoken by several officers/dispatchers, so an event plays a random clip of its banks.
// Which bank carries which line was worked out by transcribing a clip of every bank (tools/speech).
// Plays on its own waveOut stream with a short squelch before and after each transmission.
#pragma once
#include <utility>
#include <vector>

namespace chatter {

// Every pursuit line but the evade call is MW's own speech now (nativespeech, P9): its DispTimeExpired isn't reached in
// U2 (MW says it only when the pursuit object goes without the controller reset 0x71CB10).
enum Event {
    EVADED,           // search called off
    EVENT_COUNT
};

// mwDir ends with a backslash. Returns false if MW's speech files are missing.
bool Init(const char* mwDir, float volume);
void Shutdown();
// Queues the event's line unless something more important is playing; returns true if it will play.
bool Say(Event e, int tag = 0);   // tag: a clip tag (no remaining event's clips carry one)
void StopAll();          // pursuit over before the queue drained
void Mute(bool muted);   // game paused / window in the background
void DrainWhenMuted(bool on);   // hidden tests only: while muted the stream keeps running silently
bool Busy();             // a transmission is playing or queued
// P9: plays a native MW sentence (IDX bank, sample) chosen by speechseq when the radio is idle; false when busy.
bool SayNative(const std::vector<std::pair<int, int>>& clips);
unsigned LastEndTick();  // GetTickCount() when the last transmission finished
bool Preview(Event e, int tag = 0); // isolated idle-world request; never calls gameplay event logic
void StopPreview();                 // cancels only preview software buffers; device tail <=200ms
bool PreviewActive();

}  // namespace chatter
