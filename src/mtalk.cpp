#include "mtalk.h"

#include <string.h>

namespace mtalk {
namespace {

const float kRcTable[64] = {
    +0.0f,
    -.99677598476409912109375f, -.99032700061798095703125f, -.983879029750823974609375f, -.977430999279022216796875f,
    -.970982015132904052734375f, -.964533984661102294921875f, -.958085000514984130859375f, -.9516370296478271484375f,
    -.930754005908966064453125f, -.904959976673126220703125f, -.879167020320892333984375f, -.853372991085052490234375f,
    -.827579021453857421875f, -.801786005496978759765625f, -.775991976261138916015625f, -.75019800662994384765625f,
    -.724404990673065185546875f, -.6986110210418701171875f, -.6706349849700927734375f, -.61904799938201904296875f,
    -.567460000514984130859375f, -.515873014926910400390625f, -.4642859995365142822265625f, -.4126980006694793701171875f,
    -.361110985279083251953125f, -.309523999691009521484375f, -.257937014102935791015625f, -.20634900033473968505859375f,
    -.1547619998455047607421875f, -.10317499935626983642578125f, -.05158700048923492431640625f,
    +0.0f,
    +.05158700048923492431640625f, +.10317499935626983642578125f, +.1547619998455047607421875f, +.20634900033473968505859375f,
    +.257937014102935791015625f, +.309523999691009521484375f, +.361110985279083251953125f, +.4126980006694793701171875f,
    +.4642859995365142822265625f, +.515873014926910400390625f, +.567460000514984130859375f, +.61904799938201904296875f,
    +.6706349849700927734375f, +.6986110210418701171875f, +.724404990673065185546875f, +.75019800662994384765625f,
    +.775991976261138916015625f, +.801786005496978759765625f, +.827579021453857421875f, +.853372991085052490234375f,
    +.879167020320892333984375f, +.904959976673126220703125f, +.930754005908966064453125f, +.9516370296478271484375f,
    +.958085000514984130859375f, +.964533984661102294921875f, +.970982015132904052734375f, +.977430999279022216796875f,
    +.983879029750823974609375f, +.99032700061798095703125f, +.99677598476409912109375f};

const uint8_t g_codebooks[2][256] = {
    { /* normal model */
        4,  6,  5,  9,  4,  6,  5, 13,  4,  6,  5, 10,  4,  6,  5, 17,
        4,  6,  5,  9,  4,  6,  5, 14,  4,  6,  5, 10,  4,  6,  5, 21,
        4,  6,  5,  9,  4,  6,  5, 13,  4,  6,  5, 10,  4,  6,  5, 18,
        4,  6,  5,  9,  4,  6,  5, 14,  4,  6,  5, 10,  4,  6,  5, 25,
        4,  6,  5,  9,  4,  6,  5, 13,  4,  6,  5, 10,  4,  6,  5, 17,
        4,  6,  5,  9,  4,  6,  5, 14,  4,  6,  5, 10,  4,  6,  5, 22,
        4,  6,  5,  9,  4,  6,  5, 13,  4,  6,  5, 10,  4,  6,  5, 18,
        4,  6,  5,  9,  4,  6,  5, 14,  4,  6,  5, 10,  4,  6,  5,  0,
        4,  6,  5,  9,  4,  6,  5, 13,  4,  6,  5, 10,  4,  6,  5, 17,
        4,  6,  5,  9,  4,  6,  5, 14,  4,  6,  5, 10,  4,  6,  5, 21,
        4,  6,  5,  9,  4,  6,  5, 13,  4,  6,  5, 10,  4,  6,  5, 18,
        4,  6,  5,  9,  4,  6,  5, 14,  4,  6,  5, 10,  4,  6,  5, 26,
        4,  6,  5,  9,  4,  6,  5, 13,  4,  6,  5, 10,  4,  6,  5, 17,
        4,  6,  5,  9,  4,  6,  5, 14,  4,  6,  5, 10,  4,  6,  5, 22,
        4,  6,  5,  9,  4,  6,  5, 13,  4,  6,  5, 10,  4,  6,  5, 18,
        4,  6,  5,  9,  4,  6,  5, 14,  4,  6,  5, 10,  4,  6,  5,  2
    }, { /* large-pulse model */
        4, 11,  7, 15,  4, 12,  8, 19,  4, 11,  7, 16,  4, 12,  8, 23,
        4, 11,  7, 15,  4, 12,  8, 20,  4, 11,  7, 16,  4, 12,  8, 27,
        4, 11,  7, 15,  4, 12,  8, 19,  4, 11,  7, 16,  4, 12,  8, 24,
        4, 11,  7, 15,  4, 12,  8, 20,  4, 11,  7, 16,  4, 12,  8,  1,
        4, 11,  7, 15,  4, 12,  8, 19,  4, 11,  7, 16,  4, 12,  8, 23,
        4, 11,  7, 15,  4, 12,  8, 20,  4, 11,  7, 16,  4, 12,  8, 28,
        4, 11,  7, 15,  4, 12,  8, 19,  4, 11,  7, 16,  4, 12,  8, 24,
        4, 11,  7, 15,  4, 12,  8, 20,  4, 11,  7, 16,  4, 12,  8,  3,
        4, 11,  7, 15,  4, 12,  8, 19,  4, 11,  7, 16,  4, 12,  8, 23,
        4, 11,  7, 15,  4, 12,  8, 20,  4, 11,  7, 16,  4, 12,  8, 27,
        4, 11,  7, 15,  4, 12,  8, 19,  4, 11,  7, 16,  4, 12,  8, 24,
        4, 11,  7, 15,  4, 12,  8, 20,  4, 11,  7, 16,  4, 12,  8,  1,
        4, 11,  7, 15,  4, 12,  8, 19,  4, 11,  7, 16,  4, 12,  8, 23,
        4, 11,  7, 15,  4, 12,  8, 20,  4, 11,  7, 16,  4, 12,  8, 28,
        4, 11,  7, 15,  4, 12,  8, 19,  4, 11,  7, 16,  4, 12,  8, 24,
        4, 11,  7, 15,  4, 12,  8, 20,  4, 11,  7, 16,  4, 12,  8,  3
    }
};

enum { MDL_NORMAL = 0, MDL_LARGEPULSE = 1 };
struct Command { int nextModel, codeSize; float pulse; };
const Command kCommands[29] = {
    {MDL_LARGEPULSE, 8, 0.0f}, {MDL_LARGEPULSE, 7, 0.0f}, {MDL_NORMAL, 8, 0.0f}, {MDL_NORMAL, 7, 0.0f},
    {MDL_NORMAL, 2, 0.0f}, {MDL_NORMAL, 2, -1.0f}, {MDL_NORMAL, 2, +1.0f}, {MDL_NORMAL, 3, -1.0f},
    {MDL_NORMAL, 3, +1.0f}, {MDL_LARGEPULSE, 4, -2.0f}, {MDL_LARGEPULSE, 4, +2.0f}, {MDL_LARGEPULSE, 3, -2.0f},
    {MDL_LARGEPULSE, 3, +2.0f}, {MDL_LARGEPULSE, 5, -3.0f}, {MDL_LARGEPULSE, 5, +3.0f}, {MDL_LARGEPULSE, 4, -3.0f},
    {MDL_LARGEPULSE, 4, +3.0f}, {MDL_LARGEPULSE, 6, -4.0f}, {MDL_LARGEPULSE, 6, +4.0f}, {MDL_LARGEPULSE, 5, -4.0f},
    {MDL_LARGEPULSE, 5, +4.0f}, {MDL_LARGEPULSE, 7, -5.0f}, {MDL_LARGEPULSE, 7, +5.0f}, {MDL_LARGEPULSE, 6, -5.0f},
    {MDL_LARGEPULSE, 6, +5.0f}, {MDL_LARGEPULSE, 8, -6.0f}, {MDL_LARGEPULSE, 8, +6.0f}, {MDL_LARGEPULSE, 7, -6.0f},
    {MDL_LARGEPULSE, 7, +6.0f}};

struct Utk {
    const uint8_t *ptr = nullptr, *end = nullptr;
    bool parsedHeader = false;
    unsigned bitsValue = 0;
    int bitsCount = 0;
    int reducedBw = 0, multipulseThresh = 0;
    float fixedGains[64] = {};
    float rc[12] = {};
    float synthHistory[12] = {};
    float adaptCb[324] = {};
    float frame[432] = {};

