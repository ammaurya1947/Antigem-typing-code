#include "learn_typing.hpp"
#include "app_prefs.hpp"
#include "keymap_heatmap.hpp"
#include "typing_backend.hpp"
#include "hindi_keymap.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"
#include "learn_words_db.hpp"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>
#include <hb-ot.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <list>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace LearnTyping {

using std::string;
using std::vector;
using std::unordered_map;
using std::unordered_set;
using std::set;
using std::pair;
using std::min;
using std::max;

// Constants matching learn typing.cpp
static const float REF_SHORT_DP          = 390.f;
static const float INSET_TOP_DP          = 0.f;
static const float INSET_BOTTOM_DP       = 0.f;
static const bool  IS_TABLET             = false;
static const int   SESSION_SECONDS       = 600;
static const int   SESSION_ITEMS         = 3000;
static const int   GOAL_WORDS_EN         = 200;
static const int   GOAL_WORDS_HI         = 150;
static const int   GOAL_CHARS_EN         = 600;
static const int   GOAL_CHARS_HI         = 400;
static const int   WRONG_PENALTY         = 2;
static const float FLY_MS                = 460.f;

// Helpers
static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline int   iround(float v) { return (int)floorf(v + 0.5f); }
static inline float jsRound(float v) { return floorf(v + 0.5f); }
static inline Uint32 ticksMs() { return (Uint32)SDL_GetTicks(); }
static inline Uint32 nowMs() { return ticksMs(); }

static string toUpperAscii(string s) {
    for (char& c : s) if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    return s;
}

using HindiKeymap::utf8Decode;
using HindiKeymap::utf8Encode;
using HindiKeymap::displayToken;
using HindiKeymap::KeyInfo;
using HindiKeymap::hindiMap;

// Note: HindiKeymap exposes shiftLabels()/englishKeyInfo()/getKeyInfo().
static KeyInfo getKeyInfo(const string& ch, bool hi) { return HindiKeymap::getKeyInfo(ch, hi); }

// Colours
struct Col { float r, g, b, a; };
static inline Col RGBA(int r, int g, int b, float a = 1.f) { return Col{(float)r, (float)g, (float)b, a}; }
static inline Col HEX(unsigned h, float a = 1.f) { return RGBA((h >> 16) & 255, (h >> 8) & 255, h & 255, a); }
static float gAlpha = 1.f;

// Embed & render state
static SDL_Window*   win = nullptr;
static SDL_Renderer* ren = nullptr;
static bool  sOpen = false;
static bool  sSeenFinger = false;
static int   panelW = 860, panelH = 680;
static int   fullW = 1280, fullH = 720;
static int   winPxW = 860, winPxH = 680;
static int   surfW = 860, surfH = 680;
static float dp = 1.f;
static int   uiShortPx = 680, uiLongPx = 860;
static inline float D(float v) { return v * dp; }

static inline SDL_FRect FRc(const SDL_Rect& r) { return SDL_FRect{(float)r.x, (float)r.y, (float)r.w, (float)r.h}; }
static inline bool rcCopy(SDL_Renderer* r, SDL_Texture* t, const SDL_Rect* s, const SDL_Rect* d) {
    SDL_FRect fs{}, fd{}; if (s) fs = FRc(*s); if (d) fd = FRc(*d);
    return SDL_RenderTexture(r, t, s ? &fs : nullptr, d ? &fd : nullptr);
}
static inline bool rcCopyEx(SDL_Renderer* r, SDL_Texture* t, const SDL_Rect* s, const SDL_Rect* d,
                            double ang, const SDL_FPoint* c, SDL_FlipMode f) {
    SDL_FRect fs{}, fd{}; if (s) fs = FRc(*s); if (d) fd = FRc(*d);
    return SDL_RenderTextureRotated(r, t, s ? &fs : nullptr, d ? &fd : nullptr, ang, c, f);
}
static inline bool rcFill(SDL_Renderer* r, const SDL_Rect* d) {
    SDL_FRect fd = FRc(*d);
    return SDL_RenderFillRect(r, &fd);
}

// Texture cache & SDF 9-sliced shapes
template <typename K, typename V, typename OnEvict>
static void lruEvictHalf(std::list<pair<K, V>>& lru,
                         unordered_map<K, typename std::list<pair<K, V>>::iterator>& map,
                         size_t maxEntries,
                         OnEvict onEvict) {
    if (lru.size() < maxEntries) return;
    size_t target = maxEntries / 2;
    while (lru.size() > target) {
        auto last = std::prev(lru.end());
        onEvict(last->second);
        map.erase(last->first);
        lru.pop_back();
    }
}

struct Tex { SDL_Texture* t = nullptr; int w = 0, h = 0; };
static const size_t MAX_TEX_CACHE = 1600;
static const size_t MAX_TEX_BYTES = 24u * 1024u * 1024u;
static size_t texBytes = 0;
static std::list<pair<string, Tex>> texLru;
static unordered_map<string, std::list<pair<string, Tex>>::iterator> texCache;
static inline size_t texSizeBytes(const Tex& t) {
    if (!t.t || t.w <= 0 || t.h <= 0) return 0;
    return (size_t)t.w * (size_t)t.h * 4u;
}
static Tex* texFind(const string& key) {
    auto it = texCache.find(key);
    if (it == texCache.end()) return nullptr;
    if (it->second != texLru.begin()) texLru.splice(texLru.begin(), texLru, it->second);
    return &it->second->second;
}
static Tex& texPut(const string& key, Tex t) {
    if (!t.t) { static Tex emptyTex{}; return emptyTex; }
    auto it = texCache.find(key);
    if (it != texCache.end()) {
        size_t oldB = texSizeBytes(it->second->second);
        if (it->second->second.t && it->second->second.t != t.t) SDL_DestroyTexture(it->second->second.t);
        texBytes = texBytes >= oldB ? (texBytes - oldB) : 0;
        it->second->second = t;
        texBytes += texSizeBytes(t);
        if (it->second != texLru.begin()) texLru.splice(texLru.begin(), texLru, it->second);
        return it->second->second;
    }
    size_t addB = texSizeBytes(t);
    while (!texLru.empty() && (texLru.size() >= MAX_TEX_CACHE || (texBytes + addB > MAX_TEX_BYTES))) {
        auto last = std::prev(texLru.end());
        size_t oldB = texSizeBytes(last->second);
        texBytes = texBytes >= oldB ? (texBytes - oldB) : 0;
        if (last->second.t) SDL_DestroyTexture(last->second.t);
        texCache.erase(last->first);
        texLru.pop_back();
    }
    texLru.emplace_front(key, t);
    texCache.emplace(texLru.front().first, texLru.begin());
    texBytes += addB;
    return texLru.front().second;
}
static Tex makeAlphaTex(const vector<Uint8>& a, int w, int h) {
    Tex t; t.w = w; t.h = h;
    t.t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t.t) return t;
    vector<Uint32> px((size_t)w * h);
    for (size_t i = 0; i < px.size(); i++) px[i] = ((Uint32)a[i] << 24) | 0x00FFFFFFu;
    SDL_UpdateTexture(t.t, nullptr, px.data(), w * 4);
    SDL_SetTextureBlendMode(t.t, SDL_BLENDMODE_BLEND);
    return t;
}
static void blitTex(const Tex& t, int x, int y, int w, int h, Col c) {
    if (!t.t) return;
    float a = c.a * gAlpha; if (a <= 0.001f) return;
    SDL_SetTextureColorMod(t.t, (Uint8)clampf(c.r, 0, 255), (Uint8)clampf(c.g, 0, 255), (Uint8)clampf(c.b, 0, 255));
    SDL_SetTextureAlphaMod(t.t, (Uint8)clampf(a * 255.f + 0.5f, 0, 255));
    SDL_Rect d{x, y, w, h};
    rcCopy(ren, t.t, nullptr, &d);
}
static float sdfRR(float px, float py, float hw, float hh, float rtx, float rty, float rbx, float rby) {
    float rx = py < 0 ? rtx : rbx, ry = py < 0 ? rty : rby;
    float qx = fabsf(px) - (hw - rx), qy = fabsf(py) - (hh - ry);
    if (qx > 0 && qy > 0 && rx > 0 && ry > 0) {
        float e = hypotf(qx / rx, qy / ry) - 1.f;
        return e * min(rx, ry);
    }
    return max(fabsf(px) - hw, fabsf(py) - hh);
}
static inline float covOf(float d) { return clampf(0.5f - d, 0.f, 1.f); }
static void rectPx(int x, int y, int w, int h, Col c) {
    if (w <= 0 || h <= 0) return;
    float a = c.a * gAlpha; if (a <= 0.001f) return;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, (Uint8)clampf(c.r, 0, 255), (Uint8)clampf(c.g, 0, 255),
                           (Uint8)clampf(c.b, 0, 255), (Uint8)clampf(a * 255.f + 0.5f, 0, 255));
    SDL_Rect r{x, y, w, h}; rcFill(ren, &r);
}
static Tex& quadTex(int kind, int rx, int ry, int bw) {
    char key[64]; snprintf(key, sizeof key, "q|%d|%d|%d|%d", kind, rx, ry, bw);
    if (Tex* found = texFind(key)) return *found;
    vector<Uint8> a((size_t)rx * ry);
    int irx = rx - bw, iry = ry - bw;
    for (int j = 0; j < ry; j++) for (int i = 0; i < rx; i++) {
        float qx = rx - (i + 0.5f), qy = ry - (j + 0.5f);
        float co = covOf((hypotf(qx / rx, qy / ry) - 1.f) * min(rx, ry)), v;
        if (kind == 0) v = co;
        else if (kind == 2) v = 1.f - co;
        else {
            float ci;
            if (irx > 0 && iry > 0) ci = covOf((hypotf(qx / irx, qy / iry) - 1.f) * min(irx, iry));
            else ci = clampf(i + 0.5f - bw + 0.5f, 0, 1) * clampf(j + 0.5f - bw + 0.5f, 0, 1);
            v = co * (1.f - ci);
        }
        a[(size_t)j * rx + i] = (Uint8)(clampf(v, 0, 1) * 255.f + 0.5f);
    }
    return texPut(key, makeAlphaTex(a, rx, ry));
}
static void blitQuad(const Tex& t, int x, int y, bool fh, bool fv, Col c) {
    if (!t.t) return;
    float a = c.a * gAlpha; if (a <= 0.001f) return;
    SDL_SetTextureColorMod(t.t, (Uint8)clampf(c.r, 0, 255), (Uint8)clampf(c.g, 0, 255), (Uint8)clampf(c.b, 0, 255));
    SDL_SetTextureAlphaMod(t.t, (Uint8)clampf(a * 255.f + 0.5f, 0, 255));
    SDL_Rect d{x, y, t.w, t.h};
    rcCopyEx(ren, t.t, nullptr, &d, 0, nullptr,
             (SDL_FlipMode)((fh ? SDL_FLIP_HORIZONTAL : 0) | (fv ? SDL_FLIP_VERTICAL : 0)));
}
static Tex& rrFull(int w, int h, float rtx, float rty, float rbx, float rby, int kind, float bw) {
    char key[160];
    snprintf(key, sizeof key, "rf|%d|%d|%d|%d|%d|%d|%d|%d", w, h, (int)(rtx * 4), (int)(rty * 4),
             (int)(rbx * 4), (int)(rby * 4), kind, (int)(bw * 4));
    if (Tex* found = texFind(key)) return *found;
    vector<Uint8> a((size_t)w * h);
    float hw = w / 2.f, hh = h / 2.f, ihw = hw - bw, ihh = hh - bw;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float px = x + 0.5f - hw, py = y + 0.5f - hh;
        float co = covOf(sdfRR(px, py, hw, hh, rtx, rty, rbx, rby)), v = co;
        if (kind == 1) {
            float ci = 0;
            if (ihw > 0 && ihh > 0)
                ci = covOf(sdfRR(px, py, ihw, ihh, max(0.f, rtx - bw), max(0.f, rty - bw),
                                 max(0.f, rbx - bw), max(0.f, rby - bw)));
            v = co * (1.f - ci);
        }
        a[(size_t)y * w + x] = (Uint8)(clampf(v, 0, 1) * 255.f + 0.5f);
    }
    return texPut(key, makeAlphaTex(a, w, h));
}
static bool gQuant = false;
static const int SMALL_SHAPE_PX = 30000;
static void fillRRc(float x, float y, float w, float h, float rtx, float rty, float rbx, float rby, Col c) {
    int ix = iround(x), iy = iround(y), iw = iround(x + w) - ix, ih = iround(y + h) - iy;
    if (iw <= 0 || ih <= 0 || c.a <= 0) return;
    float mx = min(iw, ih) / 2.f;
    rtx = min(rtx, mx); rty = min(rty, mx); rbx = min(rbx, mx); rby = min(rby, mx);
    if (iw * ih <= SMALL_SHAPE_PX) {
        if (gQuant) {
            int qw = (iw + 7) & ~7, qh = (ih + 7) & ~7;
            blitTex(rrFull(qw, qh, floorf(rtx + 0.5f), floorf(rty + 0.5f),
                           floorf(rbx + 0.5f), floorf(rby + 0.5f), 0, 0),
                    ix, iy, iw, ih, c);
            return;
        }
        blitTex(rrFull(iw, ih, rtx, rty, rbx, rby, 0, 0), ix, iy, iw, ih, c);
        return;
    }
    int a = min(iround(rtx), iw / 2), b = iround(rty), e = min(iround(rbx), iw / 2), d = iround(rby);
    if (b + d > ih) { float s = (float)ih / (float)(b + d); b = (int)(b * s); d = ih - b; if (b + d > ih) d = ih - b; }
    if ((a <= 0 || b <= 0) && (e <= 0 || d <= 0)) { rectPx(ix, iy, iw, ih, c); return; }
    if (b > 0) {
        rectPx(ix + a, iy, iw - 2 * a, b, c);
        if (a > 0) { Tex& q = quadTex(0, a, b, 0); blitQuad(q, ix, iy, false, false, c); blitQuad(q, ix + iw - a, iy, true, false, c); }
    }
    if (d > 0) {
        rectPx(ix + e, iy + ih - d, iw - 2 * e, d, c);
        if (e > 0) { Tex& q = quadTex(0, e, d, 0); blitQuad(q, ix, iy + ih - d, false, true, c); blitQuad(q, ix + iw - e, iy + ih - d, true, true, c); }
    }
    rectPx(ix, iy + b, iw, ih - b - d, c);
    if (b > 0 && a <= 0) rectPx(ix, iy, iw, b, c);
    if (d > 0 && e <= 0) rectPx(ix, iy + ih - d, iw, d, c);
}
static void fillRR(float x, float y, float w, float h, float r, Col c) { fillRRc(x, y, w, h, r, r, r, r, c); }
static void ringRR(float x, float y, float w, float h, float r, float bw, Col c) {
    int ix = iround(x), iy = iround(y), iw = iround(x + w) - ix, ih = iround(y + h) - iy;
    if (iw <= 0 || ih <= 0 || c.a <= 0 || bw <= 0) return;
    if (iw * ih <= SMALL_SHAPE_PX) {
        float rr = min(r, min(iw, ih) / 2.f), bb = max(1.f, (float)iround(bw));
        if (gQuant) {
            int qw = (iw + 7) & ~7, qh = (ih + 7) & ~7; rr = floorf(rr + 0.5f);
            blitTex(rrFull(qw, qh, rr, rr, rr, rr, 1, bb), ix, iy, iw, ih, c);
            return;
        }
        blitTex(rrFull(iw, ih, rr, rr, rr, rr, 1, bb), ix, iy, iw, ih, c);
        return;
    }
    int b = max(1, iround(bw)), ri = iround(min(r, min(iw, ih) / 2.f));
    if (ri > 0 && ri < b) ri = b; if (ri > min(iw, ih) / 2) ri = min(iw, ih) / 2;
    if (ri <= 0) {
        rectPx(ix, iy, iw, b, c); rectPx(ix, iy + ih - b, iw, b, c);
        rectPx(ix, iy + b, b, ih - 2 * b, c); rectPx(ix + iw - b, iy + b, b, ih - 2 * b, c);
        return;
    }
    rectPx(ix + ri, iy, iw - 2 * ri, b, c); rectPx(ix + ri, iy + ih - b, iw - 2 * ri, b, c);
    rectPx(ix, iy + ri, b, ih - 2 * ri, c); rectPx(ix + iw - b, iy + ri, b, ih - 2 * ri, c);
    Tex& q = quadTex(1, ri, ri, b);
    blitQuad(q, ix, iy, false, false, c); blitQuad(q, ix + iw - ri, iy, true, false, c);
    blitQuad(q, ix, iy + ih - ri, false, true, c); blitQuad(q, ix + iw - ri, iy + ih - ri, true, true, c);
}
static void invRR(float x, float y, float w, float h, float r, Col cTL, Col cTR, Col cBL, Col cBR) {
    int ix = iround(x), iy = iround(y), iw = iround(x + w) - ix, ih = iround(y + h) - iy;
    if (iw <= 0 || ih <= 0) return;
    int ri = iround(min(r, min(iw, ih) / 2.f)); if (ri <= 0) return;
    Tex& q = quadTex(2, ri, ri, 0);
    blitQuad(q, ix, iy, false, false, cTL); blitQuad(q, ix + iw - ri, iy, true, false, cTR);
    blitQuad(q, ix, iy + ih - ri, false, true, cBL); blitQuad(q, ix + iw - ri, iy + ih - ri, true, true, cBR);
}
static void boxPass(vector<float>& a, vector<float>& tmp, int w, int h, int r, bool horiz) {
    if (r <= 0) return;
    float inv = 1.f / (2 * r + 1);
    int lines = horiz ? h : w, len = horiz ? w : h;
    for (int l = 0; l < lines; l++) {
        auto at = [&](int i) -> float& { return horiz ? a[(size_t)l * w + i] : a[(size_t)i * w + l]; };
        auto ot = [&](int i) -> float& { return horiz ? tmp[(size_t)l * w + i] : tmp[(size_t)i * w + l]; };
        float s = 0;
        for (int i = 0; i <= r && i < len; i++) s += at(i);
        for (int i = 0; i < len; i++) {
            ot(i) = s * inv;
            int add = i + r + 1, rem = i - r;
            if (add < len) s += at(add);
            if (rem >= 0) s -= at(rem);
        }
    }
    a.swap(tmp);
}
static void blurBox(vector<float>& src, int bw, int bh, int kr, float sigma) {
    (void)kr;
    vector<float> tmp((size_t)bw * bh, 0.f);
    const int n = 3;
    float wi = sqrtf(12.f * sigma * sigma / n + 1.f);
    int wl = (int)floorf(wi); if (wl % 2 == 0) wl--;
    int wu = wl + 2;
    float mi = (12.f * sigma * sigma - n * wl * wl - 4.f * n * wl - 3.f * n) / (-4.f * wl - 4.f);
    int m = (int)floorf(mi + 0.5f);
    for (int i = 0; i < n; i++) { int r = ((i < m ? wl : wu) - 1) / 2; boxPass(src, tmp, bw, bh, r, true); }
    for (int i = 0; i < n; i++) { int r = ((i < m ? wl : wu) - 1) / 2; boxPass(src, tmp, bw, bh, r, false); }
}
static Tex& shadowMaster(int bw_, int bh_, int ri, float sigma, int pad, int sdx, int sdy, const char* key) {
    if (Tex* found = texFind(key)) return *found;
    int tw = bw_ + 2 * pad, th = bh_ + 2 * pad;
    vector<float> src((size_t)tw * th, 0.f);
    for (int yy = 0; yy < bh_; yy++) for (int xx = 0; xx < bw_; xx++) {
        float px = xx + 0.5f - bw_ / 2.f, py = yy + 0.5f - bh_ / 2.f;
        src[(size_t)(yy + pad) * tw + xx + pad] = covOf(sdfRR(px, py, bw_ / 2.f, bh_ / 2.f, (float)ri, (float)ri, (float)ri, (float)ri));
    }
    blurBox(src, tw, th, pad, sigma);
    vector<Uint8> a((size_t)tw * th);
    // Mask out the unshifted card interior so translucent cards never show darkened shadow bleed underneath.
    const float htw = tw / 2.f, hth = th / 2.f, hbw = bw_ / 2.f, hbh = bh_ / 2.f, rf = (float)ri;
    for (int yy = 0; yy < th; yy++) for (int xx = 0; xx < tw; xx++) {
        float px = xx + 0.5f - htw + (float)sdx;
        float py = yy + 0.5f - hth + (float)sdy;
        float cardCov = covOf(sdfRR(px, py, hbw, hbh, rf, rf, rf, rf));
        float outA = src[(size_t)yy * tw + xx] * (1.f - cardCov);
        a[(size_t)yy * tw + xx] = (Uint8)(clampf(outA, 0, 1) * 255.f + 0.5f);
    }
    return texPut(key, makeAlphaTex(a, tw, th));
}
static void shadowRR(float x, float y, float w, float h, float r, float dx, float dy, float blur, Col c) {
    int ix = iround(x), iy = iround(y), iw = iround(x + w) - ix, ih = iround(y + h) - iy;
    if (iw <= 0 || ih <= 0 || c.a <= 0 || blur <= 0) return;
    float sigma = blur / 2.f;
    int sdx = iround(dx), sdy = iround(dy);
    int ri = iround(min(r, min(iw, ih) / 2.f)); if (ri > 4) ri = ((ri + 1) / 2) * 2;
    sigma = floorf(sigma * 2.f + 0.5f) / 2.f; if (sigma < 0.5f) sigma = 0.5f;
    int pad = (int)ceilf(sigma * 3.f) + 1;
    int qiw = gQuant ? ((iw + 7) & ~7) : iw;
    int qih = gQuant ? ((ih + 7) & ~7) : ih;
    int qri = (gQuant && ri > 0) ? min((ri + 7) & ~7, min(qiw, qih) / 2) : ri;
    int cc = max(qri, (int)ceilf(3 * sigma)) + max(abs(sdx), abs(sdy)) + 1;
    int ox = ix + sdx - pad, oy = iy + sdy - pad, W = iw + 2 * pad, H = ih + 2 * pad;
    if (iw >= 2 * cc && ih >= 2 * cc) {
        char key[80]; snprintf(key, sizeof key, "shm|%d|%d|%d|%d", qri, (int)(sigma * 4), sdx, sdy);
        Tex& m = shadowMaster(2 * cc + 2, 2 * cc + 2, qri, sigma, pad, sdx, sdy, key);
        if (!m.t) return;
        int pc = pad + cc, ts = m.w;
        float a = c.a * gAlpha; if (a <= 0.001f) return;
        SDL_SetTextureColorMod(m.t, (Uint8)clampf(c.r, 0, 255), (Uint8)clampf(c.g, 0, 255), (Uint8)clampf(c.b, 0, 255));
        SDL_SetTextureAlphaMod(m.t, (Uint8)clampf(a * 255.f + 0.5f, 0, 255));
        auto cp = [&](int sx, int sy, int sw, int sh, int dx_, int dy_, int dw, int dh) {
            SDL_Rect s{sx, sy, sw, sh}, d{dx_, dy_, dw, dh};
            if (dw > 0 && dh > 0) rcCopy(ren, m.t, &s, &d);
        };
        cp(0, 0, pc, pc, ox, oy, pc, pc); cp(ts - pc, 0, pc, pc, ox + W - pc, oy, pc, pc);
        cp(0, ts - pc, pc, pc, ox, oy + H - pc, pc, pc); cp(ts - pc, ts - pc, pc, pc, ox + W - pc, oy + H - pc, pc, pc);
        cp(pc, 0, 2, pc, ox + pc, oy, W - 2 * pc, pc); cp(pc, ts - pc, 2, pc, ox + pc, oy + H - pc, W - 2 * pc, pc);
        cp(0, pc, pc, 2, ox, oy + pc, pc, H - 2 * pc); cp(ts - pc, pc, pc, 2, ox + W - pc, oy + pc, pc, H - 2 * pc);
        return;
    }
    char key[112]; snprintf(key, sizeof key, "shd|%d|%d|%d|%d|%d|%d", qiw, qih, qri, (int)(sigma * 4), sdx, sdy);
    Tex& t = shadowMaster(qiw, qih, qri, sigma, pad, sdx, sdy, key);
    blitTex(t, ox, oy, W, H, c);
}

static void FRR(float x, float y, float w, float h, float r, Col c) { fillRR(D(x), D(y), D(w), D(h), D(r), c); }
static void RING(float x, float y, float w, float h, float r, float bw, Col c) { ringRR(D(x), D(y), D(w), D(h), D(r), D(bw), c); }
static void SHAD(float x, float y, float w, float h, float r, float dx, float dy, float blur, Col c) { shadowRR(D(x), D(y), D(w), D(h), D(r), D(dx), D(dy), D(blur), c); }
static void FRECT(float x, float y, float w, float h, Col c) {
    int ix = iround(D(x)), iy = iround(D(y)), iw = iround(D(x + w)) - ix, ih = iround(D(y + h)) - iy;
    if (iw <= 0 || ih <= 0) return;
    float a = c.a * gAlpha;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ren, (Uint8)c.r, (Uint8)c.g, (Uint8)c.b, (Uint8)clampf(a * 255.f + 0.5f, 0, 255));
    SDL_Rect r{ix, iy, iw, ih}; rcFill(ren, &r);
}
static void clipDp(float x, float y, float w, float h) {
    int ix = iround(D(x)), iy = iround(D(y)), iw = iround(D(x + w)) - ix, ih = iround(D(y + h)) - iy;
    SDL_Rect r{ix, iy, iw, ih}; SDL_SetRenderClipRect(ren, &r);
}
static void clipOff() { SDL_SetRenderClipRect(ren, nullptr); }

static SDL_Texture* gradTex = nullptr; static int gradH = 0; static unsigned gradKey = 0;
static void gradientV(Col top, Col bot, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    unsigned key = ((unsigned)top.r << 24) ^ ((unsigned)top.g << 16) ^ ((unsigned)top.b << 8) ^
                   ((unsigned)bot.r * 131) ^ ((unsigned)bot.g * 17) ^ ((unsigned)bot.b * 7);
    if (!gradTex || gradH != h || gradKey != key) {
        if (gradTex) { SDL_DestroyTexture(gradTex); gradTex = nullptr; }
        gradH = 0; gradKey = 0;
        gradTex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 1, h);
        if (!gradTex) return;
        vector<Uint32> px((size_t)h);
        for (int j = 0; j < h; j++) {
            float t = h > 1 ? (float)j / (h - 1) : 0.f;
            Uint8 r = (Uint8)(top.r + (bot.r - top.r) * t + 0.5f);
            Uint8 g = (Uint8)(top.g + (bot.g - top.g) * t + 0.5f);
            Uint8 b = (Uint8)(top.b + (bot.b - top.b) * t + 0.5f);
            px[(size_t)j] = 0xFF000000u | ((Uint32)r << 16) | ((Uint32)g << 8) | b;
        }
        SDL_UpdateTexture(gradTex, nullptr, px.data(), 4);
        gradH = h; gradKey = key;
        SDL_SetTextureBlendMode(gradTex, SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(gradTex, SDL_SCALEMODE_NEAREST);
    }
    SDL_Rect d{x, y, w, h}; rcCopy(ren, gradTex, nullptr, &d);
}

