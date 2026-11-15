// MW front-end sounds of the post-pursuit screens. A screen's script event to FFFFFFFB goes to the screen's sound
// handler (vtable +0x1C): 0x5724D0 maps the event to a sound index, the screen's vtable +8 may veto it (rewards
// 0x50DE70 and results 0x573C00 pass these through), and 0x4AE8F0 routes it: indices below 23 to the common player
// (FE_COMMON_MB.abk, PlayCommonSample, table entry = index), 23..159 to the front-end player (FE\FE_MB.abk,
// PlayFrontEndSample, entry = index - 23: its table has the 137 entries 23..159 need). An entry names a BNKl sample.
// U2 adaptation: each cue plays on an own waveOut handle at MusicVolume x U2 Master Volume, exact native samples.
#include "rewardaudio.h"
#include "game.h"
#include "ea_r2.h"
#include "testsession.h"
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include <algorithm>
#pragma comment(lib,"winmm.lib")
void Log(const char* fmt,...);
namespace rewardaudio {
namespace {
struct Sound { std::vector<int16_t> pcm; int rate = 0; };
std::map<int, Sound> g_sounds;   // MW sound index -> decoded sample
struct Voice { HWAVEOUT out = nullptr; WAVEHDR header{}; std::vector<int16_t> pcm; bool prepared = false; int index = 0; };
Voice g_voices[8];
float g_volume=1;
bool g_paused=false;
unsigned g_starts=0;
bool ReadFileBytes(const char* path,std::vector<uint8_t>& d) {
    FILE* f=nullptr; if (fopen_s(&f,path,"rb") || !f) return false;
    fseek(f,0,SEEK_END); long n=ftell(f); rewind(f);
    if (n<0 || n>4194304) { fclose(f); return false; }
    d.resize(size_t(n)); bool ok=fread(d.data(),1,d.size(),f)==d.size(); fclose(f); return ok;
}
// One table entry of the named player module in an ABKC bank, decoded (planar EA-XA R2 from the BNKl patch).
bool DecodeEntry(const std::vector<uint8_t>& d,const char* module_,unsigned entry,Sound& s,unsigned& sample) {
    auto span=[&](uint64_t at,uint64_t n) { return at<=d.size() && n<=d.size()-at; };
    auto u=[&](uint64_t at,uint32_t& v) { if (!span(at,4)) return false; v=ear2::U32(&d[size_t(at)]); return true; };
    uint32_t names=0,count=0,module=0,bank=0; int matches=0;
    const size_t mlen=strlen(module_)+1;
    if (d.size()<0x60 || memcmp(d.data(),"ABKC",4) || !u(0x38,names) || !u(names,count) || count>1024 || !u(0x20,bank)) return false;
    for (uint32_t i=0;i<count;++i) {
        uint32_t id=0,name=0;
        if (!u(uint64_t(names)+4+12*i,id) || !u(uint64_t(names)+8+12*i,name)) return false;
        if (span(uint64_t(name)+4,mlen) && !memcmp(&d[name+4],module_,mlen)) { if (id<4) return false; module=id-4; ++matches; }
    }
    uint32_t data=0,player=0,table=0,n=0;
    sample=0;
    if (matches!=1 || !span(module,0x40) || !d[module+0x24] || !u(module+0x2c,data) || !u(module+0x3c,player) ||
        !u(uint64_t(data)+player+4,table) || !u(table,n) || n<=entry || !span(uint64_t(table)+4+entry*12,12) ||
        d[table+4+entry*12]!=0 || !u(uint64_t(table)+8+entry*12,sample)) return false;
    if (!span(bank,20) || memcmp(&d[bank],"BNKl",4) || d[bank+4]!=5 || sample>=(unsigned(d[bank+6]) | unsigned(d[bank+7])<<8)) return false;
    std::vector<int16_t> mono;   // most FE samples are mono (codec 10): both channels get it
    if (ear2::DecodeBnkMono(d,bank,sample,mono,s.rate,30)) {
        s.pcm.resize(mono.size()*2);
        for (size_t i=0;i<mono.size();++i) s.pcm[2*i]=s.pcm[2*i+1]=mono[i];
        return true;
    }
    uint64_t slot=uint64_t(bank)+20+4*sample; uint32_t rel=0;
    if (!u(slot,rel) || !rel || !span(slot+rel,4) || memcmp(&d[size_t(slot+rel)],"PT\0\0",4)) return false;
    uint64_t at=slot+rel+4; uint32_t total=0,offsets[2]={}; bool ended=false;
    std::vector<uint8_t> header={'S','C','H','l',0,0,0,0,'P','T',0,0};
    for (unsigned i=0;i<128 && span(at,1);++i) {
        size_t start=size_t(at); unsigned tag=d[size_t(at++)];
        if (tag==255) { header.push_back(255); ended=true; break; }
        if (tag>=252) { header.push_back(uint8_t(tag)); continue; }
        if (!span(at,1)) return false; unsigned len=d[size_t(at++)];
        if (len>4 || !span(at,len)) return false;
        uint32_t v=0; for (unsigned j=0;j<len;++j) v=(v<<8)|d[size_t(at++)];
        if (tag==0x85) total=v;
        if (tag==0x88 || tag==0x89) offsets[tag-0x88]=v;
        if (tag!=0x88 && tag!=0x89 && tag!=0x8a) header.insert(header.end(),d.begin()+start,d.begin()+size_t(at));
    }
    if (!ended || !offsets[0] || offsets[1]<=offsets[0] || !span(uint64_t(bank)+offsets[1],1)) return false;
    auto put=[](std::vector<uint8_t>& v,uint32_t x) { for (int i=0;i<4;++i) v.push_back(uint8_t(x>>(8*i))); };
    uint32_t hs=uint32_t(header.size()); for (int i=0;i<4;++i) header[4+i]=uint8_t(hs>>(8*i));
    // BNK planar R2 has patch-declared channel offsets instead of SCDl offsets.
    // Wrap the exact compressed bytes for the existing shared R2 decoder; no resampling.
    std::vector<uint8_t> stream=header;
    put(stream,0x6c444353); put(stream,uint32_t(d.size()-bank-offsets[0]+20)); put(stream,total); put(stream,0); put(stream,offsets[1]-offsets[0]);
    stream.insert(stream.end(),d.begin()+bank+offsets[0],d.end()); put(stream,0x6c454353); put(stream,8);
    if (!ear2::Decode(stream,s.pcm,s.rate)) { s.pcm.clear(); return false; }
    return true;
}
void Close(Voice& v) {
    if (!v.out) return;
    waveOutReset(v.out);
    if (v.prepared) waveOutUnprepareHeader(v.out,&v.header,sizeof(v.header));
    waveOutClose(v.out); v.out=nullptr; v.prepared=false; v.pcm.clear();
}
}
bool Init(const char* mwDir,float volume) {
    Stop(); g_sounds.clear(); g_volume=std::max(0.0f,std::min(1.0f,volume));
    // the indices these screens' events map to (0x5724D0): 10 / 11 screen in / out, 17 reward icon, 18 icon to its
    // slot, 110 results row
    struct Need { int index; const char* bank; const char* module; } needs[] = {
        {10, "SOUND\\GLOBAL\\FE_COMMON_MB.abk", "PlayCommonSample"}, {11, "SOUND\\GLOBAL\\FE_COMMON_MB.abk", "PlayCommonSample"},
        {17, "SOUND\\GLOBAL\\FE_COMMON_MB.abk", "PlayCommonSample"}, {18, "SOUND\\GLOBAL\\FE_COMMON_MB.abk", "PlayCommonSample"},
        {110, "SOUND\\FE\\FE_MB.abk", "PlayFrontEndSample"},
    };
    std::map<std::string, std::vector<uint8_t>> files;
    for (const Need& n : needs) {
        auto& d = files[n.bank];
        if (d.empty()) { char path[MAX_PATH]; sprintf_s(path,"%s%s",mwDir,n.bank); ReadFileBytes(path,d); }
        Sound s; unsigned sample=0;
        if (!DecodeEntry(d,n.module,unsigned(n.index<23 ? n.index : n.index-23),s,sample)) { Log("NF15 audio: index %d (%s) unavailable",n.index,n.bank); continue; }
        Log("NF15 audio: index %d = %s %s entry %d BNK sample %u, frames=%u rate=%d",n.index,n.bank,n.module,n.index<23 ? n.index : n.index-23,
            sample,unsigned(s.pcm.size()/2),s.rate);
        g_sounds[n.index]=std::move(s);
    }
    return !g_sounds.empty();
}
void Stop() {
    for (Voice& v : g_voices) if (v.out) { Close(v); testsession::AudioEvent("FE","STOP",v.index,"OWNED FE SOUND HANDLE CLOSED"); }
    g_paused=false;
}
bool PlayIndex(int index) {
    testsession::AudioEvent("FE","REQUEST",index,"SCREEN EVENT TO FFFFFFFB");
    auto it=g_sounds.find(index);
    if (it==g_sounds.end()) { testsession::AudioEvent("FE","REJECTED",index,"AUTHENTIC ASSET/DECODER UNAVAILABLE"); return false; }
    Voice* v=nullptr;
    for (Voice& c : g_voices) if (!c.out) { v=&c; break; }
    if (!v) { testsession::AudioEvent("FE","REJECTED",index,"ALL FE VOICES BUSY"); return false; }
    WAVEFORMATEX fmt{}; fmt.wFormatTag=WAVE_FORMAT_PCM; fmt.nChannels=2; fmt.nSamplesPerSec=it->second.rate;
    fmt.wBitsPerSample=16; fmt.nBlockAlign=4; fmt.nAvgBytesPerSec=it->second.rate*4;
    if (waveOutOpen(&v->out,WAVE_MAPPER,&fmt,0,0,CALLBACK_NULL)!=MMSYSERR_NOERROR) { v->out=nullptr; testsession::AudioEvent("FE","REJECTED",index,"WAVEOUT OPEN FAILED"); return false; }
    v->index=index;
    v->pcm=it->second.pcm; const float gain=g_volume*game::MasterVolume(); for (auto& s:v->pcm) s=int16_t(s*gain);
    v->header={}; v->header.lpData=reinterpret_cast<LPSTR>(v->pcm.data()); v->header.dwBufferLength=DWORD(v->pcm.size()*2);
    v->prepared=waveOutPrepareHeader(v->out,&v->header,sizeof(v->header))==MMSYSERR_NOERROR;
    if (!v->prepared || waveOutWrite(v->out,&v->header,sizeof(v->header))!=MMSYSERR_NOERROR) { testsession::AudioEvent("FE","REJECTED",index,"WAVEOUT PREPARE/WRITE FAILED"); Close(*v); return false; }
    if (g_paused) waveOutPause(v->out);
    ++g_starts; Log("NF15 audio: BACKEND START index %d frames=%u starts=%u; NOT AUDIBLE CONFIRMATION",index,unsigned(v->pcm.size()/2),g_starts);
    testsession::AudioEvent("FE","BACKEND OUTPUT",index,"OWNED WAVEOUT BUFFER; NOT AUDIBLE CONFIRMATION");
    return true;
}
bool Play() { return PlayIndex(17); }
void Tick(bool paused) {
    for (Voice& v : g_voices) if (v.out && (v.header.dwFlags&WHDR_DONE)) Close(v);
    if (paused!=g_paused) { for (Voice& v : g_voices) if (v.out) { if (paused) waveOutPause(v.out); else waveOutRestart(v.out); } g_paused=paused; }
}
bool Playing() { for (const Voice& v : g_voices) if (v.out) return true; return false; }
unsigned Starts() { return g_starts; }
}
