#include "test_history_page.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <list>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace TestHistoryPage {
namespace {

constexpr float PI_F = 3.14159265358979f;

SDL_Window*   g_win = nullptr;
SDL_Renderer* g_ren = nullptr;
bool          g_open = false;
int           g_pw = 850, g_ph = 680;
float         g_s = 1.f;
float         g_dt = 0.016f;
float         g_alpha = 1.f;

bool  g_seenFinger = false;
bool  g_fingerActive = false;
SDL_FingerID g_fingerId = 0;
uint64_t g_lastTouchTs = 0;
float g_lastTouchY = 0.f;
float g_touchVel = 0.f;
bool  g_mouseDown = false;
bool  g_dragging = false;
bool  g_click = false;
bool  g_inputOn = true;
float g_mx = -1.f, g_my = -1.f;
float g_downX = 0.f, g_downY = 0.f;
float g_clickX = 0.f, g_clickY = 0.f;
uint64_t g_lastMouseTs = 0;
float g_lastMouseY = 0.f;
float g_scrollY = 0.f;
float g_scrollMax = 0.f;
float g_scrollVel = 0.f;
float g_clipTop = 0.f, g_clipBot = 9999.f;

int   g_filterIdx = 0;
uint64_t g_recordsRev = 1;
uint64_t g_cachedRev = 0;
int      g_cachedFilter = -1;
std::vector<const Record*> g_cachedFiltered;
int      g_cachedAvgWpm = 0;
int      g_cachedAvgAcc = 0;
uint64_t g_reviewSessionId = 0;
std::string g_reviewReq;
float g_fltAnim[6] = {1.f, 0.f, 0.f, 0.f, 0.f, 0.f};

// -----------------------------------------------------------------------------
// Records Store (starts empty at 0; populated dynamically by TypingBackend)
// -----------------------------------------------------------------------------
std::vector<Record>& recordStore() {
    static std::vector<Record> s;
    return s;
}

// -----------------------------------------------------------------------------
// Colors & AA Geometry Primitives (card-rendering-rules compliant)
// -----------------------------------------------------------------------------
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
std::string dateOnlyStr(const std::string& s) {
    size_t sp = s.find(' ');
    return sp == std::string::npos ? s : s.substr(0, sp);
}

SDL_Color rgba(int r, int g, int b, float a = 1.f) {
    return SDL_Color{(Uint8)r, (Uint8)g, (Uint8)b, (Uint8)std::lround(clampf(a, 0.f, 1.f) * 255.f)};
}
SDL_Color hex(unsigned v, float a = 1.f) {
    return rgba((int)((v >> 16) & 255), (int)((v >> 8) & 255), (int)(v & 255), a);
}
SDL_Color lerpCol(SDL_Color a, SDL_Color b, float t) {
    t = clampf(t, 0.f, 1.f);
    auto l = [&](Uint8 x, Uint8 y) { return (Uint8)std::lround(x + (y - x) * t); };
    return SDL_Color{l(a.r, b.r), l(a.g, b.g), l(a.b, b.b), l(a.a, b.a)};
}
SDL_FColor fc(SDL_Color c) {
    return SDL_FColor{c.r / 255.f, c.g / 255.f, c.b / 255.f, (c.a / 255.f) * g_alpha};
}

struct ColorPaint {
    SDL_Color a{0, 0, 0, 0};
    SDL_Color b{0, 0, 0, 0};
    float y0 = 0.f;
    float invSpan = 0.f;
    bool isGrad = false;
    SDL_Color operator()(float, float y) const {
        return isGrad ? lerpCol(a, b, (y - y0) * invSpan) : a;
    }
};
ColorPaint solid(SDL_Color c) { return ColorPaint{c, c, 0.f, 0.f, false}; }
ColorPaint vgrad(SDL_Color a, SDL_Color b, float y0, float y1) {
    return ColorPaint{a, b, y0, 1.f / std::max(0.001f, y1 - y0), true};
}

std::vector<SDL_FPoint> g_polyA, g_polyB, g_polyC, g_polyD, g_polyE;
std::vector<SDL_Vertex> g_verts;
std::vector<int>        g_idxs;

void buildPerimRR(float x, float y, float w, float h, float r, std::vector<SDL_FPoint>& p) {
    r = clampf(r, 0.f, std::max(0.f, std::min(w, h) * 0.5f));
    const int SEG = 9;
    static float cosT[4][SEG + 1], sinT[4][SEG + 1];
    static bool init = false;
    if (!init) {
        static const float a0s[4] = {180.f, 270.f, 0.f, 90.f};
        for (int k = 0; k < 4; ++k) {
            for (int i = 0; i <= SEG; ++i) {
                float a = (a0s[k] + 90.f * i / SEG) * PI_F / 180.f;
                cosT[k][i] = std::cos(a);
                sinT[k][i] = std::sin(a);
            }
        }
        init = true;
    }
    p.clear();
    if (p.capacity() < 4 * (SEG + 1)) p.reserve(4 * (SEG + 1));
    const float cxs[4] = {x + r, x + w - r, x + w - r, x + r};
    const float cys[4] = {y + r, y + r, y + h - r, y + h - r};
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i <= SEG; ++i) p.push_back({cxs[k] + r * cosT[k][i], cys[k] + r * sinT[k][i]});
    }
}

void buildPerimCircle(float cx, float cy, float r, std::vector<SDL_FPoint>& p) {
    const int SEG = 28;
    static float cosT[SEG], sinT[SEG];
    static bool init = false;
    if (!init) {
        for (int i = 0; i < SEG; ++i) {
            float a = 2.f * PI_F * i / SEG;
            cosT[i] = std::cos(a);
            sinT[i] = std::sin(a);
        }
        init = true;
    }
    p.clear();
    if (p.capacity() < SEG) p.reserve(SEG);
    for (int i = 0; i < SEG; ++i) p.push_back({cx + r * cosT[i], cy + r * sinT[i]});
}

float polyArea(const std::vector<SDL_FPoint>& p) {
    double a = 0;
    for (size_t i = 0; i < p.size(); i++) {
        size_t j = (i + 1) % p.size();
        a += (double)p[i].x * p[j].y - (double)p[j].x * p[i].y;
    }
    return (float)(a * 0.5);
}

