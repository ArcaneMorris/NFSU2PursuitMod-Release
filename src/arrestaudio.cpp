// B47: MW's arrest scene audio. MW (nfsmw NISActivity::UpdatePreloading -> EAXSound::QueueNISStream ->
// SFXObj_NISStream::QueueNISStream) queues one NISAudio stream per NIS. Arrest scenes are entries 36-63 of the NIS map
// (GenerateNISAnimHashMap, MW 0x4DFFxx-0x4E06xx), so they take the End branch: Csis::NIS_Select_End(scene, Track00,
// Section_Complete) -> QueStream(STRM_NIS_BUSTED), DMIX input 7 = 0x7FFF, pathfinder NIS flag 0x200. StartNIS plays it
// when the scene starts; NISFinished -> NISActivityDone sets DMIX inputs 6/7 to 0 when it ends. Arrest NIS cannot be
// skipped in MW (NISActivity.cpp:822); the mod's skip stops it, as MW's StopStream purge does for a non-start NIS.
// Scene values (MW's NIS map init, speed.exe): M01 1, M04 2, M06 4 (0x4DFF.. stores), M14 8, M16 0x10, M19 0x20 (edi
// from 0x4DFF01), M23 0x40 (esi, 0x4DFF25), F02 0x80, F06 0x100, F07 0x200, F14 0x400, F23 0x800, F18 0x4000 (ebp,
// 0x4DFFD5), M07 0x8000 (ebx, 0x4E0085); the "b" variants use the same value.
// Data: NISAudio.csi NIS_Select_End = 0x4888 -> NISAudio.idx bank id 0x4023 (3 parameters, 32 rows); a row is a BE16
// offset in 2048-byte units from the bank's base (every row lands on an SCHl header; the SoundFX bank 0x400E uses 512)
// and the bit ordinals of scene / track / section. No rows for M07, F14, F23: those scenes have no stream.
// U2 adaptations: decoded once when the scene loads and played on an owned waveOut (MW's NIS stream channel is outside
// U2's mixer), 6 channels mixed to stereo (ear2::Downmix6), at the configured MW music volume x U2 Master Volume as the
// stand-in for MW's NIS mix (as NF3's intro stream does); stopped outright at the scene's end where MW zeroes DMIX 7.
#include "arrestaudio.h"
#include "cue.h"
#include "ea_r2.h"
#include "testsession.h"
#include <stdio.h>
#include <string.h>
#include <string>
void Log(const char* fmt, ...);
namespace arrestaudio {
namespace {
char g_mwDir[MAX_PATH] = "";
float g_volume = 1;
OwnedCue g_cue;
std::string g_loaded;   // scene the decoded stream belongs to

int SceneBit(const char* name) {   // MW Type_NIS_Scene_End bit ordinal (values above)
    static const struct { const char* n; int bit; } k[] = {
        {"M01", 0}, {"M04", 1}, {"M06", 2}, {"M14", 3}, {"M16", 4}, {"M19", 5}, {"M23", 6}, {"F02", 7},
        {"F06", 8}, {"F07", 9}, {"F14", 10}, {"F23", 11}, {"F18", 14}, {"M07", 15}};
    if (_strnicmp(name, "Arrest", 6)) return -1;
    for (const auto& e : k) if (!_strnicmp(name + 6, e.n, 3) && (!name[9] || !_stricmp(name + 9, "b"))) return e.bit;
    return -1;
}

bool ReadAll(const char* path, std::vector<uint8_t>& d) {
    FILE* f = nullptr; if (fopen_s(&f, path, "rb") || !f) return false;
    fseek(f, 0, SEEK_END); const long n = ftell(f); rewind(f);
    if (n < 0 || n > 65536) { fclose(f); return false; }
    d.resize(size_t(n)); const bool ok = fread(d.data(), 1, d.size(), f) == d.size(); fclose(f); return ok;
}

// NIS_Select_End(scene, Type_NIS_Track_Track00 (bit 13), Type_NIS_Section_Complete (bit 0)) -> NISAudio.big offset.
bool FindRow(int sceneBit, uint32_t& offset) {
    char path[MAX_PATH]; sprintf_s(path, "%sSOUND\\STREAMS\\NISAudio.idx", g_mwDir);
    std::vector<uint8_t> idx; if (!ReadAll(path, idx) || idx.size() < 0x58) return false;
    const uint32_t count = ear2::U32(&idx[4]);
    if (count > 64 || 0x58 + size_t(count) * 16 > idx.size()) return false;
    int matches = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = &idx[0x58 + 16 * i];
        const uint32_t size = ear2::U32(e + 4), at = ear2::U32(e + 8), base = ear2::U32(e + 12);
        if (at > idx.size() || size > idx.size() - at || size < 12) return false;
        const uint8_t* bank = &idx[at];
        if (bank[0] != 0x23 || bank[1] != 0x40 || bank[4] != 3) continue;   // NIS_Select_End, three parameters
        const unsigned rows = bank[5]; if (12 + rows * 5u > size) return false;
        for (unsigned k = 0; k < rows; ++k) {
            const uint8_t* r = bank + 12 + 5 * k;
            if (r[2] == sceneBit && r[3] == 13 && r[4] == 0) { offset = base + (uint32_t(r[0]) << 8 | r[1]) * 2048u; ++matches; }
        }
    }
    return matches == 1;
}
}