    int ReadByte() { return ptr < end ? *ptr++ : 0; }
    int ReadI16() { int x = ReadByte(); return int16_t((x << 8) | ReadByte()); }
    int ReadBits(int count) {
        int ret = bitsValue & ((1 << count) - 1);
        bitsValue >>= count;
        bitsCount -= count;
        if (bitsCount < 8) { bitsValue |= ReadByte() << bitsCount; bitsCount += 8; }
        return ret;
    }
    void SetPtr(const uint8_t* p, const uint8_t* e) { ptr = p; end = e; bitsCount = 0; }

    void ParseHeader() {
        reducedBw = ReadBits(1);
        multipulseThresh = 32 - ReadBits(4);
        fixedGains[0] = 8.0f * (1 + ReadBits(4));
        float m = 1.04f + ReadBits(6) * 0.001f;
        for (int i = 1; i < 64; ++i) fixedGains[i] = fixedGains[i - 1] * m;
    }

    void Excitation(bool multipulse, float* out, int stride) {
        int i = 0;
        if (multipulse) {
            int model = 0;
            while (i < 108) {
                int cmd = g_codebooks[model][bitsValue & 0xFF];
                model = kCommands[cmd].nextModel;
                ReadBits(kCommands[cmd].codeSize);
                if (cmd > 3) {
                    out[i] = kCommands[cmd].pulse;
                    i += stride;
                } else if (cmd > 1) {
                    int count = 7 + ReadBits(6);
                    if (i + count * stride > 108) count = (108 - i) / stride;
                    while (count-- > 0) { out[i] = 0.0f; i += stride; }
                } else {
                    int x = 7;
                    while (ReadBits(1)) ++x;
                    if (!ReadBits(1)) x = -x;
                    out[i] = float(x);
                    i += stride;
                }
            }
        } else {
            while (i < 108) {
                if (!ReadBits(1)) out[i] = 0.0f;
                else if (!ReadBits(1)) out[i] = -2.0f;
                else out[i] = 2.0f;
                i += stride;
            }
        }
    }

