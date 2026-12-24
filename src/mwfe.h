// A small player for Most Wanted's FEng HUD screens, so the mod can show MW's own pursuit HUD in U2.
//
// It loads, straight from the user's MW install: the screen package (objects, layout and animation scripts) from
// GLOBAL\InGameB.bun, the textures it names from MW's texture packs, and MW's HUD font. Objects are found and
// driven by the same name hashes MW's HUD code uses (speed.exe Hud_HeatMeter, Hud_PursuitBoard, ...).
#pragma once
#include <stdint.h>

namespace mwfe {

struct Obj;

// Loads a screen package from MW's GLOBAL\InGameB.bun (compressed or not) with its textures. mwDir: MW's install
// folder (ends with a backslash). Returns the package id, or -1; loading a package again returns its id.
int Load(const char* mwDir, const char* package);
bool Loaded();

Obj* Find(int package, uint32_t hash);
// Starts an animation script by name hash (MW: FEngSetScript); `restart` replays one already running.
void SetScript(Obj* o, uint32_t script, bool restart = true);
bool IsScript(Obj* o, uint32_t script);
bool HasScript(Obj* o, uint32_t script);
bool ScriptDone(Obj* o);   // the current script has played out (looping ones never do)
// Swaps an image's texture for another one already loaded (by name, without extension).
void SetTexture(Obj* o, const char* name);
// NF21: a text object drawn in U2's font (MW's animation kept) with colours for its first line and the rest; 0 = MW's.
void SetGameFont(Obj* o, unsigned long line1, unsigned long rest);
// An already loaded MW texture by name (without extension), for drawing it directly; 0 if not loaded.
int TextureId(const char* name);
// Loads a texture no screen names (e.g. MINIMAP_ICON_COPCAR) from MW's packs; returns its id or 0.
int LoadTexture(const char* mwDir, const char* name);
// NF21: loads a texture enlarged `factor` times (bicubic, crisp alpha edge), found later as "<name>_UPSCALED".
int LoadTextureUpscaled(const char* mwDir, const char* name, int factor);
// NF25: MW's icons shipped with the mod (tools/make_icon_pack.py), for players without MW; returns how many loaded.
// Persuit_Icon is also loaded enlarged, as LoadTextureUpscaled does. Textures already loaded are kept.
int LoadIconPack(const char* path);
// GitHub issue 4 (mod option, not MW): while on, MW's orange family is drawn in U2's lime at the same brightness; reds,
// blues, whites and greys stay. evadeBlue: MW's evade green is drawn in the custom HUD's blue as well (the BUSTED / EVADE
// bar; user 2026-12-24).
void SetU2Colours(bool on, bool evadeBlue = false);
unsigned long U2Colour(unsigned long argb);   // the same change for a colour drawn outside mwfe
// MW's localised strings (LANGUAGES\<language>.bin), by name hash; '^' in them is a line break.
bool LoadStrings(const char* mwDir, const char* language);
const char* Str(uint32_t hash, const char* fallback = "");
void Show(Obj* o);
void Hide(Obj* o);
// Prints into a string object, or into every string object below a group (MW: FEPrintf).
void Printf(Obj* o, const char* fmt, ...);
// Object data, as MW's code reaches it: centre position, size and the multi-image mask rotation (degrees).
void GetPos(Obj* o, float& x, float& y);
void SetPos(Obj* o, float x, float y);
void GetSize(Obj* o, float& w, float& h);
void SetSize(Obj* o, float w, float h);
void SetMaskRotation(Obj* o, float degrees);
// A multi-image's first mask UV rectangle, bottom-right corner (MW 0x524C00 -> 0x5B3630, mask index 0).
void SetMaskBR(Obj* o, float u, float v);
// Turns an object about the screen's z axis (MW 0x514E20: degrees x 0x89551C into the rotation quaternion).
void SetRotationZ(Obj* o, float degrees);

void Update(float dt);
// Script events addressed to the game go here (MW 0x5C1460: FFFFFFFB = the screen's sound handler, vtable +0x1C;
// FFFFFFFF = its NotificationMessage, vtable +0x18).
void SetEventSink(void (*sink)(int package, uint32_t msg, uint32_t target));
// A screen off screen runs no scripts and gets no events (MW runs only the screens it has pushed). Packages start active.
void SetActive(int package, bool on);
// Replays every object's INIT script (a screen shown again starts from the top).
void Restart(int package);
// Plays a script on every object of the package that has it (MW broadcasts APPEAR when a screen opens).
void PlayAll(int package, uint32_t script);
// FEng messages: delivers `msg` to `target` (or every object of the screen) and runs their responders, e.g. a button
// gaining focus highlights itself and tells its label to highlight too.
void Send(int package, uint32_t msg, Obj* target = nullptr, int depth = 0);
// Draws a whole screen package (every top-level object) with one anchor.
void DrawPackage(int package, int anchor);
// Draws the subtrees under `roots` mapped from MW's 640x480 screen to the back buffer: height-scaled, with each
// root anchored to the left edge, the centre or the right edge (-1, 0, 1), and moved down by yOffsets (MW units).
void Draw(Obj* const* roots, const int* anchors, const float* yOffsets, int count);
// Draws subtrees placed so that MW screen point (pivotX, pivotY) lands on screen pixel (screenX, screenY), scaled by
// `scale` on top of the usual height scaling (used to wrap MW's heat meter around U2's own minimap).
// mirrorX: flipped left to right about the pivot.
void DrawPlaced(Obj* const* roots, int count, float pivotX, float pivotY, float screenX, float screenY, float scale, bool mirrorX = false);

// Diagnostics: the object's script, time, visibility, colour (R,G,B,A), position and size.
void Describe(Obj* o, char* buf, size_t n);
Obj* Parent(Obj* o);

// FEng name hash (bStringHash), as MW uses for objects and scripts.
uint32_t Hash(const char* s);

}  // namespace mwfe
