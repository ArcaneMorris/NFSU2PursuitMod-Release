// Offline: decodes MW cop speech clips to WAV. usage: speechdump <MW SPEECH dir> <out dir> <bank|-1 for first clip of every bank> [max]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "../../src/mtalk.h"

static std::vector<uint8_t> ReadAll(const std::string& f) {
    std::vector<uint8_t> d; FILE* fp = fopen(f.c_str(), "rb"); if (!fp) return d;
    fseek(fp, 0, SEEK_END); d.resize(ftell(fp)); fseek(fp, 0, SEEK_SET); fread(d.data(), 1, d.size(), fp); fclose(fp); return d;
}
static void WriteWav(const std::string& f, const std::vector<int16_t>& s, int rate) {
    FILE* fp = fopen(f.c_str(), "wb"); if (!fp) return;
    uint32_t n = uint32_t(s.size() * 2);
    uint32_t h[11] = {0x46464952, 36 + n, 0x45564157, 0x20746d66, 16, 0x00010001, uint32_t(rate), uint32_t(rate * 2), 0x00100002, 0x61746164, n};
    fwrite(h, 4, 11, fp); fwrite(s.data(), 2, s.size(), fp); fclose(fp);
}
int main(int argc, char** argv) {
    std::string dir = argv[1], out = argv[2];
    int want = atoi(argv[3]), maxClips = argc > 4 ? atoi(argv[4]) : 1000;
    auto big = ReadAll(dir + "/copspeech.big"), idx = ReadAll(dir + "/copspeech.idx");
    uint32_t nb; memcpy(&nb, &idx[4], 4);
    for (uint32_t b = 0; b < nb; ++b) {
        if (want >= 0 && int(b) != want) continue;
        uint32_t start, end; memcpy(&start, &idx[0x58 + 16 * b + 12], 4);
        if (b + 1 < nb) memcpy(&end, &idx[0x58 + 16 * (b + 1) + 12], 4); else end = uint32_t(big.size());
        int clip = 0;
        for (uint32_t o = start; o + 8 <= end && clip < (want >= 0 ? maxClips : 1);) {
            if (memcmp(&big[o], "SCHl", 4)) { o += 4; continue; }
            std::vector<int16_t> pcm; int rate = 24000;
            if (mtalk::DecodeStream(&big[o], big.size() - o, pcm, &rate)) {
                char name[64]; sprintf(name, "/b%03u_%03d.wav", b, clip);
                WriteWav(out + name, pcm, rate);
                printf("%u %d %x %.2f\n", b, clip, o, pcm.size() / double(rate));
            }
            ++clip;
            // skip to this stream's SCEl
            uint32_t p = o + *(uint32_t*)&big[o + 4];
            while (p + 8 <= end && memcmp(&big[p], "SCEl", 4)) { uint32_t sz = *(uint32_t*)&big[p + 4]; if (sz < 8) break; p += sz; }
            o = p + 8;
        }
    }
}