enum ShapeKind { SH_CHECK, SH_CROSS, SH_PLAY, SH_PAUSE };
static float segDist(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float len2 = vx * vx + vy * vy;
    if (len2 <= 1e-12f) return hypotf(wx, wy);
    float t = clampf((wx * vx + wy * vy) / len2, 0.f, 1.f);
    return hypotf(px - (ax + vx * t), py - (ay + vy * t));
}
static void drawShape(ShapeKind k, float x, float y, float w, float h, float strokePx, Col c) {
    int ix = iround(x), iy = iround(y), iw = max(1, iround(w)), ih = max(1, iround(h));
    char key[96]; snprintf(key, sizeof key, "sp|%d|%d|%d|%d", (int)k, iw, ih, (int)(strokePx * 4));
    Tex* tp = texFind(key);
    if (!tp) {
        vector<Uint8> a((size_t)iw * ih);
        for (int yy = 0; yy < ih; yy++) for (int xx = 0; xx < iw; xx++) {
            float X = ((xx + 0.5f) / iw) * iw, Y = ((yy + 0.5f) / ih) * ih, cov = 0;
            if (k == SH_CHECK) {
                float d = min(segDist(X, Y, 0.10f * iw, 0.55f * ih, 0.38f * iw, 0.84f * ih),
                              segDist(X, Y, 0.38f * iw, 0.84f * ih, 0.92f * iw, 0.16f * ih));
                cov = covOf(d - strokePx / 2.f);
            } else if (k == SH_CROSS) {
                float d = min(segDist(X, Y, 0.12f * iw, 0.12f * ih, 0.88f * iw, 0.88f * ih),
                              segDist(X, Y, 0.88f * iw, 0.12f * ih, 0.12f * iw, 0.88f * ih));
                cov = covOf(d - strokePx / 2.f);
            } else if (k == SH_PLAY) {
                float ax = 0.08f * iw, ay = 0.04f * ih, bx = 0.08f * iw, by = 0.96f * ih, cx = 0.96f * iw, cy = 0.5f * ih;
                auto edge = [&](float x1, float y1, float x2, float y2) {
                    float ex = x2 - x1, ey = y2 - y1, L = hypotf(ex, ey);
                    return -((X - x1) * ey - (Y - y1) * ex) / L;
                };
                float d = max(edge(ax, ay, bx, by), max(edge(bx, by, cx, cy), edge(cx, cy, ax, ay)));
                cov = covOf(d);
            } else {
                float r = 0.10f * iw;
                float d1 = sdfRR(X - 0.27f * iw, Y - 0.5f * ih, 0.15f * iw, 0.46f * ih, r, r, r, r);
                float d2 = sdfRR(X - 0.73f * iw, Y - 0.5f * ih, 0.15f * iw, 0.46f * ih, r, r, r, r);
                cov = covOf(min(d1, d2));
            }
            a[(size_t)yy * iw + xx] = (Uint8)(clampf(cov, 0, 1) * 255.f + 0.5f);
        }
        tp = &texPut(key, makeAlphaTex(a, iw, ih));
    }
    blitTex(*tp, ix, iy, iw, ih, c);
}

// Fonts
enum Role {
    RL_INTER_REG, RL_INTER_MED, RL_INTER_SEMI, RL_INTER_BOLD,
    RL_SYS, RL_SYS_BOLD, RL_COURIER, RL_MONO, RL_MONO_BOLD,
    RL_DEVA, RL_DEVA_BOLD, RL_COUNT
};
static bool roleBold(Role r) {
    return r == RL_INTER_SEMI || r == RL_INTER_BOLD || r == RL_SYS_BOLD || r == RL_MONO_BOLD || r == RL_DEVA_BOLD;
}
static const vector<unsigned char>& fontData(Role r) {
    return TTF_ScriptText::fb64Bytes((int)r);
}
static uint64_t gFrameGen = 0;
static uint64_t gFontUseSeq = 0;
struct FontEntry { TTF_Font* f = nullptr; uint64_t lastUse = 0; uint64_t lastFrame = 0; };
static const size_t MAX_FONT_CACHE = 96;
static unordered_map<uint64_t, FontEntry> fontCache;
static void evictTextForFont(TTF_Font* oldFont);
static void evictFontsTo(size_t targetSize) {
    while (fontCache.size() > targetSize) {
        auto victim = fontCache.end();
        for (auto jt = fontCache.begin(); jt != fontCache.end(); ++jt) {
            if (jt->second.lastFrame == gFrameGen) continue;
            if (victim == fontCache.end() || jt->second.lastUse < victim->second.lastUse) victim = jt;
        }
        if (victim == fontCache.end()) break; // defer eviction while all entries are active this frame
        TTF_Font* oldF = victim->second.f;
        fontCache.erase(victim);
        if (oldF) {
            evictTextForFont(oldF);
            TTF_CloseFont(oldF);
        }
    }
}
static TTF_Font* getFont(Role r, int px) {
    if ((int)r < 0 || (int)r >= RL_COUNT) return nullptr;
    px = max(1, px);
    uint64_t key = ((uint64_t)(uint32_t)r << 32) | (uint32_t)px;
    auto it = fontCache.find(key);
    if (it != fontCache.end()) {
        it->second.lastUse = ++gFontUseSeq;
        it->second.lastFrame = gFrameGen;
        return it->second.f;
    }
    evictFontsTo(MAX_FONT_CACHE - 1);
    const vector<unsigned char>& d = fontData(r);
    TTF_Font* f = nullptr;
    if (!d.empty()) {
        if (SDL_IOStream* io = SDL_IOFromConstMem(d.data(), (size_t)d.size()))
            f = TTF_OpenFontIO(io, true, (float)px);
    }
    if (!f) return nullptr;
    TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
    fontCache[key] = FontEntry{f, ++gFontUseSeq, gFrameGen};
    return f;
}

static bool isDevaCp(uint32_t cp) {
    return (cp >= 0x0900 && cp <= 0x097F) || cp == 0x200C || cp == 0x200D ||
           cp == 0x25CC || (cp >= 0xE000 && cp <= 0xE0FF);
}
struct Run { string s; bool deva; };
static vector<Run> splitRunsRaw(const string& s) {
    vector<Run> out; if (s.empty()) return out;
    auto cps = utf8Decode(s); string cur; bool curD = false; bool first = true;
    for (uint32_t cp : cps) {
        bool d = isDevaCp(cp);
        if (cp == ' ' || cp == ',' || cp == '.' || cp == '?' || cp == '(' || cp == ')') d = first ? false : curD;
        if (first) { curD = d; first = false; }
        if (d != curD) { out.push_back({cur, curD}); cur.clear(); curD = d; }
        cur += utf8Encode(cp);
    }
    if (!cur.empty()) out.push_back({cur, curD});
    return out;
}
static const size_t MAX_SPLIT_RUNS = 6000;
static std::list<pair<string, vector<Run>>> splitRunsLru;
static unordered_map<string, std::list<pair<string, vector<Run>>>::iterator> splitRunsCache;
static const vector<Run>& splitRuns(const string& s) {
    auto it = splitRunsCache.find(s);
    if (it != splitRunsCache.end()) {
        if (it->second != splitRunsLru.begin()) splitRunsLru.splice(splitRunsLru.begin(), splitRunsLru, it->second);
        return it->second->second;
    }
    lruEvictHalf(splitRunsLru, splitRunsCache, MAX_SPLIT_RUNS, [](vector<Run>&) {});
    splitRunsLru.emplace_front(s, splitRunsRaw(s));
    splitRunsCache.emplace(splitRunsLru.front().first, splitRunsLru.begin());
    return splitRunsLru.front().second;
}
static vector<string> splitClusters(const string& s) {
    vector<string> out; uint32_t prev = 0;
    for (uint32_t cp : utf8Decode(s)) {
        if (!out.empty() && (HindiKeymap::isCombiningDeva(cp) || prev == 0x094D)) out.back() += utf8Encode(cp);
        else out.push_back(utf8Encode(cp));
        prev = cp;
    }
    return out;
}
static vector<string> parseLetters(const string& s) {
    vector<string> f; string cur;
    for (char c : s + ",") { if (c == ',') { f.push_back(cur); cur.clear(); } else cur += c; }
    vector<string> out;
    for (size_t i = 0; i < f.size(); i++) {
        string t = f[i];
        size_t a = t.find_first_not_of(' ');
        t = (a == string::npos) ? string() : t.substr(a, t.find_last_not_of(' ') - a + 1);
        if (t.empty()) {
            if (i + 1 < f.size() && f[i + 1].find_first_not_of(' ') == string::npos) { out.push_back(","); i++; }
        } else {
            out.push_back(t);
        }
    }
    return out;
}

static int gPremultOK = -1;
static SDL_BlendMode gPremultBlendMode = SDL_BLENDMODE_NONE;
static bool premultSupported() {
    if (gPremultOK < 0) {
        gPremultOK = 0;
        gPremultBlendMode = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
        SDL_Texture* t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, 2, 2);
        if (t) {
            gPremultOK = SDL_SetTextureBlendMode(t, gPremultBlendMode) ? 1 : 0;
            SDL_DestroyTexture(t);
        }
    }
    return gPremultOK == 1;
}
static void setPremultBlend(SDL_Texture* t) {
    if (premultSupported()) {
        SDL_SetTextureBlendMode(t, gPremultBlendMode);
        return;
    }
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
}
static void drawPremultTexture(SDL_Texture* t, const SDL_Rect& d, float a) {
    Uint8 v = (Uint8)clampf(a * 255.f + 0.5f, 0, 255);
    if (premultSupported()) SDL_SetTextureColorMod(t, v, v, v);
    else SDL_SetTextureColorMod(t, 255, 255, 255);
    SDL_SetTextureAlphaMod(t, v);
    rcCopy(ren, t, nullptr, &d);
}

static void drawPremultSubTexture(SDL_Texture* t, const SDL_FRect& s, const SDL_Rect& d, float a) {
    Uint8 v = (Uint8)clampf(a * 255.f + 0.5f, 0, 255);
    if (premultSupported()) SDL_SetTextureColorMod(t, v, v, v);
    else SDL_SetTextureColorMod(t, 255, 255, 255);
    SDL_SetTextureAlphaMod(t, v);
    SDL_FRect fd = FRc(d);
    SDL_RenderTexture(ren, t, &s, &fd);
}

static SDL_Texture* clipLayerTex = nullptr;
static SDL_Renderer* clipLayerRen = nullptr;
static int clipLayerW = 0, clipLayerH = 0;
static int clipLayerOwner = 0; // 0 = none, 1 = menu, 2 = session
static uint64_t clipLayerSig = 0;

static bool ensureClipLayerTex(int outW, int outH) {
    if (clipLayerRen != ren) {
        if (clipLayerTex) SDL_DestroyTexture(clipLayerTex);
        clipLayerTex = nullptr;
        clipLayerW = clipLayerH = 0;
        clipLayerOwner = 0; clipLayerSig = 0;
        clipLayerRen = ren;
    }
    const int needW = (outW + 63) & ~63;
    const int needH = (outH + 63) & ~63;
    const bool tooSmall = !clipLayerTex || needW > clipLayerW || needH > clipLayerH;
    const bool muchTooBig = clipLayerTex && (clipLayerW > needW * 2 + 256 || clipLayerH > needH * 2 + 256);
    if (tooSmall || muchTooBig) {
        if (clipLayerTex) SDL_DestroyTexture(clipLayerTex);
        const int allocW = muchTooBig ? needW : max(needW, clipLayerW);
        const int allocH = muchTooBig ? needH : max(needH, clipLayerH);
        clipLayerTex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, allocW, allocH);
        clipLayerW = clipLayerTex ? allocW : 0;
        clipLayerH = clipLayerTex ? allocH : 0;
        clipLayerOwner = 0; clipLayerSig = 0;
        if (clipLayerTex) setPremultBlend(clipLayerTex);
    }
    return clipLayerTex != nullptr;
}

static bool beginClipLayer(float xDp, float yDp, float wDp, float hDp,
                           SDL_Texture*& prevTarget, bool& hadClip, SDL_Rect& oldClip,
                           int& outX, int& outY, int& outW, int& outH) {
    outX = iround(D(xDp)); outY = iround(D(yDp));
    outW = max(1, iround(D(xDp + wDp)) - outX);
    outH = max(1, iround(D(yDp + hDp)) - outY);
    if (!ensureClipLayerTex(outW, outH)) return false;
    prevTarget = SDL_GetRenderTarget(ren);
    hadClip = SDL_RenderClipEnabled(ren);
    if (hadClip) SDL_GetRenderClipRect(ren, &oldClip);
    SDL_SetRenderTarget(ren, clipLayerTex);
    SDL_SetRenderClipRect(ren, nullptr);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 0);
    SDL_RenderClear(ren);
    return true;
}

static void compositeClipLayerRounded(int x, int y, int w, int h, float radPx, float alpha = 1.f) {
    if (!clipLayerTex || clipLayerW <= 0 || clipLayerH <= 0 || w <= 0 || h <= 0 || alpha <= 0.001f) return;

    float r = clampf(radPx, 0.f, min(w, h) * 0.5f - 0.5f);
    if (r < 1.f) {
        SDL_FRect s{0.f, 0.f, (float)w, (float)h};
        SDL_Rect d{x, y, w, h};
        drawPremultSubTexture(clipLayerTex, s, d, alpha);
        return;
    }
    static vector<SDL_FPoint> ring;
    static vector<SDL_Vertex> verts;
    static vector<int> idx;
    ring.clear(); verts.clear(); idx.clear();
    const int seg = 14;
    auto arc = [&](float cx, float cy, float a0, float a1) {
        for (int i = 0; i <= seg; ++i) {
            float a = a0 + (a1 - a0) * (float)i / (float)seg;
            ring.push_back({cx + cosf(a) * r, cy + sinf(a) * r});
        }
    };
    float x0 = (float)x, y0 = (float)y, x1 = (float)(x + w), y1 = (float)(y + h);
    arc(x0 + r, y0 + r, (float)M_PI, (float)M_PI * 1.5f);
    arc(x1 - r, y0 + r, -(float)M_PI * 0.5f, 0.f);
    arc(x1 - r, y1 - r, 0.f, (float)M_PI * 0.5f);
    arc(x0 + r, y1 - r, (float)M_PI * 0.5f, (float)M_PI);

    int n = (int)ring.size();
    float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
    float invW = 1.f / (float)clipLayerW, invH = 1.f / (float)clipLayerH;
    bool pm = premultSupported();
    auto vc = [&](float cov) -> SDL_FColor {
        float c = clampf(cov, 0.f, 1.f) * alpha;
        return pm ? SDL_FColor{c, c, c, c} : SDL_FColor{1.f, 1.f, 1.f, c};
    };

    verts.reserve(1 + 2 * n);
    verts.push_back({{mx, my}, vc(1.f), {(mx - x0) * invW, (my - y0) * invH}});

    for (int i = 0; i < n; ++i) {
        int prev = (i - 1 + n) % n, next = (i + 1) % n;
        float nx1 = ring[i].y - ring[prev].y, ny1 = -(ring[i].x - ring[prev].x);
        float nx2 = ring[next].y - ring[i].y, ny2 = -(ring[next].x - ring[i].x);
        float l1 = hypotf(nx1, ny1), l2 = hypotf(nx2, ny2);
        if (l1 > 1e-5f) { nx1 /= l1; ny1 /= l1; }
        if (l2 > 1e-5f) { nx2 /= l2; ny2 /= l2; }
        float nx = nx1 + nx2, ny = ny1 + ny2, nl = hypotf(nx, ny);
        if (nl > 1e-5f) { nx /= nl; ny /= nl; }
        else { nx = 0.f; ny = 0.f; }
        SDL_FPoint pi{ring[i].x - nx * 0.5f, ring[i].y - ny * 0.5f};
        SDL_FPoint po{ring[i].x + nx * 0.5f, ring[i].y + ny * 0.5f};
        verts.push_back({pi, vc(1.f), {(pi.x - x0) * invW, (pi.y - y0) * invH}});
        verts.push_back({po, vc(0.f), {(po.x - x0) * invW, (po.y - y0) * invH}});
    }
    for (int i = 0; i < n; ++i) {
        int ni = (i + 1) % n;
        int iIn = 1 + 2 * i, iOut = iIn + 1;
        int nIn = 1 + 2 * ni, nOut = nIn + 1;
        idx.push_back(0); idx.push_back(iIn); idx.push_back(nIn);
        idx.push_back(iIn); idx.push_back(iOut); idx.push_back(nIn);
        idx.push_back(nIn); idx.push_back(iOut); idx.push_back(nOut);
    }
    SDL_SetTextureColorMod(clipLayerTex, 255, 255, 255);
    SDL_SetTextureAlphaMod(clipLayerTex, 255);
    SDL_RenderGeometry(ren, clipLayerTex, verts.data(), (int)verts.size(), idx.data(), (int)idx.size());
}

static void endClipLayerRounded(SDL_Texture* prevTarget, bool hadClip, const SDL_Rect& oldClip,
                                int x, int y, int w, int h, float radPx, float alpha = 1.f) {
    SDL_SetRenderTarget(ren, prevTarget);
    if (hadClip) SDL_SetRenderClipRect(ren, &oldClip);
    else SDL_SetRenderClipRect(ren, nullptr);
    compositeClipLayerRounded(x, y, w, h, radPx, alpha);
}
struct TM { float w = 0; int asc = 0, desc = 0; };
static Role devaOf(Role r) { return roleBold(r) ? RL_DEVA_BOLD : RL_DEVA; }