void buildOffsetPoly(const std::vector<SDL_FPoint>& p, float d, std::vector<SDL_FPoint>& o) {
    int n = (int)p.size();
    float sgn = polyArea(p) >= 0 ? 1.f : -1.f;
    o.resize(n);
    auto dist = [&](int a, int b) { return std::hypot(p[a].x - p[b].x, p[a].y - p[b].y); };
    for (int i = 0; i < n; i++) {
        int a = i, b = i;
        for (int k = 1; k < n; k++) { int t = (i - k + n) % n; if (dist(t, i) > 1e-4f) { a = t; break; } }
        for (int k = 1; k < n; k++) { int t = (i + k) % n; if (dist(t, i) > 1e-4f) { b = t; break; } }
        float d1x = p[i].x - p[a].x, d1y = p[i].y - p[a].y;
        float d2x = p[b].x - p[i].x, d2y = p[b].y - p[i].y;
        float l1 = std::hypot(d1x, d1y), l2 = std::hypot(d2x, d2y), nx = 0, ny = 0;
        if (l1 > 0) { nx += d1y / l1; ny += -d1x / l1; }
        if (l2 > 0) { nx += d2y / l2; ny += -d2x / l2; }
        float l = std::hypot(nx, ny);
        if (l > 1e-6f) { nx /= l; ny /= l; }
        o[i] = {p[i].x + sgn * nx * d, p[i].y + sgn * ny * d};
    }
}

void emit(const std::vector<SDL_Vertex>& v, const std::vector<int>& idx) {
    if (!g_ren || v.empty() || idx.empty()) return;
    SDL_RenderGeometry(g_ren, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

void fillPolyFn(const std::vector<SDL_FPoint>& p, const ColorPaint& cf, bool aa = true) {
    int n = (int)p.size();
    if (n < 3) return;
    SDL_FPoint cen{0, 0};
    for (auto& q : p) { cen.x += q.x; cen.y += q.y; }
    cen.x /= n; cen.y /= n;
    g_verts.clear();
    g_idxs.clear();
    g_verts.push_back({cen, fc(cf(cen.x, cen.y)), {0, 0}});
    for (auto& q : p) g_verts.push_back({q, fc(cf(q.x, q.y)), {0, 0}});
    for (int i = 0; i < n; i++) { g_idxs.push_back(0); g_idxs.push_back(1 + i); g_idxs.push_back(1 + (i + 1) % n); }
    if (aa) {
        buildOffsetPoly(p, 1.0f, g_polyE);
        for (int i = 0; i < n; i++) {
            SDL_Color c = cf(p[i].x, p[i].y);
            c.a = 0;
            g_verts.push_back({g_polyE[i], fc(c), {0, 0}});
        }
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            g_idxs.push_back(1 + i); g_idxs.push_back(1 + j); g_idxs.push_back(1 + n + i);
            g_idxs.push_back(1 + j); g_idxs.push_back(1 + n + j); g_idxs.push_back(1 + n + i);
        }
    }
    emit(g_verts, g_idxs);
}

void appendStrip(const std::vector<SDL_FPoint>& a, const std::vector<SDL_FPoint>& b, SDL_Color ca, SDL_Color cb) {
    int n = (int)a.size();
    int base = (int)g_verts.size();
    SDL_FColor fca = fc(ca), fcb = fc(cb);
    for (auto& q : a) g_verts.push_back({q, fca, {0, 0}});
    for (auto& q : b) g_verts.push_back({q, fcb, {0, 0}});
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        g_idxs.push_back(base + i); g_idxs.push_back(base + j); g_idxs.push_back(base + n + i);
        g_idxs.push_back(base + j); g_idxs.push_back(base + n + j); g_idxs.push_back(base + n + i);
    }
}
void strip(const std::vector<SDL_FPoint>& a, const std::vector<SDL_FPoint>& b, SDL_Color ca, SDL_Color cb) {
    g_verts.clear();
    g_idxs.clear();
    appendStrip(a, b, ca, cb);
    emit(g_verts, g_idxs);
}

