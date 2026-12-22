#include "test_history_page.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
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
bool  g_mouseDown = false;
bool  g_dragging = false;
bool  g_click = false;
bool  g_inputOn = true;
float g_mx = -1.f, g_my = -1.f;
float g_downX = 0.f, g_downY = 0.f;
float g_clickX = 0.f, g_clickY = 0.f;
float g_dragDY = 0.f;
float g_scrollY = 0.f;
float g_scrollMax = 0.f;
float g_scrollVel = 0.f;
float g_clipTop = 0.f, g_clipBot = 9999.f;

int   g_filterIdx = 0;
uint64_t g_reviewSessionId = 0;
std::string g_reviewReq;
std::unordered_map<std::string, float> g_anim;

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

using ColorFn = std::function<SDL_Color(float, float)>;
ColorFn solid(SDL_Color c) { return [c](float, float) { return c; }; }
ColorFn vgrad(SDL_Color a, SDL_Color b, float y0, float y1) {
    return [=](float, float y) { return lerpCol(a, b, (y - y0) / std::max(0.001f, y1 - y0)); };
}

std::vector<SDL_FPoint> perimRR(float x, float y, float w, float h, float r) {
    r = clampf(r, 0.f, std::max(0.f, std::min(w, h) * 0.5f));
    const int SEG = 9;
    std::vector<SDL_FPoint> p;
    p.reserve(4 * (SEG + 1));
    auto arc = [&](float cx, float cy, float a0) {
        for (int i = 0; i <= SEG; i++) {
            float a = (a0 + 90.f * i / SEG) * PI_F / 180.f;
            p.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
        }
    };
    arc(x + r,     y + r,     180.f);
    arc(x + w - r, y + r,     270.f);
    arc(x + w - r, y + h - r, 0.f);
    arc(x + r,     y + h - r, 90.f);
    return p;
}

std::vector<SDL_FPoint> perimCircle(float cx, float cy, float r) {
    const int SEG = 28;
    std::vector<SDL_FPoint> p;
    p.reserve(SEG);
    for (int i = 0; i < SEG; i++) {
        float a = 2.f * PI_F * i / SEG;
        p.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
    }
    return p;
}

float polyArea(const std::vector<SDL_FPoint>& p) {
    double a = 0;
    for (size_t i = 0; i < p.size(); i++) {
        size_t j = (i + 1) % p.size();
        a += (double)p[i].x * p[j].y - (double)p[j].x * p[i].y;
    }
    return (float)(a * 0.5);
}

std::vector<SDL_FPoint> offsetPoly(const std::vector<SDL_FPoint>& p, float d) {
    int n = (int)p.size();
    float sgn = polyArea(p) >= 0 ? 1.f : -1.f;
    std::vector<SDL_FPoint> o(n);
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
    return o;
}

void emit(const std::vector<SDL_Vertex>& v, const std::vector<int>& idx) {
    if (!g_ren || v.empty() || idx.empty()) return;
    SDL_RenderGeometry(g_ren, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

void fillPolyFn(const std::vector<SDL_FPoint>& p, const ColorFn& cf, bool aa = true) {
    int n = (int)p.size();
    if (n < 3) return;
    SDL_FPoint cen{0, 0};
    for (auto& q : p) { cen.x += q.x; cen.y += q.y; }
    cen.x /= n; cen.y /= n;
    std::vector<SDL_Vertex> v;
    std::vector<int> idx;
    v.reserve(n * 2 + 1);
    v.push_back({cen, fc(cf(cen.x, cen.y)), {0, 0}});
    for (auto& q : p) v.push_back({q, fc(cf(q.x, q.y)), {0, 0}});
    for (int i = 0; i < n; i++) { idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + (i + 1) % n); }
    if (aa) {
        auto o = offsetPoly(p, 1.0f);
        for (int i = 0; i < n; i++) {
            SDL_Color c = cf(p[i].x, p[i].y);
            c.a = 0;
            v.push_back({o[i], fc(c), {0, 0}});
        }
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            idx.push_back(1 + i); idx.push_back(1 + j); idx.push_back(1 + n + i);
            idx.push_back(1 + j); idx.push_back(1 + n + j); idx.push_back(1 + n + i);
        }
    }
    emit(v, idx);
}

