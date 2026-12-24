// Most Wanted FEng screen player (see mwfe.h).
//
// Formats, as read from MW's files (tools/fng.py, tools/mw_hud.py):
//  * Bundle chunks: u32 id, u32 size. Screen package = chunk 0x30203 holding 'FEn\xE7' + 4-char tagged chunks:
//    'PkHd', 'TypS', 'Res\xCC' { 'RsNm' resource names (NUL separated), 'RsRq' }, 'Obj\xCC' { 'Butn',
//    'FOb\xEA' per object { 'ObjD', 'Scrp'..., 'MsgR' } }.
//  * ObjD and Scrp hold 2-char tagged fields (tag, u16 size): 'Ot' type (1 image, 2 string, 5 group,
//    12 multi-image), 'Oh' name hash, 'OP' {guid, hash, flags (bit 0 hidden), resource}, 'PA' parent guid,
//    'SA' data, 'St' UTF-16 text, 'Sj' justification, 'M1' mask texture hash.
//    Data, in 32-bit words: 0-3 colour (B, G, R, A ints), 4-6 pivot, 7-9 position (centre), 10-13 rotation
//    quaternion, 14-16 size, 17-20 UV top-left / bottom-right; multi-image adds 21-32 the mask UVs (TL1..TL3,
//    BR1..BR3) and 33-35 the mask pivot and rotation in degrees (MW sets word 35, speed.exe 0x514FB0).
//    Scripts: 'Sh' {hash, length ms, flags (bit 0 loop), tracks}, 'Sc' next script, per track 'FI' {type,
//    value bytes, ...}, 'To' data word offset, 'Kd' keys {i32 time, value}: the first (time -1) is the base
//    value, the timed ones are offsets added to it.
//  * Texture packs: chunk 0xB3300000 { 0xB3310000 { 33310002 hashes, 33310004 0x7C-byte infos (hash +0x24,
//    data offset +0x30, palette offset +0x34, size +0x38, palette size +0x3C, width/height +0x44, kind +0x4A
//    (0x81 = 8-bit palettised)), 33310005 0x20-byte formats (FourCC +0x18: DXT1/DXT3/DXT5) }, 0xB3320000 { 33320002 pixel data (+0x78) } }.
//    Texture names hash upper-cased without the extension.
//  * Font: chunk 0x30201 with 'FNTF' (glyph count +0x14, line height +0x24, 16-byte glyphs at +0x80:
//    u16 code, u8 w, h, u16 u, v, u8 -, s8 x offset, u8 y offset, u8 kerning pairs, u16 kerning index, u16
//    advance) over the FONT_MW_BODY texture.
#include "mwfe.h"
#include "overlay.h"
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <functional>
#include <algorithm>
#include <ctype.h>
#include <deque>
#include "u2hud.h"

void Log(const char* fmt, ...);

#ifndef MAKEFOURCC
#define MAKEFOURCC(a, b, c, d) (uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8) | (uint32_t(uint8_t(c)) << 16) | (uint32_t(uint8_t(d)) << 24))
#endif