// HarfBuzz + FreeType Devanagari shaping
static FT_Library gFT = nullptr;
struct HbFace { FT_Face ft = nullptr; hb_blob_t* blob = nullptr; hb_face_t* face = nullptr; hb_font_t* font = nullptr; int px = 0; bool tried = false, ok = false; };
static HbFace gHb[2];
static HbFace* hbFaceFor(Role dr, int px) {
    px = max(1, px);
    HbFace& f = gHb[dr == RL_DEVA_BOLD ? 1 : 0];
    if (!f.tried) {
        f.tried = true;
        const vector<unsigned char>& d = fontData(dr);
        if (!d.empty()) {
            if (!gFT && FT_Init_FreeType(&gFT) != 0) gFT = nullptr;
            if (gFT && FT_New_Memory_Face(gFT, d.data(), (FT_Long)d.size(), 0, &f.ft) == 0) {
                f.blob = hb_blob_create((const char*)d.data(), (unsigned)d.size(), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
                f.face = hb_face_create(f.blob, 0);
                f.font = hb_font_create(f.face);
                hb_ot_font_set_funcs(f.font);
                f.ok = true;
            } else {
                f.ft = nullptr;
            }
        }
    }
    if (!f.ok) return nullptr;
    if (f.px != px) { f.px = px; FT_Set_Pixel_Sizes(f.ft, 0, (FT_UInt)px); hb_font_set_scale(f.font, px * 64, px * 64); }
    return &f;
}
struct HbGlyph { uint32_t gid = 0; int x = 0, y = 0, penX = 0, adv = 0, cpA = 0, cpB = 0; };
struct HbShaped { vector<HbGlyph> g; int width = 0, ncp = 0; };
static const size_t MAX_HB_SHAPE_CACHE = 8000;
static std::list<pair<string, HbShaped>> gHbShapeLru;
static unordered_map<string, std::list<pair<string, HbShaped>>::iterator> gHbShapeCache;
static const HbShaped& hbShape(Role dr, int px, const string& s) {
    px = max(1, px);
    thread_local string key;
    char hk[24]; snprintf(hk, sizeof hk, "%d|%d|", (int)dr, px);
    key.assign(hk); key.append(s);
    auto it = gHbShapeCache.find(key);
    if (it != gHbShapeCache.end()) {
        if (it->second != gHbShapeLru.begin()) gHbShapeLru.splice(gHbShapeLru.begin(), gHbShapeLru, it->second);
        return it->second->second;
    }
    lruEvictHalf(gHbShapeLru, gHbShapeCache, MAX_HB_SHAPE_CACHE, [](HbShaped&) {});
    HbShaped out; vector<uint32_t> u = utf8Decode(s); out.ncp = (int)u.size(); HbFace* f = hbFaceFor(dr, px);
    if (f && !u.empty()) {
        // Bare Hindi keycap matras have no base glyph: shape them as Common without
        // HarfBuzz's auto-inserted dotted circle, then centre the ink below.
        const bool bareMark = HindiKeymap::isStandaloneDevaMark(s);
        hb_buffer_t* buf = hb_buffer_create();
        hb_buffer_set_cluster_level(buf, HB_BUFFER_CLUSTER_LEVEL_CHARACTERS);
        hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
        hb_buffer_set_script(buf, bareMark ? HB_SCRIPT_COMMON : HB_SCRIPT_DEVANAGARI);
        hb_buffer_set_language(buf, hb_language_from_string("hi", -1));
        if (bareMark) hb_buffer_set_flags(buf, HB_BUFFER_FLAG_DO_NOT_INSERT_DOTTED_CIRCLE);
        hb_buffer_add_utf32(buf, (const uint32_t*)u.data(), (int)u.size(), 0, (int)u.size());
        hb_shape(f->font, buf, nullptr, 0);
        unsigned n = 0;
        hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(buf, &n);
        hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(buf, &n);
        vector<uint32_t> cl;
        for (unsigned i = 0; i < n; i++) cl.push_back(gi[i].cluster);
        sort(cl.begin(), cl.end()); cl.erase(unique(cl.begin(), cl.end()), cl.end());
        int pen = 0;
        for (unsigned i = 0; i < n; i++) {
            HbGlyph g; g.gid = gi[i].codepoint; g.penX = pen; g.x = pen + gp[i].x_offset;
            g.y = gp[i].y_offset; g.adv = gp[i].x_advance;
            auto nx = upper_bound(cl.begin(), cl.end(), gi[i].cluster);
            g.cpA = (int)gi[i].cluster;
            g.cpB = (nx == cl.end()) ? (int)u.size() - 1 : (int)*nx - 1;
            if (g.cpB < g.cpA) g.cpB = g.cpA;
            pen += gp[i].x_advance; out.g.push_back(g);
        }
        out.width = (pen + 32) >> 6;
        if (bareMark && !out.g.empty()) {
            int minX = 1 << 30, maxX = -(1 << 30);
            for (const HbGlyph& g : out.g) {
                if (FT_Load_Glyph(f->ft, g.gid, FT_LOAD_RENDER | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) continue;
                FT_GlyphSlot sl = f->ft->glyph;
                int gx = ((g.x + 32) >> 6) + sl->bitmap_left;
                minX = min(minX, gx);
                maxX = max(maxX, gx + (int)sl->bitmap.width);
            }
            if (maxX > minX) {
                int shift = minX * 64;
                for (HbGlyph& g : out.g) { g.x -= shift; g.penX -= shift; }
                out.width = maxX - minX;
            }
        }
        hb_buffer_destroy(buf);
    }
    gHbShapeLru.emplace_front(key, std::move(out));
    gHbShapeCache.emplace(gHbShapeLru.front().first, gHbShapeLru.begin());
    return gHbShapeLru.front().second;
}
struct HbGlyphTex { SDL_Texture* t = nullptr; int w = 0, h = 0, left = 0, top = 0; };
static const size_t MAX_HB_GLYPH = 6000;
static std::list<pair<uint64_t, HbGlyphTex>> gHbGlyphLru;
static unordered_map<uint64_t, std::list<pair<uint64_t, HbGlyphTex>>::iterator> gHbGlyph;
static HbGlyphTex& hbGlyphTex(Role dr, int px, uint32_t gid) {
    static HbGlyphTex emptyTex{};
    px = max(1, px);
    uint64_t key = ((uint64_t)(dr == RL_DEVA_BOLD ? 1 : 0) << 62) | ((uint64_t)(uint32_t)px << 32) | gid;
    auto it = gHbGlyph.find(key);
    if (it != gHbGlyph.end()) {
        if (it->second != gHbGlyphLru.begin()) gHbGlyphLru.splice(gHbGlyphLru.begin(), gHbGlyphLru, it->second);
        return it->second->second;
    }
    HbGlyphTex e; HbFace* f = hbFaceFor(dr, px);
    if (!f || FT_Load_Glyph(f->ft, gid, FT_LOAD_RENDER | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0)
        return emptyTex;
    FT_GlyphSlot sl = f->ft->glyph; FT_Bitmap& bm = sl->bitmap;
    e.left = sl->bitmap_left; e.top = sl->bitmap_top; e.w = (int)bm.width; e.h = (int)bm.rows;
    if (e.w > 0 && e.h > 0) {
        SDL_Surface* sf = SDL_CreateSurface(e.w, e.h, SDL_PIXELFORMAT_RGBA32);
        if (!sf) return emptyTex;
        for (int y = 0; y < e.h; y++) {
            Uint8* d = (Uint8*)sf->pixels + (size_t)y * sf->pitch;
            const Uint8* row = bm.buffer + (ptrdiff_t)y * bm.pitch;
            for (int x = 0; x < e.w; x++) {
                Uint8 a = (bm.pixel_mode == FT_PIXEL_MODE_MONO) ? (((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0) : row[x];
                d[x * 4] = 255; d[x * 4 + 1] = 255; d[x * 4 + 2] = 255; d[x * 4 + 3] = a;
            }
        }
        e.t = SDL_CreateTextureFromSurface(ren, sf);
        if (e.t) SDL_SetTextureBlendMode(e.t, SDL_BLENDMODE_BLEND);
        SDL_DestroySurface(sf);
        if (!e.t) return emptyTex;
    }
    lruEvictHalf(gHbGlyphLru, gHbGlyph, MAX_HB_GLYPH, [](HbGlyphTex& g) {
        if (g.t) SDL_DestroyTexture(g.t);
        g.t = nullptr;
    });
    gHbGlyphLru.emplace_front(key, e);
    gHbGlyph.emplace(key, gHbGlyphLru.begin());
    return gHbGlyphLru.front().second;
}
static void hbDrawGlyph(Role dr, int px, const HbGlyph& g, float ox, float base, Col c, float scale = 1.f) {
    HbGlyphTex& e = hbGlyphTex(dr, px, g.gid); float a = c.a * gAlpha; if (!e.t || a <= 0.001f) return;
    SDL_SetTextureColorMod(e.t, (Uint8)clampf(c.r, 0, 255), (Uint8)clampf(c.g, 0, 255), (Uint8)clampf(c.b, 0, 255));
    SDL_SetTextureAlphaMod(e.t, (Uint8)clampf(a * 255.f + 0.5f, 0, 255));
    float gx = (float)(((g.x + 32) >> 6) + e.left), gy = -(float)(((g.y + 32) >> 6) + e.top);
    SDL_FRect d{ox + gx * scale, base + gy * scale, e.w * scale, e.h * scale};
    SDL_RenderTexture(ren, e.t, nullptr, &d);
}
static float hbDrawRun(Role dr, int px, const string& s, float x, float baseline, Col c, float scale = 1.f) {
    const HbShaped& sh = hbShape(dr, px, s);
    for (const HbGlyph& g : sh.g) hbDrawGlyph(dr, px, g, x, baseline, c, scale);
    return (float)sh.width;
}
static bool hasDevaCp(const string& s) {
    for (uint32_t cp : utf8Decode(s)) if (cp >= 0x0900 && cp <= 0x097F) return true;
    return false;
}
struct HbPiece { SDL_Texture* t = nullptr; int cpFrom = 0, cpTo = 0, x0 = 0, x1 = 0; };
struct HbPieces { bool whole = true; vector<HbPiece> p; };
static const size_t MAX_HB_PIECES = 1500;
static std::list<pair<string, HbPieces>> gHbPiecesLru;
static unordered_map<string, std::list<pair<string, HbPieces>>::iterator> gHbPieces;
static void hbClearPieces() {
    for (auto& kv : gHbPiecesLru) for (auto& q : kv.second.p) if (q.t) SDL_DestroyTexture(q.t);
    gHbPiecesLru.clear();
    gHbPieces.clear();
}
struct HbBmp { int left = 0, top = 0, w = 0, h = 0; vector<uint8_t> a; };
static HbBmp hbBmpOf(Role dr, int px, uint32_t gid) {
    // Rasterize on demand on gHbPieces cache miss so gHbGlyph does not retain CPU bitmaps after GPU upload.
    HbBmp b;
    HbFace* f = hbFaceFor(dr, px);
    if (f && FT_Load_Glyph(f->ft, gid, FT_LOAD_RENDER | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) == 0) {
        FT_GlyphSlot sl = f->ft->glyph; FT_Bitmap& bm = sl->bitmap;
        b.left = sl->bitmap_left; b.top = sl->bitmap_top; b.w = (int)bm.width; b.h = (int)bm.rows;
        if (b.w > 0 && b.h > 0) {
            b.a.assign((size_t)b.w * b.h, 0);
            for (int y = 0; y < b.h; y++) {
                const Uint8* row = bm.buffer + (ptrdiff_t)y * bm.pitch;
                for (int x = 0; x < b.w; x++) {
                    Uint8 a = (bm.pixel_mode == FT_PIXEL_MODE_MONO) ? (((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0) : row[x];
                    b.a[(size_t)y * b.w + x] = a;
                }
            }
        }
    }
    return b;
}
static const HbPieces& hbPieces(Role dr, int px, const HbGlyph& g, const vector<uint32_t>& cps) {
    thread_local string cl;
    thread_local string key;
    cl.clear();
    for (int i = g.cpA; i <= g.cpB && i < (int)cps.size(); i++) cl += utf8Encode(cps[i]);
    char hk[48]; snprintf(hk, sizeof hk, "%d|%d|%u|%d|", (int)dr, px, g.gid, (int)((g.x - g.penX + 32) >> 6));
    key.assign(hk); key.append(cl);
    auto it = gHbPieces.find(key);
    if (it != gHbPieces.end()) {
        if (it->second != gHbPiecesLru.begin()) gHbPiecesLru.splice(gHbPiecesLru.begin(), gHbPiecesLru, it->second);
        return it->second->second;
    }
    HbPieces out; const int n = g.cpB - g.cpA + 1; HbBmp F = hbBmpOf(dr, px, g.gid);
    bool texFailed = false;
    if (n > 1 && g.cpB < (int)cps.size() && F.w > 0 && F.h > 0 && (int)F.a.size() == F.w * F.h) {
        const int fx = ((g.x - g.penX + 32) >> 6) + F.left, fy = -(((g.y + 32) >> 6) + F.top);
        struct Pg { HbBmp b; int x, y; };
        vector<vector<Pg>> pre((size_t)n);
        for (int k = 1; k <= n; k++) {
            string ps; for (int i = 0; i < k; i++) ps += utf8Encode(cps[g.cpA + i]);
            const HbShaped& sp = hbShape(dr, px, ps);
            for (const HbGlyph& pg : sp.g) {
                Pg q; q.b = hbBmpOf(dr, px, pg.gid);
                q.x = ((pg.x + 32) >> 6) + q.b.left; q.y = -(((pg.y + 32) >> 6) + q.b.top);
                pre[(size_t)k - 1].push_back(std::move(q));
            }
        }
        auto inPrefix = [&](int k, int X, int Y) {
            for (const Pg& q : pre[(size_t)k]) {
                int cx = X - q.x, cy = Y - q.y;
                if (cx >= 0 && cy >= 0 && cx < q.b.w && cy < q.b.h && q.b.a[(size_t)cy * q.b.w + cx] > 0) return true;
            }
            return false;
        };
        vector<int> own((size_t)F.w * F.h, -1), cnt((size_t)n, 0); int total = 0;
        for (int r = 0; r < F.h; r++) for (int c = 0; c < F.w; c++) {
            if (!F.a[(size_t)r * F.w + c]) continue;
            int o = n - 1; for (int k = 0; k < n; k++) if (inPrefix(k, fx + c, fy + r)) { o = k; break; }
            own[(size_t)r * F.w + c] = o; cnt[(size_t)o]++; total++;
        }
        int owners = 0; for (int k = 0; k < n; k++) if (cnt[(size_t)k] > 0) owners++;
        if (total > 0 && owners >= 2 && cnt[0] >= (int)(total * 0.12f)) {
            int from = 0; vector<int> ks;
            for (int k = 0; k < n; k++) if (cnt[(size_t)k] > 0) ks.push_back(k);
            for (size_t qi = 0; qi < ks.size(); qi++) {
                const int k = ks[qi]; HbPiece pc; pc.cpFrom = from;
                pc.cpTo = (qi + 1 == ks.size()) ? n - 1 : k; from = k + 1; pc.x0 = F.w; pc.x1 = -1;
                SDL_Surface* sf = SDL_CreateSurface(F.w, F.h, SDL_PIXELFORMAT_RGBA32);
                if (sf) {
                    for (int r = 0; r < F.h; r++) {
                        Uint8* d = (Uint8*)sf->pixels + (size_t)r * sf->pitch;
                        for (int c = 0; c < F.w; c++) {
                            Uint8 a = (own[(size_t)r * F.w + c] == k) ? F.a[(size_t)r * F.w + c] : 0;
                            d[c * 4] = 255; d[c * 4 + 1] = 255; d[c * 4 + 2] = 255; d[c * 4 + 3] = a;
                            if (a) { pc.x0 = min(pc.x0, c); pc.x1 = max(pc.x1, c); }
                        }
                    }
                    pc.t = SDL_CreateTextureFromSurface(ren, sf);
                    if (pc.t) SDL_SetTextureBlendMode(pc.t, SDL_BLENDMODE_BLEND);
                    else texFailed = true;
                    SDL_DestroySurface(sf);
                } else {
                    texFailed = true;
                }
                out.p.push_back(pc);
            }
            out.whole = false;
        }
    }
    if (texFailed) {
        for (auto& q : out.p) if (q.t) SDL_DestroyTexture(q.t);
        out.p.clear();
        static const HbPieces fallback{};
        return fallback;
    }
    lruEvictHalf(gHbPiecesLru, gHbPieces, MAX_HB_PIECES, [](HbPieces& hp) {
        for (auto& q : hp.p) if (q.t) SDL_DestroyTexture(q.t);
        hp.p.clear();
    });
    gHbPiecesLru.emplace_front(key, std::move(out));
    gHbPieces.emplace(gHbPiecesLru.front().first, gHbPiecesLru.begin());
    return gHbPiecesLru.front().second;
}
static void hbDrawPiece(const HbPiece& q, Role dr, int px, const HbGlyph& g, float ox, float base, Col c) {
    HbGlyphTex& e = hbGlyphTex(dr, px, g.gid); float a = c.a * gAlpha; if (!q.t || a <= 0.001f) return;
    SDL_SetTextureColorMod(q.t, (Uint8)clampf(c.r, 0, 255), (Uint8)clampf(c.g, 0, 255), (Uint8)clampf(c.b, 0, 255));
    SDL_SetTextureAlphaMod(q.t, (Uint8)clampf(a * 255.f + 0.5f, 0, 255));
    SDL_FRect d{ox + (float)(((g.x + 32) >> 6) + e.left), base - (float)(((g.y + 32) >> 6) + e.top), (float)e.w, (float)e.h};
    SDL_RenderTexture(ren, q.t, nullptr, &d);
}

static TM measureTextRaw(const string& s, Role role, int px, float ls) {
    TM m; TTF_Font* base = getFont(role, px); if (!base) return m;
    m.asc = TTF_GetFontAscent(base); m.desc = -TTF_GetFontDescent(base);
    if (s.empty()) return m;
    auto measureRun = [&](const string& t, bool deva) {
        TTF_Font* f = deva ? getFont(devaOf(role), px) : base; if (!f) f = base;
        m.asc = max(m.asc, TTF_GetFontAscent(f)); m.desc = max(m.desc, -TTF_GetFontDescent(f));
        if (deva) { Role dr = devaOf(role); if (hbFaceFor(dr, px)) return (float)hbShape(dr, px, t).width; }
        int w = 0, h = 0; TTF_GetStringSize(f, t.c_str(), 0, &w, &h); return (float)w;
    };
    if (ls == 0) { for (auto& r : splitRuns(s)) m.w += measureRun(r.s, r.deva); }
    else for (auto& c : splitClusters(s)) { for (auto& r : splitRuns(c)) m.w += measureRun(r.s, r.deva); m.w += ls; }
    return m;
}
static const size_t MAX_MEASURE_CACHE = 6000;
static std::list<pair<string, TM>> measureLru;
static unordered_map<string, std::list<pair<string, TM>>::iterator> measureCache;
static TM measureText(const string& s, Role role, int px, float ls = 0) {
    thread_local string key;
    char hk[40]; snprintf(hk, sizeof hk, "%d|%d|%d|", (int)role, px, (int)(ls * 4));
    key.assign(hk); key.append(s);
    auto it = measureCache.find(key);
    if (it != measureCache.end()) {
        if (it->second != measureLru.begin()) measureLru.splice(measureLru.begin(), measureLru, it->second);
        return it->second->second;
    }
    lruEvictHalf(measureLru, measureCache, MAX_MEASURE_CACHE, [](TM&) {});
    TM m = measureTextRaw(s, role, px, ls);
    measureLru.emplace_front(key, m);
    measureCache.emplace(measureLru.front().first, measureLru.begin());
    return m;
}
static int lineHpx(const string& s, Role role, int px) { TM m = measureText(s, role, px); return m.asc + m.desc; }

struct TextTex { SDL_Texture* t = nullptr; int w = 0, h = 0; TTF_Font* font = nullptr; };
static const size_t MAX_TEXT_CACHE = 4000;
static std::list<pair<string, TextTex>> textLru;
static unordered_map<string, std::list<pair<string, TextTex>>::iterator> textCache;
static void evictTextForFont(TTF_Font* oldFont) {
    if (!oldFont) return;
    for (auto it = textLru.begin(); it != textLru.end();) {
        if (it->second.font == oldFont) {
            if (it->second.t) SDL_DestroyTexture(it->second.t);
            textCache.erase(it->first);
            it = textLru.erase(it);
        } else {
            ++it;
        }
    }
}
static void trimFrameCaches() {
    evictFontsTo(MAX_FONT_CACHE);
    lruEvictHalf(gHbShapeLru, gHbShapeCache, MAX_HB_SHAPE_CACHE, [](HbShaped&) {});
}
static TextTex& textTex(TTF_Font* f, const string& s) {
    static TextTex emptyTex{};
    if (!f) return emptyTex;
    thread_local string key;
    char hk[40]; snprintf(hk, sizeof hk, "%p|", (void*)f);
    key.assign(hk); key.append(s);
    auto it = textCache.find(key);
    if (it != textCache.end()) {
        if (it->second != textLru.begin()) textLru.splice(textLru.begin(), textLru, it->second);
        return it->second->second;
    }
    TextTex tt; tt.font = f; SDL_Color white{255, 255, 255, 255};
    SDL_Surface* sf = TTF_RenderText_Blended(f, s.c_str(), 0, white);
    if (sf) {
        tt.t = SDL_CreateTextureFromSurface(ren, sf); tt.w = sf->w; tt.h = sf->h; SDL_DestroySurface(sf);
        if (tt.t) { SDL_SetTextureBlendMode(tt.t, SDL_BLENDMODE_BLEND); SDL_SetTextureScaleMode(tt.t, SDL_SCALEMODE_NEAREST); }
    }
    if (!tt.t) return emptyTex;
    lruEvictHalf(textLru, textCache, MAX_TEXT_CACHE, [](TextTex& e) {
        if (e.t) SDL_DestroyTexture(e.t);
        e.t = nullptr;
    });
    textLru.emplace_front(key, tt);
    textCache.emplace(textLru.front().first, textLru.begin());
    return textLru.front().second;
}
static float drawRunAt(const string& t, bool deva, Role role, int px, float x, float baseline, Col c) {
    TTF_Font* f = deva ? getFont(devaOf(role), px) : getFont(role, px); if (!f) f = getFont(role, px);
    if (!f || t.empty()) return 0;
    if (deva) { Role dr = devaOf(role); if (hbFaceFor(dr, px)) return hbDrawRun(dr, px, t, (float)iround(x), (float)iround(baseline), c); }
    TextTex& tt = textTex(f, t); if (!tt.t) return 0;
    float a = c.a * gAlpha;
    if (a > 0.001f) {
        SDL_SetTextureColorMod(tt.t, (Uint8)clampf(c.r, 0, 255), (Uint8)clampf(c.g, 0, 255), (Uint8)clampf(c.b, 0, 255));
        SDL_SetTextureAlphaMod(tt.t, (Uint8)clampf(a * 255.f + 0.5f, 0, 255));
        SDL_Rect d{iround(x), iround(baseline) - TTF_GetFontAscent(f), tt.w, tt.h};
        rcCopy(ren, tt.t, nullptr, &d);
    }
    return (float)tt.w;
}
static float drawText(const string& s, float x, float y, Role role, int px, Col c, float ls = 0, float lineBoxH = 0) {
    if (s.empty()) return 0;
    TM m = measureText(s, role, px, ls); if (m.asc + m.desc == 0) return 0;
    float top = lineBoxH > 0 ? y + (lineBoxH - (m.asc + m.desc)) / 2.f : y;
    float baseline = top + m.asc, cx = x;
    if (ls == 0) { for (auto& r : splitRuns(s)) cx += drawRunAt(r.s, r.deva, role, px, cx, baseline, c); }
    else for (auto& cl : splitClusters(s)) { for (auto& r : splitRuns(cl)) cx += drawRunAt(r.s, r.deva, role, px, cx, baseline, c); cx += ls; }
    return cx - x;
}
static int fitPx(const string& s, Role role, int px, float maxW, float minScale) {
    if (s.empty() || px <= 1) return max(1, px);
    int mn = max(1, (int)ceilf(px * minScale));
    if (px <= mn) return px;
    float w0 = measureText(s, role, px).w;
    if (w0 <= maxW || w0 <= 0.f) return px;
    if (maxW <= 0.f) return mn;
    // Binary search [mn, px - 1] for largest pixel size whose measured width fits maxW.
    int lo = mn, hi = px - 1, best = mn;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (measureText(s, role, mid).w <= maxW) {
            best = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return best;
}
static int   PX(float sp) { return max(1, iround(D(sp))); }
static float textWdp(const string& s, Role r, float sp, float lsDp = 0) { return measureText(s, r, PX(sp), D(lsDp)).w / dp; }
static float lineHdp(const string& s, Role r, float sp) { return (float)lineHpx(s, r, PX(sp)) / dp; }
static float drawTextDp(const string& s, float x, float y, Role r, float sp, Col c, float lsDp = 0, float boxH = 0) {
    return drawText(s, D(x), D(y), r, PX(sp), c, D(lsDp), D(boxH)) / dp;
}
static void drawTextCenterDp(const string& s, float cx, float y, float boxH, Role r, float sp, Col c, float lsDp = 0) {
    float w = textWdp(s, r, sp, lsDp); drawTextDp(s, cx - w / 2, y, r, sp, c, lsDp, boxH);
}

// Animations
static float easeOut(float t) { t = clampf(t, 0, 1); return 1 - powf(1 - t, 3); }
static float easeInOut(float t) { t = clampf(t, 0, 1); return t < 0.5f ? 4 * t * t * t : 1 - powf(-2 * t + 2, 3) / 2; }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static Col lerpCol(Col a, Col b, float t) { return Col{lerpf(a.r, b.r, t), lerpf(a.g, b.g, t), lerpf(a.b, b.b, t), lerpf(a.a, b.a, t)}; }
struct Tween {
    float from = 0, to = 0, dur = 220; Uint32 t0 = 0;
    float get(Uint32 now) const { float t = clampf((now - t0) / dur, 0, 1); return from + (to - from) * easeInOut(t); }
    void set(float target, Uint32 now) { if (target == to) return; from = get(now); to = target; t0 = now; }
    void snap(float v) { from = to = v; }
};

// Chapters & Word Sets (with Shift + Number ऑ -> ऒ fixed to match universal HindiKeymap)
struct Chapter { int n; const char* title; const char* display; const char* letters; const char* video; };
static const vector<Chapter> EN_CHAPTERS = {
    {1, "Home Row", "a s d f j k l ;", "a,s,d,f,j,k,l,;", "NRwbGn3Co2o"},
    {2, "GH", "a s d f g h j k l ;", "a,s,d,f,g,h,j,k,l,;", "aRB0X19EQwk"},
    {3, "Upper Row", "q w e r t y u i o p", "q,w,e,r,t,y,u,i,o,p", "eVN3UK-es3g"},
    {4, "Bottom Row", "z x c v b n m . /", "z,x,c,v,b,n,m,.,/", "1BTCpCNwOaY"},
    {5, "Shift + letters", "A S D F G H J K L Q W E R T Y U I O P", "A,S,D,F,G,H,J,K,L,Q,W,E,R,T,Y,U,I,O,P", "bfE58mxqHbQ"},
    {6, "Number Row", "1 2 3 4 5 6 7 8 9 0", "1,2,3,4,5,6,7,8,9,0", "sgKSex4bYZI"},
};
static const vector<Chapter> HI_CHAPTERS = {
    {1, "Home Row", "ो े ् ि र क त च", "ो,े,्,ि,र,क,त,च", "dNjBn7heRmE"},
    {2, "Home Row +", "ो े ् ि ु प र क त च ट", "ो,े,्,ि,ु,प,र,क,त,च,ट", "bVsDduM5vdc"},
    {3, "Upper Row", "ौ ै ा ी ह ग द ज", "ौ,ै,ा,ी,ह,ग,द,ज", "jszeVD-eRsw"},
    {4, "Upper Row +", "ौ ै ा ी ू ब ह ग द ज ड ़", "ौ,ै,ा,ी,ू,ब,ह,ग,द,ज,ड,़", "jszeVD-eRsw"},
    {5, "Bottom Row", "ं म न स .", "ं,म,न,स,.", "0ucSti8TC34"},
    {6, "Bottom Row +", "ं म न व ल स , . य", "ं,म,न,व,ल,स,,,.,य", "0ucSti8TC34"},
    {7, "Shift + Home", "ओ ए अ इ उ फ ऱ ख थ छ ठ", "ओ,ए,अ,इ,उ,फ,ऱ,ख,थ,छ,ठ", "hPzUpHn_Evc"},
    {8, "Shift + Upper", "औ ऐ आ ई ऊ भ ङ घ ध झ ढ ञ", "औ,ऐ,आ,ई,ऊ,भ,ङ,घ,ध,झ,ढ,ञ", "6gQhD1QyEyI"},
    {9, "Shift + Bottom", "ँ ण ऩ ऴ ळ श ष । ?", "ँ,ण,ऩ,ऴ,ळ,श,ष,।,?", "7fcRZZGSBRs"},
    {10, "Shift + Number", "ऒ ऍ ॅ ्र र् ज्ञ त्र क्ष श्र", "ऒ,ऍ,ॅ,्र,र्,ज्ञ,त्र,क्ष,श्र,(,),ः,ऋ", "CmI7u2ZYqLQ"},
};

struct WordSet { const char* id; const char* label; };
static const vector<WordSet> EN_WORD_SETS = {
    {"en-home", "Home Row"}, {"en-upper", "Upper Row"}, {"en-bottom", "Bottom Row"}, {"en-number", "Number Row"}
};
static const vector<WordSet> HI_WORD_SETS = {
    {"hi-home", "Home Row"}, {"hi-shift-home", "Shift + Home"}, {"hi-upper", "Upper Row"}, {"hi-shift-upper", "Shift + Upper"},
    {"hi-bottom", "Bottom Row"}, {"hi-shift-bottom", "Shift + Bottom"}, {"hi-number", "Number Row"}, {"hi-shift-number", "Shift + Number"}
};

static std::mt19937 rng((unsigned)time(nullptr));

// Keyboard geometry
struct KDef { const char* l; const char* k; float f; bool sp; };
static const vector<vector<KDef>> KB = {
    {{"`","`",1,false},{"1","1",1,false},{"2","2",1,false},{"3","3",1,false},{"4","4",1,false},{"5","5",1,false},{"6","6",1,false},{"7","7",1,false},{"8","8",1,false},{"9","9",1,false},{"0","0",1,false},{"-","-",1,false},{"=","=",1,false}},
    {{"Tab","tab",1.5f,true},{"q","q",1,false},{"w","w",1,false},{"e","e",1,false},{"r","r",1,false},{"t","t",1,false},{"y","y",1,false},{"u","u",1,false},{"i","i",1,false},{"o","o",1,false},{"p","p",1,false},{"[","[",1,false},{"]","]",1,false},{"\\","\\",1.5f,false}},
    {{"CapsLock","capslock",1.8f,true},{"a","a",1,false},{"s","s",1,false},{"d","d",1,false},{"f","f",1,false},{"g","g",1,false},{"h","h",1,false},{"j","j",1,false},{"k","k",1,false},{"l","l",1,false},{";",";",1,false},{"'","'",1,false},{"Enter","enter",1.8f,true}},
    {{"Shift","shift",2.3f,true},{"z","z",1,false},{"x","x",1,false},{"c","c",1,false},{"v","v",1,false},{"b","b",1,false},{"n","n",1,false},{"m","m",1,false},{",",",",1,false},{".",".",1,false},{"/","/",1,false},{"Shift","shift",2.3f,true}},
};
static string keyDisplay(const KDef& key, bool shift) {
    if (!shift || key.sp) return key.l;
    string k = key.k;
    if (k.size() == 1 && k[0] >= 'a' && k[0] <= 'z') return toUpperAscii(k);
    const auto& sl = HindiKeymap::shiftLabels();
    auto it = sl.find(k);
    return it != sl.end() ? it->second : string(key.l);
}
static string fmtTime(int s) {
    int t = max(0, s);
    char b[16]; snprintf(b, sizeof b, "%02d:%02d", t / 60, t % 60);
    return b;
}

// Interaction IDs
enum {
    ID_NONE = 0, ID_BACK, ID_TOG_CHAR, ID_TOG_WORD, ID_LANG_EN, ID_LANG_HI,
    ID_START, ID_BLOCK, ID_YT, ID_CLOSE, ID_CANCEL, ID_DONE, ID_GUIDE,
    ID_HEAT_SHIFT,
    ID_CHAPTER = 1000, ID_TUT = 2000, ID_TILE = 3000, ID_HEAT_KEY = 4000
};
struct Hit { int x, y, w, h, id; };
static vector<Hit> hits;
static int pressedId = ID_NONE;
static bool pressActive = false;
static inline bool isPressed(int id) { return pressActive && pressedId == id; }
static SDL_Rect vpPx{0, 0, 0, 0};
static bool vpValid = false;
static void addHit(int id, float x, float y, float w, float h, bool clipToVp = false) {
    int ix = iround(D(x)), iy = iround(D(y)), iw = iround(D(x + w)) - ix, ih = iround(D(y + h)) - iy;
    if (clipToVp) {
        if (!vpValid) return;
        int x0 = max(ix, vpPx.x), y0 = max(iy, vpPx.y);
        int x1 = min(ix + iw, vpPx.x + vpPx.w), y1 = min(iy + ih, vpPx.y + vpPx.h);
        if (x1 <= x0 || y1 <= y0) return;
        ix = x0; iy = y0; iw = x1 - x0; ih = y1 - y0;
    }
    hits.push_back({ix, iy, iw, ih, id});
}

// Menu & navigation state
enum Screen { SCR_MENU, SCR_SESSION };
static Screen screen = SCR_MENU;
static bool modeWord = false;
static bool hindi = false;
static int  selChapter = 0;
static set<string> checkedSets;
static bool setsInitialized = false;
static string tutorialVideoId;
static Uint32 tutOpenAt = 0;
static string noticeMsg;
static Uint32 noticeUntil = 0;
static float scrollY = 0, scrollVel = 0;
static unordered_map<int, Uint32> animStart;
static unordered_set<int> animMounted;
static unordered_set<int> tileMounted;
static Tween thumbMode, thumbLang;
static Tween screenFade{1.f, 1.f, 300.f, 0};
static string gUserName = "Maestro";
static float selAnim[16] = {0}, chkAnim[16] = {0};
static unordered_map<int, float> pressAmt;
static float gDt = 0.016f;

static void snapChecks() {
    const auto& ws = hindi ? HI_WORD_SETS : EN_WORD_SETS;
    for (int i = 0; i < 16; i++) chkAnim[i] = (i < (int)ws.size() && checkedSets.count(ws[i].id)) ? 1.f : 0.f;
}
static void replayContent(Uint32 now) {
    (void)now;
    animMounted.clear(); tileMounted.clear(); scrollY = 0; scrollVel = 0; snapChecks();
}
static void stepMenuAnims(Uint32 now) {
    (void)now;
    float k = min(1.f, gDt * 14.f);
    for (int i = 0; i < 16; i++) {
        float t = (i == selChapter && !modeWord) ? 1.f : 0.f;
        selAnim[i] += (t - selAnim[i]) * k;
        if (fabsf(t - selAnim[i]) <= 0.01f) selAnim[i] = t;
    }
    for (auto& kv : pressAmt) {
        float t = isPressed(kv.first) ? 1.f : 0.f;
        kv.second += (t - kv.second) * min(1.f, gDt * 20.f);
        if (fabsf(t - kv.second) <= 0.01f) kv.second = t;
    }
}
static float pressOf(int id) {
    auto it = pressAmt.find(id);
    if (it == pressAmt.end()) it = pressAmt.emplace(id, 0.f).first;
    return it->second;
}

static const float TUT_ICON = 28;
static vector<string> chapterTokens(const Chapter& ch) { return parseLetters(ch.letters); }
static float tutBlockH() { return TUT_ICON + 1 + lineHdp("Tutorial", RL_INTER_SEMI, 9); }
static float tutW() { return max(TUT_ICON, textWdp("Tutorial", RL_INTER_SEMI, 9)); }
static vector<string> wrapLinesDp(const string& s, Role role, float sp, float maxW) {
    vector<string> lines;
    if (s.empty()) { lines.push_back(""); return lines; }
    if (maxW <= 0.f || textWdp(s, role, sp) <= maxW) { lines.push_back(s); return lines; }
    string cur;
    size_t i = 0, n = s.size();
    while (i < n) {
        while (i < n && s[i] == ' ') i++;
        if (i >= n) break;
        size_t j = i;
        while (j < n && s[j] != ' ') j++;
        string word = s.substr(i, j - i);
        string cand = cur.empty() ? word : (cur + " " + word);
        if (!cur.empty() && textWdp(cand, role, sp) > maxW) {
            lines.push_back(cur);
            cur = std::move(word);
        } else {
            cur = std::move(cand);
        }
        i = j;
    }
    if (!cur.empty()) lines.push_back(std::move(cur));
    if (lines.empty()) lines.push_back(s);
    return lines;
}
static vector<string> chapterTitleLines(const Chapter& ch, float iw) {
    float maxTitleW = max(40.f, iw - tutW() - 10.f);
    return wrapLinesDp(ch.title, RL_INTER_BOLD, 15, maxTitleW);
}
static float chapterTextH(const Chapter& ch, float iw) {
    float labelLH = lineHdp("CHAPTER 1", RL_SYS, 10);
    float titleLH = lineHdp(ch.title, RL_INTER_BOLD, 15);
    size_t nl = max<size_t>(1, chapterTitleLines(ch, iw).size());
    return labelLH + 1 + nl * titleLH + (nl > 1 ? (nl - 1) * 1.f : 0.f);
}
static string chapterTokenLine(const Chapter& ch) {
    string s; for (auto& t : chapterTokens(ch)) s += displayToken(t) + " "; return s;
}
struct ChTokenLayout {
    int fpx = 13;
    vector<string> tx;
    vector<vector<int>> rows;
    float rowH = 0;
    float boxH = 0;
    float availPx = 0;
};
static ChTokenLayout layoutChapterTokens(const Chapter& ch, float iw) {
    ChTokenLayout L;
    vector<string> tk = chapterTokens(ch);
    int n = (int)tk.size();
    L.tx.reserve(tk.size());
    for (auto& t : tk) L.tx.push_back(displayToken(t));
    int basePx = PX(13), minPx = max(1, (int)ceilf(basePx * 0.55f));
    L.availPx = max(20.f, D(iw - 22));
    if (n == 0) {
        L.fpx = basePx;
        L.rowH = lineHdp("a", RL_INTER_SEMI, 13);
        L.boxH = 10.f + L.rowH;
        return L;
    }
    auto totalAt = [&](int p) { float s = 0; for (auto& t : L.tx) s += measureText(t, RL_INTER_SEMI, p).w; return s; };
    const float minGapPx = D(5), allGaps = minGapPx * max(0, n - 1);
    int fpx = basePx;
    float sw = totalAt(basePx);
    if (sw + allGaps > L.availPx && sw > 0.f) {
        float textAvail = L.availPx - allGaps;
        if (textAvail > 0.f) {
            int est = (int)floorf((float)basePx * (textAvail / sw));
            fpx = max(minPx, min(basePx, est));
            sw = totalAt(fpx);
            while (fpx > minPx && sw + allGaps > L.availPx) { fpx--; sw = totalAt(fpx); }
        } else {
            fpx = minPx;
            sw = totalAt(fpx);
        }
    }
    L.fpx = fpx;
    if (sw + allGaps <= L.availPx || n == 1) {
        vector<int> row; row.reserve(n);
        for (int i = 0; i < n; i++) row.push_back(i);
        L.rows.push_back(std::move(row));
    } else {
        int wrapPx = max(PX(10), minPx);
        L.fpx = wrapPx;
        vector<int> row; float rw = 0.f;
        for (int i = 0; i < n; i++) {
            float tw = measureText(L.tx[i], RL_INTER_SEMI, wrapPx).w;
            float add = row.empty() ? tw : (minGapPx + tw);
            if (!row.empty() && rw + add > L.availPx) {
                L.rows.push_back(std::move(row));
                row.clear(); row.push_back(i); rw = tw;
            } else {
                row.push_back(i); rw += add;
            }
        }
        if (!row.empty()) L.rows.push_back(std::move(row));
    }
    L.rowH = (float)lineHpx(chapterTokenLine(ch), RL_INTER_SEMI, L.fpx) / dp;
    int nr = (int)L.rows.size();
    L.boxH = 10.f + nr * L.rowH + (nr > 1 ? (nr - 1) * 4.f : 0.f);
    return L;
}
static float chapterBoxH(const Chapter& ch, float iw) { return layoutChapterTokens(ch, iw).boxH; }
static float chapterRowH(const Chapter& ch, float iw) { return max(chapterTextH(ch, iw), tutBlockH()); }
static float chapterContentH(const Chapter& ch, float iw) { return chapterRowH(ch, iw) + 6 + chapterBoxH(ch, iw); }
static float tutTopOffset(const Chapter& ch, float iw) { return (chapterRowH(ch, iw) - tutBlockH()) / 2; }
static float chapterCardH(const Chapter& ch, float cardW) {
    float iw = max(60.f, cardW - 27.f);
    return 3 + 20 + chapterContentH(ch, iw);
}

static void drawChapterStatic(const Chapter& ch, float x, float y, float iw) {
    ChTokenLayout tok = layoutChapterTokens(ch, iw);
    float labelLH = lineHdp("CHAPTER 1", RL_SYS, 10), titleLH = lineHdp(ch.title, RL_INTER_BOLD, 15);
    vector<string> tLines = chapterTitleLines(ch, iw);
    float textH = labelLH + 1 + max<size_t>(1, tLines.size()) * titleLH + (tLines.size() > 1 ? (tLines.size() - 1) * 1.f : 0.f);
    float boxH = tok.boxH;
    float tw = tutW(), rowH = max(textH, tutBlockH()), ty = y + (rowH - textH) / 2;
    drawTextDp("CHAPTER " + std::to_string(ch.n), x, ty, RL_SYS, 10, HEX(0x8a96a0), 0.6f);
    float lyy = ty + labelLH + 1;
    for (size_t li = 0; li < tLines.size(); li++) {
        drawTextDp(tLines[li], x, lyy, RL_INTER_BOLD, 15, HEX(0x1A5276));
        lyy += titleLH + 1;
    }
    drawTextCenterDp("Tutorial", x + iw - tw / 2, y + (rowH - tutBlockH()) / 2 + TUT_ICON + 1,
                     lineHdp("Tutorial", RL_INTER_SEMI, 9), RL_INTER_SEMI, 9, HEX(0x6b7782));
    float by = y + rowH + 6;
    FRR(x, by, iw, boxH, 9, HEX(0x1A5276, 0.055f));
    if (tok.rows.empty()) return;
    const bool multi = tok.rows.size() > 1;
    for (size_t ri = 0; ri < tok.rows.size(); ri++) {
        const auto& row = tok.rows[ri];
        int rn = (int)row.size();
        float rowW = 0.f;
        for (int idx : row) rowW += measureText(tok.tx[idx], RL_INTER_SEMI, tok.fpx).w;
        float gap = 0.f;
        if (rn > 1) {
            gap = multi ? min(D(8), max(D(5), (tok.availPx - rowW) / (rn - 1)))
                        : clampf((tok.availPx - rowW) / (rn - 1), D(5), D(30));
        }
        float tot = rowW + gap * max(0, rn - 1);
        float cx = D(x + iw / 2) - tot / 2;
        float cy = D(by + 5.f + ri * (tok.rowH + 4.f) + tok.rowH * 0.5f);
        for (int idx : row) {
            TM m = measureText(tok.tx[idx], RL_INTER_SEMI, tok.fpx);
            drawText(tok.tx[idx], cx, cy - (m.asc + m.desc) / 2.f, RL_INTER_SEMI, tok.fpx, HEX(0x2C3E50));
            cx += m.w + gap;
        }
    }
}

struct CardLayer { SDL_Texture* t = nullptr; int w = 0, h = 0; };
static const size_t MAX_CARD_LAYERS = 16;
static std::list<pair<string, CardLayer>> cardLayerLru;
static unordered_map<string, std::list<pair<string, CardLayer>>::iterator> cardLayers;
static float layersDp = 0;
static float layersIw = 0;
static void clearCardLayers() {
    for (auto& kv : cardLayerLru) if (kv.second.t) SDL_DestroyTexture(kv.second.t);
    cardLayerLru.clear();
    cardLayers.clear();
}
static CardLayer* cardLayer(const Chapter& ch, bool hi, float iw, bool allowBuild) {
    if (fabsf(layersDp - dp) > 0.001f || (layersIw > 0.f && fabsf(layersIw - iw) > 1.0f)) {
        clearCardLayers();
        layersDp = dp;
        layersIw = iw;
    } else if (layersIw <= 0.f) {
        layersIw = iw;
    }
    thread_local string key;
    char kb[48]; snprintf(kb, sizeof kb, "%c%d|%d", hi ? 'h' : 'e', ch.n, (int)(iw * 10));
    key.assign(kb);
    auto it = cardLayers.find(key);
    if (it != cardLayers.end()) {
        if (it->second != cardLayerLru.begin()) cardLayerLru.splice(cardLayerLru.begin(), cardLayerLru, it->second);
        return it->second->second.t ? &it->second->second : nullptr;
    }
    if (!allowBuild) return nullptr;
    CardLayer L; L.w = max(2, iround(D(iw))); L.h = max(2, iround(D(chapterContentH(ch, iw))));
    L.t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, L.w, L.h);
    if (!L.t) return nullptr;
    SDL_Texture* prev = SDL_GetRenderTarget(ren);
    SDL_Rect oc{0, 0, 0, 0}; bool hadClip = SDL_RenderClipEnabled(ren); SDL_GetRenderClipRect(ren, &oc);
    float ga = gAlpha; gAlpha = 1;
    SDL_SetRenderTarget(ren, L.t); SDL_SetRenderClipRect(ren, nullptr);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE); SDL_SetRenderDrawColor(ren, 0, 0, 0, 0); SDL_RenderClear(ren);
    drawChapterStatic(ch, 0, 0, iw);
    SDL_SetRenderTarget(ren, prev);
    if (hadClip) SDL_SetRenderClipRect(ren, &oc); else SDL_SetRenderClipRect(ren, nullptr);
    gAlpha = ga;
    setPremultBlend(L.t);
    while (cardLayerLru.size() >= MAX_CARD_LAYERS) {
        auto last = std::prev(cardLayerLru.end());
        if (last->second.t) SDL_DestroyTexture(last->second.t);
        cardLayers.erase(last->first);
        cardLayerLru.pop_back();
    }
    cardLayerLru.emplace_front(key, L);
    cardLayers.emplace(cardLayerLru.front().first, cardLayerLru.begin());
    return &cardLayerLru.front().second;
}

static float gMaxScroll = 0;
static Uint32 lastScrollT = 0;
static float lastScrollY = 0;
static SDL_Texture* glowTex = nullptr;
static SDL_Texture* rampTex = nullptr;
static void drawGlow(float cx, float cy, float r, Col c) {
    if (!glowTex) {
        vector<Uint8> a(128 * 128);
        for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x++) {
            float d = hypotf((x + 0.5f - 64) / 64.f, (y + 0.5f - 64) / 64.f);
            float v = clampf(1 - d, 0, 1); a[y * 128 + x] = (Uint8)(v * v * (3 - 2 * v) * 255);
        }
        glowTex = makeAlphaTex(a, 128, 128).t;
    }
    if (!glowTex) return;
    float a = c.a * gAlpha; if (a <= 0.001f) return;
    SDL_SetTextureColorMod(glowTex, (Uint8)c.r, (Uint8)c.g, (Uint8)c.b);
    SDL_SetTextureAlphaMod(glowTex, (Uint8)clampf(a * 255, 0, 255));
    SDL_Rect d{iround(D(cx - r)), iround(D(cy - r)), iround(D(2 * r)), iround(D(2 * r))};
    rcCopy(ren, glowTex, nullptr, &d);
}
static void drawFadeV(float x, float y, float w, float h, Col c, bool opaqueAtTop) {
    if (!rampTex) {
        vector<Uint8> a(64);
        for (int i = 0; i < 64; i++) { float t = i / 63.f; a[i] = (Uint8)(255 * (1 - t) * (1 - t)); }
        rampTex = makeAlphaTex(a, 1, 64).t;
    }
    if (!rampTex) return;
    float al = c.a * gAlpha; if (al <= 0.002f) return;
    SDL_SetTextureColorMod(rampTex, (Uint8)c.r, (Uint8)c.g, (Uint8)c.b);
    SDL_SetTextureAlphaMod(rampTex, (Uint8)clampf(al * 255, 0, 255));
    SDL_Rect d{iround(D(x)), iround(D(y)), iround(D(w)), iround(D(h))};
    rcCopyEx(ren, rampTex, nullptr, &d, 0, nullptr, opaqueAtTop ? SDL_FLIP_NONE : SDL_FLIP_VERTICAL);
}
static void openYouTube(const string& id) {
    string web = "https://www.youtube.com/watch?v=" + id;
    if (!SDL_OpenURL(web.c_str())) std::cerr << "Tutorial: " << web << "\n";
}

static void drawMenu(Uint32 now) {
    const float W = surfW / dp, H = surfH / dp;
    const Col WHITE = HEX(0xffffff), NAVY = HEX(0x0F4C81);
    gradientV(HEX(0x0D8247), HEX(0x063E21), 0, 0, surfW, surfH);
    drawGlow(W * 0.92f, 70, 180, RGBA(255, 255, 255, 0.08f));
    drawGlow(W * 0.05f, H * 0.58f, 200, RGBA(63, 203, 126, 0.09f));
    drawGlow(W * 0.5f, H + 40, 260, RGBA(0, 0, 0, 0.24f));

    const bool landscapeMenu = W > H * 1.05f;
    const vector<Chapter>& chapters = hindi ? HI_CHAPTERS : EN_CHAPTERS;
    const vector<WordSet>& wordSets = hindi ? HI_WORD_SETS : EN_WORD_SETS;
    bool canStart = true;
    if (modeWord) {
        canStart = false;
        for (auto& s : wordSets) if (checkedSets.count(s.id)) canStart = true;
    }

    // Center content horizontally if embedded in a wide panel so controls remain ergonomic
    const float maxCtrlW = landscapeMenu ? min(W - 32.f, 640.f) : (W - 32.f);
    const float cX = (W - maxCtrlW) * 0.5f;
    const float cW = maxCtrlW;

    // Nav bar
    const float padTop = INSET_TOP_DP + 10;
    const float rowH = 34.f;
    const float navH = padTop + rowH + 8;
    const float backX = landscapeMenu ? max(16.f, cX) : 16.f;
    {
        gAlpha = isPressed(ID_BACK) ? 0.6f : 1.f;
        drawTextCenterDp("\xE2\x80\xB9", backX + 18, padTop + 1, 32, RL_INTER_SEMI, 28, WHITE);
        gAlpha = 1.f;
        addHit(ID_BACK, backX - 10, padTop - 8, 36 + 20, 36 + 16);
    }
    {
        float x0 = backX + 36, x1 = (landscapeMenu ? min(W - 16.f, cX + cW) : (W - 16.f)) - 36;
        drawTextCenterDp("Learn Typing", (x0 + x1) / 2, padTop, rowH, RL_INTER_BOLD, 17, WHITE);
    }

    // Control card: mode + language rows share the exact same width and height
    const float cY = navH;
    const float ctlRowH = max(36.f, 14.f + lineHdp("Character Practice", RL_INTER_SEMI, 13));
    const float padX = clampf(cW * 0.042f, 14.f, 26.f), padY = 12.f, rowGap = 10.f;
    const float cH = padY + ctlRowH + rowGap + ctlRowH + padY;
    const Col CARD_BG = HEX(0xDEEBEF), TRACK_BG = HEX(0xE6EEF1), TRACK_RING = HEX(0xCFDDE3);
    SHAD(cX, cY, cW, cH, 18, 0, 4, 10, RGBA(0, 0, 0, 0.18f));
    FRR(cX, cY, cW, cH, 18, CARD_BG);
    RING(cX, cY, cW, cH, 18, 1.2f, HEX(0xB3CDD5));
    {
        const float ix = cX + padX, iy = cY + padY, iw = cW - 2 * padX;
        const float inset = 3.f, bw = (iw - 2 * inset) / 2, bh = ctlRowH - 2 * inset;
        const char* tl[2] = {"Character Practice", "Word Practice"};
        thumbMode.set(modeWord ? 1.f : 0.f, now);
        float pm = thumbMode.get(now);
        FRR(ix, iy, iw, ctlRowH, 10, TRACK_BG);
        RING(ix, iy, iw, ctlRowH, 10, 1.f, TRACK_RING);
        {
            float tx = ix + inset + pm * bw, ty = iy + inset;
            SHAD(tx, ty, bw, bh, 8, 0, 2, 4, RGBA(0, 0, 0, 0.14f));
            FRR(tx, ty, bw, bh, 8, NAVY);
        }
        for (int i = 0; i < 2; i++) {
            float bx = ix + inset + i * bw, by = iy + inset;
            float a = (i == 0) ? 1 - pm : pm;
            drawTextCenterDp(tl[i], bx + bw / 2, by, bh, RL_INTER_SEMI, 13, lerpCol(HEX(0x5A6670), WHITE, a));
            addHit(i == 0 ? ID_TOG_CHAR : ID_TOG_WORD, bx, by, bw, bh);
        }
        const float ly = iy + ctlRowH + rowGap;
        const char* ll[2] = {"English", "Hindi"};
        thumbLang.set(hindi ? 1.f : 0.f, now);
        float pl = thumbLang.get(now);
        FRR(ix, ly, iw, ctlRowH, 10, TRACK_BG);
        RING(ix, ly, iw, ctlRowH, 10, 1.f, TRACK_RING);
        {
            float tx = ix + inset + pl * bw, ty = ly + inset;
            SHAD(tx, ty, bw, bh, 8, 0, 2, 3, RGBA(0, 0, 0, 0.12f));
            FRR(tx, ty, bw, bh, 8, WHITE);
            RING(tx, ty, bw, bh, 8, 1.f, HEX(0xCFD8DF));
        }
        for (int i = 0; i < 2; i++) {
            float bx = ix + inset + i * bw, by = ly + inset;
            float a = (i == 0) ? 1 - pl : pl;
            drawTextCenterDp(ll[i], bx + bw / 2, by, bh, RL_INTER_SEMI, 13, lerpCol(HEX(0x5A6670), NAVY, a));
            addHit(i == 0 ? ID_LANG_EN : ID_LANG_HI, bx, by, bw, bh);
        }
    }

    // Footer geometry computed first so ScrollView takes all remaining height cleanly
    const float padBot = INSET_BOTTOM_DP + 12, padTopF = 10, pv = 12;
    const float sLH = lineHdp("Start Lesson", RL_INTER_BOLD, 16);
    const float btnH = max(44.f, 2 * pv + sLH), fH = padTopF + btnH + padBot, fy = H - fH;
    const bool toastActive = (now < noticeUntil && !noticeMsg.empty());
    const float toastH = toastActive ? 28.f : 0.f;
    const float toastGap = toastActive ? 8.f : 0.f;

    // Content card (ScrollView): two chapters side by side on tablet/desktop
    const float bX = cX, bY = cY + cH + 10, bW = cW;
    const float cardWc = bW - 2 - 28;
    const int chapterCols = (landscapeMenu && !modeWord) ? 2 : 1;
    const float chapterColGap = 10.f;
    const float chapterColW = (chapterCols == 2) ? (cardWc - chapterColGap) * 0.5f : cardWc;
    const int wordCols = (landscapeMenu && bW >= 420.f) ? 2 : 1;
    const float wordColGap = 10.f;
    vector<float> cardHs, rowHs;
    float contentH = 28;
    float tileH = 0;
    if (!modeWord) {
        const size_t nRows = (chapters.size() + chapterCols - 1) / chapterCols;
        rowHs.assign(nRows, 0.f);
        for (size_t i = 0; i < chapters.size(); i++) {
            cardHs.push_back(chapterCardH(chapters[i], chapterColW));
            rowHs[i / chapterCols] = max(rowHs[i / chapterCols], cardHs.back());
        }
        for (size_t r = 0; r < nRows; r++) contentH += rowHs[r] + (r ? 8 : 0);
    } else {
        tileH = 24 + max(22.f, lineHdp("Home Row", RL_INTER_MED, 14)) + 2;
        size_t rows = (wordSets.size() + wordCols - 1) / wordCols;
        contentH += rows * tileH + (rows > 0 ? (rows - 1) * 10 : 0);
    }
    const float avail = max(40.f, fy - bY - 10.f - toastH - toastGap);
    const float maxH = avail;
    const float bH = max(0.f, min(contentH + 2, maxH)), vpH = max(0.f, bH - 2), maxScroll = max(0.f, contentH - vpH);
    gMaxScroll = maxScroll;
    scrollY = clampf(scrollY, -140.f, maxScroll + 140.f);
    if (scrollY != lastScrollY) { lastScrollY = scrollY; lastScrollT = now; }

    vpPx = {iround(D(bX + 1)), iround(D(bY + 1)), iround(D(bW - 2)), iround(D(vpH))};
    vpValid = vpPx.w > 0 && vpPx.h > 0;
    const float sY = roundf(scrollY * dp) / dp;
    const float vis = maxScroll > 0 ? clampf((lastScrollT + 900.f - now) / 300.f, 0, 1) : 0.f;
    bool menuAnim = (vis > 0.01f && vis < 0.99f);
    uint64_t menuSig = 1469598103934665603ULL;
    auto mixMenu = [&](uint64_t v) { menuSig ^= v; menuSig *= 1099511628211ULL; };
    mixMenu(modeWord ? 1 : 0); mixMenu(hindi ? 1 : 0); mixMenu(landscapeMenu ? 1 : 0);
    mixMenu((uint64_t)chapterCols); mixMenu((uint64_t)wordCols); mixMenu((uint64_t)(selChapter + 1));
    mixMenu((uint64_t)vpPx.w); mixMenu((uint64_t)vpPx.h);
    mixMenu((uint64_t)iround(dp * 1000.f)); mixMenu((uint64_t)(int64_t)iround(D(sY)));
    mixMenu((uint64_t)(maxScroll > 0 ? 1 : 0)); mixMenu((uint64_t)iround(vis * 255.f));
    mixMenu((uint64_t)iround(D(bW - 2))); mixMenu((uint64_t)iround(D(vpH)));
    mixMenu((uint64_t)iround(D(contentH)));

    // Always register hits and advance animations before deciding whether to reuse clipLayerTex.
    const float cardX = bX + 1 + 14, cardW = bW - 2 - 28, listY0 = bY + 1 + 14 - sY;
    if (!modeWord) {
        vector<float> rowY(rowHs.size(), 0.f);
        for (size_t r = 1; r < rowHs.size(); r++) rowY[r] = rowY[r - 1] + rowHs[r - 1] + 8;
        for (size_t idx = 0; idx < chapters.size(); idx++) {
            const Chapter& ch = chapters[idx];
            float h = cardHs[idx];
            float cx = cardX + (idx % chapterCols) * (chapterColW + chapterColGap);
            float y = listY0 + rowY[idx / chapterCols];
            if (!animMounted.count(ch.n)) { animMounted.insert(ch.n); animStart[ch.n] = now + (Uint32)(idx * 65); }
            float p = now >= animStart[ch.n] ? easeOut((now - animStart[ch.n]) / 360.f) : 0.f;
            addHit(ID_CHAPTER + (int)idx, cx, y, chapterColW, h, true);
            float ix = cx + 13.5f, iw = max(60.f, chapterColW - 27.f), cy0 = y + 11.5f, tw = tutW(), tTop = tutTopOffset(ch, iw);
            addHit(ID_TUT + (int)idx, ix + iw - tw - 8, cy0 + tTop - 7, tw + 16, tutBlockH() + 14, true);
            if (y + h > bY && y < bY + 1 + vpH) {
                float sa = selAnim[min<size_t>(idx, 15)];
                if (p < 0.999f || (sa > 0.001f && sa < 0.999f) ||
                    pressOf(ID_CHAPTER + (int)idx) > 0.001f || pressOf(ID_TUT + (int)idx) > 0.001f)
                    menuAnim = true;
                mixMenu((uint64_t)(idx + 1));
                mixMenu((uint64_t)(sa > 0.5f ? 1 : 0));
            }
        }
    } else {
        float tileW = (wordCols == 2) ? (cardW - wordColGap) * 0.5f : cardW;
        for (size_t i = 0; i < wordSets.size(); i++) {
            const WordSet& s = wordSets[i];
            bool on = checkedSets.count(s.id) > 0;
            int tk = 500 + (int)i;
            if (!tileMounted.count(tk)) { tileMounted.insert(tk); animStart[tk] = now + (Uint32)(i * 55); }
            float p = now >= animStart[tk] ? easeOut((now - animStart[tk]) / 280.f) : 0.f;
            float& caRef = chkAnim[min<size_t>(i, 15)];
            float tgt = on ? 1.f : 0.f;
            caRef += (tgt - caRef) * min(1.f, gDt * 16.f);
            if (fabsf(tgt - caRef) <= 0.01f) caRef = tgt;
            size_t col = i % wordCols, row = i / wordCols;
            float tx = cardX + col * (tileW + wordColGap);
            float ty = listY0 + row * (tileH + 10);
            if (ty + tileH > bY && ty < bY + 1 + vpH) {
                if (p < 0.999f || (caRef > 0.001f && caRef < 0.999f)) menuAnim = true;
                mixMenu(((uint64_t)(i + 1) << 1) | (on ? 1ULL : 0ULL));
            }
            addHit(ID_TILE + (int)i, tx, ty, tileW, tileH, true);
        }
    }

    SHAD(bX, bY, bW, bH, 22, 0, 6, 16, RGBA(0, 0, 0, 0.1f));
    const int mClX = iround(D(bX + 1)), mClY = iround(D(bY + 1));
    const int mClW = max(1, iround(D(bX + 1 + bW - 2)) - mClX);
    const int mClH = max(1, iround(D(bY + 1 + vpH)) - mClY);
    const bool reuseMenuLayer = vpValid && !menuAnim && clipLayerTex && clipLayerRen == ren &&
                                clipLayerOwner == 1 && clipLayerSig == menuSig &&
                                mClW <= clipLayerW && mClH <= clipLayerH;
    if (reuseMenuLayer) {
        compositeClipLayerRounded(mClX, mClY, mClW, mClH, D(21.f), 1.f);
    } else {
        SDL_Texture* prevT = nullptr; bool hadC = false; SDL_Rect oldC{0, 0, 0, 0};
        int clX = 0, clY = 0, clW = 0, clH = 0;
        bool usingLayer = vpValid && beginClipLayer(bX + 1, bY + 1, bW - 2, vpH, prevT, hadC, oldC, clX, clY, clW, clH);
        float ox = usingLayer ? (bX + 1) : 0.f;
        float oy = usingLayer ? (bY + 1) : 0.f;
        if (usingLayer) {
            // Fill ScrollView surface cleanly so rounded corners clip scrolled cards sharply without misty haze.
            FRECT(0, 0, bW - 2, vpH, WHITE);
        } else {
            FRR(bX, bY, bW, bH, 22, WHITE);
            clipDp(bX + 1, bY + 1, bW - 2, vpH);
        }
        {
            float y = listY0;
            if (!modeWord) {
                vector<float> rowY(rowHs.size(), 0.f);
                for (size_t r = 1; r < rowHs.size(); r++) rowY[r] = rowY[r - 1] + rowHs[r - 1] + 8;
                for (size_t idx = 0; idx < chapters.size(); idx++) {
                    const Chapter& ch = chapters[idx];
                    float h = cardHs[idx];
                    float cx = cardX + (idx % chapterCols) * (chapterColW + chapterColGap);
                    y = listY0 + rowY[idx / chapterCols];
                    float p = now >= animStart[ch.n] ? easeOut((now - animStart[ch.n]) / 360.f) : 0.f;
                    float ix = cx + 13.5f, iw = max(60.f, chapterColW - 27.f), tw = tutW(), tTop = tutTopOffset(ch, iw);
                    if (y + h > bY && y < bY + 1 + vpH) {
                        float dy = (1 - p) * 20;
                        gAlpha = p * (1.f - 0.05f * pressOf(ID_CHAPTER + (int)idx));
                        float yy = y + dy;
                        float sa = selAnim[min<size_t>(idx, 15)];
                        float sx = cx - ox, sy = yy - oy, six = ix - ox, scy = sy + 11.5f;
                        SHAD(sx, sy, chapterColW, h, 13, 0, 2, 6, RGBA(0, 0, 0, 0.07f * (1.f - 0.6f * sa)));
                        if (sa > 0.01f) { float g0 = gAlpha; gAlpha *= sa; SHAD(sx, sy, chapterColW, h, 13, 0, 6, 16, HEX(0x1A5276, 0.30f)); gAlpha = g0; }
                        FRR(sx, sy, chapterColW, h, 13, lerpCol(HEX(0xFFFFFF), HEX(0xD8ECFC), sa));
                        CardLayer* L = cardLayer(ch, hindi, iw, true);
                        if (L) { SDL_Rect d{iround(D(six)), iround(D(scy)), L->w, L->h}; drawPremultTexture(L->t, d, gAlpha); }
                        else drawChapterStatic(ch, six, scy, iw);
                        RING(sx, sy, chapterColW, h, 13, lerpf(1.5f, 2.3f, sa), lerpCol(HEX(0xB8C7D9), NAVY, sa));
                        {
                            gQuant = true;
                            float ps = 1.f - 0.10f * pressOf(ID_TUT + (int)idx);
                            float s = TUT_ICON * ps, bx = six + iw - tw / 2 - s / 2, by = scy + tTop + (TUT_ICON - s) / 2;
                            FRR(bx, by, s, s, 10, HEX(0xFF3838));
                            FRR(bx + 1, by + 1, s - 2, s * 0.46f, 9, RGBA(255, 255, 255, 0.09f));
                            float tw2 = s * 0.40f, th2 = s * 0.44f;
                            drawShape(SH_PLAY, D(bx + s / 2 - tw2 / 2 + s * 0.03f), D(by + s / 2 - th2 / 2), D(tw2), D(th2), 0, WHITE);
                            gQuant = false;
                        }
                        gAlpha = 1;
                    }
                }
            } else {
                float tileW = (wordCols == 2) ? (cardW - wordColGap) * 0.5f : cardW;
                for (size_t i = 0; i < wordSets.size(); i++) {
                    const WordSet& s = wordSets[i];
                    bool on = checkedSets.count(s.id) > 0;
                    int tk = 500 + (int)i;
                    float p = now >= animStart[tk] ? easeOut((now - animStart[tk]) / 280.f) : 0.f;
                    float ca = chkAnim[min<size_t>(i, 15)];
                    size_t col = i % wordCols, row = i / wordCols;
                    float tx = cardX + col * (tileW + wordColGap);
                    float ty = y + row * (tileH + 10);
                    if (ty + tileH > bY && ty < bY + 1 + vpH) {
                        gAlpha = p;
                        float stx = tx - ox, yy = ty + (1 - p) * 14 - oy;
                        FRR(stx, yy, tileW, tileH, 12, on ? HEX(0xDCEEFB) : HEX(0xF1F5F9));
                        RING(stx, yy, tileW, tileH, 12, 1.3f, on ? HEX(0x0F4C81) : HEX(0xB8C7D9));
                        float cbx = stx + 1 + 14, cby = yy + tileH / 2 - 11;
                        FRR(cbx, cby, 22, 22, 5, HEX(0x1A5276, ca));
                        RING(cbx, cby, 22, 22, 5, 2, lerpCol(HEX(0xbbbbbb), NAVY, ca));
                        if (ca > 0.02f) {
                            float sz = 11 * (0.6f + 0.4f * ca);
                            gAlpha = p * ca;
                            drawShape(SH_CHECK, D(cbx + 11 - sz / 2), D(cby + 11 - sz / 2), D(sz), D(sz), D(2.0f), WHITE);
                            gAlpha = p;
                        }
                        drawTextDp(s.label, cbx + 22 + 12, yy, RL_INTER_MED, 14, HEX(0x333333), 0, tileH);
                        gAlpha = 1;
                    }
                }
            }
        }
        if (maxScroll > 0) {
            float fadeTop = clampf(scrollY / 24.f, 0, 1), fadeBot = clampf((maxScroll - scrollY) / 24.f, 0, 1);
            float fx0 = usingLayer ? 0.f : (bX + 21), fy0 = usingLayer ? 0.f : (bY + 1), fw0 = usingLayer ? (bW - 2) : (bW - 42);
            drawFadeV(fx0, fy0, fw0, 24, RGBA(245, 248, 246, 0.96f * fadeTop), true);
            drawFadeV(fx0, fy0 + vpH - 24, fw0, 24, RGBA(245, 248, 246, 0.96f * fadeBot), false);
            float th = max(36.f, vpH * vpH / contentH), ty = bY + 1 + 6 + clampf(scrollY / maxScroll, 0, 1) * (vpH - 12 - th);
            if (vis > 0.01f) FRR((bX + bW - 1 - 7) - ox, ty - oy, 3.5f, th, 1.75f, RGBA(26, 82, 118, 0.35f * vis));
        }
        if (usingLayer) {
            endClipLayerRounded(prevT, hadC, oldC, clX, clY, clW, clH, D(21.f), 1.f);
            clipLayerOwner = menuAnim ? 0 : 1;
            clipLayerSig = menuSig;
        } else {
            clipOff();
            clipLayerOwner = 0;
        }
    }
    RING(bX, bY, bW, bH, 22, 1.3f, HEX(0x9EC3AE));

    // Inline notice toast sits cleanly in the reserved gap between ScrollView and footer
    if (toastActive) {
        float nw = min(cW, textWdp(noticeMsg, RL_INTER_SEMI, 12) + 28.f), nh = toastH;
        float nx = (W - nw) * 0.5f, ny = fy - nh - 8.f;
        FRR(nx, ny, nw, nh, 14, HEX(0x111827, 0.9f));
        RING(nx, ny, nw, nh, 14, 1, HEX(0xF59E0B, 0.8f));
        drawTextCenterDp(noticeMsg, nx + nw * 0.5f, ny, nh, RL_INTER_SEMI, 12, HEX(0xFEF3C7));
    }

    // Footer bar + Start Lesson CTA
    {
        FRECT(0, fy, W, fH, HEX(0x064223));
        FRECT(0, fy, W, 1, RGBA(255, 255, 255, 0.24f));
        float tw = textWdp("Start Lesson", RL_INTER_BOLD, 16), btnW = 100 + tw;
        float bx = (W - btnW) / 2, by = fy + padTopF;
        float pa = pressOf(ID_START); gAlpha = !canStart ? 0.7f : (1.f - 0.2f * pa);
        float sc = 1.f - 0.03f * pa, sw = btnW * sc, sh = btnH * sc, sx = bx + (btnW - sw) / 2, sy = by + (btnH - sh) / 2;
        gQuant = (pa > 0.01f && pa < 0.99f);
        SHAD(sx, sy, sw, sh, sh / 2, 0, 6, 14, RGBA(0, 0, 0, 0.25f));
        FRR(sx, sy, sw, sh, 50, canStart ? NAVY : HEX(0xaaaaaa));
        if (canStart) {
            float gi = sh * 0.30f;
            FRR(sx + gi, sy + 3, sw - 2 * gi, sh * 0.26f, 50, RGBA(255, 255, 255, 0.07f));
            RING(sx, sy, sw, sh, 50, 1, RGBA(255, 255, 255, 0.18f));
        }
        drawTextCenterDp("Start Lesson", bx + btnW / 2, by, btnH, RL_INTER_BOLD, 16, WHITE);
        gQuant = false; gAlpha = 1;
        addHit(ID_START, bx, by, btnW, btnH);
    }

    // Tutorial modal
    if (!tutorialVideoId.empty()) {
        gAlpha = clampf((now - tutOpenAt) / 220.f, 0, 1);
        FRECT(0, 0, W, H, RGBA(0, 0, 0, 0.75f)); addHit(ID_BLOCK, 0, 0, W, H);
        float cardW = min(380.f, 0.85f * (W - 40));
        float tl = lineHdp("Watch Tutorial", RL_SYS_BOLD, 18), sl = lineHdp("Opens in the YouTube app or browser", RL_SYS, 13);
        float headH = 26 + 56 + 12 + tl + 6 + sl + 24 + 1;
        float ytLH = lineHdp("Open on YouTube", RL_SYS_BOLD, 15), ytH = 30 + ytLH + 1;
        float clLH = lineHdp("CLOSE TUTORIAL", RL_SYS_BOLD, 13), clH = 28 + clLH;
        float mp = easeOut((now - tutOpenAt) / 260.f);
        float cardH = headH + ytH + clH, x = (W - cardW) / 2, y = (H - cardH) / 2 + (1 - mp) * 20;
        SHAD(x, y, cardW, cardH, 20, 0, 12, 20, RGBA(0, 0, 0, 0.55f));
        FRR(x, y, cardW, cardH, 20, HEX(0x1c1c1e));
        fillRRc(D(x), D(y), D(cardW), D(headH), D(20), D(20), 0, 0, HEX(0x111111));
        FRECT(x, y + headH - 1, cardW, 1, RGBA(255, 255, 255, 0.07f));
        float icx = x + cardW / 2 - 28, icy = y + 26;
        SHAD(icx, icy, 56, 56, 14, 0, 4, 10, HEX(0xFF0000, 0.5f)); FRR(icx, icy, 56, 56, 14, HEX(0xFF0000));
        { float tw = 24 * 0.62f, th = 24 * 0.72f; drawShape(SH_PLAY, D(icx + 28 - tw / 2 + 2), D(icy + 28 - th / 2), D(tw), D(th), 0, WHITE); }
        drawTextCenterDp("Watch Tutorial", x + cardW / 2, icy + 56 + 12, tl, RL_SYS_BOLD, 18, WHITE);
        drawTextCenterDp("Opens in the YouTube app or browser", x + cardW / 2, icy + 56 + 12 + tl + 6, sl, RL_SYS, 13, RGBA(255, 255, 255, 0.5f));
        float by = y + headH;
        gAlpha *= 1.f - 0.2f * pressOf(ID_YT);
        FRECT(x, by, cardW, ytH, HEX(0xFF0000)); FRECT(x, by + ytH - 1, cardW, 1, RGBA(0, 0, 0, 0.2f));
        {
            float fs = 15, triW = fs * 0.62f, triH = fs * 0.72f, gap = textWdp(" ", RL_SYS_BOLD, fs, 0.5f);
            float tw = textWdp("Open on YouTube", RL_SYS_BOLD, fs, 0.5f), sx = x + (cardW - (triW + gap + tw)) / 2;
            drawShape(SH_PLAY, D(sx), D(by + (ytH - 1) / 2 - triH / 2), D(triW), D(triH), 0, WHITE);
            drawTextDp("Open on YouTube", sx + triW + gap, by, RL_SYS_BOLD, fs, WHITE, 0.5f, ytH - 1);
        }
        addHit(ID_YT, x, by, cardW, ytH);
        by += ytH;
        gAlpha = clampf((now - tutOpenAt) / 220.f, 0, 1) * (1.f - 0.2f * pressOf(ID_CLOSE));
        fillRRc(D(x), D(by), D(cardW), D(clH), 0, 0, D(20), D(20), RGBA(255, 255, 255, 0.06f));
        drawTextCenterDp("CLOSE TUTORIAL", x + cardW / 2 + 0.6f, by, clH, RL_SYS_BOLD, 13, RGBA(255, 255, 255, 0.6f), 1.2f);
        addHit(ID_CLOSE, x, by, cardW, clH);
        gAlpha = 1;
    }
}

// Session state
static int bestWpm = 0;
struct SessTimer { Uint32 at; int type; int idx; };
struct Fly { int idx; Uint32 t0; float off0; };
struct Sess {
    bool word = false, hi = false;
    vector<string> items;
    vector<int8_t> status, flash;
    vector<uint8_t> tokMode;
    int ci = 0, wci = 0;
    string pActive; bool pShift = false;
    string kbActive; bool kbShift = false; string kbFlash;
    int remain = SESSION_SECONDS;
    bool showDone = false, paused = false, timerOn = true;
    Uint32 nextTick = 0;
    bool pauseArmed = false; Uint32 pauseAt = 0;
    float off = 0, animFrom = 0, animTo = 0;
    float itemWdp = 0, vwDp = 0, itemGapDp = 0;
    Uint32 doneAt = 0;
    int prevCi = -1; Uint32 scaleT0 = 0; int correctCnt = 0, wrongCnt = 0;
    string pressKey; Uint32 pressUntil = 0; bool statsDone = false;
    float vel = 0, target = 0;
    Uint32 startT = 0, wrongT0 = 0, rippleT0 = 0; int rippleIdx = -1; int shiftSide = -1;
    vector<SessTimer> timers;
    vector<Fly> flies;
    float ringA = 0; Uint32 hitT0 = 0, lapT0 = 0, hurtT0 = 0, goalAt = 0; bool lapOn = false;
    int score = 0; bool goalHit = false;
    unordered_map<string, int> keyUse, keyErr;
    KeymapHeatmap::KeyGrid heatGrid[2];
    bool heatShift = false;
    int inspR = 2, inspC = 4;
    Uint32 lastKeyMs = 0;
    int cachedCpsIdx = -1;
    string cachedCpsStr;
    vector<uint32_t> cachedCps;
    bool cachedHasDeva = false;
} S;

struct SM {
    float W, H, topBarH, stripH, itemH, itemFont, gapV, bottomM, kbSideM, kbH, kbPadV, kbPadH,
          rowGap, keyRadius, keyFont, itemGap, charItemW, wordItemW, itemW, ringD, ringX, stripX, stripW;
};
static SM sessMetrics(bool word) {
    SM m;
    const bool portrait = surfW < surfH;
    if (portrait) {
        // Portrait layout keeps the keyboard full-width and taller; finger-guide hands stack below it.
        m.W = surfW / dp; m.H = surfH / dp;
        m.topBarH = jsRound(clampf(m.W * 0.145f, 50.f, 64.f));
        m.stripH = jsRound(min(m.W * 0.25f, m.H * 0.18f));
        m.itemH = jsRound(m.stripH * 0.75f); m.itemFont = jsRound(m.itemH * 0.43f);
        m.gapV = jsRound(clampf(m.W * 0.032f, 10.f, 18.f));
        m.bottomM = jsRound(clampf(m.W * 0.040f, 12.f, 20.f));
        m.kbSideM = jsRound(clampf(m.W * 0.025f, 8.f, 16.f));
        const float kwFull = m.W - 2.f * m.kbSideM;
        const float availKbH = max(120.f, m.H - m.topBarH - m.stripH - m.gapV - m.bottomM);
        const float maxKbFrac = availKbH < 280.f ? 0.52f : 0.46f;
        m.kbH = jsRound(clampf(kwFull * 0.48f, 140.f, min(260.f, availKbH * maxKbFrac)));
        m.kbPadV = jsRound(m.kbH * 0.038f); m.kbPadH = jsRound(m.W * 0.007f);
        m.rowGap = max(3.f, jsRound(m.kbH * 0.016f)); m.keyRadius = jsRound(m.kbH * 0.038f);
        m.keyFont = max(10.f, jsRound(m.kbH * 0.072f)); m.itemGap = jsRound(m.W * 0.010f);
        m.charItemW = m.itemH + m.itemGap; m.wordItemW = jsRound(m.itemH * 2.1f) + m.itemGap;
        m.itemW = word ? m.wordItemW : m.charItemW;
        m.ringD = jsRound(m.stripH * 0.86f); m.ringX = 10; m.stripX = m.ringX + m.ringD + m.itemGap;
        m.stripW = m.W - 10 - m.stripX;
        return m;
    }
    m.H = uiShortPx / dp; m.W = uiLongPx / dp;
    m.topBarH = jsRound(m.H * 0.130f); m.stripH = jsRound(m.H * 0.195f);
    m.itemH = jsRound(m.stripH * 0.75f); m.itemFont = jsRound(m.itemH * 0.43f);
    m.gapV = jsRound(m.H * 0.030f); m.bottomM = jsRound(m.H * 0.022f);
    m.kbSideM = jsRound(m.W * (m.W < 600.f ? 0.025f : 0.055f));
    const float kwFull = m.W - 2.f * m.kbSideM;
    m.kbH = jsRound(min((m.H - m.topBarH - m.stripH - m.gapV - m.bottomM) * 0.90f, kwFull * 0.45f));
    m.kbPadV = jsRound(m.kbH * 0.038f); m.kbPadH = jsRound(m.W * 0.007f);
    m.rowGap = max(3.f, jsRound(m.kbH * 0.016f)); m.keyRadius = jsRound(m.kbH * 0.038f);
    m.keyFont = max(10.f, jsRound(m.kbH * 0.068f)); m.itemGap = jsRound(m.W * 0.010f);
    m.charItemW = m.itemH + m.itemGap; m.wordItemW = jsRound(m.itemH * 2.1f) + m.itemGap;
    m.itemW = word ? m.wordItemW : m.charItemW;
    m.ringD = jsRound(m.stripH * 0.86f); m.ringX = 10; m.stripX = m.ringX + m.ringD + m.itemGap;
    m.stripW = m.W - 10 - m.stripX;
    return m;
}
static int sessGoal() { return S.word ? (S.hi ? GOAL_WORDS_HI : GOAL_WORDS_EN) : (S.hi ? GOAL_CHARS_HI : GOAL_CHARS_EN); }
static void tally(const string& exp, bool ok) {
    KeyInfo k = getKeyInfo(exp, S.hi);
    S.keyUse[k.baseKey]++;
    if (k.shiftNeeded) S.keyUse["shift"]++;
    if (!ok) S.keyErr[k.baseKey]++;

    Uint32 now = SDL_GetTicks();
    double dtSec = (S.lastKeyMs > 0 && now > S.lastKeyMs)
        ? clampf((float)(now - S.lastKeyMs) / 1000.f, 0.04f, 4.0f) : 0.35;
    S.lastKeyMs = now;
    KeymapHeatmap::recordKeystroke(S.heatGrid, exp, S.hi, ok, dtSec);
}
static void stripStep(float dt) {
    const float w = 15.f;
    float x = S.off - S.target, tmp = S.vel + w * x, e = expf(-w * dt);
    S.off = S.target + (x + tmp * dt) * e;
    S.vel = (S.vel - w * tmp * dt) * e;
}
static float centerOff(int idx) { return 14 + idx * S.itemWdp + (S.itemWdp - S.itemGapDp) / 2.f - S.vwDp / 2.f; }
static void scrollToIdx(int idx, Uint32 now) { (void)now; S.target = centerOff(idx); }
static string expectedAt(int ci, int wci) {
    if (!S.word) return S.items[ci];
    auto cps = utf8Decode(S.items[ci]);
    if (wci >= (int)cps.size()) return string();
    int n = HindiKeymap::tokenLenAt(cps, wci, S.tokMode[ci] != 0);
    string r; for (int i = 0; i < n; i++) r += utf8Encode(cps[wci + i]);
    return r;
}
static void kbUpdate(const string& a, bool sh, const string& fl) { S.kbActive = a; S.kbShift = sh; S.kbFlash = fl; }
static void updateKb(int ci, int wci) {
    S.shiftSide = -1;
    if (ci >= (int)S.items.size()) return;
    string exp = expectedAt(ci, wci); if (exp.empty()) return;
    KeyInfo k = getKeyInfo(exp, S.hi);
    S.pActive = k.baseKey; S.pShift = k.shiftNeeded;
    kbUpdate(k.baseKey, k.shiftNeeded, "");
}
static void addTimer(Uint32 now, int type, int idx) { S.timers.push_back({now + 210, type, idx}); }
static void resetInactivity(Uint32 now) { if (S.paused) S.paused = false; S.pauseArmed = true; S.pauseAt = now + 7000; }
static void showFlash(int idx, int kind, Uint32 now) { S.flash[idx] = (int8_t)kind; addTimer(now, 1, idx); }
static void launchFly(int idx, Uint32 now) { if (S.flies.size() >= 12) S.flies.erase(S.flies.begin()); S.flies.push_back({idx, now, S.off}); }

static bool initSession(Uint32 now) {
    S = Sess();
    S.word = modeWord;
    S.hi = hindi;
    S.heatGrid[0].initForLayout(hindi ? 1 : 0, 0);
    S.heatGrid[1].initForLayout(hindi ? 1 : 0, 1);
    bool tokForSession = false;
    if (modeWord) {
        const auto& ws = hindi ? HI_WORD_SETS : EN_WORD_SETS;
        vector<string> sets;
        for (const auto& s : ws) if (checkedSets.count(s.id)) sets.push_back(s.id);
        LearnWordsDB::PracticePool pool;
        vector<string> w;
        if (LearnWordsDB::loadPracticePool(hindi, sets, pool, rng)) {
            w = std::move(pool.items);
            tokForSession = pool.hasH;
        }
        if (w.empty()) {
            if (hindi) {
                noticeMsg = "Could not load Hindi word list.";
                noticeUntil = now + 2800;
                return false;
            }
            w = {"a"};
        }
        S.items.reserve(SESSION_ITEMS);
        while ((int)S.items.size() < SESSION_ITEMS) {
            size_t rem = (size_t)SESSION_ITEMS - S.items.size();
            size_t take = min(rem, w.size());
            S.items.insert(S.items.end(), w.begin(), w.begin() + (ptrdiff_t)take);
        }
    } else {
        const Chapter& ch = (hindi ? HI_CHAPTERS : EN_CHAPTERS)[selChapter];
        vector<string> b = parseLetters(ch.letters);
        if (b.empty()) b = {"a", "s", "d", "f"};
        for (int i = 0; i < SESSION_ITEMS; i++)
            S.items.push_back(i < 2 * (int)b.size() ? b[i % b.size()] : b[rng() % b.size()]);
    }
    S.status.assign(SESSION_ITEMS, 0);
    S.flash.assign(SESSION_ITEMS, 0);
    S.tokMode.assign(SESSION_ITEMS, tokForSession ? 1 : 0);
    SM m = sessMetrics(modeWord);
    S.itemWdp = m.itemW; S.itemGapDp = m.itemGap; S.vwDp = m.stripW - 2;
    KeyInfo k = getKeyInfo(expectedAt(0, 0), hindi);
    S.pActive = k.baseKey; S.pShift = k.shiftNeeded;
    kbUpdate(k.baseKey, k.shiftNeeded, "");
    S.nextTick = now + 1000; S.startT = now;
    S.off = S.target = centerOff(0); S.vel = 0;
    return true;
}

static void startSession(Uint32 now) {
    if (!initSession(now)) return;
    screen = SCR_SESSION;
    if (win) SDL_StartTextInput(win);
    screenFade.from = 0; screenFade.to = 1; screenFade.t0 = now; screenFade.dur = 300;
}
static void quitSession() {
    screen = SCR_MENU;
    if (win) SDL_StopTextInput(win);
    pressActive = false;
    Uint32 n = nowMs();
    screenFade.from = 0; screenFade.to = 1; screenFade.t0 = n; screenFade.dur = 300;
}

static void processChar(const string& raw, Uint32 now) {
    if (S.goalHit) return;
    resetInactivity(now);
    { KeyInfo pk = getKeyInfo(raw, S.hi); S.pressKey = pk.baseKey; S.pressUntil = now + 150; }
    string ch = HindiKeymap::mapChar(raw, S.hi);
    int ci = S.ci; if (ci >= (int)S.items.size()) return;
    auto wrong = [&](const string& exp) {
        S.wrongCnt++; S.wrongT0 = now; S.hurtT0 = now;
        S.score = max(0, S.score - WRONG_PENALTY);
        tally(exp, false); S.status[ci] = 2; showFlash(ci, 2, now);
        string wk = getKeyInfo(exp, S.hi).baseKey;
        kbUpdate(S.pActive, S.pShift, wk); addTimer(now, 2, 0);
    };
    auto finished = [&]() {
        S.status[ci] = 1; showFlash(ci, 1, now); launchFly(ci, now); S.score++;
        if (S.score >= sessGoal()) { S.goalHit = true; S.goalAt = now; S.timerOn = false; }
    };
    if (!S.word) {
        const string& exp = S.items[ci];
        if (ch == exp) {
            S.correctCnt++; tally(exp, true); finished();
            int next = ci + 1; if (next >= (int)S.items.size()) { S.showDone = true; S.doneAt = now; return; }
            S.prevCi = ci; S.scaleT0 = now; S.ci = next; scrollToIdx(next, now); updateKb(next, 0);
        } else wrong(exp);
    } else {
        int wci = S.wci; auto cps = utf8Decode(S.items[ci]); if (wci >= (int)cps.size()) return;
        const int tl = HindiKeymap::tokenLenAt(cps, wci, S.tokMode[ci] != 0);
        string exp; for (int i = 0; i < tl; i++) exp += utf8Encode(cps[wci + i]);
        if (ch == exp) {
            S.correctCnt++; tally(exp, true); int nw = wci + tl;
            if (nw >= (int)cps.size()) {
                finished();
                int next = ci + 1; if (next >= (int)S.items.size()) { S.showDone = true; S.doneAt = now; return; }
                S.prevCi = ci; S.scaleT0 = now; S.ci = next; S.wci = 0; scrollToIdx(next, now); updateKb(next, 0);
            } else { S.wci = nw; updateKb(ci, nw); }
        } else wrong(exp);
    }
}
static void handleBackspace() {
    if (!S.word) return;
    if (S.wci > 0) {
        auto cps = utf8Decode(S.items[S.ci]);
        const bool tm = S.tokMode[S.ci] != 0;
        int pos = 0, last = 0;
        while (pos < S.wci) { last = pos; pos += HindiKeymap::tokenLenAt(cps, pos, tm); }
        S.wci = last; updateKb(S.ci, S.wci);
    }
}
static void updateSession(Uint32 now) {
    for (size_t i = 0; i < S.flies.size();) {
        if (now >= S.flies[i].t0 + (Uint32)FLY_MS) { S.flies.erase(S.flies.begin() + i); S.hitT0 = now; }
        else i++;
    }
    if (S.goalHit && S.flies.empty() && !S.lapOn) { S.lapOn = true; S.lapT0 = now; }
    if (S.goalHit && S.lapOn && !S.showDone && now >= S.lapT0 + 900) { S.showDone = true; S.doneAt = now; }
    for (size_t i = 0; i < S.timers.size();) {
        if (now >= S.timers[i].at) {
            if (S.timers[i].type == 1) S.flash[S.timers[i].idx] = 0;
            else kbUpdate(S.pActive, S.pShift, "");
            S.timers.erase(S.timers.begin() + i);
        } else i++;
    }
    if (S.pauseArmed && now >= S.pauseAt) { S.paused = true; S.pauseArmed = false; }
    while (S.timerOn && now >= S.nextTick) {
        S.nextTick += 1000;
        if (S.paused) continue;
        if (S.remain <= 1) { S.remain = 0; S.timerOn = false; S.showDone = true; S.doneAt = now; }
        else S.remain--;
    }
}

// Finger guide
static bool fingerGuide = true;
static Tween guideT;
static float hiA[2][5] = {{0}}, hiS[2] = {0, 0};
static const float HG_GAP_DP = 6.f;
struct HGStyle {
    float creaseA = 0.075f, outlineW = 1.85f;
    float skinTop[3] = {0xE2, 0xE6, 0xFF}, skinBot[3] = {0x9C, 0xAA, 0xEB};
    float outline[3] = {0x16, 0x20, 0x44}, cuff[3] = {0x3D, 0x4C, 0x98};
    bool showCuff = true;
};
static const HGStyle HGS;
static const float HG_W = 100.f, HG_H = 134.f, HG_EXT_L = 10.2f, HG_EXT_R = 84.4f;
struct HGFinger { float bx, by, tx, ty, r1, r2; };
static const HGFinger HGF[4] = {
    {18.0f, 69.5f, 13.0f, 39.0f, 5.8f, 4.8f}, {31.5f, 64.0f, 29.5f, 21.5f, 6.5f, 5.4f},
    {46.0f, 62.5f, 46.0f, 15.5f, 6.9f, 5.7f}, {60.5f, 65.0f, 62.5f, 24.0f, 6.7f, 5.5f}
};
static inline float hgSmin(float a, float b, float k) {
    float h = clampf(0.5f + 0.5f * (b - a) / k, 0.f, 1.f);
    return lerpf(b, a, h) - k * h * (1.f - h);
}
static float hgUneven(float px, float py, float ax, float ay, float bx, float by, float r1, float r2) {
    float dx = bx - ax, dy = by - ay, h = hypotf(dx, dy), ux = dx / h, uy = dy / h, vx = -uy, vy = ux;
    float lx = fabsf((px - ax) * vx + (py - ay) * vy), ly = (px - ax) * ux + (py - ay) * uy;
    float b = (r1 - r2) / h, a = sqrtf(max(0.0001f, 1.f - b * b)), k = -lx * b + ly * a;
    if (k < 0) return hypotf(lx, ly) - r1;
    if (k > a * h) return hypotf(lx, ly - h) - r2;
    return lx * a + ly * b - r1;
}
static float hgBox(float px, float py, float hw, float hh, float r) {
    float qx = fabsf(px) - (hw - r), qy = fabsf(py) - (hh - r);
    return hypotf(max(qx, 0.f), max(qy, 0.f)) + min(max(qx, qy), 0.f) - r;
}
static float hgTrap(float px, float py, float y1, float y2, float w1, float w2, float r) {
    float he = (y2 - y1) * 0.5f, cy = (y1 + y2) * 0.5f, qx = fabsf(px), qy = py - cy;
    float k1x = w2, k1y = he, k2x = w2 - w1, k2y = 2.f * he;
    float cax = max(0.f, qx - ((qy < 0.f) ? w1 : w2)), cay = fabsf(qy) - he;
    float dot = (k1x - qx) * k2x + (k1y - qy) * k2y, t = clampf(dot / (k2x * k2x + k2y * k2y), 0.f, 1.f);
    float cbx = qx - k1x + k2x * t, cby = qy - k1y + k2y * t, s = (cbx < 0.f && cay < 0.f) ? -1.f : 1.f;
    return s * sqrtf(min(cax * cax + cay * cay, cbx * cbx + cby * cby)) - r;
}
static float hgThumb(float ux, float uy) {
    return hgSmin(hgUneven(ux, uy, 52.5f, 95.f, 65.5f, 87.f, 6.2f, 5.f),
                  hgUneven(ux, uy, 65.5f, 87.f, 79.f, 66.f, 5.2f, 4.5f), 3.8f);
}
static float hgPalmCore(float ux, float uy) {
    float tilt = (ux - 40.f) * -0.07f;
    return hgSmin(hgTrap(ux - 40.f, uy + tilt, 73.f, 101.f, 17.2f, 10.2f, 12.f),
                  hgBox(ux - 40.f, uy - 109.f, 15.8f, 8.5f, 4.2f), 4.8f);
}
static float hgHand(float ux, float uy) {
    float dPalm = hgSmin(hgPalmCore(ux, uy), hgThumb(ux, uy), 4.2f);
    float dF = 1e5f;
    for (int i = 0; i < 4; i++) {
        const HGFinger& f = HGF[i];
        dF = min(dF, hgUneven(ux, uy, f.bx, f.by, f.tx, f.ty, f.r1, f.r2));
    }
    float d = hgSmin(dPalm, dF, 2.4f);
    if (HGS.showCuff && uy > 117.f) d = 1e5f;
    return d;
}
static Tex& hgTex(int w, int h, int id) {
    char key[48]; snprintf(key, sizeof key, "hg2|%d|%d|%d", w, h, id);
    if (Tex* found = texFind(key)) return *found;
    Tex t; t.w = w; t.h = h;
    t.t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t.t) { static Tex emptyTex{}; return emptyTex; }
    vector<Uint32> px((size_t)w * h); const float sc = w / HG_W;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        float ux = (x + 0.5f) / sc, uy = (y + 0.5f) / sc, dCore = hgPalmCore(ux, uy);
        if (id >= 0) {
            float d = (id < 4) ? hgUneven(ux, uy, HGF[id].bx, HGF[id].by, HGF[id].tx, HGF[id].ty, HGF[id].r1, HGF[id].r2)
                               : hgUneven(ux, uy, 65.5f, 87.f, 79.f, 66.f, 5.6f, 4.7f);
            float ins = HGS.outlineW * 0.85f, inside = covOf((d + ins) * sc);
            float kn = clampf((dCore + 0.4f) / 2.2f, 0.f, 1.f); kn = kn * kn * (3.f - 2.f * kn);
            float edge = 0.80f + 0.20f * clampf(-(d + ins) / 2.2f, 0.f, 1.f);
            float a = inside * kn * edge * covOf((hgHand(ux, uy) + ins * 0.6f) * sc);
            px[(size_t)y * w + x] = ((Uint32)(a * 255 + 0.5f) << 24) | 0x00FFFFFFu;
            continue;
        }
        float R = 0, G = 0, B = 0, A = 0;
        auto over = [&](float r, float g, float b, float a) {
            if (a <= 0.002f) return;
            float oa = a + A * (1 - a);
            R = (r * a + R * A * (1 - a)) / oa; G = (g * a + G * A * (1 - a)) / oa; B = (b * a + B * A * (1 - a)) / oa; A = oa;
        };
        float dH = hgHand(ux, uy), cf = covOf(dH * sc);
        if (cf > 0) {
            float tt = clampf((uy - 15.f) / 100.f, 0.f, 1.f);
            float ws = HGS.showCuff ? clampf((uy - 103.f) / 10.f, 0.f, 1.f) * 0.11f : 0.f;
            float m = clampf(tt + ws, 0.f, 1.f);
            float fr = lerpf(HGS.skinTop[0], HGS.skinBot[0], m);
            float fg = lerpf(HGS.skinTop[1], HGS.skinBot[1], m);
            float fb = lerpf(HGS.skinTop[2], HGS.skinBot[2], m);
            float rim = clampf(-dH / 3.6f, 0.f, 1.f); rim = rim * rim * (3.f - 2.f * rim);
            float shade = 0.925f + 0.075f * rim;
            float bestD = 1e5f; int bi = 0;
            for (int i = 0; i < 4; i++) {
                float di = hgUneven(ux, uy, HGF[i].bx, HGF[i].by, HGF[i].tx, HGF[i].ty, HGF[i].r1, HGF[i].r2);
                if (di < bestD) { bestD = di; bi = i; }
            }
            float wf = clampf((dCore - bestD) / 3.f, 0.f, 1.f);
            if (wf > 0.01f && bestD < 0.f) {
                const HGFinger& f = HGF[bi];
                float dx = f.tx - f.bx, dy = f.ty - f.by, L = hypotf(dx, dy), ax = dx / L, ay = dy / L, nx = -ay, ny = ax;
                float al = clampf(((ux - f.bx) * ax + (uy - f.by) * ay) / L, 0.f, 1.f);
                float rr = lerpf(f.r1, f.r2, al), lat = clampf(((ux - f.bx) * nx + (uy - f.by) * ny) / rr, -1.f, 1.f);
                float cyl = 1.f + 0.085f * (1.f - lat * lat) - 0.045f * lat;
                shade *= lerpf(1.f, cyl, wf);
                if (HGS.creaseA > 0) for (float s : {0.42f, 0.70f}) {
                    float cx = f.bx + dx * s, cy = f.by + dy * s, rw = lerpf(f.r1, f.r2, s) * 0.70f;
                    float jl = segDist(ux, uy, cx - nx * rw, cy - ny * rw, cx + nx * rw, cy + ny * rw);
                    float cr = HGS.creaseA * covOf((jl - 0.42f) * sc) * wf;
                    fr -= fr * cr; fg -= fg * cr; fb -= fb * cr;
                }
            }
            float sheen = 0.05f * expf(-((ux - 37.f) * (ux - 37.f) / 260.f + (uy - 86.f) * (uy - 86.f) / 150.f));
            fr = min(255.f, fr * shade + 255 * sheen);
            fg = min(255.f, fg * shade + 255 * sheen);
            fb = min(255.f, fb * shade + 255 * sheen);
            over(fr, fg, fb, cf);
            over(HGS.outline[0], HGS.outline[1], HGS.outline[2], cf * (1.f - covOf((dH + HGS.outlineW) * sc)));
        }
        if (HGS.showCuff) {
            float d = hgBox(ux - 40.f, uy - 116.f, 20.2f, 6.6f, 4.f), cc = covOf(d * sc);
            if (cc > 0) {
                float ct = clampf((uy - 110.f) / 12.f, 0.f, 1.f);
                over(lerpf(HGS.cuff[0] * 1.12f, HGS.cuff[0] * 0.86f, ct),
                     lerpf(HGS.cuff[1] * 1.12f, HGS.cuff[1] * 0.86f, ct),
                     lerpf(HGS.cuff[2] * 1.12f, HGS.cuff[2] * 0.86f, ct), cc);
                over(HGS.outline[0], HGS.outline[1], HGS.outline[2], cc * (1.f - covOf((d + HGS.outlineW) * sc)));
            }
        }
        px[(size_t)y * w + x] = ((Uint32)(A * 255 + 0.5f) << 24) | ((Uint32)(R + 0.5f) << 16) |
                                ((Uint32)(G + 0.5f) << 8) | (Uint32)(B + 0.5f);
    }
    SDL_UpdateTexture(t.t, nullptr, px.data(), w * 4);
    SDL_SetTextureBlendMode(t.t, SDL_BLENDMODE_BLEND);
    return texPut(key, t);
}
static bool fingerFor(const string& base, int& hand, int& fing) {
    static const char* L[4] = {"`1qaz", "2wsx", "3edc", "45rtfgvb"};
    static const char* Rr[4] = {"0-=p[]\\;'/","9ol.","8ik,","67yuhjnm"};
    if (base == " ") { hand = 1; fing = 4; return true; }
    if (base.size() != 1) return false;
    char c = base[0];
    for (int i = 0; i < 4; i++) if (strchr(L[i], c)) { hand = 0; fing = i; return true; }
    for (int i = 0; i < 4; i++) if (strchr(Rr[i], c)) { hand = 1; fing = i; return true; }
    return false;
}
static inline bool isStackedGuide() { return surfW < surfH; }
static inline float guideHandW(float W, float availH = 0.f, float kbH = 0.f) {
    if (isStackedGuide()) {
        float kw = W - 2.f * jsRound(clampf(W * 0.025f, 8.f, 16.f));
        float maxH = availH > 0.f ? max(56.f, availH - kbH - 14.f) : 160.f;
        return clampf(min(kw * 0.34f, maxH * (HG_W / HG_H)), 56.f, 130.f);
    }
    return jsRound(W * (W < 600.f ? 0.115f : 0.135f));
}
static inline float guideGap(float W) {
    return (!isStackedGuide() && W < 600.f) ? 4.f : HG_GAP_DP;
}
static void drawHands(float kx, float kw, float ky, float kbH, float handW, float g, Uint32 now,
                      bool stacked, float stackY, float W) {
    (void)now;
    if (g < 0.01f) return;
    const float s = handW / HG_W, handH = HG_H * s;
    float hx[2], hy;
    if (stacked) {
        const float innerGap = clampf(W * 0.05f, 14.f, 24.f);
        const float cx = kx + kw * 0.5f;
        hx[0] = cx - innerGap * 0.5f - HG_EXT_R * s;
        hx[1] = cx + innerGap * 0.5f - (HG_W - HG_EXT_R) * s;
        hy = stackY + (1.f - g) * 14.f;
    } else {
        const float gap = guideGap(W);
        hx[0] = kx - gap - HG_EXT_R * s;
        hx[1] = kx + kw + gap - (HG_W - HG_EXT_R) * s;
        hy = ky + kbH / 2 - handH * 0.5f;
    }
    const int wpx = max(8, iround(D(handW))), hpx = max(8, (int)lroundf(wpx * HG_H / HG_W));
    Tex& ht = hgTex(wpx, hpx, -1); if (!ht.t) return;
    int hand = -1, fing = -1;
    bool have = !S.showDone && !S.pActive.empty() && fingerFor(S.pActive, hand, fing);
    int shiftHand = -1;
    if (S.kbShift) shiftHand = S.shiftSide >= 0 ? S.shiftSide : (have ? 1 - hand : -1);
    const float ka = min(1.f, gDt * 16.f);
    for (int h = 0; h < 2; h++) {
        const int rx = iround(D(hx[h])), ry = iround(D(hy));
        SDL_Rect d{rx, ry, wpx, hpx};
        const SDL_FlipMode fl = h == 1 ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE;
        SDL_SetTextureColorMod(ht.t, 255, 255, 255);
        SDL_SetTextureAlphaMod(ht.t, (Uint8)clampf(g * 0.98f * gAlpha * 255, 0, 255));
        rcCopyEx(ren, ht.t, nullptr, &d, 0, nullptr, fl);
        for (int f = 0; f < 5; f++) {
            float tgt = (have && hand == h && fing == f) ? 1.f : 0.f;
            hiA[h][f] += (tgt - hiA[h][f]) * ka; if (fabsf(tgt - hiA[h][f]) <= 0.01f) hiA[h][f] = tgt;
            if (hiA[h][f] > 0.02f) {
                Tex& m = hgTex(wpx, hpx, f);
                if (m.t) {
                    SDL_SetTextureColorMod(m.t, 255, 206, 40);
                    SDL_SetTextureAlphaMod(m.t, (Uint8)clampf(hiA[h][f] * 0.78f * g * gAlpha * 255, 0, 255));
                    rcCopyEx(ren, m.t, nullptr, &d, 0, nullptr, fl);
                }
            }
        }
        float st = (shiftHand == h) ? 1.f : 0.f;
        hiS[h] += (st - hiS[h]) * ka; if (fabsf(st - hiS[h]) <= 0.01f) hiS[h] = st;
        if (hiS[h] > 0.02f) {
            Tex& m = hgTex(wpx, hpx, 0);
            if (m.t) {
                SDL_SetTextureColorMod(m.t, 255, 140, 20);
                SDL_SetTextureAlphaMod(m.t, (Uint8)clampf(hiS[h] * 0.72f * g * gAlpha * 255, 0, 255));
                rcCopyEx(ren, m.t, nullptr, &d, 0, nullptr, fl);
            }
        }
    }
}

// Cached Keyboard
struct KbGeom { float kw, kbH, padV, padH, rowGap, keyR, keyF, kr; };
static KbGeom kbGeom(const SM& m, float W, float visW, int gs) {
    const bool stacked = isStackedGuide();
    const float gap = guideGap(W);
    float kwFull = W - 2 * m.kbSideM;
    float kwSmall = stacked ? kwFull : max(120.f, W - 2 * (m.kbSideM + visW + gap));
    float s = (gs && !stacked) ? (kwSmall / kwFull) : 1.f;
    KbGeom G; G.kw = kwFull * s; G.kbH = jsRound(m.kbH * s); G.padV = jsRound(G.kbH * 0.038f);
    G.padH = s >= 0.999f ? m.kbPadH : jsRound(m.kbPadH * s);
    G.rowGap = max(3.f, jsRound(G.kbH * 0.016f)); G.keyR = jsRound(G.kbH * 0.038f);
    G.keyF = max(10.f, jsRound(G.kbH * (stacked ? 0.072f : 0.068f))); G.kr = jsRound(G.kbH * 0.09f);
    return G;
}
static void drawKeyboardContent(const KbGeom& G, Uint32 now) {
    const Col WHITE = HEX(0xffffff);
    int shSide = -1;
    if (S.kbShift) {
        int hh, ff;
        shSide = S.shiftSide >= 0 ? S.shiftSide : ((!S.pActive.empty() && fingerFor(S.pActive, hh, ff)) ? 1 - hh : 1);
    }
    FRR(0, 0, G.kw, G.kbH, G.kr, RGBA(0, 0, 0, 0.26f));
    RING(0, 0, G.kw, G.kbH, G.kr, 1, RGBA(255, 255, 255, 0.14f));
    float ix = 1 + G.padH, iw = G.kw - 2 - 2 * G.padH, iy = 1 + G.padV, ih = G.kbH - 2 - 2 * G.padV;
    float rowH = (ih - 3 * G.rowGap) / 4.f;
    for (size_t ri = 0; ri < KB.size(); ri++) {
        float sum = 0; for (auto& k : KB[ri]) sum += k.f;
        float free = iw - 3.f * (KB[ri].size() - 1), x = ix, ry = iy + ri * (rowH + G.rowGap);
        for (size_t ki = 0; ki < KB[ri].size(); ki++) {
            const KDef& k = KB[ri][ki]; float kwid = free * k.f / sum;
            bool isA = S.kbActive == k.k;
            bool isSh = S.kbShift && string(k.k) == "shift" && (ki == 0 ? 0 : 1) == shSide;
            bool isF = S.kbFlash == k.k;
            Col face = k.sp ? HEX(0x3a3a3c) : HEX(0x2c2c2e), lip = HEX(0x111111);
            if (isA) { face = HEX(0xF1C40F); lip = HEX(0xb7950b); }
            if (isSh) { face = HEX(0xf39c12); lip = HEX(0xd68910); }
            bool pr = !isA && !isF && !isSh && S.pressKey == k.k && now < S.pressUntil;
            if (pr) { face = HEX(0x5dade2); lip = HEX(0x2e86c1); }
            if (isF) { face = HEX(0xe74c3c); lip = HEX(0xc0392b); }
            float oy = isA ? -2.f : (pr ? 1.f : 0.f), r = G.keyR;
            fillRRc(D(x), D(ry + oy), D(kwid), D(rowH), D(r), D(r), D(r), D(r), lip);
            fillRRc(D(x), D(ry + oy), D(kwid), D(rowH - 3 - (pr ? 1.f : 0.f)), D(r), D(r), D(r), D(max(0.f, r - 3)), face);
            string lbl = keyDisplay(k, S.kbShift); bool dark = isA || isSh || isF;
            int px = fitPx(lbl, RL_SYS_BOLD, PX(G.keyF), D(max(4.f, kwid - 3.f)), 0.45f);
            TM t = measureText(lbl, RL_SYS_BOLD, px);
            drawText(lbl, D(x + kwid / 2) - t.w / 2, D(ry + oy + (rowH - 3) / 2) - (t.asc + t.desc) / 2.f,
                     RL_SYS_BOLD, px, dark ? HEX(0x000000) : WHITE);
            x += kwid + 3;
        }
    }
}
struct KbSlot { SDL_Texture* t = nullptr; int w = 0, h = 0; unsigned sig = 0; bool ok = false; };
static KbSlot KBS[2];
static float kbDp = 0;
static unsigned kbSignature(Uint32 now, int gs) {
    unsigned h = 2166136261u; auto mix = [&](unsigned v) { h = (h ^ v) * 16777619u; };
    for (char c : S.kbActive) mix((unsigned char)c); mix(0x9e);
    for (char c : S.kbFlash) mix((unsigned char)c);
    mix(S.kbShift ? 7 : 3); mix(gs ? 11 : 5); mix((unsigned)(S.shiftSide + 5));
    if (now < S.pressUntil) { mix(0x51); for (char c : S.pressKey) mix((unsigned char)c); }
    return h;
}
static SDL_Texture* kbTexture(const KbGeom& G, int gs, Uint32 now) {
    if (fabsf(kbDp - dp) > 0.001f) { for (auto& s : KBS) { if (s.t) SDL_DestroyTexture(s.t); s = KbSlot(); } kbDp = dp; }
    KbSlot& K = KBS[gs]; int pw = max(8, iround(D(G.kw))), ph = max(8, iround(D(G.kbH)));
    unsigned sg = kbSignature(now, gs);
    if (K.ok && K.sig == sg && K.w == pw && K.h == ph && K.t) return K.t;
    if (!K.t || K.w != pw || K.h != ph) {
        if (K.t) SDL_DestroyTexture(K.t);
        K.t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, pw, ph);
        K.w = pw; K.h = ph;
        if (K.t) setPremultBlend(K.t);
    }
    if (!K.t) return nullptr;
    SDL_Texture* prev = SDL_GetRenderTarget(ren);
    SDL_Rect oc{0, 0, 0, 0}; bool hadClip = SDL_RenderClipEnabled(ren); SDL_GetRenderClipRect(ren, &oc);
    float ga = gAlpha; gAlpha = 1;
    SDL_SetRenderTarget(ren, K.t); SDL_SetRenderClipRect(ren, nullptr);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE); SDL_SetRenderDrawColor(ren, 0, 0, 0, 0); SDL_RenderClear(ren);
    drawKeyboardContent(G, now);
    SDL_SetRenderTarget(ren, prev);
    if (hadClip) SDL_SetRenderClipRect(ren, &oc); else SDL_SetRenderClipRect(ren, nullptr);
    gAlpha = ga; K.sig = sg; K.ok = true;
    return K.t;
}

// Session drawing
static SDL_Rect curClipPx{0, 0, 0, 0}; static bool hasClip = false;
static void setClipPx(SDL_Rect r) { curClipPx = r; hasClip = true; SDL_SetRenderClipRect(ren, &r); }
static void clearClip() { hasClip = false; SDL_SetRenderClipRect(ren, nullptr); }
static void clipSub(int x, int y, int w, int h) {
    int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
    if (hasClip) {
        x0 = max(x0, curClipPx.x); y0 = max(y0, curClipPx.y);
        x1 = min(x1, curClipPx.x + curClipPx.w); y1 = min(y1, curClipPx.y + curClipPx.h);
    }
    SDL_Rect r{x0, y0, max(0, x1 - x0), max(0, y1 - y0)};
    SDL_SetRenderClipRect(ren, &r);
}
static void restoreClip() { if (hasClip) SDL_SetRenderClipRect(ren, &curClipPx); else SDL_SetRenderClipRect(ren, nullptr); }

static void drawStripItem(const SM& m, int idx, float x, float y, Uint32 now) {
    const bool isChar = !S.word, cur = idx == S.ci; const int st = S.status[idx], fl = S.flash[idx];
    const float baseW = isChar ? m.itemH : jsRound(m.itemH * 2.1f);
    const float tsec = (now - S.scaleT0) / 1000.f;
    const float sc = idx == S.ci ? (S.prevCi < 0 ? 1.07f : 1.07f - 0.07f * expf(-6.f * tsec) * cosf(22.f * tsec))
                                 : (idx == S.prevCi ? 1.07f - 0.07f * easeOut(tsec / 0.14f) : 1.f);
    if (idx == S.ci && S.wrongT0) { float wt = (now - S.wrongT0) / 1000.f; if (wt < 0.4f) x += sinf(wt * 72.f) * 4.5f * expf(-wt * 10.f); }
    const float w = baseW * sc, h = m.itemH * sc, xx = x - (w - baseW) / 2, yy = y - (h - m.itemH) / 2;
    const float radius = jsRound(m.itemH * 0.22f) * sc;
    Col bg = fl == 1 ? HEX(0x2ecc71) : fl == 2 ? HEX(0xe74c3c) : cur ? HEX(0xfff9c4) :
             st == 1 ? RGBA(46, 204, 113, 0.22f) : st == 2 ? RGBA(231, 76, 60, 0.22f) : RGBA(255, 255, 255, 0.10f);
    Col bc = fl == 1 ? HEX(0x27ae60) : fl == 2 ? HEX(0xc0392b) : cur ? HEX(0xF1C40F) :
             st == 1 ? HEX(0x2ecc71) : st == 2 ? HEX(0xe74c3c) : RGBA(255, 255, 255, 0.15f);
    Col tc = fl ? HEX(0xffffff) : cur ? HEX(0x1A3A5C) :
             st == 1 ? HEX(0x1e8449) : st == 2 ? HEX(0xc0392b) : RGBA(255, 255, 255, 0.85f);
    float bw = (cur ? 3.f : (st || fl ? 2.f : 1.f)) * sc;
    const float tsc = (idx == S.ci) ? 1.07f : 1.f, wT = baseW * tsc, bwT = (cur ? 3.f : (st || fl ? 2.f : 1.f)) * tsc;
    gQuant = (fabsf(sc - 1.f) > 0.0005f && fabsf(sc - 1.07f) > 0.0005f);
    if (cur) SHAD(xx, yy, w, h, radius, 0, 0, 10, HEX(0xF1C40F, 0.55f));
    FRR(xx, yy, w, h, radius, bg); RING(xx, yy, w, h, radius, bw, bc); gQuant = false;
    const string& item = S.items[idx];
    if (isChar || !cur) {
        int px = PX(m.itemFont * tsc); float padH = isChar ? 0 : jsRound(m.itemH * 0.18f) * tsc;
        if (!isChar) px = fitPx(item, RL_MONO_BOLD, px, D(wT - 2 * bwT - 2 * padH), 0.45f);
        const string shown = isChar ? displayToken(item) : item;
        TM t = measureText(shown, RL_MONO_BOLD, px);
        drawText(shown, D(xx + w / 2) - t.w / 2, D(yy + h / 2) - (t.asc + t.desc) / 2.f, RL_MONO_BOLD, px, tc);
    } else {
        int px = PX(jsRound(m.itemFont * 0.80f) * tsc); float padH = jsRound(m.itemH * 0.18f) * tsc;
        px = fitPx(item, RL_MONO_BOLD, px, D(wT - 2 * bwT - 2 * padH), 0.45f);
        TM t = measureText(item, RL_MONO_BOLD, px);
        float tx = D(xx + w / 2) - t.w / 2, ty = D(yy + h / 2) - (t.asc + t.desc) / 2.f;
        if (S.cachedCpsIdx != idx || S.cachedCpsStr != item) {
            S.cachedCpsIdx = idx;
            S.cachedCpsStr = item;
            S.cachedCps = utf8Decode(item);
            S.cachedHasDeva = false;
            for (uint32_t cp : S.cachedCps) {
                if (cp >= 0x0900 && cp <= 0x097F) { S.cachedHasDeva = true; break; }
            }
        }
        const vector<uint32_t>& cps = S.cachedCps;
        int wci = min(S.wci, (int)cps.size());
        if (S.hi && S.cachedHasDeva && hbFaceFor(devaOf(RL_MONO_BOLD), px)) {
            const Role dr = devaOf(RL_MONO_BOLD);
            const HbShaped& sh = hbShape(dr, px, item);
            const int bx = iround(tx), bl = iround(ty + t.asc), boxH = t.asc + t.desc;
            const int curLen = HindiKeymap::tokenLenAt(cps, wci, S.tokMode[idx] != 0), curEnd = wci + curLen - 1;
            const Col navy = HEX(0x1A3A5C), fade = RGBA(26, 58, 92, 0.3f), hot = HEX(0xE8590C);
            const int ulY = (int)lroundf(ty) + boxH + iround(D(1.f)), ulH = max(2, iround(D(2.5f)));
            auto stOf = [&](int from, int to) { return to < wci ? 2 : ((from <= curEnd && to >= wci) ? 1 : 0); };
            auto colOf = [&](int stv) { return stv == 1 ? hot : (stv == 2 ? fade : navy); };
            for (const HbGlyph& g : sh.g) {
                const HbGlyphTex& e0 = hbGlyphTex(dr, px, g.gid); const int eLeft = e0.left, eW = e0.w;
                const int a0 = bx + ((g.x + 32) >> 6) + eLeft, a1 = a0 + max(1, eW);
                const int p0 = bx + ((g.penX + 32) >> 6), p1 = p0 + max(1, (g.adv + 32) >> 6);
                const bool useAdv = ((g.adv + 32) >> 6) >= 3; const int u0 = useAdv ? p0 : a0, u1 = useAdv ? p1 : a1;
                const int n = g.cpB - g.cpA + 1;
                const HbPieces* pcs = (n > 1) ? &hbPieces(dr, px, g, cps) : nullptr;
                if (!pcs || pcs->whole) {
                    const int stv = stOf(g.cpA, g.cpB);
                    hbDrawGlyph(dr, px, g, (float)bx, (float)bl, colOf(stv));
                    if (stv == 1) fillRR((float)u0, (float)ulY, (float)(u1 - u0), (float)ulH, 0, hot);
                } else {
                    for (const HbPiece& q : pcs->p) {
                        const int stv = stOf(g.cpA + q.cpFrom, g.cpA + q.cpTo);
                        hbDrawPiece(q, dr, px, g, (float)bx, (float)bl, colOf(stv));
                        if (stv == 1 && q.x1 >= q.x0) fillRR((float)(a0 + q.x0), (float)ulY, (float)(q.x1 - q.x0 + 1), (float)ulH, 0, hot);
                    }
                }
            }
            return;
        }
        auto prefix = [&](int n) { string p; for (int i = 0; i < n; i++) p += utf8Encode(cps[i]); return measureText(p, RL_MONO_BOLD, px).w; };
        float a = prefix(wci), b = prefix(min((int)cps.size(), wci + 1));
        int ty0 = (int)ty - 2, th = t.asc + t.desc + 4;
        if (wci < (int)cps.size()) fillRR(tx + a, ty, b - a, (float)(t.asc + t.desc), 0, HEX(0xF1C40F));
        Col navy = HEX(0x1A3A5C), fade = RGBA(26, 58, 92, 0.3f);
        SDL_Rect segs[3] = {{(int)floorf(tx) - 4, ty0, (int)ceilf(a) + 4, th},
                            {(int)floorf(tx + a), ty0, (int)ceilf(b - a), th},
                            {(int)floorf(tx + b), ty0, (int)ceilf(t.w - b) + 6, th}};
        Col cols[3] = {fade, navy, navy};
        for (int s = 0; s < 3; s++) { clipSub(segs[s].x, segs[s].y, segs[s].w, segs[s].h); drawText(item, tx, ty, RL_MONO_BOLD, px, cols[s]); }
        restoreClip();
    }
}

static Tex& ringAlphaTex(int Dp, int bw) {
    char key[48]; snprintf(key, sizeof key, "pr|%d|%d", Dp, bw);
    if (Tex* found = texFind(key)) return *found;
    int T = Dp + 4; vector<Uint8> a((size_t)T * T); float c = T / 2.f, rMid = Dp / 2.f - bw / 2.f;
    for (int y = 0; y < T; y++) for (int x = 0; x < T; x++)
        a[(size_t)y * T + x] = (Uint8)(covOf(fabsf(hypotf(x + 0.5f - c, y + 0.5f - c) - rMid) - bw / 2.f) * 255.f + 0.5f);
    return texPut(key, makeAlphaTex(a, T, T));
}
static Tex& ringDotTex(int d) {
    char key[32]; snprintf(key, sizeof key, "pd|%d", d);
    if (Tex* found = texFind(key)) return *found;
    int T = d + 2; vector<Uint8> a((size_t)T * T); float c = T / 2.f;
    for (int y = 0; y < T; y++) for (int x = 0; x < T; x++)
        a[(size_t)y * T + x] = (Uint8)(covOf(hypotf(x + 0.5f - c, y + 0.5f - c) - d / 2.f) * 255.f + 0.5f);
    return texPut(key, makeAlphaTex(a, T, T));
}
static void drawArcPx(float cx, float cy, int Dp, int bw, float frac, Col c) {
    float al = c.a * gAlpha; if (frac <= 0.003f || al <= 0.002f) return;
    frac = min(frac, 1.f);
    Tex& rt = ringAlphaTex(Dp, bw); if (!rt.t) return;
    const float a0 = -1.5707963f, sweep = frac * 6.2831853f, Rr = Dp / 2.f + 1.5f, T = (float)rt.w, rMid = Dp / 2.f - bw / 2.f;
    int n = max(2, (int)ceilf(sweep / 0.0873f));
    SDL_FColor col{c.r / 255.f, c.g / 255.f, c.b / 255.f, al};
    static vector<SDL_Vertex> v; static vector<int> ix;
    v.clear(); ix.clear();
    v.reserve(n + 2); ix.reserve((size_t)n * 3);
    v.push_back(SDL_Vertex{{cx, cy}, col, {0.5f, 0.5f}});
    for (int i = 0; i <= n; i++) {
        float an = a0 + sweep * i / n, ca = cosf(an), sa = sinf(an);
        v.push_back(SDL_Vertex{{cx + Rr * ca, cy + Rr * sa}, col, {0.5f + Rr * ca / T, 0.5f + Rr * sa / T}});
    }
    for (int i = 0; i < n; i++) { ix.push_back(0); ix.push_back(i + 1); ix.push_back(i + 2); }
    SDL_RenderGeometry(ren, rt.t, v.data(), (int)v.size(), ix.data(), (int)ix.size());
    Tex& dt = ringDotTex(bw); if (!dt.t) return;
    SDL_SetTextureColorMod(dt.t, (Uint8)c.r, (Uint8)c.g, (Uint8)c.b);
    SDL_SetTextureAlphaMod(dt.t, (Uint8)clampf(al * 255.f + 0.5f, 0, 255));
    for (int k = 0; k < 2; k++) {
        float an = a0 + (k ? sweep : 0.f);
        SDL_FRect d{cx + rMid * cosf(an) - dt.w / 2.f, cy + rMid * sinf(an) - dt.h / 2.f, (float)dt.w, (float)dt.h};
        SDL_RenderTexture(ren, dt.t, nullptr, &d);
    }
}
static void drawTextScaled(const string& s, Role role, int px, float cx, float cy, float scale, Col c) {
    if (s.empty()) return; TM m = measureText(s, role, px); if (m.asc + m.desc == 0) return;
    float al = c.a * gAlpha; if (al <= 0.002f) return;
    float x = cx - m.w * scale / 2.f, base = cy - (m.asc + m.desc) * scale / 2.f + m.asc * scale;
    for (auto& r : splitRuns(s)) {
        if (r.deva && hbFaceFor(devaOf(role), px)) { x += hbDrawRun(devaOf(role), px, r.s, x, base, c, scale) * scale; continue; }
        TTF_Font* f = r.deva ? getFont(devaOf(role), px) : getFont(role, px); if (!f) f = getFont(role, px);
        if (!f || r.s.empty()) continue;
        TextTex& tt = textTex(f, r.s); if (!tt.t) continue;
        SDL_SetTextureColorMod(tt.t, (Uint8)clampf(c.r, 0, 255), (Uint8)clampf(c.g, 0, 255), (Uint8)clampf(c.b, 0, 255));
        SDL_SetTextureAlphaMod(tt.t, (Uint8)clampf(al * 255.f + 0.5f, 0, 255));
        SDL_FRect d{x, base - TTF_GetFontAscent(f) * scale, tt.w * scale, tt.h * scale};
        SDL_RenderTexture(ren, tt.t, nullptr, &d); x += tt.w * scale;
    }
}
static void drawProgressRing(const SM& m, float wx, float wy, float wh, float ent, Uint32 now) {
    const float rd = m.ringD, cxDp = m.ringX + rd / 2.f, cyDp = wy + wh / 2.f;
    const int Dp = (iround(D(rd)) + 1) & ~1, bw = max(3, iround(D(rd * 0.09f))), cx = iround(D(cxDp)), cy = iround(D(cyDp));
    const int G = sessGoal();
    const float target = (float)max(0, min(G, S.score - (int)S.flies.size()));
    {
        float diff = target - S.ringA;
        if (fabsf(diff) > 0.002f) S.ringA += diff * (1.f - expf(-min(gDt, 0.05f) * (diff < 0 ? 12.f : 9.f)));
        else S.ringA = target;
    }
    const float frac = clampf(S.ringA / G, 0.f, 1.f);
    const float bump = S.hitT0 ? expf(-(float)(now - S.hitT0) / 1000.f * 9.f) : 0.f;
    const float hurt = S.hurtT0 ? expf(-(float)(now - S.hurtT0) / 1000.f * 5.f) : 0.f;
    gAlpha = ent;
    blitTex(rrFull(Dp, Dp, Dp / 2.f, Dp / 2.f, Dp / 2.f, Dp / 2.f, 0, 0), cx - Dp / 2, cy - Dp / 2, Dp, Dp, RGBA(0, 0, 0, 0.045f));
    if (bump > 0.01f) drawGlow(cxDp, cyDp, rd * 0.85f, RGBA(255, 224, 102, 0.34f * bump));
    if (hurt > 0.01f) drawGlow(cxDp, cyDp, rd * 0.85f, RGBA(231, 76, 60, 0.42f * hurt));
    const float baseW = S.word ? jsRound(m.itemH * 2.1f) : m.itemH, padH = jsRound(m.itemH * 0.18f), y0 = wy + wh / 2.f;
    for (auto& f : S.flies) {
        float t = (float)((int)(now - f.t0)) / FLY_MS; if (t < 0.f || t >= 1.f) continue;
        float x0 = wx + 1 + 14 + f.idx * m.itemW - f.off0 + baseW / 2.f, u = easeInOut(t), mx = (x0 + cxDp) / 2.f, my = y0 - m.itemH * 0.30f;
        float px = (1 - u) * (1 - u) * x0 + 2 * (1 - u) * u * mx + u * u * cxDp;
        float py = (1 - u) * (1 - u) * y0 + 2 * (1 - u) * u * my + u * u * cyDp;
        float sc = lerpf(1.07f, 0.10f, powf(t, 1.7f)), w = baseW * sc, h = m.itemH * sc, rad = jsRound(m.itemH * 0.22f) * sc;
        gAlpha = ent * clampf((1.f - t) / 0.22f, 0.f, 1.f); gQuant = true;
        FRR(px - w / 2, py - h / 2, w, h, rad, HEX(0x2ecc71)); RING(px - w / 2, py - h / 2, w, h, rad, 2.f * sc, HEX(0x27ae60));
        gQuant = false;
        const string& item = S.items[f.idx]; const string shown = S.word ? item : displayToken(item);
        int tpx = S.word ? fitPx(item, RL_MONO_BOLD, PX(m.itemFont), D(baseW - 4 - 2 * padH), 0.45f) : PX(m.itemFont);
        drawTextScaled(shown, RL_MONO_BOLD, tpx, D(px), D(py), sc, HEX(0xffffff));
    }
    gAlpha = ent;
    Tex& rt = ringAlphaTex(Dp, bw);
    if (rt.t) {
        blitTex(rt, cx - rt.w / 2, cy - rt.h / 2, rt.w, rt.h, RGBA(255, 255, 255, 0.16f));
        float lt = S.lapOn ? (float)(now - S.lapT0) / 1000.f : 99.f, lf = expf(-lt * 5.f);
        Col ac = lerpCol(lerpCol(HEX(0xF1C40F), HEX(0xffffff), 0.7f * lf), HEX(0xE74C3C), hurt * 0.85f);
        drawArcPx((float)cx, (float)cy, Dp, bw, frac, ac);
        if (lt < 0.8f) {
            float e = easeOut(lt / 0.8f), d2 = rd * (1 + 0.45f * e);
            gQuant = true; gAlpha = ent * (1.f - lt / 0.8f) * 0.6f;
            RING(cxDp - d2 / 2, cyDp - d2 / 2, d2, d2, d2 / 2, 2.f, HEX(0xF1C40F));
            gQuant = false; gAlpha = ent;
        }
        char pb[16]; snprintf(pb, sizeof pb, "%d%%", (int)lroundf(100.f * S.ringA / G)); const string pct = pb;
        int cpx = fitPx(pct, RL_MONO_BOLD, PX(rd * 0.26f), (Dp - 2 * bw) * 0.80f, 0.5f);
        drawTextScaled(pct, RL_MONO_BOLD, cpx, (float)cx, (float)cy, 1.f + 0.22f * bump,
                       lerpCol(RGBA(255, 255, 255, 0.95f), HEX(0xFF8A80), hurt));
    }
    gAlpha = 1;
}

static void drawSession(Uint32 now) {
    const SM m = sessMetrics(S.word);
    const float W = surfW / dp, H = surfH / dp;
    const Col WHITE = HEX(0xffffff), GREEN = HEX(0x27AE60), RD = HEX(0xE74C3C), BL = HEX(0x2980B9), NAVY = HEX(0x1A3A5C);
    gradientV(HEX(0x27AE60), HEX(0x145A32), 0, 0, surfW, surfH);
    drawGlow(W * 0.5f, -30, 330, RGBA(255, 255, 255, 0.11f));
    drawGlow(W * 0.5f, H + 70, 420, RGBA(0, 0, 0, 0.17f));

    // Top bar
    {
        const float topRef = min(m.H, m.W);
        int fs = max(10, (int)jsRound(topRef * 0.030f)), tfs = max(11, (int)jsRound(topRef * 0.036f));
        float cLH = lineHdp("Cancel", RL_SYS_BOLD, fs), crossAdv = fs * 0.84f, sp = textWdp(" ", RL_SYS_BOLD, fs);
        float cw = 13 * 2 + crossAdv + 2 * sp + textWdp("Cancel", RL_SYS_BOLD, fs, 0.2f), ch = max(28.f, 10 + cLH);
        float cx = 14, cy = (m.topBarH - ch) / 2;
        gAlpha = isPressed(ID_CANCEL) ? 0.85f : 1.f;
        SHAD(cx, cy, cw, ch, 40, 0, 3, 7, HEX(0xE74C3C, 0.4f)); FRR(cx, cy, cw, ch, 40, RD); RING(cx, cy, cw, ch, 40, 1, RGBA(255, 255, 255, 0.28f));
        drawShape(SH_CROSS, D(cx + 13 + crossAdv * 0.12f), D(cy + ch / 2 - fs * 0.28f), D(fs * 0.56f), D(fs * 0.56f), D(fs * 0.10f), WHITE);
        drawTextDp("Cancel", cx + 13 + crossAdv + 2 * sp, cy, RL_SYS_BOLD, fs, WHITE, 0.2f, ch);
        { float hh = max(40.f, ch); addHit(ID_CANCEL, cx - 2.f, cy + (ch - hh) * 0.5f, cw + 4.f, hh); }
        gAlpha = 1;
        string tl = S.paused ? "PAUSED" : fmtTime(S.remain); float ls = S.paused ? 0.5f : 1.5f;
        float tLH = lineHdp("00:00", RL_MONO_BOLD, tfs), glyphAdv = S.paused ? tfs * 1.0f : 0, tsp = S.paused ? 2 * textWdp(" ", RL_MONO_BOLD, tfs, ls) : 0;
        float tw = textWdp(tl, RL_MONO_BOLD, tfs, ls) + glyphAdv + tsp, pw = 15 * 2 + tw, ph = max(28.f, 10 + tLH), px = W - 14 - pw, py = (m.topBarH - ph) / 2;
        {
            const bool narrowBar = W < 480.f;
            const char* gLabel = narrowBar ? "Guide" : "Finger guide";
            int gf = max(10, (int)jsRound(topRef * (narrowBar ? 0.028f : 0.026f)));
            float gLH = lineHdp(gLabel, RL_SYS_BOLD, gf), tw2 = textWdp(gLabel, RL_SYS_BOLD, gf);
            float sw = narrowBar ? 32 : 32, shh = narrowBar ? 18 : 18;
            float lPad = narrowBar ? 11.f : 14.f, lGap = narrowBar ? 6.f : 9.f, rPad = narrowBar ? 8.f : 10.f;
            float gw = lPad + tw2 + lGap + sw + rPad;
            float gh = max(30.f, max(shh + 12.f, 10 + gLH));
            float gx = (W - gw) * 0.5f;
            float minGx = cx + cw + 6.f, maxGx = px - 6.f - gw;
            if (maxGx >= minGx) gx = clampf(gx, minGx, maxGx);
            float gy = (m.topBarH - gh) / 2;
            gAlpha = isPressed(ID_GUIDE) ? 0.85f : 1.f; float gt = guideT.get(now);
            FRR(gx, gy, gw, gh, 40, RGBA(0, 0, 0, 0.20f)); RING(gx, gy, gw, gh, 40, 1, RGBA(255, 255, 255, 0.22f));
            drawTextDp(gLabel, gx + lPad, gy, RL_SYS_BOLD, gf, RGBA(255, 255, 255, 0.95f), 0, gh);
            float tx0 = gx + lPad + tw2 + lGap, ty0 = gy + (gh - shh) / 2;
            FRR(tx0, ty0, sw, shh, shh / 2, lerpCol(RGBA(255, 255, 255, 0.32f), HEX(0x2ECC71), gt));
            float kn = shh - 4; FRR(tx0 + 2 + gt * (sw - kn - 4), ty0 + 2, kn, kn, kn / 2, HEX(0xffffff));
            { float hh = max(40.f, gh); addHit(ID_GUIDE, gx - 2.f, gy + (gh - hh) * 0.5f, gw + 4.f, hh); }
            gAlpha = 1;
        }
        Col pc = S.paused ? HEX(0xe67e22) : BL;
        SHAD(px, py, pw, ph, 40, 0, 3, 7, Col{pc.r, pc.g, pc.b, 0.4f}); FRR(px, py, pw, ph, 40, pc); RING(px, py, pw, ph, 40, 1, RGBA(255, 255, 255, 0.28f));
        float tx = px + 15;
        if (S.paused) { drawShape(SH_PAUSE, D(tx + tfs * 0.1f), D(py + ph / 2 - tfs * 0.32f), D(tfs * 0.7f), D(tfs * 0.64f), 0, WHITE); tx += glyphAdv + tsp; }
        drawTextDp(tl, tx, py, RL_MONO_BOLD, tfs, WHITE, ls, ph);
    }

    // Strip + ring
    {
        float wx = m.stripX, wy = m.topBarH, ww = m.stripW, wh = m.stripH, r = 16;
        float ent = easeOut((now - S.startT) / 480.f); float dyE = (1.f - ent) * 14.f; gAlpha = ent;
        wy += dyE;
        FRR(wx, wy, ww, wh, r, RGBA(0, 0, 0, 0.045f)); RING(wx, wy, ww, wh, r, 1, RGBA(255, 255, 255, 0.10f));
        SM mm = m; S.itemWdp = mm.itemW; S.itemGapDp = mm.itemGap; S.vwDp = ww - 2; S.target = centerOff(S.ci);
        stripStep(min(gDt, 0.05f));
        float off = roundf(S.off * dp) / dp;
        int i0 = max(0, (int)floorf((off - 14) / mm.itemW) - 1);
        int i1 = min(SESSION_ITEMS - 1, (int)ceilf((off - 14 + S.vwDp) / mm.itemW) + 1);
        int cur = S.ci; float iy = wy + (wh - mm.itemH) / 2;
        const int sSlX = iround(D(wx + 1)), sSlY = iround(D(wy + 1));
        const int sSlW = max(1, iround(D(wx + 1 + ww - 2)) - sSlX);
        const int sSlH = max(1, iround(D(wy + 1 + wh - 2)) - sSlY);
        bool stripAnim = (ent < 0.999f)
            || (S.wrongT0 && now - S.wrongT0 < 400)
            || (S.prevCi >= 0 && now - S.scaleT0 < 1200)
            || (S.rippleIdx >= 0 && now - S.rippleT0 < 420)
            || !S.flies.empty()
            || fabsf(S.vel) > 0.05f || fabsf(S.off - S.target) > 0.05f;
        uint64_t stripSig = 1469598103934665603ULL;
        auto mixStrip = [&](uint64_t v) { stripSig ^= v; stripSig *= 1099511628211ULL; };
        mixStrip(S.startT); mixStrip(S.word ? 1 : 0); mixStrip(S.hi ? 1 : 0);
        mixStrip((uint64_t)(S.ci + 1)); mixStrip((uint64_t)(S.wci + 1)); mixStrip((uint64_t)(S.prevCi + 2));
        mixStrip((uint64_t)(int64_t)iround(D(off)));
        mixStrip((uint64_t)sSlW); mixStrip((uint64_t)sSlH);
        mixStrip((uint64_t)iround(dp * 1000.f)); mixStrip((uint64_t)iround(ent * 255.f));
        mixStrip((uint64_t)iround(D(mm.itemH))); mixStrip((uint64_t)iround(D(mm.itemW)));
        mixStrip((uint64_t)(i0 + 1)); mixStrip((uint64_t)(i1 + 1));
        for (int i = i0; i <= i1; i++) {
            if (S.flash[i] != 0) stripAnim = true;
            mixStrip(((uint64_t)(uint8_t)S.status[i] << 8) | (uint64_t)(uint8_t)S.flash[i]);
        }
        const bool reuseStripLayer = !stripAnim && clipLayerTex && clipLayerRen == ren &&
                                     clipLayerOwner == 2 && clipLayerSig == stripSig &&
                                     sSlW <= clipLayerW && sSlH <= clipLayerH;
        if (reuseStripLayer) {
            compositeClipLayerRounded(sSlX, sSlY, sSlW, sSlH, D(r - 1.f), 1.f);
        } else {
            SDL_Texture* sPrevT = nullptr; bool sHadC = false; SDL_Rect sOldC{0, 0, 0, 0};
            int slX = 0, slY = 0, slW = 0, slH = 0;
            bool usingStripLayer = beginClipLayer(wx + 1, wy + 1, ww - 2, wh - 2, sPrevT, sHadC, sOldC, slX, slY, slW, slH);
            float sox = usingStripLayer ? (wx + 1) : 0.f;
            float soy = usingStripLayer ? (wy + 1) : 0.f;
            if (!usingStripLayer) setClipPx(SDL_Rect{iround(D(wx + 1)), iround(D(wy + 1)), iround(D(ww - 2)), iround(D(wh - 2))});
            auto itemAt = [&](int i) {
                for (auto& f : S.flies) if (f.idx == i) return;
                float ix = wx + 1 + 14 + i * mm.itemW - off;
                float cx = ix + mm.itemW / 2 - wx - ww / 2, ed = min(1.f, max(0.f, (ww / 2 - fabsf(cx) - 8) / 38.f));
                gAlpha = ent * (0.30f + 0.70f * ed * ed * (3 - 2 * ed));
                drawStripItem(mm, i, ix - sox, iy - soy, now); gAlpha = ent;
            };
            for (int i = i0; i <= i1; i++) { if (i == cur || i == S.prevCi) continue; itemAt(i); }
            if (S.prevCi >= i0 && S.prevCi <= i1 && S.prevCi != cur) itemAt(S.prevCi);
            if (cur >= i0 && cur <= i1) itemAt(cur);
            if (S.rippleIdx >= 0 && now - S.rippleT0 < 420) {
                float rt = (now - S.rippleT0) / 420.f, e2 = easeOut(rt);
                float ix = wx + 1 + 14 + S.rippleIdx * mm.itemW - off;
                float bw = (S.word ? jsRound(mm.itemH * 2.1f) : mm.itemH), g2 = bw * (1 + 0.55f * e2), h2 = mm.itemH * (1 + 0.55f * e2);
                gAlpha = ent * (1.f - rt) * 0.55f;
                RING((ix - sox) + bw / 2 - g2 / 2, (iy - soy) + mm.itemH / 2 - h2 / 2, g2, h2, jsRound(mm.itemH * 0.22f) * (1 + 0.55f * e2), 2.f, HEX(0x2ecc71));
                gAlpha = ent;
            }
            if (usingStripLayer) {
                endClipLayerRounded(sPrevT, sHadC, sOldC, slX, slY, slW, slH, D(r - 1.f), 1.f);
                clipLayerOwner = stripAnim ? 0 : 2;
                clipLayerSig = stripSig;
            } else {
                clearClip();
                clipLayerOwner = 0;
                // Sample exact background gradient + radial glows at each corner instead of flat GREEN.
                auto bgCornerAt = [&](float pxDp, float pyDp) -> Col {
                    float t = surfH > 1 ? clampf(D(pyDp) / (float)(surfH - 1), 0.f, 1.f) : 0.f;
                    Col c = lerpCol(HEX(0x27AE60), HEX(0x145A32), t);
                    auto blendGlow = [&](float gx, float gy, float rad, Col gc) {
                        float d = hypotf((pxDp - gx) / rad, (pyDp - gy) / rad);
                        float v = clampf(1.f - d, 0.f, 1.f);
                        float a = v * v * (3.f - 2.f * v) * gc.a;
                        c.r = lerpf(c.r, gc.r, a); c.g = lerpf(c.g, gc.g, a); c.b = lerpf(c.b, gc.b, a);
                    };
                    blendGlow(W * 0.5f, -30.f, 330.f, RGBA(255, 255, 255, 0.11f));
                    blendGlow(W * 0.5f, H + 70.f, 420.f, RGBA(0, 0, 0, 0.17f));
                    c.a = 1.f;
                    return c;
                };
                gAlpha = 1.f;
                invRR(D(wx + 1), D(wy + 1), D(ww - 2), D(wh - 2), D(r - 1),
                      bgCornerAt(wx + 1, wy + 1), bgCornerAt(wx + ww - 1, wy + 1),
                      bgCornerAt(wx + 1, wy + wh - 1), bgCornerAt(wx + ww - 1, wy + wh - 1));
            }
        }
        gAlpha = ent; RING(wx, wy, ww, wh, r, 1, RGBA(255, 255, 255, 0.10f)); gAlpha = 1;
        drawProgressRing(m, wx, wy, wh, ent, now);
    }

    // Keyboard + hands
    {
        guideT.dur = 420; guideT.set(fingerGuide ? 1.f : 0.f, now);
        float g = guideT.get(now); bool animG = (g != guideT.to);
        const bool stacked = isStackedGuide();
        float aTop = m.topBarH + m.stripH + m.gapV, aBot = H - m.bottomM;
        float availH = max(80.f, aBot - aTop);
        float handW = guideHandW(W, availH, m.kbH), visW = (HG_EXT_R - HG_EXT_L) / HG_W * handW;
        float gap = guideGap(W);
        float kwFull = W - 2 * m.kbSideM;
        float kwSmall = stacked ? kwFull : max(120.f, W - 2 * (m.kbSideM + visW + gap));
        float s = stacked ? 1.f : lerpf(1.f, kwSmall / kwFull, g);
        int gs = fingerGuide ? 1 : 0; KbGeom GT = kbGeom(m, W, visW, gs);
        float kbH = m.kbH * s, kw = kwFull * s, kx = (W - kw) / 2;
        float handH = HG_H * (handW / HG_W);
        float yFull = stacked ? (aTop + (availH - kbH) * 0.5f) : (H - m.bottomM - m.kbH);
        float yMid = stacked ? (aTop + max(0.f, (availH - (kbH + 14.f + handH)) * 0.5f))
                             : (aTop + (availH - kbH) / 2.f);
        float ky = lerpf(yFull, yMid, g);
        drawHands(kx, kw, ky, kbH, handW, g, now, stacked, ky + kbH + 14.f, W);
        SDL_Texture* kt = kbTexture(GT, gs, now);
        if (kt) {
            int tw = KBS[gs].w, th = KBS[gs].h;
            SDL_Rect d{iround(D(kx)), iround(D(ky)), iround(D(kx + kw)) - iround(D(kx)), iround(D(ky + kbH)) - iround(D(ky))};
            if (!animG) { d.x += (d.w - tw) / 2; d.y += (d.h - th) / 2; d.w = tw; d.h = th; }
            SDL_SetTextureColorMod(kt, 255, 255, 255); SDL_SetTextureAlphaMod(kt, 255);
            rcCopy(ren, kt, nullptr, &d);
        }
    }

    // Result screen
    if (S.showDone) {
        float p = clampf((now - S.doneAt) / 250.f, 0, 1); gAlpha = p;
        const int G = sessGoal(), tot = S.correctCnt + S.wrongCnt, acc = tot ? (int)lroundf(100.f * S.correctCnt / tot) : 100;
        const int pct = (int)lroundf(100.f * clampf((float)S.score / G, 0.f, 1.f)); const bool ok = S.goalHit;
        if (!S.statsDone) {
            S.statsDone = true;
            double elSec = (S.startT > 0 && S.doneAt >= S.startT)
                ? clampf((float)(S.doneAt - S.startT) / 1000.f, 1.f, (float)SESSION_SECONDS)
                : 1.0;
            TypingBackend::recordLearnPractice(S.hi, elSec, S.correctCnt, S.wrongCnt, S.heatGrid);
        }
        const string title = ok ? "Target completed!" : "Time's up!";
        const string sub = std::to_string(S.ci) + (S.word ? " words" : " letters") + " typed   \xE2\x80\xA2   target " +
                           std::to_string(G) + "   \xE2\x80\xA2   progress " + std::to_string(pct) + "%";
        FRECT(0, 0, W, H, RGBA(0, 0, 0, 0.8f)); addHit(ID_BLOCK, 0, 0, W, H);
        // Use side-by-side layout on short 4:3 landscape tablets so heatmap rows stay tall and readable.
        const bool narrowModal = (W < 560.f && H >= 440.f) || (W < 460.f);
        const float cw = min(0.94f * W, narrowModal ? 480.f : 720.f);
        const float chh = min(0.94f * H, narrowModal ? 460.f : 364.f), cx = (W - cw) / 2;
        const float cy = (H - chh) / 2 + (1 - easeOut(p)) * 16, pad = 16, bH = 40;
        if (ok) {
            float t = (now - S.doneAt) / 1000.f;
            if (t < 3.4f) {
                static const unsigned pal[6] = {0xF1C40F, 0xE74C3C, 0x3498DB, 0x2ECC71, 0xE91E63, 0x9B59B6};
                static vector<SDL_Vertex> cVerts;
                static vector<int> cIdx;
                cVerts.clear(); cIdx.clear();
                cVerts.reserve(90 * 4); cIdx.reserve(90 * 6);
                const float fadeA = clampf((3.4f - t) / 0.7f, 0, 1) * p;
                for (int i = 0; i < 90; i++) {
                    auto rn = [&](int k) { float v = sinf((i + 1) * 12.9898f + k * 78.233f) * 43758.5453f; return v - floorf(v); };
                    float x = rn(1) * W + sinf(t * (2.f + rn(2) * 3.f) + rn(3) * 6.f) * 16.f;
                    float y = -16 + t * (150.f + rn(4) * 200.f) * (0.7f + 0.3f * t), sz = 5 + rn(5) * 5;
                    if (y > H + 10) continue;
                    float sh = sz * (0.5f + rn(6) * 0.5f);
                    unsigned hx = pal[i % 6];
                    SDL_FColor col{((hx >> 16) & 255) / 255.f, ((hx >> 8) & 255) / 255.f, (hx & 255) / 255.f, fadeA};
                    float x0 = D(x), y0 = D(y), x1 = D(x + sz), y1 = D(y + sh);
                    int base = (int)cVerts.size();
                    cVerts.push_back({{x0, y0}, col, {0.f, 0.f}});
                    cVerts.push_back({{x1, y0}, col, {0.f, 0.f}});
                    cVerts.push_back({{x1, y1}, col, {0.f, 0.f}});
                    cVerts.push_back({{x0, y1}, col, {0.f, 0.f}});
                    cIdx.push_back(base); cIdx.push_back(base + 1); cIdx.push_back(base + 2);
                    cIdx.push_back(base); cIdx.push_back(base + 2); cIdx.push_back(base + 3);
                }
                if (!cVerts.empty()) {
                    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                    SDL_RenderGeometry(ren, nullptr, cVerts.data(), (int)cVerts.size(), cIdx.data(), (int)cIdx.size());
                }
            }
        }
        FRR(cx, cy, cw, chh, 26, WHITE);
        const float tLH = lineHdp(title, RL_SYS_BOLD, 20), sLH = lineHdp(sub, RL_SYS, 12);
        float y = cy + 14;
        drawTextCenterDp(title, cx + cw / 2, y, tLH, RL_SYS_BOLD, 20, ok ? GREEN : HEX(0x2C3E50)); y += tLH + 2;
        drawTextCenterDp(sub, cx + cw / 2, y, sLH, RL_SYS, 12, HEX(0x666666)); y += sLH + 10;
        const float btnY = cy + chh - pad - bH, bodyY = y, bodyH = btnY - 10 - bodyY;
        const float lw = narrowModal ? (cw - 2 * pad) : min(220.f, max(168.f, cw * 0.32f));
        const float statsX = cx + pad, statsY = bodyY, statsW = cw - 2 * pad, statsH = narrowModal ? 68.f : bodyH;
        const float rx = narrowModal ? (cx + pad) : (cx + pad * 2 + lw);
        const float rw = narrowModal ? (cw - 2 * pad) : (cx + cw - pad - rx);
        const float hy0 = narrowModal ? (bodyY + statsH + 8.f) : bodyY;
        const float hh = narrowModal ? (bodyH - statsH - 8.f) : bodyH;
        {
            struct St { string v, l; Col c; } st[4] = {
                {std::to_string(tot), "TOTAL TYPED", HEX(0x1A3A5C)},
                {std::to_string(S.correctCnt), "CORRECT", HEX(0x27AE60)},
                {std::to_string(S.wrongCnt), "WRONG", HEX(0xE74C3C)},
                {std::to_string(acc) + "%", "ACCURACY", HEX(0x2471A3)}
            };
            if (narrowModal) {
                const float tg = 6, tw = (statsW - 3 * tg) / 4, th = statsH;
                const float vsp = min(22.f, th * 0.36f);
                for (int i = 0; i < 4; i++) {
                    float tx = statsX + i * (tw + tg), ty = statsY;
                    FRR(tx, ty, tw, th, 12, HEX(0xF3F6F9));
                    drawTextCenterDp(st[i].v, tx + tw / 2, ty + th * 0.08f, th * 0.48f, RL_SYS_BOLD, vsp, st[i].c);
                    int lpx = fitPx(st[i].l, RL_SYS_BOLD, PX(10.f), D(max(20.f, tw - 6.f)), 0.78f);
                    TM lm = measureText(st[i].l, RL_SYS_BOLD, lpx);
                    drawText(st[i].l, D(tx + tw / 2) - lm.w * 0.5f, D(ty + th * 0.73f) - (lm.asc + lm.desc) * 0.5f, RL_SYS_BOLD, lpx, HEX(0x7F8C8D));
                }
            } else {
                const float tg = 8, tw = (lw - tg) / 2, th = (bodyH - tg) / 2, vsp = min(26.f, th * 0.32f);
                for (int i = 0; i < 4; i++) {
                    float tx = cx + pad + (i % 2) * (tw + tg), ty = bodyY + (i / 2) * (th + tg);
                    FRR(tx, ty, tw, th, 14, HEX(0xF3F6F9));
                    drawTextCenterDp(st[i].v, tx + tw / 2, ty + th * 0.14f, th * 0.50f, RL_SYS_BOLD, vsp, st[i].c);
                    int lpx = fitPx(st[i].l, RL_SYS_BOLD, PX(10.f), D(max(20.f, tw - 6.f)), 0.78f);
                    TM lm = measureText(st[i].l, RL_SYS_BOLD, lpx);
                    drawText(st[i].l, D(tx + tw / 2) - lm.w * 0.5f, D(ty + th * 0.77f) - (lm.asc + lm.desc) * 0.5f, RL_SYS_BOLD, lpx, HEX(0x7F8C8D));
                }
            }
        }
        {
            const int langIdx = S.hi ? 1 : 0;
            const int shIdx = S.heatShift ? 1 : 0;
            FRR(rx, hy0, rw, hh, 14, HEX(0x0B101E));
            RING(rx, hy0, rw, hh, 14, 1.2f, HEX(0x334155));

            const float sbw = 58.f, sbh = 24.f, sbx = rx + rw - 10.f - sbw, sby = hy0 + 6.f;
            {
                const char* dTitle = KeymapHeatmap::deckTitle(langIdx, shIdx);
                float titleMaxW = max(40.f, sbx - (rx + 12.f) - 8.f);
                int tpx = fitPx(dTitle, RL_SYS_BOLD, PX(11.f), D(titleMaxW), 0.75f);
                TM tm = measureText(dTitle, RL_SYS_BOLD, tpx);
                drawText(dTitle, D(rx + 12.f), D(sby + sbh * 0.5f) - (tm.asc + tm.desc) * 0.5f, RL_SYS_BOLD, tpx, HEX(0xF1F5F9));
            }
            {
                FRR(sbx, sby, sbw, sbh, sbh * 0.5f, S.heatShift ? HEX(0x25637A) : HEX(0x151C2C));
                RING(sbx, sby, sbw, sbh, sbh * 0.5f, 1.f, S.heatShift ? HEX(0x7DD3FC) : HEX(0x334155));
                drawTextCenterDp("SHIFT", sbx + sbw * 0.5f, sby, sbh, RL_SYS_BOLD, 11.2f, S.heatShift ? HEX(0xE0F2FE) : HEX(0xE2E8F0));
                addHit(ID_HEAT_SHIFT, sbx - 4.f, sby - 8.f, sbw + 8.f, 40.f);
            }

            // Clip heatmap interior so narrow panels never spill keys, inspector text, or legend outside the card.
            clipSub(iround(D(rx + 4.f)), iround(D(hy0 + 30.f)), max(1, iround(D(rw - 8.f))), max(1, iround(D(hh - 32.f))));

            // Key telemetry inspector strip (matches HUD Keymap Deck)
            const float inspY = hy0 + 34.f, inspH = 24.f;
            FRR(rx + 10.f, inspY, rw - 20.f, inspH, 6, HEX(0x070B1A));
            RING(rx + 10.f, inspY, rw - 20.f, inspH, 6, 1.f, RGBA(255, 255, 255, 0.12f));
            {
                const auto& rSpec = KeymapHeatmap::rowLayout(langIdx, shIdx, S.inspR);
                int c = min(S.inspC, max(0, (int)rSpec.size() - 1));
                const auto& ik = rSpec[(size_t)c];
                const auto& ks = S.heatGrid[shIdx].at(S.inspR, c);
                KeymapHeatmap::HeatPalette hp = KeymapHeatmap::heatColors(ik.special, ks.hasData(), ks.acc());
                float bdw = max(24.f, textWdp(ik.label, RL_SYS_BOLD, 11.f) + 12.f);
                FRR(rx + 15.f, inspY + 3.f, bdw, 18.f, 4, HEX(hp.fill));
                RING(rx + 15.f, inspY + 3.f, bdw, 18.f, 4, 1.f, HEX(hp.border));
                drawTextCenterDp(ik.label, rx + 15.f + bdw * 0.5f, inspY + 3.f, 18.f, RL_SYS_BOLD, 11.f, HEX(hp.text));

                const float msgLeft = rx + 15.f + bdw + 8.f;
                const float msgRight = rx + rw - 14.f;
                const float msgAvail = max(0.f, msgRight - msgLeft);
                if (msgAvail > 12.f) {
                    string mStr = ks.hasData()
                        ? ("Hits: " + std::to_string(ks.hits) + "  |  Acc: " + std::to_string(ks.acc()) + "%  |  Miss: " + std::to_string(ks.errPct()) + "%")
                        : "Untyped key  |  Tap any key";
                    if (textWdp(mStr, RL_SYS_BOLD, 11.f) > msgAvail) {
                        mStr = ks.hasData()
                            ? ("H:" + std::to_string(ks.hits) + "  A:" + std::to_string(ks.acc()) + "%  M:" + std::to_string(ks.errPct()) + "%")
                            : "Tap any key";
                    }
                    int mpx = fitPx(mStr, RL_SYS_BOLD, PX(10.f), D(msgAvail), 0.78f);
                    TM mm = measureText(mStr, RL_SYS_BOLD, mpx);
                    clipSub(iround(D(msgLeft)), iround(D(inspY)), max(1, iround(D(msgAvail))), max(1, iround(D(inspH))));
                    drawText(mStr, D(msgRight) - mm.w, D(inspY + inspH * 0.5f) - (mm.asc + mm.desc) * 0.5f, RL_SYS_BOLD, mpx, HEX(0xB6B9E6));
                    restoreClip();
                    clipSub(iround(D(rx + 4.f)), iround(D(hy0 + 30.f)), max(1, iround(D(rw - 8.f))), max(1, iround(D(hh - 32.f))));
                }
            }

            // Compute legend layout first so keyboard height reserves exact room (1 or 2 rows at 10dp).
            const auto& lg = KeymapHeatmap::legendItems();
            const float baseFs = 10.f, baseGap = 10.f, baseDot = 6.f;
            const float legAvail = max(40.f, rw - 16.f);
            auto legRowW = [&](size_t a, size_t b, float fs, float gap2, float dot) {
                float w = 0.f;
                for (size_t i = a; i < b; i++) {
                    w += dot * 1.5f + textWdp(lg[i].label, RL_SYS_BOLD, fs);
                    if (i + 1 < b) w += gap2;
                }
                return w;
            };
            const bool twoLegRows = (legRowW(0, lg.size(), baseFs, baseGap, baseDot) > legAvail && lg.size() >= 2);
            const size_t legSplit = twoLegRows ? (lg.size() + 1) / 2 : lg.size();
            const float legRowH = max(13.f, lineHdp("A", RL_SYS_BOLD, baseFs));
            const float legendH = twoLegRows ? (2.f * legRowH + 8.f) : (legRowH + 6.f);

            const float kx0 = rx + 10.f, kw0 = rw - 20.f, ky0 = inspY + inspH + 5.f;
            const float kh0 = max(40.f, hy0 + hh - ky0 - legendH - 4.f), gap = 2.5f;
            const float rowH = min((kh0 - 3 * gap) / 4.f, 34.f), kbTotal = 4 * rowH + 3 * gap;
            const float kyS = ky0 + max(0.f, (kh0 - kbTotal) / 2.f);
            for (int ri = 0; ri < KeymapHeatmap::NUM_ROWS; ++ri) {
                const auto& row = KeymapHeatmap::rowLayout(langIdx, shIdx, ri);
                float sum = 0.f;
                for (const auto& k : row) sum += KeymapHeatmap::WIDE_FLEX[k.wide];
                const float freeW = kw0 - gap * (float)(row.size() - 1);
                float kx = kx0;
                const float ky = kyS + ri * (rowH + gap);
                for (size_t ki = 0; ki < row.size(); ++ki) {
                    const auto& k = row[ki];
                    const float kwid = freeW * KeymapHeatmap::WIDE_FLEX[k.wide] / max(1.f, sum);
                    const auto& ks = S.heatGrid[shIdx].at(ri, (int)ki);
                    KeymapHeatmap::HeatPalette hp = KeymapHeatmap::heatColors(k.special, ks.hasData(), ks.acc());
                    Col face = HEX(hp.fill), txt = HEX(hp.text), brd = lerpCol(face, WHITE, 0.10f);
                    if (k.shift && S.heatShift) { face = HEX(0x25637A); brd = lerpCol(face, WHITE, 0.15f); txt = HEX(0xE0F2FE); }

                    float faceH = max(6.f, rowH - 2.f);
                    FRR(kx, ky + 2.f, kwid, faceH, 4.5f, HEX(0x03040C));
                    FRR(kx, ky, kwid, faceH, 4.5f, brd);
                    FRR(kx + 1.f, ky + 1.f, max(2.f, kwid - 2.f), max(2.f, faceH - 2.f), 3.6f, face);

                    bool hiLbl = S.hi && !k.special && !k.shift && !k.label.empty();
                    float startSp = (k.special || k.shift) ? min(10.f, faceH * 0.44f) : min(hiLbl ? 13.f : 10.5f, faceH * (hiLbl ? 0.54f : 0.46f));
                    int kpx = fitPx(k.label, RL_SYS_BOLD, max(1, PX(startSp)), D(max(3.f, kwid - 3.f)), 0.55f);
                    TM km = measureText(k.label, RL_SYS_BOLD, kpx);
                    drawText(k.label, D(kx + kwid * 0.5f) - km.w * 0.5f, D(ky + faceH * 0.5f) - (km.asc + km.desc) * 0.5f, RL_SYS_BOLD, kpx, txt);
                    if (k.homing) FRR(kx + kwid * 0.5f - 4.f, ky + faceH - 4.f, 8.f, 1.5f, 0.8f, txt);
                    addHit(ID_HEAT_KEY + ri * 20 + (int)ki, kx, ky, kwid, rowH);
                    kx += kwid + gap;
                }
            }
            {   // Exact HUD 5-tier legend dots (10dp base, wrapped to 2 rows on narrow panels)
                auto drawLegRow = [&](size_t a, size_t b, float ly) {
                    float tot = legRowW(a, b, baseFs, baseGap, baseDot);
                    float k = min(1.f, legAvail / max(1.f, tot));
                    float fs = max(8.f, baseFs * k), gap2 = baseGap * k, dot = max(4.f, baseDot * k);
                    float rwActual = legRowW(a, b, fs, gap2, dot);
                    float lx = rx + (rw - rwActual) * 0.5f;
                    for (size_t i = a; i < b; i++) {
                        FRR(lx, ly + (legRowH - dot) * 0.5f, dot, dot, dot * 0.5f, HEX(lg[i].dotRgb));
                        lx += dot * 1.5f;
                        drawTextDp(lg[i].label, lx, ly, RL_SYS_BOLD, fs, HEX(0xB6B9E6), 0, legRowH);
                        lx += textWdp(lg[i].label, RL_SYS_BOLD, fs) + gap2;
                    }
                };
                if (!twoLegRows) {
                    drawLegRow(0, lg.size(), hy0 + hh - legRowH - 4.f);
                } else {
                    float ly0 = hy0 + hh - 2.f * legRowH - 6.f;
                    drawLegRow(0, legSplit, ly0);
                    drawLegRow(legSplit, lg.size(), ly0 + legRowH + 2.f);
                }
            }
            restoreClip();
        }
        gAlpha = p * (isPressed(ID_DONE) ? 0.85f : 1.f);
        {
            const float bw = min(cw - 2 * pad, 220.f), bx = cx + (cw - bw) / 2;
            FRR(bx, btnY, bw, bH, 50, NAVY);
            drawTextCenterDp("Back to Chapters", cx + cw / 2, btnY, bH, RL_SYS_BOLD, 14, WHITE);
            addHit(ID_DONE, bx, btnY, bw, bH);
        }
        gAlpha = 1;
    }
}

// Frame orchestration inside HUD target or fullscreen
static void sessionPrepare(Uint32 now) {
    const SM m = sessMetrics(S.word); const float W = surfW / dp, H = surfH / dp;
    float availH = max(80.f, (H - m.bottomM) - (m.topBarH + m.stripH + m.gapV));
    float handW = guideHandW(W, availH, m.kbH), visW = (HG_EXT_R - HG_EXT_L) / HG_W * handW;
    int gs = fingerGuide ? 1 : 0;
    kbTexture(kbGeom(m, W, visW, gs), gs, now);
}

static void renderEmbeddedFrame(int outW, int outH, Uint32 now) {
    gFrameGen++;
    trimFrameCaches();
    winPxW = max(64, outW); winPxH = max(64, outH);
    const int iw = winPxW, ih = winPxH;
    surfW = iw; surfH = ih; uiShortPx = min(iw, ih); uiLongPx = max(iw, ih);
    if (screen == SCR_MENU) {
        // Ergonomic dp scaling both in landscape embedded panel and tall portrait screens
        dp = (iw > ih) ? max(0.86f, (float)uiShortPx / 480.f) : ((float)uiShortPx / REF_SHORT_DP);
    } else {
        dp = (float)uiShortPx / REF_SHORT_DP;
    }

    if (screen == SCR_SESSION) sessionPrepare(now);
    hits.clear(); vpValid = false;
    SDL_SetRenderClipRect(ren, nullptr);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren, 20, 90, 50, 255);
    SDL_RenderClear(ren);
    if (screen == SCR_MENU) { stepMenuAnims(now); drawMenu(now); }
    else drawSession(now);
    {
        float fp = screenFade.get(now);
        if (fp < 0.999f) { gAlpha = 1; FRECT(0, 0, surfW / dp, surfH / dp, HEX(0x27AE60, 1.f - fp)); }
    }
}