void strip(const std::vector<SDL_FPoint>& a, const std::vector<SDL_FPoint>& b, SDL_Color ca, SDL_Color cb) {
    int n = (int)a.size();
    std::vector<SDL_Vertex> v;
    std::vector<int> idx;
    v.reserve(n * 2);
    idx.reserve(n * 6);
    for (auto& q : a) v.push_back({q, fc(ca), {0, 0}});
    for (auto& q : b) v.push_back({q, fc(cb), {0, 0}});
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        idx.push_back(i); idx.push_back(j); idx.push_back(n + i);
        idx.push_back(j); idx.push_back(n + j); idx.push_back(n + i);
    }
    emit(v, idx);
}

void fillRR(float x, float y, float w, float h, float r, SDL_Color c) {
    if (c.a == 0 || w <= 0.f || h <= 0.f) return;
    fillPolyFn(perimRR(x, y, w, h, r), solid(c), true);
}
void fillRRG(float x, float y, float w, float h, float r, const ColorFn& cf) {
    if (w <= 0.f || h <= 0.f) return;
    fillPolyFn(perimRR(x, y, w, h, r), cf, true);
}
void ringRR(float x, float y, float w, float h, float r, float bw, SDL_Color c) {
    if (c.a == 0 || w <= 2.f * bw || h <= 2.f * bw) return;
    auto o = perimRR(x, y, w, h, r);
    auto in = perimRR(x + bw, y + bw, w - 2.f * bw, h - 2.f * bw, std::max(0.f, r - bw));
    SDL_Color c0 = c; c0.a = 0;
    strip(o, in, c, c);
    strip(o, offsetPoly(o, 1.f), c, c0);
    strip(in, offsetPoly(in, -1.f), c, c0);
}
void shadowRR(float x, float y, float w, float h, float r, float blur, float alpha, float dy) {
    if (alpha <= 0.002f || w <= 0.f || h <= 0.f) return;
    auto pIn = perimRR(x, y + dy, w, h, r);
    auto p0 = offsetPoly(pIn, 0.25f * blur);
    auto p1 = offsetPoly(pIn, 0.58f * blur);
    auto p2 = offsetPoly(pIn, blur);
    SDL_Color cZ = rgba(0, 0, 0, 0.f), c0 = rgba(0, 0, 0, alpha * 0.85f), c1 = rgba(0, 0, 0, alpha * 0.32f);
    strip(offsetPoly(pIn, -0.35f), p0, cZ, c0);
    strip(p0, p1, c0, c1);
    strip(p1, p2, c1, cZ);
}
void fillCircle(float cx, float cy, float r, SDL_Color c) {
    if (c.a == 0 || r <= 0.f) return;
    fillPolyFn(perimCircle(cx, cy, r), solid(c), true);
}
void ringCircle(float cx, float cy, float r, float bw, SDL_Color c) {
    if (c.a == 0 || r <= bw) return;
    auto o = perimCircle(cx, cy, r);
    auto in = perimCircle(cx, cy, std::max(0.5f, r - bw));
    SDL_Color c0 = c; c0.a = 0;
    strip(o, in, c, c);
    strip(o, offsetPoly(o, 1.f), c, c0);
    strip(in, offsetPoly(in, -1.f), c, c0);
}
void fillRect(float x, float y, float w, float h, SDL_Color c) {
    if (!g_ren || c.a == 0) return;
    c.a = (Uint8)std::lround(c.a * g_alpha);
    SDL_SetRenderDrawColor(g_ren, c.r, c.g, c.b, c.a);
    SDL_FRect r{x, y, w, h};
    SDL_RenderFillRect(g_ren, &r);
}
void fillRectG(float x, float y, float w, float h, const ColorFn& cf) {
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
    std::vector<SDL_Vertex> v; std::vector<int> idx;
    v.reserve(SEG + 1); idx.reserve(SEG * 3);
    v.push_back({{cx, cy}, fc(c), {0, 0}});
    SDL_Color c0 = c; c0.a = 0;
    for (int i = 0; i < SEG; i++) {
        float a = 2.f * PI_F * i / SEG;
        v.push_back({{cx + r * std::cos(a), cy + r * std::sin(a)}, fc(c0), {0, 0}});
        idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + (i + 1) % SEG);
    }
    emit(v, idx);
}
void thickLine(float x0, float y0, float x1, float y1, float lw, SDL_Color c) {
    float dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
    if (len < 1e-4f || c.a == 0) return;
    float nx = -dy / len * lw * 0.5f, ny = dx / len * lw * 0.5f;
    fillPolyFn({{x0 + nx, y0 + ny}, {x1 + nx, y1 + ny}, {x1 - nx, y1 - ny}, {x0 - nx, y0 - ny}}, solid(c), true);
}