namespace mwfe {

struct Key { int time; uint32_t v[4]; };
struct Track { int offset = 0, words = 0, type = 0; std::vector<Key> keys; };
// FEng script events ('EV'): at `time` (ms) into the script, message `msg` goes to object `target` (by guid) or, with
// FFFFFFFC, to the whole screen. MW's HUD needs them: GENERIC_ICONS' APPEAR sends 456B3A5B, which plays
// TOTAL_INFRACTIONS_TEXT's 001CA7C0 (the infraction count on the shield); its LEAVE sends F2D284F9 (HIDE).
struct Event { uint32_t msg, target; int time; };
struct Script { uint32_t hash = 0, flags = 0, chain = 0; int length = 0; std::vector<Track> tracks; std::vector<Event> events; };

// FEng message responders ('MsgR'): when the object receives message `msg` it runs its responses in order.
// Response type 0 plays script `what` on the object; type 1 sends message `what` on to object `target` (by guid)
// or, with target FFFFFFFC, to the whole screen. Other types (sounds, flow control) aren't used by the mod.
struct Response { uint32_t type, what, target; };
struct Handler { uint32_t msg; std::vector<Response> responses; };

struct Obj {
    std::vector<Handler> handlers;
    uint32_t guid = 0, hash = 0, type = 0, parentGuid = 0, maskHash = 0, just = 0;
    int pkg = -1;         // package id
    int order = 0;        // position in its package: at equal depth the earlier object is in front (FEng)
    uint32_t label = 0;   // 'SH': MW's language string shown by a text object ('St' is only the placeholder)
    std::string resName;
    int tex = 0, mask = 0;
    bool hidden = false;
    DWORD gameFont[2] = {0, 0};   // NF21: drawn in U2's font with these colours (line 1, the rest); 0 = MW's font
    bool console = false;   // FEng flag 0x40: MW PC never shows it (0x514CC0 refuses), e.g. the console button prompts
    uint32_t d[36] = {};
    std::vector<Script> scripts;
    int cur = -1;
    float time = 0;
    std::string text;
    std::vector<Obj*> kids;
    Obj* parent = nullptr;
};

void QueueEvents(Obj* o, float from, float to);

namespace {

struct Glyph { int w, h, u, v, xoff, yoff, adv; };

std::deque<Obj> g_objs;                         // all packages' objects (a deque keeps pointers valid)
std::vector<std::map<uint32_t, Obj*>> g_byHash;  // per package
std::map<std::string, int> g_packages;          // name -> package id
std::vector<std::pair<size_t, size_t>> g_ranges;   // per package: first object, end
std::vector<bool> g_active;   // per package: on screen (MW runs only the screens it has pushed)
std::map<uint32_t, int> g_texCache;             // texture name hash -> overlay texture
bool g_loaded = false;
int g_fontTex = 0;
float g_lineHeight = 23;
Glyph g_glyphs[256] = {};
bool g_haveGlyph[256] = {};
float g_screenW = 1280, g_screenH = 720;

inline uint32_t Rd32(const BYTE* p) { return *reinterpret_cast<const uint32_t*>(p); }
inline float F(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }
inline uint32_t W(float f) { uint32_t w; memcpy(&w, &f, 4); return w; }
inline uint16_t Tag2(char a, char b) { return uint16_t(uint8_t(a) | (uint8_t(b) << 8)); }

std::vector<BYTE> ReadAll(const std::string& path) {
    std::vector<BYTE> out;
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") || !f) return out;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0) {
        out.resize(size_t(n));
        if (fread(out.data(), 1, out.size(), f) != out.size()) out.clear();
    }
    fclose(f);
    return out;
}

uint32_t HashUpper(const std::string& s) {
    uint32_t h = 0xFFFFFFFF;
    for (char c : s) h = h * 33 + uint8_t(toupper(uint8_t(c)));
    return h;
}

template <class Fn> void Chunks(const BYTE* p, size_t n, Fn fn) {
    size_t o = 0;
    while (o + 8 <= n) {
        uint32_t id = Rd32(p + o), sz = Rd32(p + o + 4);
        if (o + 8 + size_t(sz) > n) break;
        fn(id, p + o + 8, size_t(sz));
        o += 8 + size_t(sz);
    }
}

// FEng's 4-char tagged chunks; containers end their tag in 0xCC or 0xEA.
template <class Fn> void Tags(const BYTE* p, size_t n, Fn fn) {
    size_t o = 0;
    while (o + 8 <= n) {
        uint32_t sz = Rd32(p + o + 4);
        if (o + 8 + size_t(sz) > n) break;
        fn(p + o, p + o + 8, size_t(sz));
        o += 8 + size_t(sz);
    }
}

template <class Fn> void Fields(const BYTE* p, size_t n, Fn fn) {
    size_t o = 0;
    while (o + 4 <= n) {
        uint16_t tag = *reinterpret_cast<const uint16_t*>(p + o), sz = *reinterpret_cast<const uint16_t*>(p + o + 2);
        if (o + 4 + sz > n) break;
        fn(tag, p + o + 4, size_t(sz));
        o += 4 + size_t(sz);
    }
}

Script ParseScript(const BYTE* p, size_t n) {
    Script s;
    Track* t = nullptr;
    Fields(p, n, [&](uint16_t tag, const BYTE* v, size_t sz) {
        if (tag == Tag2('S', 'h') && sz >= 16) {
            s.hash = Rd32(v); s.length = int(Rd32(v + 4)); s.flags = Rd32(v + 8);
        } else if (tag == Tag2('S', 'c') && sz >= 4) {
            s.chain = Rd32(v);
        } else if (tag == Tag2('E', 'V')) {
            for (size_t o = 0; o + 12 <= sz; o += 12) s.events.push_back({Rd32(v + o), Rd32(v + o + 4), int(Rd32(v + o + 8))});
        } else if (tag == Tag2('F', 'I') && sz >= 2) {
            s.tracks.emplace_back();
            t = &s.tracks.back();
            t->type = v[0];
            t->words = v[1] / 4;
        } else if (tag == Tag2('T', 'o') && t && sz >= 4) {
            t->offset = int(Rd32(v));
        } else if (tag == Tag2('K', 'd') && t && t->words > 0 && t->words <= 4) {
            size_t step = 4 + size_t(t->words) * 4;
            for (size_t o = 0; o + step <= sz; o += step) {
                Key k{int(Rd32(v + o)), {}};
                for (int i = 0; i < t->words; ++i) k.v[i] = Rd32(v + o + 4 + 4 * i);
                t->keys.push_back(k);
            }
        }
    });
    return s;
}

// EA JDLZ (header: 'JDLZ', 2, flags, u32 size, u32 compressed size; two flag bytes steer literals and two kinds
// of back-reference).
std::vector<BYTE> Jdlz(const BYTE* in, size_t n) {
    std::vector<BYTE> out;
    if (n < 16 || memcmp(in, "JDLZ", 4) || in[4] != 2) return out;
    out.resize(Rd32(in + 8));
    size_t r = 16, w = 0;
    unsigned f1 = 1, f2 = 1;
    while (r < n && w < out.size()) {
        if (f1 == 1) { if (r >= n) break; f1 = in[r++] | 0x100; }
        if (f2 == 1) { if (r >= n) break; f2 = in[r++] | 0x100; }
        if (f1 & 1) {
            if (r + 1 >= n) break;
            size_t len, off;
            if (f2 & 1) { len = (in[r + 1] | ((in[r] & 0xF0) << 4)) + 3; off = (in[r] & 0x0F) + 1; }
            else { off = (in[r + 1] | ((in[r] & 0xE0) << 3)) + 17; len = (in[r] & 0x1F) + 3; }
            r += 2;
            if (off > w) break;
            for (size_t i = 0; i < len && w < out.size(); ++i, ++w) out[w] = out[w - off];
            f2 >>= 1;
        } else {
            out[w++] = in[r++];
        }
        f1 >>= 1;
    }
    return out;
}

bool HasName(const BYTE* p, size_t n, const char* name) {
    size_t len = strlen(name);
    for (size_t i = 0; i + len <= n && i < 0x200; ++i)
        if (!memcmp(p + i, name, len)) return true;
    return false;
}

bool LoadPackage(const std::vector<BYTE>& bundle, const char* package) {
    const BYTE* pkg = nullptr;
    size_t pkgSize = 0;
    std::vector<BYTE> expanded;
    Chunks(bundle.data(), bundle.size(), [&](uint32_t id, const BYTE* p, size_t n) {
        if ((id != 0x30203 && id != 0x30210) || pkg) return;
        if (id == 0x30210 && n >= 20 && !memcmp(p + 4, "JDLZ", 4)) {   // most screens: name hash + JDLZ block
            std::vector<BYTE> d = Jdlz(p + 4, n - 4);
            if (!d.empty() && HasName(d.data(), d.size(), package)) { expanded = std::move(d); pkg = expanded.data(); pkgSize = expanded.size(); }
        } else if (HasName(p, n, package)) {
            pkg = p; pkgSize = n;
        }
    });
    if (!pkg) return false;
    size_t first = g_objs.size();
    g_byHash.emplace_back();
    size_t start = 0;
    while (start + 4 <= pkgSize && memcmp(pkg + start, "PkHd", 4)) ++start;
    std::vector<std::string> res;
    Tags(pkg + start, pkgSize - start, [&](const BYTE* tag, const BYTE* p, size_t n) {
        if (!memcmp(tag, "Res\xCC", 4)) {
            Tags(p, n, [&](const BYTE* t2, const BYTE* q, size_t m) {
                if (memcmp(t2, "RsNm", 4)) return;
                size_t o = 0;
                while (o < m) {
                    std::string s(reinterpret_cast<const char*>(q + o), strnlen(reinterpret_cast<const char*>(q + o), m - o));
                    res.push_back(s);
                    o += s.size() + 1;
                }
            });
        } else if (!memcmp(tag, "Obj\xCC", 4)) {
            Tags(p, n, [&](const BYTE* t2, const BYTE* q, size_t m) {
                if (memcmp(t2, "FOb\xEA", 4)) return;
                Obj o;
                Tags(q, m, [&](const BYTE* t3, const BYTE* r, size_t k) {
                    if (!memcmp(t3, "ObjD", 4)) {
                        Fields(r, k, [&](uint16_t tg, const BYTE* v, size_t sz) {
                            if (tg == Tag2('O', 't') && sz >= 4) o.type = Rd32(v);
                            else if (tg == Tag2('O', 'P') && sz >= 16) {
                                o.guid = Rd32(v); o.hash = Rd32(v + 4); o.console = (Rd32(v + 8) & 0x40) != 0; o.hidden = (Rd32(v + 8) & 1) || o.console;
                                uint32_t ri = Rd32(v + 12);
                                if (ri < res.size()) o.resName = res[ri];
                            } else if (tg == Tag2('P', 'A') && sz >= 4) o.parentGuid = Rd32(v);
                            else if (tg == Tag2('S', 'A')) {
                                memcpy(o.d, v, sz < sizeof(o.d) ? sz : sizeof(o.d));
                                if (sz < 84) { o.d[17] = W(0); o.d[18] = W(0); o.d[19] = W(1); o.d[20] = W(1); }
                            } else if (tg == Tag2('S', 't')) {
                                o.text.clear();
                                for (size_t i = 0; i + 1 < sz; i += 2) {
                                    wchar_t c = *reinterpret_cast<const wchar_t*>(v + i);
                                    if (!c) break;
                                    o.text += c < 128 ? char(c) : '?';
                                }
                            } else if (tg == Tag2('S', 'j') && sz >= 4) o.just = Rd32(v);
                            else if (tg == Tag2('S', 'H') && sz >= 4) o.label = Rd32(v);
                            else if (tg == Tag2('M', '1') && sz >= 4) o.maskHash = Rd32(v);
                        });
                    } else if (!memcmp(t3, "Scrp", 4)) {
                        o.scripts.push_back(ParseScript(r, k));
                    } else if (!memcmp(t3, "MsgR", 4)) {
                        Fields(r, k, [&](uint16_t tg, const BYTE* v, size_t sz) {
                            if (sz < 4) return;
                            if (tg == Tag2('M', 'i')) o.handlers.push_back({Rd32(v), {}});
                            else if (o.handlers.empty()) return;
                            else if (tg == Tag2('R', 'i')) o.handlers.back().responses.push_back({Rd32(v), 0, 0});
                            else if (tg == Tag2('R', 'u') && !o.handlers.back().responses.empty()) o.handlers.back().responses.back().what = Rd32(v);
                            else if (tg == Tag2('R', 't') && !o.handlers.back().responses.empty()) o.handlers.back().responses.back().target = Rd32(v);
                        });
                    }
                });
                g_objs.push_back(std::move(o));
            });
        }
    });
    // links, within this package
    std::map<uint32_t, Obj*> byGuid;
    for (size_t i = first; i < g_objs.size(); ++i) byGuid[g_objs[i].guid] = &g_objs[i];
    for (size_t i = first; i < g_objs.size(); ++i) {
        Obj& o = g_objs[i];
        g_byHash.back().emplace(o.hash, &o);
        auto it = byGuid.find(o.parentGuid);
        if (o.parentGuid && it != byGuid.end()) { o.parent = it->second; it->second->kids.push_back(&o); }
    }
    return g_objs.size() > first;
}

// NF21: one texture can be loaded upscaled (LoadTextureUpscaled): its DXT pixels are decoded, enlarged with
// Catmull-Rom bicubic filtering on premultiplied colour, and the alpha edge tightened so the outline stays crisp.
uint32_t g_upscaleHash = 0;
int g_upscaleFactor = 1;

void DecodeDxt(const BYTE* src, int w, int h, overlay::TexFormat fmt, std::vector<uint32_t>& out) {   // B,G,R,A bytes
    out.assign(size_t(w) * h, 0);
    const int bw = (w + 3) / 4, bh = (h + 3) / 4, bytes = fmt == overlay::TEX_DXT1 ? 8 : 16;
    for (int by = 0; by < bh; ++by)
        for (int bx = 0; bx < bw; ++bx) {
            const BYTE* b = src + (size_t(by) * bw + bx) * bytes;
            const BYTE* col = fmt == overlay::TEX_DXT1 ? b : b + 8;
            const uint16_t c0 = uint16_t(col[0] | col[1] << 8), c1 = uint16_t(col[2] | col[3] << 8);
            int r[4], g[4], bl[4], a[16];
            auto unpack = [](uint16_t c, int& R, int& G, int& B) {
                R = (c >> 11 & 31) * 255 / 31; G = (c >> 5 & 63) * 255 / 63; B = (c & 31) * 255 / 31;
            };
            unpack(c0, r[0], g[0], bl[0]); unpack(c1, r[1], g[1], bl[1]);
            const bool four = fmt != overlay::TEX_DXT1 || c0 > c1;
            if (four) {
                r[2] = (2 * r[0] + r[1]) / 3; g[2] = (2 * g[0] + g[1]) / 3; bl[2] = (2 * bl[0] + bl[1]) / 3;
                r[3] = (r[0] + 2 * r[1]) / 3; g[3] = (g[0] + 2 * g[1]) / 3; bl[3] = (bl[0] + 2 * bl[1]) / 3;
            } else {
                r[2] = (r[0] + r[1]) / 2; g[2] = (g[0] + g[1]) / 2; bl[2] = (bl[0] + bl[1]) / 2;
                r[3] = g[3] = bl[3] = 0;
            }
            for (int i = 0; i < 16; ++i) a[i] = 255;
            if (fmt == overlay::TEX_DXT3) {
                for (int i = 0; i < 16; ++i) a[i] = ((b[i / 2] >> (4 * (i & 1))) & 15) * 17;
            } else if (fmt == overlay::TEX_DXT5) {
                int al[8] = {b[0], b[1]};
                if (al[0] > al[1]) for (int i = 1; i < 7; ++i) al[i + 1] = ((7 - i) * al[0] + i * al[1]) / 7;
                else { for (int i = 1; i < 5; ++i) al[i + 1] = ((5 - i) * al[0] + i * al[1]) / 5; al[6] = 0; al[7] = 255; }
                uint64_t bits = 0;
                for (int i = 0; i < 6; ++i) bits |= uint64_t(b[2 + i]) << (8 * i);
                for (int i = 0; i < 16; ++i) a[i] = al[(bits >> (3 * i)) & 7];
            }
            const uint32_t idx = uint32_t(col[4] | col[5] << 8 | col[6] << 16 | uint32_t(col[7]) << 24);
            for (int i = 0; i < 16; ++i) {
                const int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                if (x >= w || y >= h) continue;
                const int k = (idx >> (2 * i)) & 3;
                const int A = fmt == overlay::TEX_DXT1 && !four && k == 3 ? 0 : a[i];
                out[size_t(y) * w + x] = uint32_t(bl[k]) | uint32_t(g[k]) << 8 | uint32_t(r[k]) << 16 | uint32_t(A) << 24;
            }
        }
}

std::vector<uint32_t> Upscale(const std::vector<uint32_t>& src, int w, int h, int f) {
    const int W = w * f, H = h * f;
    std::vector<float> pm(size_t(w) * h * 4);   // premultiplied B, G, R, A in 0..1
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        const float a = float(src[i] >> 24) / 255.0f;
        for (int c = 0; c < 3; ++c) pm[i * 4 + c] = float(src[i] >> (8 * c) & 255) / 255.0f * a;
        pm[i * 4 + 3] = a;
    }
    auto cr = [](float t, float p0, float p1, float p2, float p3) {
        return 0.5f * (2 * p1 + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (-p0 + 3 * p1 - 3 * p2 + p3) * t * t * t);
    };
    auto at = [&](int x, int y, int c) {
        x = x < 0 ? 0 : x >= w ? w - 1 : x; y = y < 0 ? 0 : y >= h ? h - 1 : y;
        return pm[(size_t(y) * w + x) * 4 + c];
    };
    std::vector<uint32_t> out(size_t(W) * H);
    for (int Y = 0; Y < H; ++Y)
        for (int X = 0; X < W; ++X) {
            const float sx = (X + 0.5f) / f - 0.5f, sy = (Y + 0.5f) / f - 0.5f;
            const int ix = int(floorf(sx)), iy = int(floorf(sy));
            const float tx = sx - ix, ty = sy - iy;
            float v[4];
            for (int c = 0; c < 4; ++c) {
                float row[4];
                for (int j = 0; j < 4; ++j)
                    row[j] = cr(tx, at(ix - 1, iy - 1 + j, c), at(ix, iy - 1 + j, c), at(ix + 1, iy - 1 + j, c), at(ix + 2, iy - 1 + j, c));
                v[c] = cr(ty, row[0], row[1], row[2], row[3]);
            }
            const float a0 = fminf(1.0f, fmaxf(0.0f, v[3]));
            float t = fminf(1.0f, fmaxf(0.0f, (a0 - 0.2f) / 0.6f));   // tightened alpha edge
            const float a = t * t * (3 - 2 * t);
            uint32_t px = uint32_t(a * 255.0f + 0.5f) << 24;
            for (int c = 0; c < 3; ++c) {
                const float col = a0 > 0.001f ? fminf(1.0f, fmaxf(0.0f, v[c] / a0)) : 0.0f;
                px |= uint32_t(col * 255.0f + 0.5f) << (8 * c);
            }
            out[size_t(Y) * W + X] = px;
        }
    return out;
}

