// EA-XA revision2 planar stream reader. Uses the existing music/ea_audio predictor
// recurrence; MW NIS streams store block counts/offsets little-endian (music uses BE).
// Mono, stereo or 6 channels (SCHl tag 0x82 absent = EA's default of 1 channel, e.g. the NF11 breaker crash moments);
// SCDl = count, one LE offset per channel, planar frames. Always returned as interleaved stereo: mono on both sides,
// 6 channels mixed down (see Downmix6). maxSeconds bounds the declared length.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <vector>
#include <algorithm>
#include <cmath>
namespace ear2 {
inline uint32_t U32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1])<<8 | uint32_t(p[2])<<16 | uint32_t(p[3])<<24; }
inline int BE16(const uint8_t* p) { return int(int16_t(uint16_t(p[0])<<8 | p[1])); }
// U2 adaptation for MW's 6-channel arrest NIS streams (NISAudio bank 0x4023): MW hands them to its own surround mixer;
// the mod's owned waveOut is stereo. Channel order L C R Ls Rs LFE, read from MW's data (tools/mw_arrest_nis.py): channel
// 6 is bass only (98 % of its energy under 150 Hz, centroid ~55 Hz), 4/5 correlate as a pair (0.6-0.7), 1/3 as a pair
// (0.83 in ArrestF02) with 2 between them. Mixed with the ITU-R BS.775 stereo downmix (centre and surrounds at -3 dB, LFE
// left out); one constant gain for the whole stream keeps the peak in range (no limiter).
inline void Downmix6(const std::vector<int16_t> (&ch)[6], size_t total, std::vector<int16_t>& pcm) {
    const float k = 0.70710678f;
    float peak = 1;
    for (size_t i = 0; i < total; ++i) {
        const float c = k * ch[1][i];
        peak = std::max(peak, std::max(std::abs(ch[0][i] + c + k * ch[3][i]), std::abs(ch[2][i] + c + k * ch[4][i])));
    }
    const float g = std::min(1.0f, 32767.0f / peak);
    pcm.resize(total * 2);
    for (size_t i = 0; i < total; ++i) {
        const float c = k * ch[1][i];
        pcm[2 * i] = int16_t((ch[0][i] + c + k * ch[3][i]) * g);
        pcm[2 * i + 1] = int16_t((ch[2][i] + c + k * ch[4][i]) * g);
    }
}
inline bool Decode(const std::vector<uint8_t>& d, std::vector<int16_t>& pcm, int& rate, uint32_t maxSeconds = 30) {
    pcm.clear(); rate = 0;
    if (d.size()<16 || U32(d.data())!=0x6C484353 || U32(&d[8])!=0x00005450) return false;
    size_t header=U32(&d[4]), at=12;
    if (header>d.size() || header<16) return false;
    uint32_t channels=1,total=0,revision=0;
    while (at<header) {
        unsigned tag=d[at++]; if (tag==255) break; if (tag>=252) continue;
        if (at>=header) return false;
        unsigned n=d[at++]; if (n>4 || at+n>header) return false;
        uint32_t value=0; for (unsigned i=0;i<n;++i) value=(value<<8)|d[at++];
        if (tag==0x80) revision=value;
        if (tag==0x82) channels=value;
        if (tag==0x84) rate=int(value);
        if (tag==0x85) total=value;
        if (tag==0x83 || tag==0xA0) return false; // different codec: never guess
    }
    if (revision!=2 || (channels!=1 && channels!=2 && channels!=6) || rate<8000 || rate>48000 || !total || total>uint32_t(rate)*maxSeconds) return false;
    const int coeff[4][2]={{0,0},{240,0},{460,-208},{392,-220}};
    int history[6][2]={};
    std::vector<int16_t> out[6];
    bool ended=false;
    for (at=header; at+8<=d.size();) {
        uint32_t tag=U32(&d[at]), size=U32(&d[at+4]);
        if (size<8 || size>d.size()-at) return false;
        if (tag==0x6C444353) { // SCDl: count, one LE offset per channel, then planar frames
            const uint32_t data=12+4*channels;
            if (size<data) return false;
            uint32_t n=U32(&d[at+8]), offsets[6]={};
            for (uint32_t c=0;c<channels;++c) offsets[c]=U32(&d[at+12+4*c]);
            if (!n || n>total || out[0].size()+n>total || offsets[channels-1]>size-data) return false;
            for (uint32_t c=1;c<channels;++c) if (offsets[c-1]>offsets[c]) return false;
            for (uint32_t c=0;c<channels;++c) {
                size_t p=at+data+offsets[c], end=c+1<channels ? at+data+offsets[c+1] : at+size;
                const size_t target=out[c].size()+n;
                while (out[c].size()<target) {
                    if (p>=end) return false;
                    if (d[p]==0xEE) {
                        if (end-p<61) return false;
                        history[c][0]=BE16(&d[p+1]); history[c][1]=BE16(&d[p+3]);
                        for (int i=0;i<28 && out[c].size()<target;++i) out[c].push_back(int16_t(BE16(&d[p+5+2*i])));
                        p+=61;
                    } else {
                        if (end-p<15 || (d[p]>>4)>3) return false;
                        int predictor=d[p]>>4, shift=(d[p]&15)+8;
                        for (int i=0;i<28 && out[c].size()<target;++i) {
                            int nib=(i&1) ? d[p+1+i/2]&15 : d[p+1+i/2]>>4;
                            if (nib&8) nib-=16;
                            int value=(nib*(1<<(28-shift))+coeff[predictor][0]*history[c][0]+coeff[predictor][1]*history[c][1])>>8;
                            value=std::max(-32768,std::min(32767,value));
                            history[c][1]=history[c][0]; history[c][0]=value; out[c].push_back(int16_t(value));
                        }
                        p+=15;
                    }
                }
            }
        } else if (tag==0x6C454353) { ended=true; break; }
        at+=size;
    }
    if (channels==1) out[1]=out[0];
    if (!ended) return false;
    for (uint32_t c=0;c<std::max(channels,2u);++c) if (out[c].size()!=total) return false;
    if (channels==6) { Downmix6(out,total,pcm); return true; }
    pcm.reserve(size_t(total)*2);
    for (size_t i=0;i<total;++i) { pcm.push_back(out[0][i]); pcm.push_back(out[1][i]); }
    return true;
}
// A mono EA-XA revision 2 sample from an ABK's BNKl bank (codec 10, interleaved 28-sample frames: 0xEE raw or 15-byte
// ADPCM). Moved from radaraudio.cpp (NF3) for NF14; maxSeconds bounds the declared length.
inline bool DecodeBnkMono(const std::vector<uint8_t>& d, uint32_t bank, uint32_t sample, std::vector<int16_t>& pcm, int& rate,
                          uint32_t maxSeconds) {
    auto span=[&](uint64_t at,uint64_t size) { return at<=d.size() && size<=d.size()-at; };
    pcm.clear(); rate=0;
    if (!span(bank,20) || d[bank]!='B' || d[bank+1]!='N' || d[bank+2]!='K' || d[bank+3]!='l' || d[bank+4]!=5) return false;
    unsigned count=unsigned(d[bank+6]) | unsigned(d[bank+7])<<8;
    if (sample>=count) return false;
    uint64_t slot=uint64_t(bank)+20+sample*4;
    if (!span(slot,4)) return false;
    uint32_t relative=U32(&d[size_t(slot)]);
    if (!relative) return false;
    uint64_t at=slot+relative;
    if (!span(at,4) || d[size_t(at)]!='P' || d[size_t(at)+1]!='T' || d[size_t(at)+2] || d[size_t(at)+3]) return false;
    at+=4; uint32_t total=0,srate=22050,data=0,codec=10,channels=1,revision=0; bool ended=false;
    for (unsigned i=0;i<128 && span(at,1);++i) {
        unsigned tag=d[size_t(at++)]; if (tag==255) { ended=true; break; } if (tag>=252) continue;
        if (!span(at,1)) return false;
        unsigned n=d[size_t(at++)]; if (n>4 || !span(at,n)) return false;
        uint32_t v=0; for (unsigned j=0;j<n;++j) v=(v<<8)|d[size_t(at++)];
        if (tag==0x80) revision=v;
        if (tag==0x82) channels=v;
        if (tag==0x84) srate=v;
        if (tag==0x85) total=v;
        if (tag==0x88) data=v;
        if (tag==0xA0) codec=v;
    }
    if (!ended || revision!=2 || codec!=10 || channels!=1 || !total || srate<8000 || srate>48000 || total>srate*maxSeconds) return false;
    at=uint64_t(bank)+data;
    const int coef[4][2]={{0,0},{240,0},{460,-208},{392,-220}}; int h1=0,h2=0;
    while (pcm.size()<total) {
        if (!span(at,1)) return false;
        const uint8_t* p=&d[size_t(at)];
        if (*p==0xEE) {
            if (!span(at,61)) return false;
            h1=BE16(p+1); h2=BE16(p+3);
            for (int j=0;j<28 && pcm.size()<total;++j) pcm.push_back(int16_t(BE16(p+5+2*j)));
            at+=61;
        } else {
            if (!span(at,15) || (*p>>4)>3) return false;
            unsigned pred=*p>>4,shift=(*p&15)+8;
            for (int j=0;j<28 && pcm.size()<total;++j) {
                int nib=(j&1) ? p[1+j/2]&15 : p[1+j/2]>>4; if (nib&8) nib-=16;
                int v=(nib*(1<<(28-shift))+coef[pred][0]*h1+coef[pred][1]*h2)>>8;
                v=std::max(-32768,std::min(32767,v)); h2=h1; h1=v;
                pcm.push_back(int16_t(v));
            }
            at+=15;
        }
    }
    rate=int(srate);
    return true;
}
} // namespace ear2