// -----------------------------------------------------------------------------
// Font & Text Cache (Bundled Inter via LearnTypingFonts)
// -----------------------------------------------------------------------------
struct Tex { SDL_Texture* t = nullptr; float w = 0.f, h = 0.f; };
struct FontStore {
    bool decoded[4] = {};
    std::vector<unsigned char> bytes[4];
    std::map<int, TTF_Font*> fonts;
    std::map<int, TTF_Font*> devaFonts;
    std::unordered_map<std::string, Tex> texCache;
    SDL_Renderer* boundRen = nullptr;
};
FontStore& fstore() { static FontStore f; return f; }

const std::vector<unsigned char>& fontBytes(int idx) {
    FontStore& st = fstore();
    if (st.decoded[idx]) return st.bytes[idx];
    st.decoded[idx] = true;
    static int T[256]; static bool init = false;
    if (!init) {
        for (int i = 0; i < 256; ++i) T[i] = -1;
        const char* al = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) T[(unsigned char)al[i]] = i;
        init = true;
    }
    const char* s = LearnTypingFonts::FB64[idx];
    std::vector<unsigned char>& out = st.bytes[idx];
    int val = 0, bits = -8;
    for (; *s; ++s) {
        int d = T[(unsigned char)*s];
        if (d < 0) continue;
        val = (val << 6) | d;
        bits += 6;
        if (bits >= 0) { out.push_back((unsigned char)((val >> bits) & 0xFF)); bits -= 8; }
    }
    return out;
}

void clearTextCaches() {
    FontStore& st = fstore();
    for (auto& kv : st.texCache) if (kv.second.t) SDL_DestroyTexture(kv.second.t);
    st.texCache.clear();
}
void dropAssets() {
    clearTextCaches();
    FontStore& st = fstore();
    for (auto& kv : st.fonts) if (kv.second) TTF_CloseFont(kv.second);
    st.fonts.clear();
    for (auto& kv : st.devaFonts) if (kv.second) TTF_CloseFont(kv.second);
    st.devaFonts.clear();
    st.boundRen = nullptr;
}

TTF_Font* fontWt(float pxF, int wt) {
    wt = std::clamp(wt, 0, 3);
    int px = std::max(8, (int)std::lround(pxF));
    int key = px * 8 + wt;
    FontStore& st = fstore();
    auto it = st.fonts.find(key);
    if (it != st.fonts.end()) return it->second;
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
    if (f) TTF_SetFontHinting(f, TTF_HINTING_LIGHT);
    st.fonts[key] = f;
    return f;
}

TTF_Font* devaFontWt(float pxF, int wt) {
    bool bold = (wt >= 2);
    int px = std::max(8, (int)std::lround(pxF));
    int key = px * 2 + (bold ? 1 : 0);
    FontStore& st = fstore();
    auto it = st.devaFonts.find(key);
    if (it != st.devaFonts.end()) return it->second;
    TTF_Font* df = TTF_ScriptText::openDevaFont(bold, (float)px, TTF_HINTING_LIGHT);
    st.devaFonts[key] = df;
    return df;
}

float textW(const std::string& s, float px, int wt = 0) {
    if (s.empty()) return 0.f;
    TTF_Font* f = fontWt(px, wt);
    TTF_Font* df = devaFontWt(px, wt);
    if (!f && !df) return s.size() * px * 0.5f;
    int w = 0, h = 0;
    TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &w, &h);
    return (float)w;
}
float textH(float px, int wt = 0) {
    TTF_Font* f = fontWt(px, wt);
    return f ? (float)TTF_GetFontHeight(f) : px * 1.25f;
}