    static void RcToLpc(const float* rc, float* lpc) {
        float tmp1[12], tmp2[12];
        for (int i = 10; i >= 0; --i) tmp2[1 + i] = rc[i];
        tmp2[0] = 1.0f;
        for (int i = 0; i < 12; ++i) {
            float x = -tmp2[11] * rc[11];
            for (int j = 10; j >= 0; --j) {
                x -= tmp2[j] * rc[j];
                tmp2[j + 1] = x * rc[j] + tmp2[j];
            }
            tmp1[i] = tmp2[0] = x;
            for (int j = 0; j < i; ++j) x -= tmp1[i - 1 - j] * lpc[j];
            lpc[i] = x;
        }
    }

    void Synthesis(int offset, int blocks) {
        float lpc[12];
        float* p = &frame[offset];
        RcToLpc(rc, lpc);
        for (int i = 0; i < blocks; ++i) {
            for (int j = 0; j < 12; ++j) {
                float x = *p;
                int k = 0;
                for (; k < j; ++k) x += lpc[k] * synthHistory[k - j + 12];
                for (; k < 12; ++k) x += lpc[k] * synthHistory[k - j];
                synthHistory[11 - j] = x;
                *p++ = x;
            }
        }
    }

    void DecodeFrame() {
        bool multipulse = false;
        float exc[5 + 108 + 5];
        float rcDelta[12];
        if (!bitsCount) { bitsValue = ReadByte(); bitsCount = 8; }
        if (!parsedHeader) { ParseHeader(); parsedHeader = true; }
        memset(exc, 0, 5 * sizeof(float));
        memset(exc + 5 + 108, 0, 5 * sizeof(float));
        for (int i = 0; i < 12; ++i) {
            int idx;
            if (i == 0) { idx = ReadBits(6); if (idx < multipulseThresh) multipulse = true; }
            else if (i < 4) idx = ReadBits(6);
            else idx = 16 + ReadBits(5);
            rcDelta[i] = (kRcTable[idx] - rc[i]) * 0.25f;
        }
        for (int i = 0; i < 4; ++i) {
            int lag = ReadBits(8);
            float pitchGain = float(ReadBits(4)) / 15.0f;
            float fixedGain = fixedGains[ReadBits(6)];
            if (!reducedBw) {
                Excitation(multipulse, exc + 5, 1);
            } else {
                int align = ReadBits(1), zero = ReadBits(1);
                Excitation(multipulse, exc + 5 + align, 2);
                if (zero) {
                    for (int j = 0; j < 54; ++j) exc[5 + (1 - align) + 2 * j] = 0.0f;
                } else {
                    float* q = exc + 5 + (1 - align);
                    for (int j = 0; j < 108; j += 2)
                        q[j] = q[j - 5] * 0.01803267933428287506103515625f - q[j - 3] * 0.114591561257839202880859375f +
                               q[j - 1] * 0.597385942935943603515625f + q[j + 1] * 0.597385942935943603515625f -
                               q[j + 3] * 0.114591561257839202880859375f + q[j + 5] * 0.01803267933428287506103515625f;
                    fixedGain *= 0.5f;
                }
            }
            for (int j = 0; j < 108; ++j) {
                // the adaptive codebook may reach into this frame (lag < 108): same layout as the reference struct
                int src = 108 * i + 216 - lag + j;
                float past = src < 324 ? adaptCb[src] : frame[src - 324];
                frame[108 * i + j] = fixedGain * exc[5 + j] + pitchGain * past;
            }
        }
        for (int i = 0; i < 324; ++i) adaptCb[i] = frame[108 + i];
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 12; ++j) rc[j] += rcDelta[j];
            Synthesis(12 * i, i < 3 ? 1 : 33);
        }
    }