int CreateMaybeUpscaled(uint32_t hash, int w, int h, overlay::TexFormat fmt, const BYTE* px, size_t size) {
    if (hash != g_upscaleHash || g_upscaleFactor <= 1 || fmt == overlay::TEX_ARGB8) return overlay::CreateTexture(w, h, fmt, px, size);
    std::vector<uint32_t> rgba;
    DecodeDxt(px, w, h, fmt, rgba);
    std::vector<uint32_t> big = Upscale(rgba, w, h, g_upscaleFactor);
    Log("mw hud: texture %08X %dx%d upscaled x%d", hash, w, h, g_upscaleFactor);
    return overlay::CreateTexture(w * g_upscaleFactor, h * g_upscaleFactor, overlay::TEX_ARGB8, big.data(), big.size() * 4);
}

// Texture packs: every texture whose name hash is wanted becomes an overlay texture.
void LoadTextures(const std::vector<BYTE>& file, std::map<uint32_t, int>& want) {
    std::function<void(const BYTE*, size_t)> walk;
    auto tpk = [&](const BYTE* p, size_t n) {
        std::map<uint32_t, std::pair<const BYTE*, size_t>> c;
        std::function<void(const BYTE*, size_t)> inner = [&](const BYTE* q, size_t m) {
            Chunks(q, m, [&](uint32_t id, const BYTE* r, size_t k) {
                if (id == 0xB3310000 || id == 0xB3320000) inner(r, k);
                else if (id) c[id] = {r, k};
            });
        };
        inner(p, n);
        if (c.count(0x33310003) && !c.count(0x33310004)) {
            // compressed pack (GLOBAL\DYNTEX.BIN): 24-byte index entries {hash, file offset, packed size, ...}; each
            // texture is its own JDLZ block holding the pixels followed by its 0x7C info and 0x20 format records
            const BYTE* idx = c[0x33310003].first;
            for (size_t i = 0; i + 1 <= c[0x33310003].second / 24; ++i) {
                uint32_t hash = Rd32(idx + 24 * i), off = Rd32(idx + 24 * i + 4), packed = Rd32(idx + 24 * i + 8);
                auto it = want.find(hash);
                if (it == want.end() || it->second || size_t(off) + packed > file.size()) continue;
                std::vector<BYTE> t = Jdlz(file.data() + off, packed);
                if (t.size() < 0x9C) { Log("mw hud: compressed texture %08X at %X didn't unpack", hash, off); continue; }
                const BYTE* info = t.data() + t.size() - 0x9C;
                const BYTE* format = t.data() + t.size() - 0x20;
                uint32_t size = Rd32(info + 0x38);   // pixels start the block (+0x30 holds a stale pointer here)
                int w = *reinterpret_cast<const uint16_t*>(info + 0x44), h = *reinterpret_cast<const uint16_t*>(info + 0x46);
                if (w <= 0 || h <= 0 || size > t.size() - 0x9C) continue;
                uint32_t fourcc = 0;   // the FourCC sits at +0x14 of these trailing format records
                for (int k = 0; k + 4 <= 0x20; k += 4)
                    if (!memcmp(format + k, "DXT", 3)) { fourcc = Rd32(format + k); break; }
                overlay::TexFormat fmt = fourcc == MAKEFOURCC('D', 'X', 'T', '1') ? overlay::TEX_DXT1
                                       : fourcc == MAKEFOURCC('D', 'X', 'T', '5') ? overlay::TEX_DXT5
                                       : fourcc == MAKEFOURCC('D', 'X', 'T', '3') ? overlay::TEX_DXT3 : overlay::TEX_ARGB8;
                it->second = CreateMaybeUpscaled(hash, w, h, fmt, t.data(), size);
                Log("mw hud: compressed texture %08X %dx%d -> %d", hash, w, h, it->second);
            }
            return;
        }
        if (!c.count(0x33310004) || !c.count(0x33320002)) return;
        const BYTE* infos = c[0x33310004].first;
        size_t count = c[0x33310004].second / 0x7C;
        const BYTE* formats = c.count(0x33310005) && c[0x33310005].second >= count * 0x20 ? c[0x33310005].first : nullptr;
        const BYTE* base = c[0x33320002].first + 0x78;
        const BYTE* end = c[0x33320002].first + c[0x33320002].second;
        for (size_t i = 0; i < count; ++i) {
            const BYTE* info = infos + 0x7C * i;
            uint32_t hash = Rd32(info + 0x24);
            auto it = want.find(hash);
            if (it == want.end() || it->second) continue;
            uint32_t place = Rd32(info + 0x30), palPlace = Rd32(info + 0x34), size = Rd32(info + 0x38), palSize = Rd32(info + 0x3C);
            int w = *reinterpret_cast<const uint16_t*>(info + 0x44), h = *reinterpret_cast<const uint16_t*>(info + 0x46);
            int kind = info[0x4A];
            if (base + place + size > end || w <= 0 || h <= 0) continue;
            const BYTE* px = base + place;
            int id = 0;
            // 8-bit palettised: kind 0x81, and 0x08 with a 256-colour palette (the GIcon particle textures FX_MARKER_BG,
            // FX_WORLD_PURSUITBREAKER, FX_HIDE_CAR_ICON; read as DXT3 before, which left their alpha near zero)
            if ((kind == 0x81 || kind == 0x08) && palSize >= 1024 && base + palPlace + palSize <= end && size >= uint32_t(w * h)) {
                const uint32_t* pal = reinterpret_cast<const uint32_t*>(base + palPlace);   // B, G, R, A bytes
                std::vector<uint32_t> argb(size_t(w) * h);
                for (size_t k = 0; k < argb.size(); ++k) argb[k] = pal[px[k]];
                id = overlay::CreateTexture(w, h, overlay::TEX_ARGB8, argb.data(), argb.size() * 4);
            } else {
                // the format record names the compression (FourCC at +0x18); DXT3 and DXT5 share a size
                uint32_t fourcc = formats ? Rd32(formats + 0x20 * i + 0x18) : 0;
                overlay::TexFormat fmt = fourcc == MAKEFOURCC('D', 'X', 'T', '1') ? overlay::TEX_DXT1
                                       : fourcc == MAKEFOURCC('D', 'X', 'T', '3') ? overlay::TEX_DXT3
                                       : fourcc == MAKEFOURCC('D', 'X', 'T', '5') ? overlay::TEX_DXT5
                                       : size >= uint32_t(w * h * 4) ? overlay::TEX_ARGB8
                                       : size >= uint32_t(w * h) ? overlay::TEX_DXT3 : overlay::TEX_DXT1;
                id = CreateMaybeUpscaled(hash, w, h, fmt, px, size);
            }
            it->second = id;
        }
    };
    walk = [&](const BYTE* p, size_t n) {
        Chunks(p, n, [&](uint32_t id, const BYTE* q, size_t m) {
            if (id == 0xB3300000) tpk(q, m);
            else if (id & 0x80000000) walk(q, m);
        });
    };
    walk(file.data(), file.size());
}

