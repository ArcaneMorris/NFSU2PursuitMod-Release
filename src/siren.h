// Police siren on its own waveOut stream (the game's audio is left untouched). Plays Most Wanted's
// own siren loops when they have been extracted next to the mod, otherwise a synthesized siren.
#pragma once

namespace siren {

bool Start(float masterVolume, const char* soundDir);  // volume 0..1; soundDir ends with a backslash
void Stop();
// loudness 0..1 (driven by the nearest cop's distance); yelp = fast sweep used at close range
void Set(float loudness, bool yelp);

}  // namespace siren