// Input mapping
static void toLogical(int wx, int wy, int& lx, int& ly) {
    lx = wx; ly = wy;
}
static int hitAt(int x, int y) {
    for (int i = (int)hits.size() - 1; i >= 0; i--) {
        const Hit& h = hits[i];
        if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) return h.id;
    }
    return ID_NONE;
}
static void handleStart(Uint32 now) {
    if (modeWord) {
        bool any = false;
        for (auto& s : (hindi ? HI_WORD_SETS : EN_WORD_SETS)) if (checkedSets.count(s.id)) any = true;
        if (!any) { noticeMsg = "Please select at least one row to practice."; noticeUntil = now + 2400; return; }
    }
    startSession(now);
}
static void saveLearnPrefs() {
    AppPrefs::update([](AppPrefs::State& p) {
        p.learnWordMode = modeWord;
        p.learnHindi = hindi;
        p.learnChapter = selChapter;
        p.learnFingerGuide = fingerGuide;
        p.learnWordSetsSaved = true;
        p.learnCheckedSets.assign(checkedSets.begin(), checkedSets.end());
    });
}

static void onTap(int id, Uint32 now) {
    if (id >= ID_HEAT_KEY) {
        int r = (id - ID_HEAT_KEY) / 20, c = (id - ID_HEAT_KEY) % 20;
        if (r >= 0 && r < KeymapHeatmap::NUM_ROWS) {
            const auto& row = KeymapHeatmap::rowLayout(S.hi ? 1 : 0, S.heatShift ? 1 : 0, r);
            if (c >= 0 && c < (int)row.size() && row[(size_t)c].shift) {
                S.heatShift = !S.heatShift;
            } else {
                S.inspR = r; S.inspC = c;
            }
        }
        return;
    }
    if (id >= ID_TILE) {
        const auto& ws = hindi ? HI_WORD_SETS : EN_WORD_SETS;
        size_t i = id - ID_TILE;
        if (i < ws.size()) {
            string k = ws[i].id;
            if (checkedSets.count(k)) checkedSets.erase(k); else checkedSets.insert(k);
            saveLearnPrefs();
        }
        return;
    }
    if (id >= ID_TUT) {
        size_t i = id - ID_TUT;
        const auto& c = hindi ? HI_CHAPTERS : EN_CHAPTERS;
        if (i < c.size()) { tutorialVideoId = c[i].video; tutOpenAt = now; }
        return;
    }
    if (id >= ID_CHAPTER) { selChapter = id - ID_CHAPTER; saveLearnPrefs(); return; }
    switch (id) {
        case ID_BACK: Embed::close(); break;
        case ID_TOG_CHAR: if (modeWord) { modeWord = false; replayContent(now); saveLearnPrefs(); } break;
        case ID_TOG_WORD: if (!modeWord) { modeWord = true; replayContent(now); saveLearnPrefs(); } break;
        case ID_LANG_EN: if (hindi) { hindi = false; selChapter = 0; replayContent(now); saveLearnPrefs(); } break;
        case ID_LANG_HI: if (!hindi) { hindi = true; selChapter = 0; replayContent(now); saveLearnPrefs(); } break;
        case ID_START: handleStart(now); break;
        case ID_YT: if (!tutorialVideoId.empty()) openYouTube(tutorialVideoId); break;
        case ID_CLOSE: tutorialVideoId.clear(); break;
        case ID_CANCEL: case ID_DONE: quitSession(); break;
        case ID_HEAT_SHIFT: S.heatShift = !S.heatShift; break;
        case ID_GUIDE: fingerGuide = !fingerGuide; saveLearnPrefs(); break;
        default: break;
    }
}