void LoadFont(const std::vector<BYTE>& file) {
    Chunks(file.data(), file.size(), [&](uint32_t id, const BYTE* p, size_t n) {
        if (id != 0x30201) return;
        for (size_t o = 0; o + 0x80 <= n; o += 4) {
            if (memcmp(p + o, "FNTF", 4)) continue;
            uint32_t count = Rd32(p + o + 0x14);
            g_lineHeight = float(Rd32(p + o + 0x24));
            for (uint32_t i = 0; i < count && o + 0x80 + 16 * (i + 1) <= n; ++i) {
                const BYTE* g = p + o + 0x80 + 16 * i;
                int code = *reinterpret_cast<const uint16_t*>(g);
                if (code < 0 || code > 255) continue;
                g_glyphs[code] = {g[2], g[3], *reinterpret_cast<const uint16_t*>(g + 4), *reinterpret_cast<const uint16_t*>(g + 6),
                                  int(int8_t(g[9])), int(g[10]),
                                  *reinterpret_cast<const uint16_t*>(g + 14)};
                g_haveGlyph[code] = true;
            }
            return;
        }
    });
}

Script* FindScript(Obj* o, uint32_t hash) {
    for (auto& s : o->scripts) if (s.hash == hash) return &s;
    return nullptr;
}

void Apply(Obj* o) {
    if (o->cur < 0) return;
    const Script& s = o->scripts[size_t(o->cur)];
    int t = int(o->time);
    for (const Track& tr : s.tracks) {
        if (tr.keys.empty() || tr.offset < 0 || tr.offset + tr.words > 36) continue;
        // the first key (time -1) is the base value; the timed keys after it are offsets from the base
        const Key& base = tr.keys[0];
        const Key* a = nullptr;
        const Key* b = nullptr;
        for (size_t i = 1; i < tr.keys.size(); ++i) {
            const Key& k = tr.keys[i];
            if (k.time <= t) { a = &k; continue; }
            b = &k;
            break;
        }
        if (!a) a = b;   // before the first key: hold it
        float f = 0;
        if (a && b && a != b && b->time > a->time) {
            f = float(t - a->time) / float(b->time - a->time);
            if (f < 0) f = 0;
            if (f > 1) f = 1;
        }
        for (int i = 0; i < tr.words; ++i) {
            if (!a) { o->d[tr.offset + i] = base.v[i]; continue; }
            uint32_t va = a->v[i], vb = (b && a != b) ? b->v[i] : va;
            if (tr.type == 6) o->d[tr.offset + i] = uint32_t(int(base.v[i]) + int(int(va) + (int(vb) - int(va)) * f));   // colour ints
            else o->d[tr.offset + i] = W(F(base.v[i]) + F(va) + (F(vb) - F(va)) * f);
        }
    }
}

// ---- drawing ----
int g_anchor = 0;
float g_sx = 1, g_sy = 1;   // accumulated group scale: a group's size scales everything inside it (FEng)
bool g_placed = false, g_mirror = false;
float g_pivX, g_pivY, g_scrX, g_scrY, g_scale;
float ScreenX(float x) {
    float s = g_screenH / 480.0f;
    if (g_placed) return g_scrX + (g_mirror ? g_pivX - x : x - g_pivX) * s * g_scale;
    // U2 adaptation (user 2026-11-02: the MW HUD follows U2's HUD at any resolution): MW pins its left/right widgets to
    // the screen edges; here they take the side offsets U2's widescreen-fixed HUD uses (u2hud), so they move with it
    if (g_anchor < 0) return u2hud::X(x, u2hud::INFO);    // MW top left: the infractions, beside U2's info panel
    if (g_anchor > 0) return u2hud::X(x, u2hud::BANK);    // MW top right: the timer/bounty board, under U2's Bank box
    return g_screenW * 0.5f + x * s;
}
float ScreenY(float y) {
    if (g_placed) return g_scrY + (y - g_pivY) * (g_screenH / 480.0f) * g_scale;
    if (g_anchor < 0) return u2hud::Y(y, u2hud::INFO);
    if (g_anchor > 0) return u2hud::Y(y, u2hud::BANK);
    return (y + 240.0f) * (g_screenH / 480.0f);
}

bool g_u2Colours = false, g_u2EvadeBlue = false;   // SetU2Colours

DWORD Color(const float c[4]) {
    auto b = [](float v) { int i = int(v * 255.0f + 0.5f); return i < 0 ? 0 : i > 255 ? 255 : i; };
    const DWORD argb = (DWORD(b(c[3])) << 24) | (DWORD(b(c[2])) << 16) | (DWORD(b(c[1])) << 8) | DWORD(b(c[0]));   // stored B, G, R, A
    return U2Colour(argb);
}

// Rotation inherited from the groups above the object being drawn (FEng turns a group's children with it, e.g. the
// busted ticket is tilted 8 degrees); identity outside whole-screen drawing.
float g_pm[4] = {1, 0, 0, 1};

// The 2D part of an object's rotation quaternion.
void Rot2(const Obj* o, float m[4]) {
    float qx = F(o->d[10]), qy = F(o->d[11]), qz = F(o->d[12]), qw = F(o->d[13]);
    m[0] = 1 - 2 * (qy * qy + qz * qz); m[1] = 2 * (qx * qy - qz * qw);
    m[2] = 2 * (qx * qy + qz * qw);     m[3] = 1 - 2 * (qx * qx + qz * qz);
}

void DrawImage(Obj* o, float cx, float cy, const float col[4]) {
    if (!o->tex) return;
    float w = F(o->d[14]) * g_sx, h = F(o->d[15]) * g_sy;
    if (fabsf(w) < 0.01f || fabsf(h) < 0.01f) return;
    // the full rotation quaternion, projected onto the screen: MW flips pieces with 180-degree turns about axes in
    // the screen plane (the heat meter's arcs), not only spins them about z
    float qx = F(o->d[10]), qy = F(o->d[11]), qz = F(o->d[12]), qw = F(o->d[13]);
    float r00 = 1 - 2 * (qy * qy + qz * qz), r01 = 2 * (qx * qy - qz * qw);
    float r10 = 2 * (qx * qy + qz * qw), r11 = 1 - 2 * (qx * qx + qz * qz);
    float pvx = F(o->d[4]) * g_sx, pvy = F(o->d[5]) * g_sy;
    float lx[4] = {-w / 2, w / 2, w / 2, -w / 2}, ly[4] = {-h / 2, -h / 2, h / 2, h / 2};
    float sx[4], sy[4];
    for (int i = 0; i < 4; ++i) {
        float x = lx[i] - pvx, y = ly[i] - pvy;
        float rx = r00 * x + r01 * y + pvx, ry = r10 * x + r11 * y + pvy;
        sx[i] = ScreenX(cx + g_pm[0] * rx + g_pm[1] * ry);
        sy[i] = ScreenY(cy + g_pm[2] * rx + g_pm[3] * ry);
    }
    float u0 = F(o->d[17]), v0 = F(o->d[18]), u1 = F(o->d[19]), v1 = F(o->d[20]);
    overlay::QuadUV uv[4] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
    if (o->type == 12 && o->mask) {
        float mu0 = F(o->d[21]), mv0 = F(o->d[22]), mu1 = F(o->d[27]), mv1 = F(o->d[28]);
        float px = F(o->d[33]), py = F(o->d[34]), deg = F(o->d[35]);
        float r = -deg * 3.14159265f / 180.0f, cr = cosf(r), sr = sinf(r);   // FEng turns the mask, i.e. its UVs the other way
        overlay::QuadUV m[4] = {{mu0, mv0}, {mu1, mv0}, {mu1, mv1}, {mu0, mv1}};
        for (auto& q : m) {
            float x = q.u - px, y = q.v - py;
            q = {x * cr - y * sr + px, x * sr + y * cr + py};
        }
        overlay::TexQuad(o->tex, sx, sy, uv, Color(col), o->mask, m);
    } else {
        overlay::TexQuad(o->tex, sx, sy, uv, Color(col));
    }
}