void fillRR(float x, float y, float w, float h, float r, SDL_Color c) {
    if (c.a == 0 || w <= 0.f || h <= 0.f) return;
    buildPerimRR(x, y, w, h, r, g_polyA);
    fillPolyFn(g_polyA, solid(c), true);
}
void fillRRG(float x, float y, float w, float h, float r, const ColorPaint& cf) {
    if (w <= 0.f || h <= 0.f) return;
    buildPerimRR(x, y, w, h, r, g_polyA);
    fillPolyFn(g_polyA, cf, true);
}
void ringRR(float x, float y, float w, float h, float r, float bw, SDL_Color c) {
    if (c.a == 0 || w <= 2.f * bw || h <= 2.f * bw) return;
    buildPerimRR(x, y, w, h, r, g_polyA);
    buildPerimRR(x + bw, y + bw, w - 2.f * bw, h - 2.f * bw, std::max(0.f, r - bw), g_polyB);
    SDL_Color c0 = c; c0.a = 0;
    g_verts.clear();
    g_idxs.clear();
    appendStrip(g_polyA, g_polyB, c, c);
    buildOffsetPoly(g_polyA, 1.f, g_polyC);
    appendStrip(g_polyA, g_polyC, c, c0);
    buildOffsetPoly(g_polyB, -1.f, g_polyC);
    appendStrip(g_polyB, g_polyC, c, c0);
    emit(g_verts, g_idxs);
}
void shadowRR(float x, float y, float w, float h, float r, float blur, float alpha, float dy) {
    if (alpha <= 0.002f || w <= 0.f || h <= 0.f) return;
    buildPerimRR(x, y + dy, w, h, r, g_polyA);
    buildOffsetPoly(g_polyA, 0.25f * blur, g_polyB);
    buildOffsetPoly(g_polyA, 0.58f * blur, g_polyC);
    buildOffsetPoly(g_polyA, blur, g_polyD);
    SDL_Color cZ = rgba(0, 0, 0, 0.f), c0 = rgba(0, 0, 0, alpha * 0.85f), c1 = rgba(0, 0, 0, alpha * 0.32f);
    buildOffsetPoly(g_polyA, -0.35f, g_polyE);
    g_verts.clear();
    g_idxs.clear();
    appendStrip(g_polyE, g_polyB, cZ, c0);
    appendStrip(g_polyB, g_polyC, c0, c1);
    appendStrip(g_polyC, g_polyD, c1, cZ);
    emit(g_verts, g_idxs);
}
void fillCircle(float cx, float cy, float r, SDL_Color c) {
    if (c.a == 0 || r <= 0.f) return;
    buildPerimCircle(cx, cy, r, g_polyA);
    fillPolyFn(g_polyA, solid(c), true);
}
void ringCircle(float cx, float cy, float r, float bw, SDL_Color c) {
    if (c.a == 0 || r <= bw) return;
    buildPerimCircle(cx, cy, r, g_polyA);
    buildPerimCircle(cx, cy, std::max(0.5f, r - bw), g_polyB);
    SDL_Color c0 = c; c0.a = 0;
    g_verts.clear();
    g_idxs.clear();
    appendStrip(g_polyA, g_polyB, c, c);
    buildOffsetPoly(g_polyA, 1.f, g_polyC);
    appendStrip(g_polyA, g_polyC, c, c0);
    buildOffsetPoly(g_polyB, -1.f, g_polyC);
    appendStrip(g_polyB, g_polyC, c, c0);
    emit(g_verts, g_idxs);
}
void fillRect(float x, float y, float w, float h, SDL_Color c) {
    if (!g_ren || c.a == 0) return;
    c.a = (Uint8)std::lround(c.a * g_alpha);
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
    SDL_FRect r{x, y, w, h};
    SDL_RenderFillRect(g_ren, &r);
}
void fillRectG(float x, float y, float w, float h, const ColorPaint& cf) {
    if (!g_ren) return;
    SDL_FPoint a{x, y}, b{x + w, y}, c{x + w, y + h}, d{x, y + h};
    SDL_Vertex v[4] = {{a, fc(cf(a.x, a.y)), {0, 0}}, {b, fc(cf(b.x, b.y)), {0, 0}},
                       {c, fc(cf(c.x, c.y)), {0, 0}}, {d, fc(cf(d.x, d.y)), {0, 0}}};
    int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(g_ren, nullptr, v, 4, idx, 6);
}
void radialGlow(float cx, float cy, float r, SDL_Color c) {
    if (c.a == 0 || r <= 1.f || !g_ren) return;
    const int SEG = 28;
    g_verts.clear(); g_idxs.clear();
    g_verts.push_back({{cx, cy}, fc(c), {0, 0}});
    SDL_Color c0 = c; c0.a = 0;
    SDL_FColor fc0 = fc(c0);
    for (int i = 0; i < SEG; i++) {
        float a = 2.f * PI_F * i / SEG;
        g_verts.push_back({{cx + r * std::cos(a), cy + r * std::sin(a)}, fc0, {0, 0}});
        g_idxs.push_back(0); g_idxs.push_back(1 + i); g_idxs.push_back(1 + (i + 1) % SEG);
    }
    emit(g_verts, g_idxs);
}
void thickLine(float x0, float y0, float x1, float y1, float lw, SDL_Color c) {
    float dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
    if (len < 1e-4f || c.a == 0) return;
    float nx = -dy / len * lw * 0.5f, ny = dx / len * lw * 0.5f;
    g_polyA.clear();
    g_polyA.push_back({x0 + nx, y0 + ny});
    g_polyA.push_back({x1 + nx, y1 + ny});
    g_polyA.push_back({x1 - nx, y1 - ny});
    g_polyA.push_back({x0 - nx, y0 - ny});
    fillPolyFn(g_polyA, solid(c), true);
}

// -----------------------------------------------------------------------------
// Font & Text Cache (Bundled Inter via LearnTypingFonts)
// -----------------------------------------------------------------------------
struct Tex {
    SDL_Texture* t = nullptr;
    float w = 0.f, h = 0.f;
    std::list<std::string>::iterator lruIt;
};
struct MeasEntry {
    float w = 0.f;
    std::list<std::string>::iterator lruIt;
};
struct FontStore {
    std::map<int, TTF_Font*> fonts;
    std::list<int> fontLru;
    std::unordered_map<int, std::list<int>::iterator> fontLruIt;
    std::map<int, TTF_Font*> devaFonts;
    std::list<int> devaLru;
    std::unordered_map<int, std::list<int>::iterator> devaLruIt;
    std::list<std::string> texLru;
    std::unordered_map<std::string, Tex> texCache;
    std::list<std::string> measLru;
    std::unordered_map<std::string, MeasEntry> measCache;
    SDL_Renderer* boundRen = nullptr;
};
FontStore& fstore() { static FontStore f; return f; }

const std::vector<unsigned char>& fontBytes(int idx) {
    return TTF_ScriptText::fb64Bytes(idx);
}

void clearTexCacheOnly() {
    FontStore& st = fstore();
    for (auto& kv : st.texCache) if (kv.second.t) SDL_DestroyTexture(kv.second.t);
    st.texCache.clear();
    st.texLru.clear();
}
void clearTextCaches() {
    clearTexCacheOnly();
    FontStore& st = fstore();
    st.measCache.clear();
    st.measLru.clear();
}
void dropAssets() {
    clearTextCaches();
    FontStore& st = fstore();
    for (auto& kv : st.fonts) if (kv.second) TTF_CloseFont(kv.second);
    st.fonts.clear(); st.fontLru.clear(); st.fontLruIt.clear();
    for (auto& kv : st.devaFonts) if (kv.second) TTF_CloseFont(kv.second);
    st.devaFonts.clear(); st.devaLru.clear(); st.devaLruIt.clear();
    st.boundRen = nullptr;
}

TTF_Font* fontWt(float pxF, int wt) {
    wt = std::clamp(wt, 0, 3);
    int px = std::max(8, (int)std::lround(pxF));
    int key = px * 8 + wt;
    FontStore& st = fstore();
    auto it = st.fonts.find(key);
    if (it != st.fonts.end()) {
        auto lit = st.fontLruIt.find(key);
        if (lit != st.fontLruIt.end()) st.fontLru.splice(st.fontLru.end(), st.fontLru, lit->second);
        return it->second;
    }
    TTF_Font* f = nullptr;
    const auto& data = fontBytes(wt);
    if (!data.empty()) {
        if (SDL_IOStream* io = SDL_IOFromConstMem(data.data(), data.size()))
            f = TTF_OpenFontIO(io, true, (float)px);
    }
    if (!f) {
        const char* fb = (wt >= 2) ? "/system/fonts/Roboto-Bold.ttf" : "/system/fonts/Roboto-Regular.ttf";
        f = TTF_OpenFont(fb, (float)px);
    }
    if (!f) return nullptr;
    TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
    while (st.fonts.size() >= 48 && !st.fontLru.empty()) {
        int oldKey = st.fontLru.front();
        st.fontLru.pop_front();
        st.fontLruIt.erase(oldKey);
        auto oit = st.fonts.find(oldKey);
        if (oit != st.fonts.end()) {
            if (oit->second) TTF_CloseFont(oit->second);
            st.fonts.erase(oit);
        }
    }
    st.fonts[key] = f;
    st.fontLruIt[key] = st.fontLru.insert(st.fontLru.end(), key);
    return f;
}

