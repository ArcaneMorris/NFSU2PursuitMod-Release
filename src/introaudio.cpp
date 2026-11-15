// NF3 authentic MW introduction sounds. MW0x469EC0 (TrackCop shot start) sends two messages:
// - MomentStrm event88BFF834; 0x4F72A0/0x4F0BA0/0x4F09C0 -> aud_moment_strm/spot_cop_camera -> SoundFX_Select.
//   Native vault: stream80 (bit7), param08000000 (bit27), VolSlot11, unpositioned.
// - MMiscSound(1) to "Snd" (0x469DA0; kind 0x469D20): SFX_Common::MsgPlayMiscSound(1) -> Csis::FX_UVES(0, ...)
//   (FX_Misc_MB.abk bank sample 2) and DMIX input 1 (MW's mixer; not ported).
// U2 adaptation: read the NISAudio bank/stream and the FX_UVES sample and play them on owned waveOut handles, with the
// configured MW music volume; no substitute cue or EA audio-manager call.
#include "introaudio.h"
#include "game.h"
#include "ea_r2.h"
#include "cue.h"
#include "mwmix.h"
#include "testsession.h"
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <string.h>
#pragma comment(lib,"winmm.lib")
void Log(const char* fmt,...);
namespace introaudio {
namespace {
std::vector<int16_t> g_source,g_pcm;
HWAVEOUT g_out=nullptr;
WAVEHDR g_header{};
int g_rate=0;
float g_volume=1;
bool g_prepared=false,g_paused=false;
unsigned g_starts=0;
OwnedCue g_uves0;   // FX_UVES(0), started with the stinger
bool ReadFileBytes(const char* path,std::vector<uint8_t>& d,long limit=1048576) {
    FILE* f=nullptr; if (fopen_s(&f,path,"rb") || !f) return false;
    fseek(f,0,SEEK_END); long n=ftell(f); rewind(f);
    if (n<0 || n>limit) { fclose(f); return false; }
    d.resize(size_t(n)); bool ok=fread(d.data(),1,d.size(),f)==d.size(); fclose(f); return ok;
}
}
bool LoadMoment(const char* mwDir,int typeBit,int paramBit,std::vector<int16_t>& pcm,int& rate,uint32_t* offsetOut) {
    pcm.clear(); rate=0;
    char path[MAX_PATH]; sprintf_s(path,"%sSOUND\\STREAMS\\NISAudio.idx",mwDir);
    std::vector<uint8_t> idx; if (!ReadFileBytes(path,idx) || idx.size()<0x58) return false;
    uint32_t count=ear2::U32(&idx[4]), offset=0; int matches=0;
    if (count>1024 || 0x58+size_t(count)*16>idx.size()) return false;
    for (uint32_t i=0;i<count;++i) {
        const uint8_t* e=&idx[0x58+16*i];
        uint32_t size=ear2::U32(e+4), at=ear2::U32(e+8), base=ear2::U32(e+12);
        if (at>idx.size() || size>idx.size()-at || size<12) return false;
        const uint8_t* bank=&idx[at];
        if (bank[0]!=0x0E || bank[1]!=0x40 || bank[4]!=2) continue; // native SoundFX selector, two parameters
        unsigned samples=bank[5]; if (12+samples*4u>size) return false;
        for (unsigned k=0;k<samples;++k) {
            const uint8_t* row=bank+12+4*k;
            if (row[2]==typeBit && row[3]==paramBit) { // bit ordinals of native type/parameter masks
                uint64_t absolute=uint64_t(base)+(uint32_t(row[0])*256+row[1])*512ull;
                if (absolute>0x7FFFFFFF) return false;
                offset=uint32_t(absolute); ++matches;
            }
        }
    }
    if (matches!=1) { Log("MW moment %d/%d: selector ambiguous/missing matches=%d",typeBit,paramBit,matches); return false; }
    sprintf_s(path,"%sSOUND\\STREAMS\\NISAudio.big",mwDir);
    FILE* f=nullptr; if (fopen_s(&f,path,"rb") || !f) return false;
    const size_t kLimit=4u<<20;   // the longest used (purs_break_start_fx, 17.4 s) is about 0.8 MB
    std::vector<uint8_t> stream; bool end=false;
    if (!_fseeki64(f,offset,SEEK_SET)) for (int i=0;i<4096 && stream.size()<kLimit;++i) {
        uint8_t header[8]; if (fread(header,1,8,f)!=8) break;
        uint32_t size=ear2::U32(header+4); if (size<8 || size>kLimit-stream.size()) break;
        size_t at=stream.size(); stream.insert(stream.end(),header,header+8); stream.resize(at+size);
        if (fread(&stream[at+8],1,size-8,f)!=size-8) break;
        if (!memcmp(header,"SCEl",4)) { end=true; break; }
    }
    fclose(f);
    if (!end || !ear2::Decode(stream,pcm,rate)) { pcm.clear(); Log("MW moment %d/%d: EA-R2 decode rejected",typeBit,paramBit); return false; }
    if (offsetOut) *offsetOut=offset;
    return true;
}
bool LoadUves(const char* mwDir,int arg,std::vector<int16_t>& pcm,int& rate,uint32_t* sampleOut) {
    return LoadAbk(mwDir,"SOUND\\IG_GLOBAL\\FX_Misc_MB.abk","FX_UVES",arg,pcm,rate,sampleOut);
}
bool LoadAbk(const char* mwDir,const char* file,const char* module,int arg,std::vector<int16_t>& pcm,int& rate,uint32_t* sampleOut) {
    pcm.clear(); rate=0;
    char path[MAX_PATH]; sprintf_s(path,"%s%s",mwDir,file);
    const size_t mlen=strlen(module)+1;
    std::vector<uint8_t> d; if (!ReadFileBytes(path,d,4194304) || d.size()<0x58 || memcmp(d.data(),"ABKC",4)) return false;
    auto u=[&](uint64_t at,uint32_t& v) { if (at+4>d.size()) return false; v=ear2::U32(&d[size_t(at)]); return true; };
    uint32_t names=0,bank=0,count=0,table=0;
    // header +0x38: the module name table {count, then 12-byte {module offset, name offset, hash}}; (+0x34 is the module
    // offset list: read as names it only lined up in FX_Misc_MB.abk, 8 offsets = 3 entries)
    if (!u(0x38,names) || !u(0x20,bank) || !u(names,count) || count>1024) return false;
    for (uint32_t i=0;i<count && !table;++i) {
        uint32_t id=0,name=0,data=0,player=0;
        if (!u(uint64_t(names)+4+12*i,id) || !u(uint64_t(names)+8+12*i,name)) return false;
        if (uint64_t(name)+4+mlen>d.size() || memcmp(&d[name+4],module,mlen) || id<4) continue;
        if (!u(id-4+0x2C,data) || !u(id-4+0x3C,player) || !u(uint64_t(data)+player+4,table)) return false;
    }
    uint32_t n=0,sample=0;   // player table entries, 12 bytes: {byte 0, 3 bytes, u32 bank sample, u32}
    if (!table || !u(table,n) || arg<0 || uint32_t(arg)>=n || !u(table+8+12*uint32_t(arg),sample)) return false;
    if (!ear2::DecodeBnkMono(d,bank,sample,pcm,rate,10)) return false;
    if (sampleOut) *sampleOut=sample;
    return true;
}
// NF16: every player table entry of one module, the file read once (same layout as LoadAbk).
int LoadAbkTable(const char* mwDir,const char* file,const char* module,std::vector<std::vector<int16_t>>& pcm,std::vector<int>& rate) {
    pcm.clear(); rate.clear();
    char path[MAX_PATH]; sprintf_s(path,"%s%s",mwDir,file);
    const size_t mlen=strlen(module)+1;
    std::vector<uint8_t> d; if (!ReadFileBytes(path,d,8388608) || d.size()<0x58 || memcmp(d.data(),"ABKC",4)) return 0;
    auto u=[&](uint64_t at,uint32_t& v) { if (at+4>d.size()) return false; v=ear2::U32(&d[size_t(at)]); return true; };
    uint32_t names=0,bank=0,count=0,table=0;
    if (!u(0x38,names) || !u(0x20,bank) || !u(names,count) || count>1024) return 0;
    for (uint32_t i=0;i<count && !table;++i) {
        uint32_t id=0,name=0,data=0,player=0;
        if (!u(uint64_t(names)+4+12*i,id) || !u(uint64_t(names)+8+12*i,name)) return 0;
        if (uint64_t(name)+4+mlen>d.size() || memcmp(&d[name+4],module,mlen) || id<4) continue;
        if (!u(id-4+0x2C,data) || !u(id-4+0x3C,player) || !u(uint64_t(data)+player+4,table)) return 0;
    }
    uint32_t n=0; if (!table || !u(table,n) || n>4096) return 0;
    pcm.resize(n); rate.assign(n,0);
    int ok=0;
    for (uint32_t k=0;k<n;++k) {
        uint32_t sample=0;
        if (u(table+8+12*k,sample) && ear2::DecodeBnkMono(d,bank,sample,pcm[k],rate[k],10)) ++ok;
        else { pcm[k].clear(); rate[k]=0; }
    }
    return ok;
}
bool Init(const char* mwDir,float volume) {
    Stop(); g_source.clear(); g_volume=std::max(0.0f,std::min(1.0f,volume));
    uint32_t offset=0, sample=0;
    if (LoadUves(mwDir,0,g_uves0.pcm,g_uves0.rate,&sample))
        Log("NF3 audio: FX_UVES(0) BNK%u decoded frames=%u rate=%d mono=1",sample,unsigned(g_uves0.pcm.size()),g_uves0.rate);
    else Log("NF3 audio: FX_UVES(0) unavailable");
    if (!LoadMoment(mwDir,7,27,g_source,g_rate,&offset)) { Log("NF3 audio: authentic spot_cop_camera stream unavailable"); return false; }
    Log("NF3 audio: spot_cop_camera event88BFF834 selector7/27 offset%08X decoded frames=%u rate=%d stereo=1 volume=%.2f",offset,unsigned(g_source.size()/2),g_rate,g_volume);
    testsession::AudioEvent("INTRO","DECODED",int(0x88BFF834),"AUTHENTIC NISAUDIO SOUNDFX7/27; NO AUDIBILITY CLAIM");
    return true;
}
void Stop() {
    g_uves0.Stop();
    if (!g_out) return;
    waveOutReset(g_out);
    if (g_prepared) waveOutUnprepareHeader(g_out,&g_header,sizeof(g_header));
    waveOutClose(g_out); g_out=nullptr; g_prepared=false; g_paused=false; g_pcm.clear();
    testsession::AudioEvent("INTRO","STOP",int(0x88BFF834),"OWNED INTRO HANDLE CLOSED");
}
bool Play() {
    testsession::AudioEvent("INTRO","REQUEST",int(0x88BFF834),"ACCEPTED PURSUIT INTRODUCTION CAMERA");
    // MW 0x469EC0: MMiscSound(1) -> FX_UVES(0); SFX_Common deletes a running one only when it has finished (case 1
    // creates it if none), so a cue still playing is left alone.
    mwmix::TriggerUves();   // the same message drives MW's mixer event "Uves" (SetDMIX_Input(1, 0x7FFF))
    if (!g_uves0.Playing() && g_uves0.Play(g_volume))
        Log("NF3 audio: BACKEND START FX_UVES(0) frames=%u; NOT AUDIBLE CONFIRMATION",unsigned(g_uves0.pcm.size()));
    if (g_source.empty() || g_out) {
        testsession::AudioEvent("INTRO","REJECTED",int(0x88BFF834),g_out ? "OWNED INTRO CUE ALREADY ACTIVE" : "AUTHENTIC ASSET/DECODER UNAVAILABLE"); return false;
    }
    WAVEFORMATEX fmt{}; fmt.wFormatTag=WAVE_FORMAT_PCM; fmt.nChannels=2; fmt.nSamplesPerSec=g_rate;
    fmt.wBitsPerSample=16; fmt.nBlockAlign=4; fmt.nAvgBytesPerSec=g_rate*4;
    if (waveOutOpen(&g_out,WAVE_MAPPER,&fmt,0,0,CALLBACK_NULL)!=MMSYSERR_NOERROR) { g_out=nullptr; testsession::AudioEvent("INTRO","REJECTED",int(0x88BFF834),"WAVEOUT OPEN FAILED"); return false; }
    g_pcm=g_source; const float gain=g_volume*game::MasterVolume(); for (auto& sample:g_pcm) sample=int16_t(sample*gain);
    g_header={}; g_header.lpData=reinterpret_cast<LPSTR>(g_pcm.data()); g_header.dwBufferLength=DWORD(g_pcm.size()*2);
    g_prepared=waveOutPrepareHeader(g_out,&g_header,sizeof(g_header))==MMSYSERR_NOERROR;
    if (!g_prepared || waveOutWrite(g_out,&g_header,sizeof(g_header))!=MMSYSERR_NOERROR) { testsession::AudioEvent("INTRO","REJECTED",int(0x88BFF834),"WAVEOUT PREPARE/WRITE FAILED"); Stop(); return false; }
    ++g_starts; Log("NF3 audio: BACKEND START event88BFF834 frames=%u rate=%d starts=%u; NOT AUDIBLE CONFIRMATION",unsigned(g_pcm.size()/2),g_rate,g_starts);
    testsession::AudioEvent("INTRO","BACKEND OUTPUT",int(0x88BFF834),"OWNED WAVEOUT BUFFER; NOT AUDIBLE CONFIRMATION");
    return true;
}
void Tick(bool paused) {
    g_uves0.Tick(paused);
    if (!g_out) return;
    if (g_header.dwFlags&WHDR_DONE) { Log("NF3 audio: native cue drained; no loop/extension"); waveOutReset(g_out);
        testsession::AudioEvent("INTRO","STOP",int(0x88BFF834),"OWNED INTRO HANDLE CLOSED");
        if (g_prepared) waveOutUnprepareHeader(g_out,&g_header,sizeof(g_header));
        waveOutClose(g_out); g_out=nullptr; g_prepared=false; g_paused=false; g_pcm.clear(); return; }
    if (paused!=g_paused) { if (paused) waveOutPause(g_out); else waveOutRestart(g_out); g_paused=paused; }
}
bool Playing() { return g_out!=nullptr || g_uves0.Playing(); }
unsigned Starts() { return g_starts; }
}