float g_textX = 0, g_textY = 0;   // the text object's position: inherited rotation turns its glyphs about it

void DrawLine(const Obj* o, const std::string& line, float x, float top, DWORD c) {
    float scx = F(o->d[14]) * g_sx, scy = F(o->d[15]) * g_sy;
    float width = 0;
    for (char ch : line) { int cc = uint8_t(ch); width += float(g_haveGlyph[cc] ? g_glyphs[cc].adv : g_glyphs[' '].adv) * scx; }
    float pen = x;
    if ((o->just & 3) == 1) pen -= width * 0.5f;
    else if ((o->just & 3) == 2) pen -= width;
    for (char ch : line) {
        int code = uint8_t(ch);
        if (!g_haveGlyph[code]) { pen += g_glyphs[' '].adv * scx; continue; }
        const Glyph& g = g_glyphs[code];
        if (g.w && g.h) {
            float gx = pen + g.xoff * scx, gy = top + g.yoff * scy;
            float px[4] = {gx, gx + g.w * scx, gx + g.w * scx, gx}, py[4] = {gy, gy, gy + g.h * scy, gy + g.h * scy};
            float sx[4], sy[4];
            for (int k = 0; k < 4; ++k) {
                float dx = px[k] - g_textX, dy = py[k] - g_textY;
                sx[k] = ScreenX(g_textX + g_pm[0] * dx + g_pm[1] * dy);
                sy[k] = ScreenY(g_textY + g_pm[2] * dx + g_pm[3] * dy);
            }
            float u0 = g.u / 256.0f, v0 = g.v / 256.0f, u1 = (g.u + g.w) / 256.0f, v1 = (g.v + g.h) / 256.0f;
            overlay::QuadUV uv[4] = {{u0, v0}, {u1, v0}, {u1, v1}, {u0, v1}};
            overlay::TexQuad(g_fontTex, sx, sy, uv, c);
        }
        pen += g.adv * scx;
    }
}

// Lines break at '\n' and at MW's '^'.
void DrawText(Obj* o, float x, float y, const float col[4]) {
    if (!g_fontTex || o->text.empty()) return;
    std::vector<std::string> lines(1);
    for (char ch : o->text) {
        if (ch == '\n' || ch == '^') lines.emplace_back();
        else lines.back() += ch;
    }
    float scy = F(o->d[15]) * g_sy, lh = g_lineHeight * scy;
    if (fabsf(scy) < 0.001f || fabsf(F(o->d[14]) * g_sx) < 0.001f) return;
    float top = y;
    g_textX = x;
    g_textY = y;
    if (o->just & 4) top -= lh * float(lines.size()) * 0.5f;
    else if (o->just & 8) top -= lh * float(lines.size());
    if (o->gameFont[0]) {   // NF21: MW's animated place, scale and fade, U2's font and the custom HUD's colours
        // B107 (user: the destroyed-unit message's shadow looks bad): MW's drop-shadow copy (the black string object
        // offset +2,+2 under 32A7A521) is not drawn in this font
        if (o->d[0] == 0 && o->d[1] == 0 && o->d[2] == 0) return;
        const float pxLine = fabsf(ScreenY(top + lh) - ScreenY(top));
        const overlay::Align al = (o->just & 3) == 1 ? overlay::CENTER : (o->just & 3) == 2 ? overlay::RIGHT : overlay::LEFT;
        for (size_t i = 0; i < lines.size(); ++i) {
            const DWORD base = o->gameFont[i ? 1 : 0];
            const float a = col[3] * float(base >> 24) / 255.0f;
            // B107 (user, version A): the overlay's soft shadow stays; the lines after the first (the "Combo Bounty" line)
            // a little smaller
            const float size = pxLine * (i ? 0.52f : 0.62f) / 7.0f;
            overlay::Text(ScreenX(x), ScreenY(top + lh * float(i)) + pxLine * (i ? 0.2f : 0.15f), size,
                          overlay::WithAlpha(base | 0xFF000000u, a), al, lines[i].c_str());
        }
        return;
    }
    DWORD c = Color(col);
    for (size_t i = 0; i < lines.size(); ++i) DrawLine(o, lines[i], x, top + lh * float(i), c);
}

// FEng draw order: larger z further back; at equal z the object listed earlier is in front (a drop shadow listed
// after its ticket or text sits behind it).
bool BackToFront(const Obj* a, const Obj* b) {
    float za = F(a->d[9]), zb = F(b->d[9]);
    return za != zb ? za > zb : a->order > b->order;
}

void DrawObj(Obj* o, float px, float py, const float pc[4]) {
    if (o->hidden) return;
    float x = px + F(o->d[7]) * g_sx, y = py + F(o->d[8]) * g_sy;
    float c[4];
    for (int i = 0; i < 4; ++i) {
        int v = int(o->d[i]);
        c[i] = (v < 0 ? 0 : v > 255 ? 255 : v) / 255.0f * pc[i];
    }
    if (o->type == 1 || o->type == 12) DrawImage(o, x, y, c);
    else if (o->type == 2) DrawText(o, x, y, c);
    if (o->kids.size() > 1) std::sort(o->kids.begin(), o->kids.end(), BackToFront);
    float sx = g_sx, sy = g_sy;
    if (o->type == 5) { g_sx *= F(o->d[14]); g_sy *= F(o->d[15]); }
    for (Obj* k : o->kids) DrawObj(k, x, y, o->type == 5 ? c : pc);
    g_sx = sx; g_sy = sy;
}

void Descendants(Obj* o, std::vector<Obj*>& out) {
    out.push_back(o);
    for (Obj* k : o->kids) Descendants(k, out);
}

}  // namespace

uint32_t Hash(const char* s) {
    uint32_t h = 0xFFFFFFFF;
    for (; *s; ++s) h = h * 33 + uint8_t(*s);
    return h;
}

// A bundle file; FRONTEND/FrontB.lzc is one JDLZ block as a whole.
std::vector<BYTE> ReadBundle(const std::string& path) {
    std::vector<BYTE> d = ReadAll(path);
    if (d.size() > 16 && !memcmp(d.data(), "JDLZ", 4)) d = Jdlz(d.data(), d.size());
    return d;
}

// Where MW keeps screens and their textures: the in-game bundles, then the frontend (e.g. the busted ticket).
const char* const kBundles[] = {"GLOBAL\\HUDTEXRACE.BIN", "GLOBAL\\InGameA.bun", "GLOBAL\\InGameB.bun", "GLOBAL\\GLOBALB.BUN",
                                "GLOBAL\\GLOBALA.BUN", "FRONTEND\\FrontB.lzc",
                                "GLOBAL\\DYNTEX.BIN"};   // DYNTEX: textures MW loads on demand (e.g. BUSTED_ENG)

void ApplyLabels(size_t first, size_t end);

// NF20 branding (U2 adaptation, a deliberate departure from MW): optional files in the game's scripts\NFSU2Branding,
// made by tools/art_override.py. <TEXTURE>.tex stands in for MW's screen texture of that name (FourCC, width, height,
// size, pixels); strings.txt "from=to" lines are replaced in MW's language strings. Without them: MW's own.
const char* const kBrandDir = "scripts\\NFSU2Branding\\";

int BrandTexture(const std::string& name) {
    std::vector<BYTE> d = ReadAll(kBrandDir + name + ".tex");
    if (d.size() < 16) return 0;
    const uint32_t fourcc = Rd32(d.data()), w = Rd32(d.data() + 4), h = Rd32(d.data() + 8), size = Rd32(d.data() + 12);
    if (!w || !h || w > 4096 || h > 4096 || size > d.size() - 16 ||
        (fourcc != MAKEFOURCC('D', 'X', 'T', '1') && fourcc != MAKEFOURCC('D', 'X', 'T', '3'))) {
        Log("NF20 branding: %s.tex not usable", name.c_str());
        return 0;
    }
    const int id = overlay::CreateTexture(int(w), int(h), fourcc == MAKEFOURCC('D', 'X', 'T', '1') ? overlay::TEX_DXT1
                                          : overlay::TEX_DXT3, d.data() + 16, size);
    Log("NF20 branding: texture %s %ux%u -> %d", name.c_str(), w, h, id);
    return id;
}