TTF_Font* devaFontWt(float pxF, int wt) {
    bool bold = (wt >= 2);
    int px = std::max(8, (int)std::lround(pxF));
    int key = px * 2 + (bold ? 1 : 0);
    FontStore& st = fstore();
    auto it = st.devaFonts.find(key);
    if (it != st.devaFonts.end()) {
        auto lit = st.devaLruIt.find(key);
        if (lit != st.devaLruIt.end()) st.devaLru.splice(st.devaLru.end(), st.devaLru, lit->second);
        return it->second;
    }
    TTF_Font* df = TTF_ScriptText::openDevaFont(bold, (float)px, TTF_HINTING_NORMAL);
    if (!df) return nullptr;
    while (st.devaFonts.size() >= 24 && !st.devaLru.empty()) {
        int oldKey = st.devaLru.front();
        st.devaLru.pop_front();
        st.devaLruIt.erase(oldKey);
        auto oit = st.devaFonts.find(oldKey);
        if (oit != st.devaFonts.end()) {
            if (oit->second) TTF_CloseFont(oit->second);
            st.devaFonts.erase(oit);
        }
    }
    st.devaFonts[key] = df;
    st.devaLruIt[key] = st.devaLru.insert(st.devaLru.end(), key);
    return df;
}

std::string cacheKey(int px, int wt, const std::string& s) {
    std::string k;
    k.reserve(s.size() + 6);
    k.push_back((char)('0' + wt));
    k.append(reinterpret_cast<const char*>(&px), sizeof(int));
    k.append(s);
    return k;
}

float textW(const std::string& s, float pxF, int wt = 0) {
    if (s.empty()) return 0.f;
    FontStore& st = fstore();
    int px = std::max(8, (int)std::lround(pxF));
    std::string k = cacheKey(px, wt, s);
    auto it = st.measCache.find(k);
    if (it != st.measCache.end()) {
        st.measLru.splice(st.measLru.end(), st.measLru, it->second.lruIt);
        return it->second.w;
    }
    TTF_Font* f = fontWt((float)px, wt);
    TTF_Font* df = devaFontWt((float)px, wt);
    float res = 0.f;
    if (!f && !df) res = s.size() * px * 0.5f;
    else {
        int w = 0, h = 0;
        TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &w, &h);
        res = (float)w;
    }
    while (st.measCache.size() >= 2048 && !st.measLru.empty()) {
        st.measCache.erase(st.measLru.front());
        st.measLru.pop_front();
    }
    auto lit = st.measLru.insert(st.measLru.end(), k);
    st.measCache.emplace(std::move(k), MeasEntry{res, lit});
    return res;
}
float textH(float px, int wt = 0) {
    TTF_Font* f = fontWt(px, wt);
    return f ? (float)TTF_GetFontHeight(f) : px * 1.25f;
}