static vector<pair<Uint32, float>> scrollSamples;
static float dragTarget = 0;
static bool dragging = false, downInVp = false;
static int downX = 0, downY = 0;
static float dragStartScroll = 0;
static Uint32 lastMoveT = 0;

static void onDown(int wx, int wy, Uint32 now) {
    int x, y; toLogical(wx, wy, x, y); (void)now;
    pressedId = hitAt(x, y); pressActive = pressedId != ID_NONE;
    dragging = false; downX = x; downY = y; dragStartScroll = scrollY; dragTarget = scrollY;
    scrollVel = 0; lastMoveT = ticksMs(); scrollSamples.clear();
    downInVp = screen == SCR_MENU && tutorialVideoId.empty() && vpValid &&
               x >= vpPx.x && x < vpPx.x + vpPx.w && y >= vpPx.y && y < vpPx.y + vpPx.h;
}
static void onMove(int wx, int wy) {
    int x, y; toLogical(wx, wy, x, y);
    if (!downInVp) { if (pressActive && hitAt(x, y) != pressedId) pressActive = false; return; }
    if (!dragging && fabsf((float)(y - downY)) > D(8)) { dragging = true; pressActive = false; }
    if (dragging) {
        float dyDp = (y - downY) / dp, raw = dragStartScroll - dyDp;
        if (raw < 0) raw *= 0.45f;
        else if (raw > gMaxScroll) raw = gMaxScroll + (raw - gMaxScroll) * 0.45f;
        dragTarget = raw; Uint32 t = ticksMs(); lastMoveT = t;
        scrollSamples.push_back({t, dragTarget});
        while (scrollSamples.size() > 2 && t - scrollSamples.front().first > 120) scrollSamples.erase(scrollSamples.begin());
    }
}
static void onUp(int wx, int wy, Uint32 now) {
    int x, y; toLogical(wx, wy, x, y);
    if (dragging) {
        dragging = false; pressActive = false; scrollVel = 0;
        if (ticksMs() - lastMoveT <= 80 && scrollSamples.size() >= 2) {
            auto& a = scrollSamples.front(); auto& b = scrollSamples.back();
            float dt = max(1u, b.first - a.first) / 1000.f;
            scrollVel = clampf((b.second - a.second) / dt, -6000.f, 6000.f);
        }
        scrollSamples.clear(); return;
    }
    int id = hitAt(x, y); bool fire = pressActive && id == pressedId && id != ID_NONE;
    pressActive = false; pressedId = ID_NONE;
    if (fire) onTap(id, now);
}
static void stepScroll(float dt) {
    if (screen != SCR_MENU) return;
    if (dragging) { scrollY += (dragTarget - scrollY) * (1.f - expf(-dt * 42.f)); return; }
    float mx = gMaxScroll; bool out = scrollY < 0 || scrollY > mx;
    if (out) {
        float tgt = scrollY < 0 ? 0.f : mx;
        if (fabsf(scrollVel) > 8.f) { scrollY += scrollVel * dt; scrollVel *= powf(0.0008f, dt); }
        scrollY += (tgt - scrollY) * min(1.f, dt * 11.f);
        if (fabsf(scrollY - tgt) < 0.25f) { scrollY = tgt; scrollVel = 0; }
        return;
    }
    if (fabsf(scrollVel) > 8.f) { scrollY += scrollVel * dt; scrollVel *= powf(0.10f, dt); }
    else scrollVel = 0;
}
static void handleKeyDown(const SDL_KeyboardEvent& k, Uint32 now) {
    SDL_Keycode c = k.key;
    if (c == SDLK_ESCAPE || c == SDLK_AC_BACK) {
        if (screen == SCR_SESSION) quitSession();
        else if (!tutorialVideoId.empty()) tutorialVideoId.clear();
        else Embed::close();
        return;
    }
    if (screen != SCR_SESSION || S.showDone) return;
    if (c == SDLK_BACKSPACE) handleBackspace();
    else if (c == SDLK_LSHIFT || c == SDLK_RSHIFT) {
        kbUpdate(S.pActive, true, "");
        S.shiftSide = (c == SDLK_LSHIFT) ? 0 : 1;
    }
    (void)now;
}
static void handleText(const char* text, Uint32 now) {
    if (screen != SCR_SESSION || S.showDone || !text) return;
    vector<uint32_t> cps = utf8Decode(text);
    int pos = 0, n = (int)cps.size();
    while (pos < n) {
        if (cps[pos] < 32) { pos++; continue; }
        bool tm = S.hi && (!S.word || (S.ci < (int)S.tokMode.size() && S.tokMode[S.ci] != 0));
        int len = HindiKeymap::tokenLenAt(cps, pos, tm);
        if (len <= 0) len = 1;
        string tok;
        for (int i = 0; i < len && pos + i < n; i++) tok += utf8Encode(cps[pos + i]);
        processChar(tok, now);
        pos += len;
        if (S.showDone) break;
    }
}