void BrandStrings(std::map<uint32_t, std::string>& strings) {
    const std::vector<BYTE> d = ReadAll(std::string(kBrandDir) + "strings.txt");
    if (d.empty()) return;
    int changed = 0;
    std::set<uint32_t> hit;
    const std::string text(d.begin(), d.end());
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == ';' || eq == std::string::npos || eq == 0) continue;
        const std::string from = line.substr(0, eq), to = line.substr(eq + 1);
        for (auto& s : strings)
            for (size_t p = s.second.find(from); p != std::string::npos; p = s.second.find(from, p + to.size())) {
                s.second.replace(p, from.size(), to);
                hit.insert(s.first);
                ++changed;
            }
    }
    Log("NF20 branding: %d replacements in %d strings", changed, int(hit.size()));
}

int Load(const char* mwDir, const char* package) {
    auto known = g_packages.find(package);
    if (known != g_packages.end()) return known->second;
    std::string mw = mwDir;
    std::vector<BYTE> screens = ReadAll(mw + "GLOBAL\\InGameB.bun");
    size_t first = g_objs.size();
    std::string from = "GLOBAL\\InGameB.bun";
    if (screens.empty() || !LoadPackage(screens, package)) {
        screens = ReadBundle(mw + "FRONTEND\\FrontB.lzc");
        from = "FRONTEND\\FrontB.lzc";
        if (screens.empty() || !LoadPackage(screens, package)) { Log("mw hud: %s not found in MW's GLOBAL or FRONTEND bundles", package); return -1; }
    }
    int id = int(g_byHash.size()) - 1;
    g_packages[package] = id;
    g_ranges.emplace_back(first, g_objs.size());
    g_active.push_back(true);
    for (size_t i = first; i < g_objs.size(); ++i) { g_objs[i].order = int(i - first); g_objs[i].pkg = id; }
    std::map<uint32_t, int> want;
    for (size_t i = first; i < g_objs.size(); ++i) {
        Obj& o = g_objs[i];
        if (!o.resName.empty()) {
            std::string n = o.resName.substr(0, o.resName.rfind('.'));
            want[HashUpper(n)] = 0;
        }
        if (o.maskHash) want[o.maskHash] = 0;
    }
    uint32_t fontHash = HashUpper("FONT_MW_BODY");
    want[fontHash] = 0;
    for (auto& w : want) { auto c = g_texCache.find(w.first); if (c != g_texCache.end()) w.second = c->second; }
    for (size_t i = first; i < g_objs.size(); ++i) {   // NF20: our art instead of MW's, when the file is there
        const std::string& r = g_objs[i].resName;
        if (r.empty()) continue;
        const std::string n = r.substr(0, r.rfind('.'));
        int& t = want[HashUpper(n)];
        if (!t) t = BrandTexture(n);
    }
    bool needed = std::any_of(want.begin(), want.end(), [](const std::pair<const uint32_t, int>& p) { return p.second == 0; });
    for (const char* f : kBundles) {
        if (!needed && g_fontTex) break;
        std::vector<BYTE> d = from == f ? screens : ReadBundle(mw + f);
        LoadTextures(d, want);
        if (strstr(f, "GLOBALA.BUN") && !g_fontTex) LoadFont(d);
        needed = std::any_of(want.begin(), want.end(), [](const std::pair<const uint32_t, int>& p) { return p.second == 0; });
    }
    for (auto& w : want) if (w.second) g_texCache[w.first] = w.second;
    int missing = 0;
    for (size_t i = first; i < g_objs.size(); ++i) {
        Obj& o = g_objs[i];
        if (!o.resName.empty()) o.tex = want[HashUpper(o.resName.substr(0, o.resName.rfind('.')))];
        if (o.maskHash) o.mask = want[o.maskHash];
        if (!o.resName.empty() && !o.tex && o.type != 2 && o.type != 5) ++missing;
    }
    if (!g_fontTex) g_fontTex = want[fontHash];
    uint32_t init = Hash("INIT");
    for (size_t i = first; i < g_objs.size(); ++i) SetScript(&g_objs[i], init);
    ApplyLabels(first, g_objs.size());
    g_loaded = true;
    Log("mw hud: %s loaded, %d objects, %d textures, font %s, %d images without a texture", package, int(g_objs.size() - first),
        int(std::count_if(want.begin(), want.end(), [](const std::pair<const uint32_t, int>& p) { return p.second != 0; })),
        g_fontTex ? "ok" : "missing", missing);
    return id;
}

bool Loaded() { return g_loaded; }

void Describe(Obj* o, char* buf, size_t n) {
    if (!o) { snprintf(buf, n, "(none)"); return; }
    uint32_t sh = o->cur >= 0 ? o->scripts[size_t(o->cur)].hash : 0;
    snprintf(buf, n, "%08X script %08X t %.0f hidden %d colour %d,%d,%d,%d pos %.1f,%.1f size %.1f,%.1f", o->hash, sh, o->time,
             int(o->hidden), int(o->d[2]), int(o->d[1]), int(o->d[0]), int(o->d[3]), F(o->d[7]), F(o->d[8]), F(o->d[14]), F(o->d[15]));
}

Obj* Parent(Obj* o) { return o ? o->parent : nullptr; }

Obj* Find(int package, uint32_t hash) {
    if (package < 0 || package >= int(g_byHash.size())) return nullptr;
    auto it = g_byHash[size_t(package)].find(hash);
    return it == g_byHash[size_t(package)].end() ? nullptr : it->second;
}

void SetScript(Obj* o, uint32_t script, bool restart) {
    if (!o) return;
    for (size_t i = 0; i < o->scripts.size(); ++i) {
        if (o->scripts[i].hash != script) continue;
        if (o->cur == int(i) && !restart) return;
        o->cur = int(i);
        o->time = 0;
        Apply(o);
        QueueEvents(o, -1.0f, 0.0f);   // the script's events at time 0
        return;
    }
}

bool HasScript(Obj* o, uint32_t script) {
    if (o)
        for (const auto& s : o->scripts)
            if (s.hash == script) return true;
    return false;
}

bool ScriptDone(Obj* o) {
    if (!o || o->cur < 0) return true;
    const Script& s = o->scripts[size_t(o->cur)];
    return !(s.flags & 1) && o->time >= float(s.length);
}

int LoadTexture(const char* mwDir, const char* name) {
    int id = TextureId(name);
    if (id) return id;
    std::map<uint32_t, int> want;
    want[HashUpper(name)] = 0;
    for (const char* f : kBundles) {
        LoadTextures(ReadBundle(std::string(mwDir) + f), want);
        if (want.begin()->second) break;
    }
    if (want.begin()->second) g_texCache[want.begin()->first] = want.begin()->second;
    else Log("mw hud: texture %s not found", name);
    return want.begin()->second;
}

int LoadTextureUpscaled(const char* mwDir, const char* name, int factor) {
    const std::string key = std::string(name) + "_UPSCALED";
    if (int id = TextureId(key.c_str())) return id;
    std::map<uint32_t, int> want;
    want[HashUpper(name)] = 0;
    g_upscaleHash = HashUpper(name);
    g_upscaleFactor = factor;
    for (const char* f : kBundles) {
        LoadTextures(ReadBundle(std::string(mwDir) + f), want);
        if (want.begin()->second) break;
    }
    g_upscaleHash = 0;
    g_upscaleFactor = 1;
    if (want.begin()->second) g_texCache[HashUpper(key.c_str())] = want.begin()->second;
    else Log("mw hud: texture %s not found", name);
    return want.begin()->second;
}

int LoadIconPack(const char* path) {
    const std::vector<BYTE> d = ReadAll(path);
    if (d.size() < 8 || memcmp(d.data(), "MWIC", 4)) { Log("NF25: no icon pack at %s", path); return 0; }
    const uint32_t count = Rd32(d.data() + 4), watch = HashUpper("Persuit_Icon");
    int loaded = 0;
    size_t at = 8;
    for (uint32_t i = 0; i < count && at + 20 <= d.size(); ++i) {
        const uint32_t hash = Rd32(d.data() + at), w = Rd32(d.data() + at + 4), h = Rd32(d.data() + at + 8);
        const uint32_t fmt = Rd32(d.data() + at + 12), size = Rd32(d.data() + at + 16);
        at += 20;
        if (!w || !h || w > 1024 || h > 1024 || fmt > overlay::TEX_DXT5 || size > d.size() - at) break;
        const BYTE* px = d.data() + at;
        at += size;
        int& id = g_texCache[hash];
        if (!id) id = overlay::CreateTexture(int(w), int(h), overlay::TexFormat(fmt), px, size);
        loaded += id != 0;
        if (hash != watch) continue;
        g_upscaleHash = hash;
        g_upscaleFactor = 8;   // as mwhud::Init loads it
        int& big = g_texCache[HashUpper("Persuit_Icon_UPSCALED")];
        if (!big) big = CreateMaybeUpscaled(hash, int(w), int(h), overlay::TexFormat(fmt), px, size);
        g_upscaleHash = 0;
        g_upscaleFactor = 1;
    }
    Log("NF25: %d of %u icons loaded from %s", loaded, count, path);
    return loaded;
}