Tex makeTex(const std::string& s, float pxF, int wt) {
    FontStore& st = fstore();
    if (st.boundRen != g_ren) {
        clearTextCaches();
        st.boundRen = g_ren;
    }
    int px = std::max(8, (int)std::lround(pxF));
    std::string k = cacheKey(px, wt, s);
    auto it = st.texCache.find(k);
    if (it != st.texCache.end()) {
        if (!it->second.t) {
            st.texLru.erase(it->second.lruIt);
            st.texCache.erase(it);
        } else {
            st.texLru.splice(st.texLru.end(), st.texLru, it->second.lruIt);
            return it->second;
        }
    }
    Tex tx;
    TTF_Font* f = fontWt((float)px, wt);
    TTF_Font* df = devaFontWt((float)px, wt);
    if ((f || df) && !s.empty() && g_ren) {
        SDL_Surface* sf = TTF_ScriptText::renderStringBlended(f, df, s.c_str(), s.size(), SDL_Color{255, 255, 255, 255});
        if (sf) {
            tx.t = SDL_CreateTextureFromSurface(g_ren, sf);
            if (tx.t) {
                SDL_SetTextureBlendMode(tx.t, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(tx.t, SDL_SCALEMODE_NEAREST);
                tx.w = (float)sf->w;
                tx.h = (float)sf->h;
            }
            SDL_DestroySurface(sf);
        }
    }
    if (!tx.t) return tx;
    while (st.texCache.size() >= 1024 && !st.texLru.empty()) {
        auto oldIt = st.texCache.find(st.texLru.front());
        if (oldIt != st.texCache.end()) {
            if (oldIt->second.t) SDL_DestroyTexture(oldIt->second.t);
            st.texCache.erase(oldIt);
        }
        st.texLru.pop_front();
    }
    tx.lruIt = st.texLru.insert(st.texLru.end(), k);
    st.texCache.emplace(std::move(k), tx);
    return tx;
}

void drawText(const std::string& s, float x, float y, float px, SDL_Color c, int wt = 0, float maxW = 0.f) {
    if (s.empty() || !g_ren || c.a == 0) return;
    std::string show = s;
    if (maxW > 12.f && textW(show, px, wt) > maxW) {
        while (!show.empty() && textW(show + "...", px, wt) > maxW) {
            size_t i = show.size() - 1;
            while (i > 0 && ((unsigned char)show[i] & 0xC0) == 0x80) --i;
            show.resize(i);
        }
        show += "...";
    }
    Tex tx = makeTex(show, px, wt);
    if (!tx.t) return;
    SDL_SetTextureColorMod(tx.t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(tx.t, (Uint8)std::lround(c.a * g_alpha));
    SDL_FRect d{std::round(x), std::round(y), tx.w, tx.h};
    SDL_RenderTexture(g_ren, tx.t, nullptr, &d);
}
void drawTextCx(const std::string& s, float cx, float y, float px, SDL_Color c, int wt = 0, float maxW = 0.f) {
    if (s.empty() || !g_ren || c.a == 0) return;
    std::string show = s;
    if (maxW > 12.f && textW(show, px, wt) > maxW) {
        while (!show.empty() && textW(show + "...", px, wt) > maxW) {
            size_t i = show.size() - 1;
            while (i > 0 && ((unsigned char)show[i] & 0xC0) == 0x80) --i;
            show.resize(i);
        }
        show += "...";
    }
    drawText(show, cx - textW(show, px, wt) * 0.5f, y, px, c, wt);
}

// -----------------------------------------------------------------------------
// Input Hit Helpers
// -----------------------------------------------------------------------------
bool inRect(float x, float y, float w, float h, float px, float py) {
    return px >= x && px <= x + w && py >= y && py <= y + h;
}
bool tapped(float x, float y, float w, float h) {
    return g_click && g_inputOn && inRect(x, y, w, h, g_clickX, g_clickY) &&
           g_clickY >= g_clipTop && g_clickY <= g_clipBot;
}
bool pressedIn(float x, float y, float w, float h) {
    return g_mouseDown && !g_dragging && g_inputOn && inRect(x, y, w, h, g_mx, g_my) &&
           g_my >= g_clipTop && g_my <= g_clipBot;
}
float animSlot(float& v, float target, float speed = 16.f) {
    v += (target - v) * (1.f - std::exp(-speed * g_dt));
    return v;
}

// -----------------------------------------------------------------------------
// Frame Render
// -----------------------------------------------------------------------------
void renderFrame() {
    const float W = (float)g_pw, H = (float)g_ph;
    const float s = g_s;

    const bool phoneLayoutBg = (g_ph > g_pw) || (g_pw < 700);
    // Page backdrop: darker slate on phone so the solid test cards clearly stand out.
    if (phoneLayoutBg) {
        fillRectG(0.f, 0.f, W, H, vgrad(hex(0x050914), hex(0x02040A), 0.f, H));
        radialGlow(W * 0.85f, 40.f * s, 210.f * s, hex(0x38BDF8, 0.07f));
    } else {
        // Deep cosmic-navy gradient matching Typing Maestro HUD
        fillRectG(0.f, 0.f, W, H, vgrad(hex(0x091124), hex(0x050914), 0.f, H));
        radialGlow(W * 0.85f, 40.f * s, 210.f * s, hex(0x38BDF8, 0.09f));
        radialGlow(W * 0.12f, H * 0.72f, 220.f * s, hex(0x818CF8, 0.07f));
    }

    const auto& allRecs = recordStore();
    static const char* FILTERS[6] = {"All", "Raw", "Custom", "Exam", "Sprint", "Race"};

    if (g_cachedRev != g_recordsRev || g_cachedFilter != g_filterIdx) {
        g_cachedRev = g_recordsRev;
        g_cachedFilter = g_filterIdx;
        g_cachedFiltered.clear();
        g_cachedFiltered.reserve(allRecs.size());
        for (const auto& r : allRecs) {
            if (g_filterIdx == 0 || r.tag == FILTERS[g_filterIdx]) g_cachedFiltered.push_back(&r);
        }
        g_cachedAvgWpm = 0;
        g_cachedAvgAcc = 0;
        if (!g_cachedFiltered.empty()) {
            int64_t sw = 0, sa = 0;
            for (const auto* r : g_cachedFiltered) {
                sw += std::strtol(r->wpm.c_str(), nullptr, 10);
                sa += r->acc;
            }
            g_cachedAvgWpm = (int)std::lround((double)sw / (double)g_cachedFiltered.size());
            g_cachedAvgAcc = (int)std::lround((double)sa / (double)g_cachedFiltered.size());
        }
    }
    const auto& filtered = g_cachedFiltered;
    const int avgWpm = g_cachedAvgWpm;
    const int avgAcc = g_cachedAvgAcc;

    const bool phone = (g_ph > g_pw) || (g_pw < 700);
    const bool narrow = phone;
    const float padX = (phone ? 18.f : 20.f) * s;
    const float hdrH = (phone ? 64.f : 54.f) * s;

    // ---- Header Bar ----
    g_inputOn = true;
    g_clipTop = 0.f; g_clipBot = H;
    {
        float btnD = (phone ? 42.f : 32.f) * s, bx = padX, by = (hdrH - btnD) * 0.5f;
        float bcx = bx + btnD * 0.5f, bcy = by + btnD * 0.5f;
        bool pr = pressedIn(bx - 6.f * s, by - 6.f * s, btnD + 12.f * s, btnD + 12.f * s);
        fillCircle(bcx, bcy, btnD * 0.5f, hex(0xFFFFFF, pr ? 0.24f : 0.12f));
        ringCircle(bcx, bcy, btnD * 0.5f, 1.f * s, hex(0x38BDF8, 0.40f));
        thickLine(bcx + 2.2f * s, bcy - 4.8f * s, bcx - 2.8f * s, bcy, 2.2f * s, hex(0xFFFFFF));
        thickLine(bcx - 2.8f * s, bcy, bcx + 2.2f * s, bcy + 4.8f * s, 2.2f * s, hex(0xFFFFFF));
        if (tapped(bx - 6.f * s, by - 6.f * s, btnD + 12.f * s, btnD + 12.f * s)) {
            Embed::close();
            return;
        }

        // Summary pill: right-aligned on wide screens, sub-row below title on narrow phone screens
        char sumTxt[96];
        std::snprintf(sumTxt, sizeof(sumTxt), "%zu Tests   |   Avg %d WPM   |   %d%% Acc",
                      filtered.size(), avgWpm, avgAcc);
        float sSz = (phone ? 12.8f : 11.5f) * s;
        float sw = std::min(W - 2.f * padX, textW(sumTxt, sSz, 2) + 26.f * s);
        if (phone) sw = W - 2.f * padX;
        float sh = (phone ? 34.f : 26.f) * s;
        float sx = narrow ? padX : (W - padX - sw);
        float sy = narrow ? (hdrH + 3.f * s) : (bcy - sh * 0.5f);

        float titleX = bx + btnD + 12.f * s;
        float titleSz = (phone ? 21.f : 19.f) * s;
        float titleMaxW = std::max(40.f, (narrow ? (W - padX) : (sx - 12.f * s)) - titleX);
        float t1w = textW("All Test ", titleSz, 3);
        float t2w = textW("History", titleSz, 3);
        float ty = bcy - textH(titleSz, 3) * 0.5f;
        if (t1w + t2w <= titleMaxW) {
            drawText("All Test ", titleX, ty, titleSz, hex(0xFFFFFF), 3);
            drawText("History", titleX + t1w, ty, titleSz, hex(0x93C5FD), 3);
        } else {
            drawText("All Test History", titleX, ty, titleSz, hex(0xFFFFFF), 3, titleMaxW);
        }

        fillRR(sx, sy, sw, sh, sh * 0.5f, hex(0x16263A, 0.90f));
        ringRR(sx, sy, sw, sh, sh * 0.5f, 1.f * s, hex(0x38BDF8, 0.35f));
        drawTextCx(sumTxt, sx + sw * 0.5f, sy + (sh - textH(sSz, 2)) * 0.5f, sSz, hex(0xE0F2FE), 2, std::max(24.f, sw - 14.f * s));
    }

    // ---- Filter Chips Row (wraps cleanly on narrow screens) ----
    float topArea = hdrH + (phone ? 46.f * s : 6.f * s);
    {
        float cx = padX, cy = topArea, ch = (phone ? 37.f : 32.f) * s;
        float cSz = (phone ? 12.8f : 11.5f) * s;
        for (int i = 0; i < 6; ++i) {
            std::string lbl = FILTERS[i];
            float cw = textW(lbl, cSz, 2) + (phone ? 23.f : 24.f) * s;
            if (cx > padX && cx + cw > W - padX) {
                cx = padX;
                cy += ch + 8.f * s;
            }
            float t = animSlot(g_fltAnim[i], i == g_filterIdx ? 1.f : 0.f, 16.f);
            float hx = cx - 3.f * s, hy = cy - 3.f * s, hw = cw + 6.f * s, hh = ch + 6.f * s;
            bool pr = pressedIn(hx, hy, hw, hh);
            SDL_Color bg = lerpCol(hex(0x111B30, 0.94f), hex(0x0284C7, 0.98f), t);
            if (pr) bg = lerpCol(bg, hex(0xFFFFFF), 0.10f);
            fillRR(cx, cy, cw, ch, ch * 0.5f, bg);
            ringRR(cx, cy, cw, ch, ch * 0.5f, 1.25f * s, lerpCol(hex(0x475E88, 0.85f), hex(0x38BDF8, 0.95f), t));
            drawTextCx(lbl, cx + cw * 0.5f, cy + (ch - textH(cSz, 2)) * 0.5f, cSz,
                       lerpCol(hex(0xDCE6F5), hex(0xFFFFFF), t), i == g_filterIdx ? 3 : 2);
            if (tapped(hx, hy, hw, hh)) {
                g_filterIdx = i;
                g_scrollY = 0.f;
                g_scrollVel = 0.f;
            }
            cx += cw + 8.f * s;
        }
        topArea = cy + ch + 10.f * s;
    }

    // ---- Scrollable Cards Grid (1-col on narrow phone, 2-col on wide) ----
    const float listTop = topArea;
    const float listH = std::max(60.f, H - listTop - 10.f * s);
    SDL_Rect vp{(int)std::floor(0.f), (int)std::floor(listTop),
                (int)std::ceil(W), (int)std::ceil(listH)};
    SDL_SetRenderClipRect(g_ren, &vp);
    g_clipTop = listTop; g_clipBot = listTop + listH;

    const int cols = narrow ? 1 : 2;
    const float colGap = 14.f * s;
    const float rowGap = (phone ? 14.f : 12.f) * s;
    const float cardW = (cols == 1) ? (W - 2.f * padX) : ((W - 2.f * padX - colGap) * 0.5f);
    const float cardH = (phone ? 128.f : 104.f) * s;

    const int n = (int)filtered.size();
    const int rows = (n + cols - 1) / cols;
    const float totalH = rows > 0 ? (10.f * s + rows * cardH + (rows - 1) * rowGap + 14.f * s) : cardH;
    g_scrollMax = std::max(0.f, totalH - listH);
    g_scrollY = clampf(g_scrollY, 0.f, g_scrollMax);

    for (int i = 0; i < n; ++i) {
        const Record& rec = *filtered[i];
        int r = i / cols;
        int c = i % cols;
        float x = padX + c * (cardW + colGap);
        float y = listTop + 10.f * s + r * (cardH + rowGap) - g_scrollY;
        if (y > listTop + listH + 8.f || y + cardH < listTop - 8.f) continue;

        bool cardPr = pressedIn(x, y, cardW, cardH);
        float cr = (phone ? 18.f : 14.f) * s;
        shadowRR(x, y, cardW, cardH, cr, 10.f * s, 0.32f, 3.f * s);
        if (phone) {
            fillRR(x, y, cardW, cardH, cr, cardPr ? hex(0x22365A) : hex(0x17273F));
        } else {
            fillRRG(x, y, cardW, cardH, cr,
                    vgrad(cardPr ? hex(0x182A46, 0.97f) : hex(0x111E34, 0.96f), hex(0x091120, 0.98f), y, y + cardH));
        }
        ringRR(x, y, cardW, cardH, cr, 1.35f * s, hex(phone ? 0x4F8FD6 : 0x38BDF8, phone ? 0.58f : 0.45f));

        // Card Top Row: Mode Title + Language Tag + Review > Pill
        float px = x + (phone ? 17.f : 15.f) * s;
        float r1y = y + (phone ? 28.f : 22.f) * s;

        float revSz = (phone ? 12.2f : 10.5f) * s;
        float revW = textW("Review >", revSz, 2) + (phone ? 24.f : 20.f) * s;
        float revH = (phone ? 32.f : 24.f) * s;
        float revX = x + cardW - (phone ? 16.f : 14.f) * s - revW;
        float revY = r1y - revH * 0.5f;
        bool revPr = pressedIn(revX, revY, revW, revH);
        fillRR(revX, revY, revW, revH, revH * 0.5f, revPr ? hex(0x1B4A6E, 0.98f) : hex(0x0E243B, 0.96f));
        ringRR(revX, revY, revW, revH, revH * 0.5f, 1.2f * s, hex(0x38BDF8, revPr ? 0.90f : 0.65f));
        drawTextCx("Review >", revX + revW * 0.5f, revY + (revH - textH(revSz, 2)) * 0.5f,
                   revSz, hex(0xE0F2FE), 2);

        float langSz = (phone ? 11.2f : 9.5f) * s;
        float langW = textW(rec.lang, langSz, 3) + (phone ? 16.f : 14.f) * s;
        float langH = (phone ? 25.f : 19.f) * s;
        float langX = revX - (phone ? 9.f : 8.f) * s - langW;
        float langY = r1y - langH * 0.5f;
        bool isHi = (rec.lang == "HI");
        fillRR(langX, langY, langW, langH, langH * 0.5f,
               isHi ? hex(0x7C2D12, 0.55f) : hex(0x1E3A8A, 0.55f));
        ringRR(langX, langY, langW, langH, langH * 0.5f, 1.f * s,
               isHi ? hex(0xFB923C, 0.50f) : hex(0x60A5FA, 0.45f));
        drawTextCx(rec.lang, langX + langW * 0.5f, langY + (langH - textH(langSz, 3)) * 0.5f,
                   langSz, isHi ? hex(0xFDBA74) : hex(0xBFDBFE), 3);

        int titleWt = phone ? 0 : 3;
        float titleSz = (phone ? 15.0f : 14.f) * s;
        float titleMaxW = std::max(40.f, langX - px - 10.f * s);
        drawText(rec.mode, px, r1y - textH(titleSz, titleWt) * 0.5f, titleSz, hex(0xFFFFFF), titleWt, titleMaxW);

        // Divider Line
        fillRect(px, y + (phone ? 56.f : 43.f) * s, cardW - 2.f * (px - x), std::max(1.f, 1.f * s), hex(0xFFFFFF, 0.11f));

        // Bottom 4-Column Metric Row: WPM | ACCURACY (NO progress bar!) | DURATION | DATE
        const float innerW = cardW - 2.f * (px - x);
        const float frac[4] = {phone ? 0.19f : 0.20f, phone ? 0.25f : 0.24f, 0.24f, 0.32f};
        const char* hdrs[4] = {"WPM", "ACCURACY", "DURATION", "DATE"};
        float cx = px;
        float lblY = y + (phone ? 71.f : 54.f) * s;
        float valY = y + (phone ? 94.f : 71.f) * s;
        float lblSz = (phone ? 10.8f : 9.2f) * s;
        float valSz = (phone ? 17.f : 13.5f) * s;
        for (int col = 0; col < 4; ++col) {
            float cw = innerW * frac[col];
            drawText(hdrs[col], cx, lblY, lblSz, hex(0xCBD5E1), 2, cw - 4.f * s);
            float vsz = (col == 2) ? valSz * 0.93f : (col == 3 ? valSz * 0.80f : valSz);
            if (col == 0) {
                drawText(rec.wpm, cx, valY, vsz, hex(0x7DD3FC), 3, cw - 4.f * s);
            } else if (col == 1) {
                SDL_Color ac = rec.acc >= 90 ? hex(0x34D399) : (rec.acc >= 85 ? hex(0x38BDF8) : hex(0xF0A868));
                drawText(std::to_string(rec.acc) + "%", cx, valY, vsz, ac, 3, cw - 4.f * s);
            } else if (col == 2) {
                drawText(rec.dur, cx, valY, vsz, hex(0xF1F5F9), 2, cw - 4.f * s);
            } else {
                drawText(phone ? dateOnlyStr(rec.date) : rec.date, cx, valY + (phone ? 1.f * s : 0.f), vsz, hex(0xCBD5E1), 2, cw - 2.f * s);
            }
            cx += cw;
        }

        if (tapped(revX, revY, revW, revH) || tapped(x, y, cardW, cardH)) {
            g_reviewSessionId = rec.sessionId;
            g_reviewReq = rec.mode + " (" + rec.wpm + " WPM, " + std::to_string(rec.acc) + "%)";
        }
    }

    if (n == 0) {
        float maxEW = std::max(80.f, W - 2.f * padX);
        const char* msg = "No tests recorded in this category yet.";
        float esz = (phone ? 16.f : 14.f) * s;
        if (textW(msg, esz, 2) <= maxEW) {
            drawTextCx(msg, W * 0.5f, listTop + listH * 0.42f, esz, hex(0x94A3B8), 2);
        } else {
            drawTextCx("No tests recorded in", W * 0.5f, listTop + listH * 0.40f, esz, hex(0x94A3B8), 2, maxEW);
            drawTextCx("this category yet.", W * 0.5f, listTop + listH * 0.40f + textH(esz, 2) + 4.f * s, esz, hex(0x94A3B8), 2, maxEW);
        }
    }

    SDL_SetRenderClipRect(g_ren, nullptr);

    // Subtle Scrollbar when content overflows
    if (g_scrollMax > 2.f) {
        float sbW = (phone ? 5.f : 4.f) * s;
        float sbH = std::max(28.f * s, listH * (listH / totalH));
        float sbY = listTop + (listH - sbH) * (g_scrollY / g_scrollMax);
        fillRR(W - 8.f * s, sbY, sbW, sbH, sbW * 0.5f, hex(0x38BDF8, 0.45f));
    }
}

void updateScale(int pw, int ph) {
    if (pw > 0 && ph > 0) {
        g_pw = pw; g_ph = ph;
        const bool portrait = (ph > pw);
        const bool phoneCompact = portrait || (pw < 700);
        if (phoneCompact) {
            float s = (float)pw / 410.f;
            if (portrait) s = std::min(s, (float)ph / 760.f);
            g_s = clampf(s, 0.85f, 3.6f);
        } else {
            const float denom = (pw <= 1024) ? 740.f : 820.f;
            g_s = clampf((float)pw / denom, 0.92f, 3.4f);
        }
    }
}

}  // namespace

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int pw, int ph) {
    g_win = win;
    g_ren = ren;
    updateScale(pw, ph);
    g_open = true;
    g_mouseDown = false;
    g_fingerActive = false;
    g_dragging = false;
    g_click = false;
    g_scrollY = 0.f;
    g_scrollVel = 0.f;
    g_touchVel = 0.f;
    g_filterIdx = 0;
    g_reviewSessionId = 0;
    g_reviewReq.clear();
}

