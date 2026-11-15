// EA MicroTalk (MT10:1) speech decoder for Most Wanted's cop chatter (SOUND\SPEECH\copspeech.big).
// Each clip is an EA SCHl stream (codec 4, mono 24 kHz): SCDl blocks of {u32 samples, u32 channel offset,
// u8 flag, frames}, frames are MicroTalk rev. 3 (a 0xEE prefix carries raw PCM). Decoder after Andrew
// D'Addesio's public-domain utkdecode (github.com/daddesio/utkencode).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace mtalk {

// Decodes one SCHl stream starting at p (avail bytes readable). Returns false if it isn't MicroTalk.
bool DecodeStream(const uint8_t* p, size_t avail, std::vector<int16_t>& out, int* sampleRate = nullptr);

}  // namespace mtalk