namespace Embed {

static bool sFingerActive = false;
static SDL_FingerID sActiveFinger = 0;

void setUserName(const std::string& name) {
    if (!name.empty()) gUserName = name;
}

void open(SDL_Window* w, SDL_Renderer* rd, int pw, int ph, int fw, int fh, const std::string& playerName) {
    if (ren && ren != rd) Embed::resetAssets();
    win = w; ren = rd;
    if (!playerName.empty()) gUserName = playerName;
    panelW = max(64, pw); panelH = max(64, ph);
    fullW = max(64, fw); fullH = max(64, fh);
    if (!setsInitialized) {
        setsInitialized = true;
        const auto& pr = AppPrefs::get();
        modeWord = pr.learnWordMode;
        hindi = pr.learnHindi;
        const auto& chaps = hindi ? HI_CHAPTERS : EN_CHAPTERS;
        selChapter = chaps.empty() ? 0 : std::clamp(pr.learnChapter, 0, (int)chaps.size() - 1);
        fingerGuide = pr.learnFingerGuide;
        if (pr.learnWordSetsSaved) {
            std::set<std::string> valid;
            for (const auto& s : EN_WORD_SETS) valid.insert(s.id);
            for (const auto& s : HI_WORD_SETS) valid.insert(s.id);
            for (const auto& id : pr.learnCheckedSets) {
                if (valid.count(id)) checkedSets.insert(id);
            }
        } else {
            for (const auto& s : EN_WORD_SETS) checkedSets.insert(s.id);
            for (const auto& s : HI_WORD_SETS) checkedSets.insert(s.id);
        }
    }
    if (!sOpen) {
        sOpen = true;
        screen = SCR_MENU;
        tutorialVideoId.clear();
        noticeMsg.clear();
        thumbMode.snap(modeWord ? 1.f : 0.f);
        thumbLang.snap(hindi ? 1.f : 0.f);
        guideT.snap(fingerGuide ? 1.f : 0.f);
        replayContent(nowMs());
    }
#ifdef DEBUG
    if (const char* dbg = std::getenv("LT_DEBUG")) {   // TEMP screenshot hook
        if (!std::strcmp(dbg, "session") || !std::strcmp(dbg, "done")) {
            Uint32 t = nowMs();
            startSession(t);
            if (!std::strcmp(dbg, "done")) {
                int guard = 0;
                while (!S.goalHit && guard++ < 5000) {
                    std::string exp = S.items[S.ci];
                    processChar(exp, t);
                }
                S.showDone = true; S.doneAt = t;
            }
        }
    }
#endif
}

void close() {
    if (!sOpen) return;
    if (screen == SCR_SESSION && win) SDL_StopTextInput(win);
    screen = SCR_MENU;
    tutorialVideoId.clear();
    pressActive = false; pressedId = ID_NONE;
    dragging = false; downInVp = false;
    sFingerActive = false;
    scrollSamples.clear();
    S = Sess();
    sOpen = false;
}

bool isOpen() { return sOpen; }
bool inMenu() { return sOpen && screen == SCR_MENU; }
bool inFullscreenSession() { return sOpen && screen == SCR_SESSION; }

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph, int fw, int fh) {
    if (!sOpen) return;
    if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP ||
        e.type == SDL_EVENT_FINGER_MOTION || e.type == SDL_EVENT_FINGER_CANCELED) sSeenFinger = true;
    if (sSeenFinger) {
        if ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
            ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID))
            return;
    }
    panelW = max(64, pw); panelH = max(64, ph);
    fullW = max(64, fw); fullH = max(64, fh);
    int ix = (int)lroundf(lx), iy = (int)lroundf(ly);
    Uint32 now = nowMs();

    switch (e.type) {
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT && (inside || screen == SCR_SESSION)) onDown(ix, iy, now);
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (inside || dragging || pressActive || screen == SCR_SESSION) onMove(ix, iy);
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) onUp(ix, iy, now);
            break;
        case SDL_EVENT_FINGER_DOWN:
            if (!sFingerActive && (inside || screen == SCR_SESSION)) {
                sFingerActive = true;
                sActiveFinger = e.tfinger.fingerID;
                onDown(ix, iy, now);
            }
            break;
        case SDL_EVENT_FINGER_MOTION:
            if (sFingerActive && e.tfinger.fingerID == sActiveFinger &&
                (inside || dragging || pressActive || screen == SCR_SESSION)) onMove(ix, iy);
            break;
        case SDL_EVENT_FINGER_UP:
            if (sFingerActive && e.tfinger.fingerID == sActiveFinger) {
                sFingerActive = false;
                onUp(ix, iy, now);
            }
            break;
        case SDL_EVENT_FINGER_CANCELED:
            if (sFingerActive && e.tfinger.fingerID == sActiveFinger) {
                sFingerActive = false;
                dragging = false; downInVp = false;
                pressActive = false; pressedId = ID_NONE;
                scrollVel = 0; scrollSamples.clear();
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (screen == SCR_MENU && inside && tutorialVideoId.empty() && gMaxScroll > 0) {
                scrollVel = 0; dragging = false; downInVp = false; scrollSamples.clear();
                scrollY = clampf(scrollY - e.wheel.y * 42.f, 0.f, gMaxScroll);
                lastScrollY = scrollY; lastScrollT = now;
            }
            break;
        case SDL_EVENT_KEY_DOWN:
            if (!e.key.repeat) handleKeyDown(e.key, now);
            else if (screen == SCR_SESSION && !S.showDone && e.key.key == SDLK_BACKSPACE) handleBackspace();
            break;
        case SDL_EVENT_KEY_UP:
            if (screen == SCR_SESSION && (e.key.key == SDLK_LSHIFT || e.key.key == SDLK_RSHIFT)) {
                S.shiftSide = -1;
                kbUpdate(S.pActive, S.pShift, "");
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            handleText(e.text.text, now);
            break;
        default: break;
    }
}

