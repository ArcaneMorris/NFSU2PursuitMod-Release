// NF3 MW radar ping. Hud_RadarDetector0x566170 posts Snd0; Snd ctor0x4F5360
// registers0x4EBD90. FX_Misc_MB.abk named FX_Radar module has one RAM sample:BNK5.
// U2 adaptation: preserve the native HUD interval/eligibility and play that sample
// on an owned waveOut handle at configured MW music volume (no substitute sound).
#include "radaraudio.h"
#include "game.h"
#include "ea_r2.h"
#include "testsession.h"
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <string.h>
#pragma comment(lib,"winmm.lib")
void Log(const char* fmt,...);
namespace radaraudio {
namespace {
std::vector<int16_t> g_pcm;
std::vector<int16_t> g_play;   // g_pcm at Master Volume, the buffer the device plays
int g_rate=0;
float g_volume=1;
HWAVEOUT g_out=nullptr;
WAVEHDR g_header{};
bool g_prepared=false;
unsigned g_count=0;
bool Span(const std::vector<uint8_t>& d,uint64_t at,uint64_t size) { return at<=d.size() && size<=d.size()-at; }
bool U(const std::vector<uint8_t>& d,uint64_t at,uint32_t& value) {
    if (!Span(d,at,4)) return false; value=ear2::U32(&d[size_t(at)]); return true;
}
bool Decode(const std::vector<uint8_t>& d,uint32_t bank,uint32_t sample) {
    std::vector<int16_t> pcm; int rate=0;
    if (!ear2::DecodeBnkMono(d,bank,sample,pcm,rate,1)) return false;
    for (auto& value:pcm) value=int16_t(value*g_volume);
    g_pcm=std::move(pcm); g_rate=rate; return true;
}
}
bool Init(const char* mwDir,float volume) {
    Stop(); g_pcm.clear(); g_volume=std::max(0.0f,std::min(1.0f,volume));
    char path[MAX_PATH]; sprintf_s(path,"%sSOUND\\IG_GLOBAL\\FX_Misc_MB.abk",mwDir);
    FILE* f=nullptr; if (fopen_s(&f,path,"rb") || !f) return false;
    fseek(f,0,SEEK_END); long size=ftell(f); rewind(f);
    if (size<0x58 || size>4194304) { fclose(f); return false; }
    std::vector<uint8_t> d(size_t(size),0); bool read=fread(d.data(),1,d.size(),f)==d.size(); fclose(f);
    if (!read || memcmp(d.data(),"ABKC",4)) return false;
    uint32_t names=0,bank=0,count=0,sample=0; int matches=0;
    if (!U(d,0x34,names) || !U(d,0x20,bank) || !U(d,names,count) || count>1024) return false;
    for (uint32_t i=0;i<count;++i) {
        uint32_t moduleId=0,name=0;
        if (!U(d,uint64_t(names)+4+12*i,moduleId) || !U(d,uint64_t(names)+8+12*i,name)) return false;
        if (!Span(d,uint64_t(name)+4,9) || memcmp(&d[name+4],"FX_Radar\0",9)) continue;
        if (moduleId<4) return false;
        uint32_t module=moduleId-4,data=0,player=0,table=0,n=0;
        if (!Span(d,module,0x40) || d[module+0x24]!=1 || !U(d,module+0x2c,data) || !U(d,module+0x3c,player) ||
            !U(d,uint64_t(data)+player+4,table) || !U(d,table,n) || n!=1 || !Span(d,uint64_t(table)+4,12) || d[table+4]!=0 || !U(d,uint64_t(table)+8,sample)) return false;
        ++matches;
    }
    if (matches!=1 || !Decode(d,bank,sample)) { g_pcm.clear(); return false; }
    Log("NF3 radar audio: FX_Radar mapped BNK%u frames=%u rate=%d mono=1 volume=%.2f",sample,unsigned(g_pcm.size()),g_rate,g_volume);
    testsession::AudioEvent("RADAR","DECODED",int(sample),"NATIVE FX_RADAR MODULE RAM SAMPLE; NOT AUDIBLE CONFIRMATION");
    return true;
}
void Stop() {
    if (!g_out) return;
    waveOutReset(g_out); if (g_prepared) waveOutUnprepareHeader(g_out,&g_header,sizeof(g_header));
    waveOutClose(g_out); g_out=nullptr; g_prepared=false;
}
void Tick(bool available) { if (g_out && (!available || (g_header.dwFlags&WHDR_DONE))) Stop(); }
void Ping() {
    Tick(true); if (g_pcm.empty() || g_out) return;
    WAVEFORMATEX fmt{}; fmt.wFormatTag=WAVE_FORMAT_PCM; fmt.nChannels=1; fmt.nSamplesPerSec=g_rate;
    fmt.wBitsPerSample=16; fmt.nBlockAlign=2; fmt.nAvgBytesPerSec=g_rate*2;
    if (waveOutOpen(&g_out,WAVE_MAPPER,&fmt,0,0,CALLBACK_NULL)!=MMSYSERR_NOERROR) { g_out=nullptr; return; }
    g_play=g_pcm; const float master=game::MasterVolume(); for (auto& value:g_play) value=int16_t(value*master);
    g_header={}; g_header.lpData=reinterpret_cast<LPSTR>(g_play.data()); g_header.dwBufferLength=DWORD(g_play.size()*2);
    g_prepared=waveOutPrepareHeader(g_out,&g_header,sizeof(g_header))==MMSYSERR_NOERROR;
    if (!g_prepared || waveOutWrite(g_out,&g_header,sizeof(g_header))!=MMSYSERR_NOERROR) { Stop(); return; }
    Log("NF3 radar audio: BACKEND PING %u native FX_Radar/BNK5; NOT AUDIBLE CONFIRMATION",++g_count);
    testsession::AudioEvent("RADAR","BACKEND OUTPUT",5,"NATIVE HUD PING; OWNED HANDLE; NO AUDIBILITY CLAIM");
}
}