    // MicroTalk rev. 3: a leading 0xEE byte means raw PCM samples overwrite part of the frame.
    void DecodeFrameRev3() {
        bool pcm = ReadByte() == 0xEE;
        DecodeFrame();
        --ptr;   // unread the bit reader's look-ahead byte
        bitsCount = 0;
        if (pcm) {
            int offset = ReadI16(), count = ReadI16();
            if (offset < 0 || offset > 432 || count < 0 || count > 432 - offset) { ptr = end; return; }
            for (int i = 0; i < count; ++i) frame[offset + i] = float(ReadI16());
        }
    }
};

uint32_t Rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }

}  // namespace

bool DecodeStream(const uint8_t* p, size_t avail, std::vector<int16_t>& out, int* sampleRate) {
    if (avail < 16 || memcmp(p, "SCHl", 4)) return false;
    // PT header: tag/len/value triples; 0x82 channels (default 1), 0x84 sample rate, 0x85 samples, 0xA0 codec
    size_t o = 12, hdrEnd = Rd32(p + 4);
    int rate = 22050, codec = -1, channels = 1;
    uint32_t total = 0;
    while (o < hdrEnd && o + 2 <= avail) {
        int tag = p[o++];
        if (tag == 0xFF) break;
        if (tag >= 0xFC) continue;
        int n = p[o++];
        uint32_t v = 0;
        for (int i = 0; i < n && o < avail; ++i) v = (v << 8) | p[o++];
        if (tag == 0x82) channels = int(v);
        else if (tag == 0x84) rate = int(v);
        else if (tag == 0x85) total = v;
        else if (tag == 0xA0) codec = int(v);
    }
    if (codec != 4 && codec != 0x16) return false;   // MT10:1 / MT5:1
    if (channels < 1 || channels > 2) return false;
    if (sampleRate) *sampleRate = rate;
    out.clear();
    out.reserve(total);
    Utk* u = new Utk();
    o = hdrEnd;
    while (o + 8 <= avail) {
        uint32_t size = Rd32(p + o + 4);
        if (size < 8 || o + size > avail) break;
        if (!memcmp(p + o, "SCEl", 4)) break;
        // SCDl: size, samples, one data offset per channel, then the channels' data (each starts with one skipped byte).
        // B61: MW's bullhorn banks are stereo with the channels nearly opposite in phase (correlation -0.67: a mono mix
        // cancels the voice). U2 adaptation (the chatter device is mono): the first channel, at the level of the mono speech.
        const uint32_t data = 0x0C + 4 * uint32_t(channels);
        if (!memcmp(p + o, "SCDl", 4) && size > data + 1) {
            uint32_t samples = Rd32(p + o + 8);
            const uint32_t from = data + Rd32(p + o + 0x0C);
            const uint32_t to = channels > 1 ? data + Rd32(p + o + 0x10) : size;
            if (from + 1 >= to || to > size) break;
            u->SetPtr(p + o + from + 1, p + o + to);
            while (samples > 0) {
                u->DecodeFrameRev3();
                uint32_t n = samples < 432 ? samples : 432;
                for (uint32_t i = 0; i < n; ++i) {
                    float x = u->frame[i];
                    int s = int(x >= 0 ? x + 0.5f : x - 0.5f);
                    out.push_back(int16_t(s < -32768 ? -32768 : s > 32767 ? 32767 : s));
                }
                samples -= n;
            }
        }
        o += size;
    }
    delete u;
    return !out.empty();
}

}  // namespace mtalk