void close() {
    g_open = false;
    g_mouseDown = false;
    g_fingerActive = false;
    g_dragging = false;
    g_click = false;
    clearTexCacheOnly();
}

bool isOpen() { return g_open; }

void addRecord(const Record& rec) {
    auto& vec = recordStore();
    vec.insert(vec.begin(), rec);
    ++g_recordsRev;
}

void setRecords(std::vector<Record> recs) {
    recordStore() = std::move(recs);
    ++g_recordsRev;
}

void clearRecords() {
    recordStore().clear();
    ++g_recordsRev;
}

const std::vector<Record>& records() {
    return recordStore();
}

uint64_t consumeReviewSessionId() {
    uint64_t id = g_reviewSessionId;
    g_reviewSessionId = 0;
    return id;
}

std::string consumeReviewRequest() {
    std::string out = g_reviewReq;
    g_reviewReq.clear();
    return out;
}

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph) {
    if (!g_open) return;
    updateScale(pw, ph);
    if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_MOTION) {
        g_seenFinger = true;
    }
    if (g_seenFinger &&
        ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
         ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID))) {
        return;
    }

    switch (e.type) {
        case SDL_EVENT_KEY_DOWN: {
            SDL_Keycode k = e.key.key;
            if (k == SDLK_ESCAPE || k == SDLK_AC_BACK) close();
            else if (k == SDLK_UP) { g_scrollY = std::max(0.f, g_scrollY - 64.f * g_s); g_scrollVel = 0.f; }
            else if (k == SDLK_DOWN) { g_scrollY = std::min(g_scrollMax, g_scrollY + 64.f * g_s); g_scrollVel = 0.f; }
            else if (k == SDLK_PAGEUP) { g_scrollY = std::max(0.f, g_scrollY - std::max(120.f, (float)g_ph * 0.75f)); g_scrollVel = 0.f; }
            else if (k == SDLK_PAGEDOWN) { g_scrollY = std::min(g_scrollMax, g_scrollY + std::max(120.f, (float)g_ph * 0.75f)); g_scrollVel = 0.f; }
            else if (k == SDLK_HOME) { g_scrollY = 0.f; g_scrollVel = 0.f; }
            else if (k == SDLK_END) { g_scrollY = g_scrollMax; g_scrollVel = 0.f; }
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT && inside) {
                g_mouseDown = true; g_dragging = false; g_scrollVel = 0.f; g_touchVel = 0.f;
                g_mx = g_downX = lx;
                g_my = g_downY = g_lastMouseY = ly;
                g_lastMouseTs = e.button.timestamp;
            }
            break;
        case SDL_EVENT_FINGER_DOWN:
            if (!g_fingerActive && inside) {
                g_fingerActive = true;
                g_fingerId = e.tfinger.fingerID;
                g_mouseDown = true; g_dragging = false; g_scrollVel = 0.f; g_touchVel = 0.f;
                g_mx = g_downX = lx; g_my = g_downY = g_lastTouchY = ly;
                g_lastTouchTs = e.tfinger.timestamp;
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (g_fingerActive) break;
            if (e.button.button == SDL_BUTTON_LEFT) {
                g_mx = lx; g_my = ly;
                if (g_mouseDown && !g_dragging && inside) {
                    g_click = true; g_clickX = lx; g_clickY = ly;
                } else if (g_dragging) {
                    g_scrollVel = clampf(g_touchVel, -4500.f * g_s, 4500.f * g_s);
                }
                g_mouseDown = false; g_dragging = false;
            }
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            if (!g_fingerActive || e.tfinger.fingerID != g_fingerId) break;
            g_fingerActive = false;
            g_mx = lx; g_my = ly;
            if (e.type == SDL_EVENT_FINGER_UP && g_mouseDown && !g_dragging && inside) {
                g_click = true; g_clickX = lx; g_clickY = ly;
            } else if (g_dragging && e.type == SDL_EVENT_FINGER_UP) {
                g_scrollVel = clampf(g_touchVel, -4500.f * g_s, 4500.f * g_s);
            }
            g_mouseDown = false; g_dragging = false;
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            g_mx = lx; g_my = ly;
            if (g_mouseDown && !g_fingerActive) {
                if (!g_dragging && std::hypot(lx - g_downX, ly - g_downY) > 7.f * g_s) g_dragging = true;
                if (g_dragging) {
                    float dy = ly - g_lastMouseY;
                    g_scrollY -= dy;
                    if (e.motion.timestamp > g_lastMouseTs) {
                        double dts = std::max(1e-3, (double)(e.motion.timestamp - g_lastMouseTs) * 1e-9);
                        g_touchVel = g_touchVel * 0.6f + (float)(-dy / dts) * 0.4f;
                    }
                }
                g_lastMouseY = ly;
                g_lastMouseTs = e.motion.timestamp;
            }
            break;
        }
        case SDL_EVENT_FINGER_MOTION: {
            if (!g_fingerActive || e.tfinger.fingerID != g_fingerId) break;
            g_mx = lx; g_my = ly;
            if (g_mouseDown) {
                if (!g_dragging && std::hypot(lx - g_downX, ly - g_downY) > 10.f * g_s) g_dragging = true;
                if (g_dragging) {
                    float dy = ly - g_lastTouchY;
                    g_scrollY -= dy;
                    if (e.tfinger.timestamp > g_lastTouchTs) {
                        double dts = std::max(1e-3, (double)(e.tfinger.timestamp - g_lastTouchTs) * 1e-9);
                        g_touchVel = g_touchVel * 0.6f + (float)(-dy / dts) * 0.4f;
                    }
                }
                g_lastTouchY = ly;
                g_lastTouchTs = e.tfinger.timestamp;
            }
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            if (inside) {
                g_scrollY -= e.wheel.y * 44.f * g_s;
                g_scrollVel = 0.f;
            }
            break;
        default: break;
    }
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int pw, int ph) {
    if (!g_open || !ren) return false;
    g_ren = ren;
    g_dt = clampf(dt, 0.0005f, 0.05f);
    updateScale(pw, ph);

    if (!g_mouseDown && std::fabs(g_scrollVel) > 0.f) {
        g_scrollY += g_scrollVel * g_dt;
        g_scrollVel *= std::exp(-5.0f * g_dt);
        if (std::fabs(g_scrollVel) < 6.f) g_scrollVel = 0.f;
    }

    renderFrame();
    SDL_SetRenderClipRect(g_ren, nullptr);
    g_click = false;
    return g_open;
}

void resetAssets() {
    dropAssets();
}

}  // namespace Embed
}  // namespace TestHistoryPage
