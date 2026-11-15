// MW's dynamic mixer pieces the mod ports (NF3 / NF14): NFSMixShape (curve and dB <-> Q15 conversions, tables from
// speed.exe via tools/gen_mixshape.py), the player car's "Car Pos" 3D roll-off and MAPOUTPUT's event controls driven
// by mixer inputs 1 (SFX_Common: the pursuit-start camera's MMiscSound(1)) and 8 (SFXCTL_MasterVol: Speedbreaker),
// applied to U2's own volume sliders (TECHNICAL_REFERENCE §7.7 NF3 mix / §7.18).
#pragma once

namespace mwmix {

// NFSMixShape (MW decompilation NFSMixShape.cpp; tables at speed.exe 0x8F03E8 / 0x8F0D50 / 0x8F1550)
int Q15FromHundredthsDb(int hundredthsDb);
int HundredthsDbFromQ15(int q15);
int ShapeDownOneMinEqPwr(int q15Ratio);   // eMIXTABLEID 4, SHAPE_DWN_ONE_MIN_EQPWR, Q15 out

// MMiscSound(1) from the pursuit-start camera: SFX_Common::MsgPlayMiscSound -> SetDMIX_Input(1, 0x7FFF).
void TriggerUves();
// NF16: the player's U2 Sound Effects Volume (0..1), the saved value while this module scales U2's slider.
float PlayerSfxVolume();
// From the pursuit-start camera every frame it runs: `shot` = MW's camera is on screen, `camToCar` = 2-D camera-to-
// player-car distance (m) for "Car Pos".
void SetShot(bool shot, float camToCar);
// Every frame in a world (dllmain, after speedbreaker::Tick): input 8 = Speedbreaker on (SFXCTL_MasterVol::
// UpdateParams: SND_PURSUITBREAKER), then the event envelopes and U2's sliders. `paused`: a pause that isn't the
// pursuit-start camera's own hold (U2's pause menu can show and save the sliders): sliders restored, envelopes held.
void Update(bool inWorld, bool pursuitBreaker, float realDt, bool paused = false);
void Restore();   // U2's sliders back to their own values (envelopes keep running)
void Reset();     // Restore + every envelope idle (world exit, mod off)

}  // namespace mwmix