void SetU2Colours(bool on, bool evadeBlue) { g_u2Colours = on; g_u2EvadeBlue = evadeBlue; }

unsigned long U2Colour(unsigned long argb) {
    if (!g_u2Colours) return argb;
    const float r = float(argb >> 16 & 255), g = float(argb >> 8 & 255), b = float(argb & 255);
    if (g_u2EvadeBlue && g > r && r > b && (g - b) / g >= 0.02f) {
        // the EVADE side: MW's green 194,242,66 (saturation 0.73) -> a mid blue 80,150,215 (0.63; user 2026-12-24: darker, for contrast)
        const float hi = g * 215.0f / 242.0f, lo = hi * (1.0f - (g - b) / g * 0.863f), mid = lo + (hi - lo) * 0.52f;
        return (argb & 0xFF000000) | (DWORD(lo + 0.5f) << 16) | (DWORD(mid + 0.5f) << 8) | DWORD(hi > 255.0f ? 255.0f : hi + 0.5f);
    }
    if (r <= g || g < b || r < 1.0f) return argb;
    const float sat = (r - b) / r, hue = 60.0f * (g - b) / (r - b);   // degrees: 0 red, 60 yellow
    if (sat < 0.02f || hue < 18.0f || hue > 55.0f) return argb;
    // MW's orange 255,195,115 (saturation 0.55) -> the custom HUD's lime 202,244,138 (0.43), other shades in proportion
    const float hi = r * 244.0f / 255.0f, lo = hi * (1.0f - sat * 0.79f), mid = lo + (hi - lo) * 64.0f / 106.0f;
    return (argb & 0xFF000000) | (DWORD(mid + 0.5f) << 16) | (DWORD(hi + 0.5f) << 8) | DWORD(lo + 0.5f);
}

int TextureId(const char* name) {
    auto it = g_texCache.find(HashUpper(name));
    return it == g_texCache.end() ? 0 : it->second;
}

void SetGameFont(Obj* o, DWORD line1, DWORD rest) {   // the object and every object below it (as Printf)
    if (!o) return;
    o->gameFont[0] = line1; o->gameFont[1] = rest;
    for (Obj* k : o->kids) SetGameFont(k, line1, rest);
}

void SetTexture(Obj* o, const char* name) {
    if (!o) return;
    auto it = g_texCache.find(HashUpper(name));
    if (it != g_texCache.end() && it->second) o->tex = it->second;
}

// MW's language file (LANGUAGES\English.bin, chunk 0x39000): u32 header size, count, hash table offset (u32 hash,
// u32 string offset), strings offset; plain ASCII strings.
std::map<uint32_t, std::string> g_strings;
// Text objects show their language string (by 'SH' hash) when the language table has it, as in MW.
void ApplyLabels(size_t first, size_t end) {
    for (size_t i = first; i < end; ++i) {
        Obj& o = g_objs[i];
        if (o.type != 2 || !o.label) continue;
        auto it = g_strings.find(o.label);
        if (it != g_strings.end()) o.text = it->second;
    }
}

bool LoadStrings(const char* mwDir, const char* language) {
    std::vector<BYTE> d = ReadAll(std::string(mwDir) + "LANGUAGES\\" + language + ".bin");
    Chunks(d.data(), d.size(), [&](uint32_t id, const BYTE* p, size_t n) {
        if (id != 0x39000 || n < 16) return;
        uint32_t count = Rd32(p + 4), table = Rd32(p + 8), strings = Rd32(p + 12);
        for (uint32_t i = 0; i < count && table + 8 * (i + 1) <= n; ++i) {
            uint32_t h = Rd32(p + table + 8 * i), off = Rd32(p + table + 8 * i + 4);
            if (strings + off >= n) continue;
            const char* s = reinterpret_cast<const char*>(p + strings + off);
            g_strings[h] = std::string(s, strnlen(s, n - strings - off));
        }
    });
    Log("mw hud: %d strings from %s.bin", int(g_strings.size()), language);
    BrandStrings(g_strings);
    ApplyLabels(0, g_objs.size());
    return !g_strings.empty();
}

const char* Str(uint32_t hash, const char* fallback) {
    auto it = g_strings.find(hash);
    return it == g_strings.end() ? fallback : it->second.c_str();
}

bool IsScript(Obj* o, uint32_t script) { return o && o->cur >= 0 && o->scripts[size_t(o->cur)].hash == script; }
void Show(Obj* o) { if (o && !o->console) o->hidden = false; }
void Hide(Obj* o) { if (o) o->hidden = true; }

void Printf(Obj* o, const char* fmt, ...) {
    if (!o) return;
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    std::vector<Obj*> all;
    Descendants(o, all);
    for (Obj* s : all) if (s->type == 2) s->text = buf;
}

void GetPos(Obj* o, float& x, float& y) { x = o ? F(o->d[7]) : 0; y = o ? F(o->d[8]) : 0; }
void SetPos(Obj* o, float x, float y) { if (o) { o->d[7] = W(x); o->d[8] = W(y); } }
void GetSize(Obj* o, float& w, float& h) { w = o ? F(o->d[14]) : 0; h = o ? F(o->d[15]) : 0; }
void SetSize(Obj* o, float w, float h) { if (o) { o->d[14] = W(w); o->d[15] = W(h); } }
void SetMaskRotation(Obj* o, float degrees) { if (o) o->d[35] = W(degrees); }
void SetMaskBR(Obj* o, float u, float v) { if (o) { o->d[27] = W(u); o->d[28] = W(v); } }
// MW builds the matrix rows (c, s) / (-s, c) and converts it to the quaternion (0x45EFA0): positive degrees turn the
// object anticlockwise on screen (hidden test 2026-10-27: the radar arrow then points at a unit on the left).
void SetRotationZ(Obj* o, float degrees) {
    if (!o) return;
    const float h = degrees * 0.0174532924f * 0.5f;
    o->d[10] = W(0.0f); o->d[11] = W(0.0f); o->d[12] = W(-sinf(h)); o->d[13] = W(cosf(h));
}

// Script events reached since the last look, delivered after the frame's script pass (FEng queues them).
struct Pending { int pkg; uint32_t msg, target; };
std::vector<Pending> g_events;

void QueueEvents(Obj* o, float from, float to) {   // events with from < time <= to (from < 0: include time 0)
    if (o->cur < 0 || o->pkg < 0) return;
    for (const Event& e : o->scripts[size_t(o->cur)].events)
        if (float(e.time) > from && float(e.time) <= to) g_events.push_back({o->pkg, e.msg, e.target});
}

void (*g_sink)(int, uint32_t, uint32_t) = nullptr;   // the screens' own code (MW: the FE screen's NotificationMessage)

void DeliverEvents() {
    for (int round = 0; round < 4 && !g_events.empty(); ++round) {   // responses may start scripts with events of their own
        std::vector<Pending> now;
        now.swap(g_events);
        for (const Pending& e : now) {
            if (!g_active[size_t(e.pkg)]) continue;
            // MW 0x5C1460: FFFFFFFC = this screen, 0 / FFFFFFFE = every loaded screen, FFFFFFFB / FFFFFFFF = the screen's
            // own code, anything else = the object with that guid
            if (e.target == 0xFFFFFFFC) { Send(e.pkg, e.msg); continue; }
            if (e.target == 0 || e.target == 0xFFFFFFFE) { for (int k = 0; k < int(g_ranges.size()); ++k) if (g_active[size_t(k)]) Send(k, e.msg); continue; }
            if (e.target == 0xFFFFFFFB || e.target == 0xFFFFFFFF) { if (g_sink) g_sink(e.pkg, e.msg, e.target); continue; }
            for (size_t i = g_ranges[size_t(e.pkg)].first; i < g_ranges[size_t(e.pkg)].second; ++i)
                if (g_objs[i].guid == e.target) { Send(e.pkg, e.msg, &g_objs[i]); break; }
        }
    }
    g_events.clear();
}

void SetEventSink(void (*sink)(int package, uint32_t msg, uint32_t target)) { g_sink = sink; }
void SetActive(int package, bool on) { if (package >= 0 && package < int(g_active.size())) g_active[size_t(package)] = on; }