bool stepAndDraw(SDL_Renderer* rd, float dt, int w, int h) {
    if (!sOpen || !rd) return false;
    if (ren && ren != rd) Embed::resetAssets();
    ren = rd;
    if (!std::isfinite(dt)) dt = 0.016f;
    gDt = clampf(dt, 0.001f, 0.05f);
    Uint32 now = nowMs();
    if (screen == SCR_MENU) stepScroll(gDt);
    else updateSession(now);
    renderEmbeddedFrame(w, h, now);
    return sOpen;
}

void resetAssets() {
    for (auto& kv : texLru) if (kv.second.t) SDL_DestroyTexture(kv.second.t);
    texLru.clear();
    texCache.clear();
    texBytes = 0;
    for (auto& kv : textLru) if (kv.second.t) SDL_DestroyTexture(kv.second.t);
    textLru.clear();
    textCache.clear();
    for (auto& kv : gHbGlyphLru) if (kv.second.t) SDL_DestroyTexture(kv.second.t);
    gHbGlyphLru.clear();
    gHbGlyph.clear();
    hbClearPieces();
    clearCardLayers();
    layersDp = 0;
    layersIw = 0;
    if (glowTex) { SDL_DestroyTexture(glowTex); glowTex = nullptr; }
    if (rampTex) { SDL_DestroyTexture(rampTex); rampTex = nullptr; }
    for (auto& s : KBS) { if (s.t) SDL_DestroyTexture(s.t); s = KbSlot(); }
    kbDp = 0;
    if (gradTex) { SDL_DestroyTexture(gradTex); gradTex = nullptr; }
    gradH = 0; gradKey = 0;
    if (clipLayerTex) { SDL_DestroyTexture(clipLayerTex); clipLayerTex = nullptr; }
    clipLayerRen = nullptr;
    clipLayerW = clipLayerH = 0;
    clipLayerOwner = 0; clipLayerSig = 0;
    gPremultOK = -1;
    gPremultBlendMode = SDL_BLENDMODE_NONE;
    gHbShapeLru.clear();
    gHbShapeCache.clear();
    measureLru.clear();
    measureCache.clear();
    splitRunsLru.clear();
    splitRunsCache.clear();
    // Close TTF fonts and FreeType/HarfBuzz state only after dependent GPU caches are cleared.
    for (auto& kv : fontCache) if (kv.second.f) TTF_CloseFont(kv.second.f);
    fontCache.clear();
    for (auto& f : gHb) {
        if (f.font) hb_font_destroy(f.font);
        if (f.face) hb_face_destroy(f.face);
        if (f.blob) hb_blob_destroy(f.blob);
        if (f.ft) FT_Done_Face(f.ft);
        f = HbFace();
    }
    if (gFT) { FT_Done_FreeType(gFT); gFT = nullptr; }
}

}  // namespace Embed
}  // namespace LearnTyping