Tex makeTex(const std::string& s, float pxF, int wt) {
    FontStore& st = fstore();
    if (st.boundRen != g_ren) { clearTextCaches(); st.boundRen = g_ren; }
    if (st.texCache.size() > 1200) clearTextCaches();
    int px = std::max(8, (int)std::lround(pxF));
    std::string k = std::to_string(px) + ":" + std::to_string(wt) + ":" + s;
    auto it = st.texCache.find(k);
    if (it != st.texCache.end()) return it->second;
    Tex tx;
    TTF_Font* f = fontWt((float)px, wt);
    TTF_Font* df = devaFontWt((float)px, wt);
    if ((f || df) && !s.empty() && g_ren) {
        SDL_Surface* sf = TTF_ScriptText::renderStringBlended(f, df, s.c_str(), s.size(), SDL_Color{255, 255, 255, 255});
        if (sf) {
            tx.t = SDL_CreateTextureFromSurface(g_ren, sf);
            if (tx.t) {
                SDL_SetTextureBlendMode(tx.t, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(tx.t, SDL_SCALEMODE_LINEAR);
                tx.w = (float)sf->w;
                tx.h = (float)sf->h;
            }
            SDL_DestroySurface(sf);
        }
    }
    st.texCache[k] = tx;
    return tx;
}

void drawText(const std::string& s, float x, float y, float px, SDL_Color c, int wt = 0, float maxW = 0.f) {
    if (s.empty() || !g_ren || c.a == 0) return;
    std::string show = s;
    if (maxW > 12.f && textW(show, px, wt) > maxW) {
        while (show.size() > 1 && textW(show + "...", px, wt) > maxW) show.pop_back();
        show += "...";
    }
    Tex tx = makeTex(show, px, wt);
    if (!tx.t) return;
    SDL_SetTextureColorMod(tx.t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(tx.t, (Uint8)std::lround(c.a * g_alpha));
    SDL_FRect d{std::round(x), std::round(y), tx.w, tx.h};
    SDL_RenderTexture(g_ren, tx.t, nullptr, &d);
}
void drawTextCx(const std::string& s, float cx, float y, float px, SDL_Color c, int wt = 0) {
    drawText(s, cx - textW(s, px, wt) * 0.5f, y, px, c, wt);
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
float animTo(const std::string& key, float target, float speed = 14.f) {
    auto it = g_anim.find(key);
    if (it == g_anim.end()) { g_anim[key] = target; return target; }
    it->second += (target - it->second) * (1.f - std::exp(-speed * g_dt));
    return it->second;
}

// -----------------------------------------------------------------------------
// Frame Render
// -----------------------------------------------------------------------------
void renderFrame() {
    const float W = (float)g_pw, H = (float)g_ph;
    const float s = g_s;

    // Deep cosmic-navy gradient matching Typing Maestro HUD
    fillRectG(0.f, 0.f, W, H, vgrad(hex(0x0B152A), hex(0x070E1D), 0.f, H));
    radialGlow(W * 0.85f, 40.f * s, 260.f * s, hex(0x38BDF8, 0.14f));
    radialGlow(W * 0.12f, H * 0.72f, 280.f * s, hex(0x818CF8, 0.10f));

    const auto& allRecs = recordStore();
    static const char* FILTERS[6] = {"All", "Raw", "Custom", "Exam", "Sprint", "Race"};

    // Filter active list
    std::vector<const Record*> filtered;
    filtered.reserve(allRecs.size());
    for (const auto& r : allRecs) {
        if (g_filterIdx == 0 || r.tag == FILTERS[g_filterIdx]) filtered.push_back(&r);
    }

    int avgWpm = 0, avgAcc = 0;
    if (!filtered.empty()) {
        int sw = 0, sa = 0;
        for (const auto* r : filtered) {
            sw += std::atoi(r->wpm.c_str());
            sa += r->acc;
        }
        avgWpm = (int)std::lround((double)sw / (double)filtered.size());
        avgAcc = (int)std::lround((double)sa / (double)filtered.size());
    }

    const float padX = 20.f * s;
    const float hdrH = 54.f * s;
    const bool narrow = (W < 580.f * s);

    // ---- Header Bar ----
    g_inputOn = true;
    g_clipTop = 0.f; g_clipBot = H;
    {
        float btnD = 32.f * s, bx = padX, by = (hdrH - btnD) * 0.5f;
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

        float titleX = bx + btnD + 12.f * s;
        float titleSz = (narrow ? 18.f : 19.f) * s;
        float t1w = textW("All Test ", titleSz, 3);
        drawText("All Test ", titleX, bcy - textH(titleSz, 3) * 0.5f, titleSz, hex(0xFFFFFF), 3);
        drawText("History", titleX + t1w, bcy - textH(titleSz, 3) * 0.5f, titleSz, hex(0x93C5FD), 3);

        // Summary pill: right-aligned on wide screens, sub-row below title on narrow phone screens
        char sumTxt[96];
        std::snprintf(sumTxt, sizeof(sumTxt), "%zu Tests   |   Avg %d WPM   |   %d%% Acc",
                      filtered.size(), avgWpm, avgAcc);
        float sSz = (narrow ? 10.8f : 11.5f) * s;
        float sw = std::min(W - 2.f * padX, textW(sumTxt, sSz, 2) + 22.f * s);
        float sh = 26.f * s;
        float sx = narrow ? padX : (W - padX - sw);
        float sy = narrow ? (hdrH + 2.f * s) : (bcy - sh * 0.5f);
        fillRR(sx, sy, sw, sh, sh * 0.5f, hex(0x16263A, 0.90f));
        ringRR(sx, sy, sw, sh, sh * 0.5f, 1.f * s, hex(0x38BDF8, 0.35f));
        drawTextCx(sumTxt, sx + sw * 0.5f, sy + (sh - textH(sSz, 2)) * 0.5f, sSz, hex(0xE0F2FE), 2);
    }

    // ---- Filter Chips Row (wraps cleanly on narrow screens) ----
    float topArea = hdrH + (narrow ? 34.f * s : 4.f * s);
    {
        float cx = padX, cy = topArea, ch = 28.f * s;
        float cSz = 11.5f * s;
        for (int i = 0; i < 6; ++i) {
            std::string lbl = FILTERS[i];
            float cw = textW(lbl, cSz, 2) + 22.f * s;
            if (cx > padX && cx + cw > W - padX) {
                cx = padX;
                cy += ch + 6.f * s;
            }
            float t = animTo("flt:" + lbl, i == g_filterIdx ? 1.f : 0.f, 16.f);
            bool pr = pressedIn(cx, cy, cw, ch);
            SDL_Color bg = lerpCol(hex(0x132033, 0.85f), hex(0x0284C7, 0.92f), t);
            if (pr) bg = lerpCol(bg, hex(0xFFFFFF), 0.10f);
            fillRR(cx, cy, cw, ch, ch * 0.5f, bg);
            ringRR(cx, cy, cw, ch, ch * 0.5f, 1.f * s, lerpCol(hex(0x334155, 0.75f), hex(0x38BDF8, 0.85f), t));
            drawTextCx(lbl, cx + cw * 0.5f, cy + (ch - textH(cSz, 2)) * 0.5f, cSz,
                       lerpCol(hex(0xCBD5E1), hex(0xFFFFFF), t), i == g_filterIdx ? 3 : 2);
            if (tapped(cx, cy, cw, ch)) {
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
    const float rowGap = 12.f * s;
    const float cardW = (cols == 1) ? (W - 2.f * padX) : ((W - 2.f * padX - colGap) * 0.5f);
    const float cardH = 104.f * s;

    const int n = (int)filtered.size();
    const int rows = (n + cols - 1) / cols;
    const float totalH = rows > 0 ? (rows * cardH + (rows - 1) * rowGap + 16.f * s) : cardH;
    g_scrollMax = std::max(0.f, totalH - listH);
    g_scrollY = clampf(g_scrollY, 0.f, g_scrollMax);

    for (int i = 0; i < n; ++i) {
        const Record& rec = *filtered[i];
        int r = i / cols;
        int c = i % cols;
        float x = padX + c * (cardW + colGap);
        float y = listTop + 4.f * s + r * (cardH + rowGap) - g_scrollY;
        if (y > listTop + listH + 8.f || y + cardH < listTop - 8.f) continue;

        bool cardPr = pressedIn(x, y, cardW, cardH);
        shadowRR(x, y, cardW, cardH, 14.f * s, 10.f * s, 0.32f, 3.f * s);
        fillRRG(x, y, cardW, cardH, 14.f * s,
                vgrad(cardPr ? hex(0x1D324C, 0.92f) : hex(0x16263A, 0.88f), hex(0x0E1B2B, 0.92f), y, y + cardH));
        ringRR(x, y, cardW, cardH, 14.f * s, 1.2f * s, hex(0x38BDF8, 0.26f));

        // Card Top Row: Mode Title + Language Tag + Review > Pill
        float px = x + 15.f * s;
        float r1y = y + 22.f * s;

        float revW = textW("Review >", 10.5f * s, 2) + 20.f * s;
        float revH = 24.f * s;
        float revX = x + cardW - 14.f * s - revW;
        float revY = r1y - revH * 0.5f;
        bool revPr = pressedIn(revX, revY, revW, revH);
        fillRR(revX, revY, revW, revH, revH * 0.5f, revPr ? hex(0x1E2D45, 0.95f) : hex(0x0B1426, 0.88f));
        ringRR(revX, revY, revW, revH, revH * 0.5f, 1.f * s, hex(0x94A3B8, revPr ? 0.72f : 0.45f));
        drawTextCx("Review >", revX + revW * 0.5f, revY + (revH - textH(10.5f * s, 2)) * 0.5f,
                   10.5f * s, hex(0xE2E8F0), 2);

        float langW = textW(rec.lang, 9.5f * s, 3) + 14.f * s;
        float langH = 19.f * s;
        float langX = revX - 8.f * s - langW;
        float langY = r1y - langH * 0.5f;
        bool isHi = (rec.lang == "HI");
        fillRR(langX, langY, langW, langH, langH * 0.5f,
               isHi ? hex(0x7C2D12, 0.55f) : hex(0x1E3A8A, 0.55f));
        ringRR(langX, langY, langW, langH, langH * 0.5f, 1.f * s,
               isHi ? hex(0xFB923C, 0.50f) : hex(0x60A5FA, 0.45f));
        drawTextCx(rec.lang, langX + langW * 0.5f, langY + (langH - textH(9.5f * s, 3)) * 0.5f,
                   9.5f * s, isHi ? hex(0xFDBA74) : hex(0xBFDBFE), 3);

        float titleMaxW = std::max(40.f, langX - px - 10.f * s);
        drawText(rec.mode, px, r1y - textH(14.f * s, 3) * 0.5f, 14.f * s, hex(0xFFFFFF), 3, titleMaxW);

        // Divider Line
        fillRect(px, y + 43.f * s, cardW - 30.f * s, std::max(1.f, 1.f * s), hex(0xFFFFFF, 0.11f));

        // Bottom 4-Column Metric Row: WPM | ACCURACY (NO progress bar!) | DURATION | DATE
        const float innerW = cardW - 30.f * s;
        const float frac[4] = {0.20f, 0.24f, 0.24f, 0.32f};
        const char* hdrs[4] = {"WPM", "ACCURACY", "DURATION", "DATE"};
        float cx = px;
        float lblY = y + 54.f * s;
        float valY = y + 71.f * s;
        for (int col = 0; col < 4; ++col) {
            float cw = innerW * frac[col];
            drawText(hdrs[col], cx, lblY, 9.2f * s, hex(0x94A3B8), 2, cw - 4.f * s);
            if (col == 0) {
                drawText(rec.wpm, cx, valY, 13.5f * s, hex(0x7DD3FC), 3, cw - 4.f * s);
            } else if (col == 1) {
                SDL_Color ac = rec.acc >= 90 ? hex(0x34D399) : (rec.acc >= 85 ? hex(0x38BDF8) : hex(0xF0A868));
                drawText(std::to_string(rec.acc) + "%", cx, valY, 13.5f * s, ac, 3, cw - 4.f * s);
            } else if (col == 2) {
                drawText(rec.dur, cx, valY, 13.f * s, hex(0xF1F5F9), 2, cw - 4.f * s);
            } else {
                drawText(rec.date, cx, valY, 12.2f * s, hex(0xCBD5E1), 2, cw - 2.f * s);
            }
            cx += cw;
        }

        if (tapped(revX, revY, revW, revH) || tapped(x, y, cardW, cardH)) {
            g_reviewSessionId = rec.sessionId;
            g_reviewReq = rec.mode + " (" + rec.wpm + " WPM, " + std::to_string(rec.acc) + "%)";
        }
    }

    if (n == 0) {
        drawTextCx("No tests recorded in this category yet.", W * 0.5f, listTop + listH * 0.42f,
                   14.f * s, hex(0x94A3B8), 2);
    }

    SDL_SetRenderClipRect(g_ren, nullptr);

    // Subtle Scrollbar when content overflows
    if (g_scrollMax > 2.f) {
        float sbH = std::max(28.f * s, listH * (listH / totalH));
        float sbY = listTop + (listH - sbH) * (g_scrollY / g_scrollMax);
        fillRR(W - 8.f * s, sbY, 4.f * s, sbH, 2.f * s, hex(0x38BDF8, 0.45f));
    }
}

}  // namespace

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int pw, int ph) {
    g_win = win;
    g_ren = ren;
    if (pw > 0 && ph > 0) {
        g_pw = pw; g_ph = ph;
        const bool phoneNarrow = (pw < ph) || (pw < 760);
        g_s = phoneNarrow ? clampf((float)pw / 410.f, 0.72f, 3.2f) : clampf((float)pw / 840.f, 0.72f, 2.5f);
    }
    g_open = true;
    g_mouseDown = false;
    g_dragging = false;
    g_click = false;
    g_scrollY = 0.f;
    g_scrollVel = 0.f;
    g_filterIdx = 0;
    g_reviewSessionId = 0;
    g_reviewReq.clear();
}

void close() {
    g_open = false;
    g_mouseDown = false;
    g_dragging = false;
    g_click = false;
}

bool isOpen() { return g_open; }

void addRecord(const Record& rec) {
    auto& vec = recordStore();
    vec.insert(vec.begin(), rec);
}

void clearRecords() {
    recordStore().clear();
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
    if (pw > 0 && ph > 0) {
        g_pw = pw; g_ph = ph;
        const bool phoneNarrow = (pw < ph) || (pw < 760);
        g_s = phoneNarrow ? clampf((float)pw / 410.f, 0.72f, 3.2f) : clampf((float)pw / 840.f, 0.72f, 2.5f);
    }
    if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_MOTION) {
        g_seenFinger = true;
    }
    if (g_seenFinger &&
        ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
         ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID))) {
        return;
    }

    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) close();
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT && inside) {
                g_mouseDown = true; g_dragging = false; g_scrollVel = 0.f; g_dragDY = 0.f;
                g_mx = g_downX = lx; g_my = g_downY = ly;
            }
            break;
        case SDL_EVENT_FINGER_DOWN:
            if (inside) {
                g_mouseDown = true; g_dragging = false; g_scrollVel = 0.f; g_dragDY = 0.f;
                g_mx = g_downX = lx; g_my = g_downY = ly;
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                g_mx = lx; g_my = ly;
                if (g_mouseDown && !g_dragging && inside) {
                    g_click = true; g_clickX = lx; g_clickY = ly;
                }
                g_mouseDown = false; g_dragging = false;
            }
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            g_mx = lx; g_my = ly;
            if (e.type == SDL_EVENT_FINGER_UP && g_mouseDown && !g_dragging && inside) {
                g_click = true; g_clickX = lx; g_clickY = ly;
            }
            g_mouseDown = false; g_dragging = false;
            break;
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_FINGER_MOTION: {
            float prevY = g_my;
            g_mx = lx; g_my = ly;
            if (g_mouseDown) {
                if (!g_dragging && std::hypot(lx - g_downX, ly - g_downY) > 7.f * g_s) g_dragging = true;
                if (g_dragging) {
                    float dy = ly - prevY;
                    g_scrollY -= dy;
                    g_dragDY += dy;
                }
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
    if (pw > 0 && ph > 0) {
        g_pw = pw; g_ph = ph;
        const bool phoneNarrow = (pw < ph) || (pw < 760);
        g_s = phoneNarrow ? clampf((float)pw / 410.f, 0.72f, 3.2f) : clampf((float)pw / 840.f, 0.72f, 2.5f);
    }

    if (g_mouseDown && g_dragging) {
        float v = -g_dragDY / std::max(g_dt, 0.004f);
        g_scrollVel = g_scrollVel * 0.6f + v * 0.4f;
        g_dragDY = 0.f;
    } else if (!g_mouseDown) {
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