void Update(float dt) {
    DeliverEvents();   // from scripts started by the game since the last frame
    for (auto& o : g_objs) {
        if (o.cur < 0 || (o.pkg >= 0 && !g_active[size_t(o.pkg)])) continue;
        Script& s = o.scripts[size_t(o.cur)];
        // a finished script no longer drives the object (FEng stops it), so the game's own changes stick
        if (!(s.flags & 1) && !s.chain && o.time >= float(s.length) && o.time > 0) continue;
        const float was = o.time;
        o.time += dt * 1000.0f;
        QueueEvents(&o, was, s.flags & 1 ? fminf(o.time, float(s.length)) : o.time);
        if ((s.flags & 1) && o.time >= float(s.length) && s.length > 0) QueueEvents(&o, -1.0f, fmodf(o.time, float(s.length)));
        if (o.time >= float(s.length)) {
            if (s.flags & 1) {
                o.time = s.length > 0 ? fmodf(o.time, float(s.length)) : 0.0f;
            } else if (s.chain && FindScript(&o, s.chain)) {
                Apply(&o);   // finish this one, then run the next
                SetScript(&o, s.chain);
                continue;
            } else {
                o.time = float(s.length);
                Apply(&o);   // its last frame, once
                o.time += 1.0f;
                continue;
            }
        }
        Apply(&o);
    }
    DeliverEvents();
}

void Draw(Obj* const* roots, const int* anchors, const float* yOffsets, int count) {
    g_screenW = overlay::Width();
    g_screenH = overlay::Height();
    const float white[4] = {1, 1, 1, 1};
    for (int i = 0; i < count; ++i) {
        Obj* r = roots[i];
        if (!r) continue;
        g_anchor = anchors[i];
        // the root's own parents place it on MW's screen
        float x = 0, y = yOffsets ? yOffsets[i] : 0.0f, col[4] = {1, 1, 1, 1};
        bool visible = true;
        std::vector<Obj*> chain;
        for (Obj* p = r->parent; p; p = p->parent) chain.push_back(p);
        g_sx = g_sy = 1;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {   // outermost first: positions and scales compose
            Obj* p = *it;
            x += F(p->d[7]) * g_sx;
            y += F(p->d[8]) * g_sy;
            if (p->type == 5) {
                for (int k = 0; k < 4; ++k) { int v = int(p->d[k]); col[k] *= (v < 0 ? 0 : v > 255 ? 255 : v) / 255.0f; }
                g_sx *= F(p->d[14]);
                g_sy *= F(p->d[15]);
            }
            if (p->hidden) visible = false;
        }
        (void)white;
        if (visible) DrawObj(r, x, y, col);
        g_sx = g_sy = 1;
    }
}

void Restart(int package) {
    if (package < 0 || package >= int(g_ranges.size())) return;
    uint32_t init = Hash("INIT");
    for (size_t i = g_ranges[size_t(package)].first; i < g_ranges[size_t(package)].second; ++i) {
        g_objs[i].cur = -1;
        SetScript(&g_objs[i], init);
    }
}

void Deliver(int package, Obj* o, uint32_t msg, int depth);

void Send(int package, uint32_t msg, Obj* target, int depth) {
    if (package < 0 || package >= int(g_ranges.size()) || depth > 4) return;
    if (target) { Deliver(package, target, msg, depth); return; }
    for (size_t i = g_ranges[size_t(package)].first; i < g_ranges[size_t(package)].second; ++i) Deliver(package, &g_objs[i], msg, depth);
}

// MW 0x5B0140: from response i, past the block it opens: 0x300/0x301 (if) nest, 0x500 (else) ends a block at the
// first level, 0x501 (end) closes one. Returns the index of the response that ends it.
size_t SkipBlock(const std::vector<Response>& rs, size_t i) {
    if (i + 1 >= rs.size()) return rs.size();
    int depth = 1;
    do {
        const uint32_t t = rs[++i].type;
        if (t == 0x500) { if (depth == 1) depth = 0; }
        else if (t == 0x300 || t == 0x301) ++depth;
        else if (t == 0x501) --depth;
    } while (i + 1 < rs.size() && depth != 0);
    return i;
}

// MW's responder loop (0x5BBxxx): type 0 plays a script, 1 sends a message; 0x300 runs the block only when the object's
// current script is `what`, 0x301 only when it isn't, 0x500 (else) skips to the end of its block, 0x501 ends one.
void Deliver(int package, Obj* o, uint32_t msg, int depth) {
    for (const Handler& h : o->handlers) {
        if (h.msg != msg) continue;
        const std::vector<Response>& rs = h.responses;
        for (size_t i = 0; i < rs.size(); ++i) {
            const Response& r = rs[i];
            const uint32_t cur = o->cur >= 0 ? o->scripts[size_t(o->cur)].hash : 0;
            if (r.type == 0) SetScript(o, r.what);
            else if (r.type == 1 && r.target == 0xFFFFFFFC) Send(package, r.what, nullptr, depth + 1);
            else if (r.type == 1) {
                for (size_t k = g_ranges[size_t(package)].first; k < g_ranges[size_t(package)].second; ++k)
                    if (g_objs[k].guid == r.target) { Deliver(package, &g_objs[k], r.what, depth + 1); break; }
            } else if ((r.type == 0x300 && cur != r.what) || (r.type == 0x301 && cur == r.what) || r.type == 0x500) {
                i = SkipBlock(rs, i);
            }
        }
    }
}

void PlayAll(int package, uint32_t script) {
    if (package < 0 || package >= int(g_ranges.size())) return;
    for (size_t i = g_ranges[size_t(package)].first; i < g_ranges[size_t(package)].second; ++i) SetScript(&g_objs[i], script);
}

// A whole screen, drawn as FEng does: every visible object sorted by its absolute depth (the sum of its own and its
// parents' z), back to front; at equal depth the object listed earlier is in front. Groups pass on their colour
// and scale to what is below them.
struct Flat { Obj* o; float x, y, z, sx, sy, c[4], m[4]; };

void Collect(Obj* o, float px, float py, float pz, const float pc[4], float sx, float sy, const float pm[4],
             std::vector<Flat>& out) {
    if (o->hidden) return;
    float lx = F(o->d[7]) * sx, ly = F(o->d[8]) * sy;
    Flat f{o, px + pm[0] * lx + pm[1] * ly, py + pm[2] * lx + pm[3] * ly, pz + F(o->d[9]), sx, sy, {}, {pm[0], pm[1], pm[2], pm[3]}};
    for (int i = 0; i < 4; ++i) {
        int v = int(o->d[i]);
        f.c[i] = (v < 0 ? 0 : v > 255 ? 255 : v) / 255.0f * pc[i];
    }
    // MW FEngine::RenderObject (nfsmw FEngine.cpp:863): an object goes to the sorter only if its pivot + position in its
    // parent's context, through the view (identity: cFEngGameInterface::GetViewTransformation), has z > 0. NF15: the
    // ticket's Generic_Alert '!' (Infractions.fng 001716A8, z -2, the only such object in the screens the mod draws).
    if ((o->type == 1 || o->type == 12 || o->type == 2) && f.z + F(o->d[6]) > 0.0f) out.push_back(f);
    bool group = o->type == 5;
    float km[4] = {pm[0], pm[1], pm[2], pm[3]};
    if (group) {   // a group's rotation turns everything below it
        float r[4];
        Rot2(o, r);
        km[0] = pm[0] * r[0] + pm[1] * r[2]; km[1] = pm[0] * r[1] + pm[1] * r[3];
        km[2] = pm[2] * r[0] + pm[3] * r[2]; km[3] = pm[2] * r[1] + pm[3] * r[3];
    }
    for (Obj* k : o->kids)
        Collect(k, f.x, f.y, f.z, group ? f.c : pc, group ? sx * F(o->d[14]) : sx, group ? sy * F(o->d[15]) : sy, km, out);
}

void DrawPackage(int package, int anchor) {
    if (package < 0 || package >= int(g_ranges.size())) return;
    g_screenW = overlay::Width();
    g_screenH = overlay::Height();
    g_anchor = anchor;
    const float white[4] = {1, 1, 1, 1};
    std::vector<Flat> all;
    for (size_t i = g_ranges[size_t(package)].first; i < g_ranges[size_t(package)].second; ++i)
        if (!g_objs[i].parent) Collect(&g_objs[i], 0, 0, 0, white, 1, 1, g_pm, all);
    std::stable_sort(all.begin(), all.end(), [](const Flat& a, const Flat& b) {
        return a.z != b.z ? a.z > b.z : a.o->order > b.o->order;
    });
    for (const Flat& f : all) {
        g_sx = f.sx;
        g_sy = f.sy;
        memcpy(g_pm, f.m, sizeof(g_pm));
        if (f.o->type == 2) DrawText(f.o, f.x, f.y, f.c);
        else DrawImage(f.o, f.x, f.y, f.c);
    }
    g_sx = g_sy = 1;
    g_pm[0] = g_pm[3] = 1;
    g_pm[1] = g_pm[2] = 0;
}

void DrawPlaced(Obj* const* roots, int count, float pivotX, float pivotY, float screenX, float screenY, float scale, bool mirrorX) {
    g_placed = true; g_mirror = mirrorX;
    g_pivX = pivotX; g_pivY = pivotY; g_scrX = screenX; g_scrY = screenY; g_scale = scale;
    int anchors[16] = {};
    float down[16] = {};
    Draw(roots, anchors, down, count < 16 ? count : 16);
    g_placed = g_mirror = false;
}

}  // namespace mwfe