void Init(const char* mwDir, float volume) {
    strcpy_s(g_mwDir, mwDir ? mwDir : "");
    g_volume = std::max(0.0f, std::min(1.0f, volume));
}

bool Load(const char* sceneName) {
    Stop("new scene");
    if (sceneName && g_loaded == sceneName && g_cue.Ready()) return true;
    g_cue.pcm.clear(); g_cue.rate = 0; g_loaded.clear();
    const int bit = sceneName ? SceneBit(sceneName) : -1;
    uint32_t offset = 0;
    if (!*g_mwDir || bit < 0 || !FindRow(bit, offset)) {
        Log("B47 arrest audio: %s has no MW stream (scene bit %d)", sceneName ? sceneName : "-", bit);
        return false;
    }
    char path[MAX_PATH]; sprintf_s(path, "%sSOUND\\STREAMS\\NISAudio.big", g_mwDir);
    FILE* f = nullptr; if (fopen_s(&f, path, "rb") || !f) return false;
    const size_t kLimit = 16u << 20;   // the longest (ArrestF18, 51.6 s, 6 channels) is about 7.3 MB
    std::vector<uint8_t> s; bool end = false;
    if (!_fseeki64(f, offset, SEEK_SET)) for (int i = 0; i < 65536 && s.size() < kLimit; ++i) {
        uint8_t h[8]; if (fread(h, 1, 8, f) != 8) break;
        const uint32_t size = ear2::U32(h + 4); if (size < 8 || size > kLimit - s.size()) break;
        const size_t at = s.size(); s.insert(s.end(), h, h + 8); s.resize(at + size);
        if (fread(&s[at + 8], 1, size - 8, f) != size - 8) break;
        if (!memcmp(h, "SCEl", 4)) { end = true; break; }
    }
    fclose(f);
    if (!end || !ear2::Decode(s, g_cue.pcm, g_cue.rate, 60)) {
        g_cue.pcm.clear(); Log("B47 arrest audio: %s stream at %08X rejected by the decoder", sceneName, offset); return false;
    }
    g_cue.channels = 2; g_loaded = sceneName;
    Log("B47 arrest audio: %s NIS_Select_End bit %d offset %08X, %.2f s at %d Hz", sceneName, bit, offset,
        g_cue.pcm.size() / 2.0 / g_cue.rate, g_cue.rate);
    return true;
}

bool Play() {
    if (!g_cue.Ready()) return false;
    const bool ok = g_cue.Play(g_volume);
    Log("B47 arrest audio: %s %s; NOT AUDIBLE CONFIRMATION", g_loaded.c_str(), ok ? "BACKEND START" : "waveOut failed");
    testsession::AudioEvent("ARREST NIS", ok ? "BACKEND OUTPUT" : "REJECTED", 0x4888, ok ? "OWNED WAVEOUT BUFFER" : "WAVEOUT FAILED");
    return ok;
}

void Stop(const char* why) {
    if (!g_cue.Playing()) return;
    g_cue.Stop();
    Log("B47 arrest audio: stopped (%s)", why);
}

void Tick(bool paused) {
    const bool was = g_cue.Playing();
    g_cue.Tick(paused);
    if (was && !g_cue.Playing()) Log("B47 arrest audio: stream played out");
}

bool Playing() { return g_cue.Playing(); }
}
