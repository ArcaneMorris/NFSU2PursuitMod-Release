// Police sirens on their own waveOut stream (the game's audio is left untouched): Most Wanted's four cop car sound
// states (CSTATEMGR_CopCar), each a CARSFX_Siren voice running MW's COP_SIREN AEMS module (the SIREN class program of
// SOUND/IG_GLOBAL/SIREN_MB.abk, ported node by node in siren.cpp) on MW's siren loops (extracted next to the mod by
// tools/ea_audio.py siren; a synthesized siren without them). pursuit.cpp runs MW's siren state machines and attaches
// the voices; mwmix::SirenMix gives each voice's volume, pitch and azimuth.
#pragma once

namespace siren {

// Sound::SirenState (nfsmw EAXSoundTypes.h): the Csis::SIREN TYPE a voice plays; OFF = no Csis::SIREN (voice deleted)
enum Type { OFF = -1, WAIL = 0, YELP = 1, SCREAM = 2, DIE = 3 };
constexpr int kVoices = 4;

bool Start(float masterVolume, const char* soundDir);  // volume 0..1; soundDir ends with a backslash
void Stop();
// One voice's Csis::SIREN member data for this frame: type = TYPE (OFF deletes the instance), vol = VOL (DMX_VOL,
// 0..0x7FFF), pitchOffs = PITCH_OFFS (DMX_PITCH - 0x1000), distance = DISTANCE (DistanceToView x 12.8, 0..0x400),
// pan = PAN (DMX_AZIM, 0..0xFFFF).
void SetVoice(int i, int type, int vol, int pitchOffs, int distance, int pan);
// Once per frame after SetVoice: runs the module on MW's audio tick (20 ms) for the elapsed time.
void Update(float dtSeconds);
void Mute(bool mute);   // the game unfocused or paused: output silent, the voices kept

}  // namespace siren
