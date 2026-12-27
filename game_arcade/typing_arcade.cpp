#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>
#include "typing_arcade.hpp"
#include "typing_space.hpp"
#include "bubble_typer.hpp"
#include "type_or_die.hpp"

namespace TypingArcade {
namespace Hub {

struct Col { Uint8 r, g, b, a; };
struct R { float x, y, w, h; };

static SDL_Renderer* rd = nullptr;
static int W = 1280, H = 720;
static float U = 1.0f;       // everything scales by U, so any screen size works
static bool land = true;     // wide screen: 3 columns, tall screen: 3 rows

static Col C(int r, int g, int b, int a = 255) { return Col{(Uint8)r, (Uint8)g, (Uint8)b, (Uint8)a}; }
static Col lerpC(Col a, Col b, float t) {
    return Col{(Uint8)(a.r + (b.r - a.r) * t), (Uint8)(a.g + (b.g - a.g) * t),
               (Uint8)(a.b + (b.b - a.b) * t), (Uint8)(a.a + (b.a - a.a) * t)};
}
static SDL_FColor fc(Col c) { return SDL_FColor{c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f}; }

// ---------------- primitives ----------------

static void vgrad(float x, float y, float w, float h, Col a, Col b) {
    SDL_Vertex v[4];
    float xs[4] = {x, x + w, x, x + w}, ys[4] = {y, y, y + h, y + h};
    Col cs[4] = {a, a, b, b};
    for (int i = 0; i < 4; ++i) {
        v[i].position = SDL_FPoint{xs[i], ys[i]};
        v[i].color = fc(cs[i]);
        v[i].tex_coord = SDL_FPoint{0, 0};
    }
    int idx[6] = {0, 1, 2, 2, 1, 3};
    SDL_RenderGeometry(rd, nullptr, v, 4, idx, 6);
}

static void buildRR(float x, float y, float w, float h, float r,
                    std::vector<SDL_FPoint>& pts, std::vector<SDL_FPoint>& norms) {
    pts.clear(); norms.clear();
    if (w <= 0 || h <= 0) return;
    r = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f));
    const int seg = std::max(3, std::min(10, (int)std::ceil(r * 0.45f)));
    const float cx[4] = {x + w - r, x + r, x + r, x + w - r};
    const float cy[4] = {y + r, y + r, y + h - r, y + h - r};
    const float a0[4] = {-1.5707963f, 3.1415926f, 1.5707963f, 0.0f};
    const float a1[4] = {0.0f, 4.7123889f, 3.1415926f, 1.5707963f};
    // Build clockwise perimeter: TR -> BR -> BL -> TL
    const int order[4] = {0, 3, 2, 1};
    const float angS[4] = {-1.5707963f, 0.0f, 1.5707963f, 3.1415926f};
    (void)a0; (void)a1;
    for (int k = 0; k < 4; ++k) {
        int c = order[k];
        float st = angS[k];
        for (int i = 0; i <= seg; ++i) {
            float a = st + (1.5707963f * i) / seg;
            float nx = std::cos(a), ny = std::sin(a);
            pts.push_back({cx[c] + nx * r, cy[c] + ny * r});
            norms.push_back({nx, ny});
        }
    }
}

static void rround(float x, float y, float w, float h, float r, Col c) {
    if (w <= 0 || h <= 0 || c.a == 0) return;
    static std::vector<SDL_FPoint> pts, norms;
    buildRR(x, y, w, h, r, pts, norms);
    int n = (int)pts.size();
    if (n < 3) return;
    float mx = x + w * 0.5f, my = y + h * 0.5f;
    static std::vector<SDL_Vertex> v;
    static std::vector<int> idx;
    v.clear(); idx.clear();
    SDL_FColor fi = fc(c), fo = fc(Col{c.r, c.g, c.b, 0});
    v.push_back(SDL_Vertex{{mx, my}, fi, {0, 0}});
    for (int i = 0; i < n; ++i)
        v.push_back(SDL_Vertex{{pts[i].x - norms[i].x * 0.5f, pts[i].y - norms[i].y * 0.5f}, fi, {0, 0}});
    for (int i = 0; i < n; ++i)
        v.push_back(SDL_Vertex{{pts[i].x + norms[i].x * 0.5f, pts[i].y + norms[i].y * 0.5f}, fo, {0, 0}});
    for (int i = 0; i < n; ++i) {
        int nxt = (i + 1) % n;
        idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + nxt);
        idx.push_back(1 + i); idx.push_back(1 + n + i); idx.push_back(1 + nxt);
        idx.push_back(1 + nxt); idx.push_back(1 + n + i); idx.push_back(1 + n + nxt);
    }
    SDL_RenderGeometry(rd, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

static void rrStroke(float x, float y, float w, float h, float r, float bw, Col c) {
    if (w <= 0 || h <= 0 || bw <= 0 || c.a == 0) return;
    static std::vector<SDL_FPoint> pts, norms;
    buildRR(x, y, w, h, r, pts, norms);
    int n = (int)pts.size();
    if (n < 3) return;
    bw = std::max(1.0f, bw);
    const float off[4] = {0.5f, -0.5f, -(bw - 0.5f), -(bw + 0.5f)};
    const float al[4] = {0.0f, 1.0f, 1.0f, 0.0f};
    static std::vector<SDL_Vertex> v;
    static std::vector<int> idx;
    v.clear(); idx.clear();
    SDL_FColor base = fc(c);
    for (int k = 0; k < 4; ++k) {
        SDL_FColor ck = {base.r, base.g, base.b, base.a * al[k]};
        for (int i = 0; i < n; ++i)
            v.push_back(SDL_Vertex{{pts[i].x + norms[i].x * off[k], pts[i].y + norms[i].y * off[k]}, ck, {0, 0}});
    }
    for (int k = 0; k < 3; ++k) {
        int b0 = k * n, b1 = (k + 1) * n;
        for (int i = 0; i < n; ++i) {
            int nxt = (i + 1) % n;
            idx.push_back(b0 + i); idx.push_back(b1 + i); idx.push_back(b0 + nxt);
            idx.push_back(b0 + nxt); idx.push_back(b1 + i); idx.push_back(b1 + nxt);
        }
    }
    SDL_RenderGeometry(rd, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

static void rrShadow(float x, float y, float w, float h, float r, float dx, float dy, float spread, Col c) {
    if (w <= 0 || h <= 0 || spread <= 0 || c.a == 0) return;
    static std::vector<SDL_FPoint> pts, norms;
    buildRR(x, y, w, h, r, pts, norms);
    int n = (int)pts.size();
    if (n < 3) return;
    static const float fo[4] = {0.0f, 0.33f, 0.66f, 1.0f};
    static const float fa[4] = {1.0f, 0.42f, 0.10f, 0.0f};
    static std::vector<SDL_Vertex> v;
    static std::vector<int> idx;
    v.clear(); idx.clear();
    SDL_FColor base = fc(c);
    for (int k = 0; k < 4; ++k) {
        SDL_FColor ck = {base.r, base.g, base.b, base.a * fa[k]};
        for (int i = 0; i < n; ++i) {
            v.push_back(SDL_Vertex{{pts[i].x + dx + norms[i].x * spread * fo[k],
                                    pts[i].y + dy + norms[i].y * spread * fo[k]}, ck, {0, 0}});
        }
    }
    for (int k = 0; k < 3; ++k) {
        int b0 = k * n, b1 = (k + 1) * n;
        for (int i = 0; i < n; ++i) {
            int nxt = (i + 1) % n;
            idx.push_back(b0 + i); idx.push_back(b1 + i); idx.push_back(b0 + nxt);
            idx.push_back(b0 + nxt); idx.push_back(b1 + i); idx.push_back(b1 + nxt);
        }
    }
    SDL_RenderGeometry(rd, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

static void rrTextured(SDL_Texture* tex, float x, float y, float w, float h, float r) {
    if (!tex || w <= 0 || h <= 0) return;
    static std::vector<SDL_FPoint> pts, norms;
    buildRR(x, y, w, h, r, pts, norms);
    int n = (int)pts.size();
    if (n < 3) return;
    auto mk = [&](float px, float py, float a) {
        float u = std::max(0.0f, std::min(1.0f, (px - x) / w));
        float vv = std::max(0.0f, std::min(1.0f, (py - y) / h));
        return SDL_Vertex{{px, py}, {1.0f, 1.0f, 1.0f, a}, {u, vv}};
    };
    static std::vector<SDL_Vertex> v;
    static std::vector<int> idx;
    v.clear(); idx.clear();
    v.push_back(mk(x + w * 0.5f, y + h * 0.5f, 1.0f));
    for (int i = 0; i < n; ++i) v.push_back(mk(pts[i].x - norms[i].x * 0.5f, pts[i].y - norms[i].y * 0.5f, 1.0f));
    for (int i = 0; i < n; ++i) v.push_back(mk(pts[i].x + norms[i].x * 0.5f, pts[i].y + norms[i].y * 0.5f, 0.0f));
    for (int i = 0; i < n; ++i) {
        int nxt = (i + 1) % n;
        idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + nxt);
        idx.push_back(1 + i); idx.push_back(1 + n + i); idx.push_back(1 + nxt);
        idx.push_back(1 + nxt); idx.push_back(1 + n + i); idx.push_back(1 + n + nxt);
    }
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureColorMod(tex, 255, 255, 255);
    SDL_SetTextureAlphaMod(tex, 255);
    SDL_RenderGeometry(rd, tex, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

// ---------------- text (small cache, rebuilt when the scale changes) ----------------
struct TE { SDL_Texture* t; int w, h; };
static std::unordered_map<std::string, TE> tcache;
static TTF_Font* fnt[3] = {nullptr, nullptr, nullptr};   // 0 title, 1 heading, 2 body
static float fontU = -1.0f;
static bool fontLand = true;
static bool fontTried = false;

static const char* kFonts[] = {
    "/system/fonts/Roboto-Regular.ttf", "/system/fonts/NotoSans-Regular.ttf", "/system/fonts/DroidSans.ttf",
    "Roboto-Regular.ttf", "NotoSans-Regular.ttf", "font.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "C:/Windows/Fonts/arial.ttf", "/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial.ttf"
};

static TTF_Font* openFont(float px, bool bold) {
    for (const char* path : kFonts) {
        TTF_Font* f = TTF_OpenFont(path, px);
        if (f) {
            if (bold) TTF_SetFontStyle(f, TTF_STYLE_BOLD);
            TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
            return f;
        }
    }
    return nullptr;
}

static void clearText() {
    for (auto& kv : tcache) if (kv.second.t) SDL_DestroyTexture(kv.second.t);
    tcache.clear();
}

static void buildFonts() {
    clearText();
    for (TTF_Font*& f : fnt) { if (f) TTF_CloseFont(f); f = nullptr; }
    fnt[0] = openFont(std::max(16.0f, (land ? 56.0f : 38.0f) * U), true);
    fnt[1] = openFont(std::max(15.0f, 31.0f * U), true);
    fnt[2] = openFont(std::max(15.0f, 21.5f * U), false);
    fontU = U;
    fontLand = land;
    fontTried = true;
}

static SDL_Texture* getTex(int f, const std::string& s, int& w, int& h) {
    w = h = 0;
    if (f < 0 || f >= 3 || !fnt[f] || s.empty()) return nullptr;
    if (tcache.size() > 200) clearText();
    std::string key;
    key.reserve(1 + s.size());
    key.push_back(static_cast<char>('0' + f));
    key.append(s);
    auto it = tcache.find(key);
    if (it != tcache.end()) { w = it->second.w; h = it->second.h; return it->second.t; }
    SDL_Surface* sf = TTF_RenderText_Blended(fnt[f], s.c_str(), 0, SDL_Color{255, 255, 255, 255});
    if (!sf) return nullptr;
    SDL_Texture* t = SDL_CreateTextureFromSurface(rd, sf);
    w = sf->w; h = sf->h;
    SDL_DestroySurface(sf);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    tcache.emplace(std::move(key), TE{t, w, h});
    return t;
}

// anchor: 0 left, 1 center, 2 right. cy = vertical center.
static float text(int f, const std::string& s, float x, float cy, int anchor, Col c) {
    int w, h;
    SDL_Texture* t = getTex(f, s, w, h);
    if (!t) return 0;
    float dx = anchor == 1 ? x - w / 2.0f : (anchor == 2 ? x - w : x);
    SDL_SetTextureScaleMode(t, SDL_SCALEMODE_NEAREST);
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
    SDL_FRect d{std::round(dx), std::round(cy - h / 2.0f), (float)w, (float)h};
    SDL_RenderTexture(rd, t, nullptr, &d);
    return (float)w;
}

static int textW(int f, const std::string& s) {
    if (f < 0 || f >= 3 || !fnt[f] || s.empty()) return 0;
    int w = 0, h = 0;
    TTF_GetStringSize(fnt[f], s.c_str(), 0, &w, &h);
    return w;
}

// Draws text constrained to maxW; steps down one font slot before proportional fit to stay crisp.
static float textFit(int f, const std::string& s, float x, float cy, float maxW, int anchor, Col c) {
    if (maxW <= 4.0f) return 0.0f;
    int useF = f;
    if (useF == 0 && textW(0, s) > maxW && textW(1, s) <= maxW) useF = 1;
    else if (useF == 1 && textW(1, s) > maxW) useF = 2;
    int w = 0, h = 0;
    SDL_Texture* t = getTex(useF, s, w, h);
    if (!t) return 0.0f;
    float dw = (float)w, dh = (float)h;
    bool scaled = false;
    if (dw > maxW) {
        float k = maxW / dw;
        dw = maxW;
        dh = std::max(1.0f, dh * k);
        scaled = true;
    }
    float dx = anchor == 1 ? x - dw * 0.5f : (anchor == 2 ? x - dw : x);
    SDL_SetTextureScaleMode(t, scaled ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
    SDL_FRect d{scaled ? dx : std::round(dx), scaled ? (cy - dh * 0.5f) : std::round(cy - dh * 0.5f), dw, dh};
    SDL_RenderTexture(rd, t, nullptr, &d);
    return dw;
}

// word-wrap inside maxW; stops before passing limitY. y = center of first line.
static void wrap(int f, const std::string& s, float x, float y, float maxW, float limitY, Col c) {
    if (!fnt[f]) return;
    float lh = TTF_GetFontHeight(fnt[f]) * 1.12f;
    static std::string line, word, t;
    static std::vector<std::string> words;
    line.clear(); word.clear(); words.clear();
    for (char ch : s) {
        if (ch == ' ') { if (!word.empty()) words.push_back(word); word.clear(); }
        else word += ch;
    }
    if (!word.empty()) words.push_back(word);
    for (const std::string& w : words) {
        t = line.empty() ? w : line + " " + w;
        if (!line.empty() && textW(f, t) > maxW) {
            if (y + lh / 2 > limitY) return;
            text(f, line, x, y, 0, c);
            y += lh;
            line = w;
        } else line = t;
    }
    if (!line.empty() && y + lh / 2 <= limitY) text(f, line, x, y, 0, c);
}

// ---------------- layout + cards ----------------
struct GameInfo { const char* name; const char* tag; const char* how; Col accent; };
static const GameInfo GI[3] = {
    {"TYPING SPACE", "Shoot down alien ships", "Type each ship's word before it reaches you. Seven enemy types, levels and fever combos.", {110, 231, 255, 255}},
    {"BUBBLE TYPER", "Pop the bubbles", "Type the letter on each bubble before it floats away. Shift for capitals, plus power-up bubbles.", {74, 168, 255, 255}},
    {"TYPE OR DIE", "Save the crowd", "Meteors fall on the crowd. Type each word before it lands. Three impacts and it is over.", {255, 154, 60, 255}}
};

static R bannerR;
static R cardR[3];

static int g_sel = 0;
static SDL_Texture* ptex[3] = {nullptr, nullptr, nullptr};   // each game's menu preview, rendered ONCE
static int ptw[3] = {0, 0, 0}, pth[3] = {0, 0, 0};
static int pWantW[3] = {0, 0, 0}, pWantH[3] = {0, 0, 0}, pWantN[3] = {0, 0, 0};
static bool pFailed[3] = {false, false, false};

// Bump this whenever a game's menu artwork changes so old cached thumbnails are ignored.
static const int kPreviewCacheVersion = 1;

// Small mismatch is fine because the preview is stretched into the card frame anyway;
// this prevents layout jitter from re-baking the previews every frame.
static bool previewSizeClose(int a, int b) {
    int d = std::abs(a - b);
    return d <= std::max(3, std::max(a, b) / 40);
}

static std::string previewCachePath(int i) {
    static bool init = false;
    static std::string dir;
    if (!init) {
        init = true;
        if (char* p = SDL_GetPrefPath("TypingMaestro", "Arcade")) {
            dir = p;
            SDL_free(p);
        }
    }
    if (dir.empty()) return {};
    return dir + "hubpreview_v" + std::to_string(kPreviewCacheVersion) + "_" +
           std::to_string(i) + ".png";
}

// Persistent preview cache: first run bakes the three previews once and stores them as
// PNGs in the app's prefs dir; every later hub open / app launch loads them immediately.
static bool loadCachedPreview(int i, int iw, int ih) {
    std::string path = previewCachePath(i);
    if (path.empty()) return false;
    SDL_Surface* sf = SDL_LoadPNG(path.c_str());
    if (!sf) return false;
    if (!previewSizeClose(sf->w, iw) || !previewSizeClose(sf->h, ih)) {
        SDL_DestroySurface(sf);
        return false;
    }
    SDL_Texture* t = SDL_CreateTextureFromSurface(rd, sf);
    SDL_DestroySurface(sf);
    if (!t) return false;
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_NONE);
    if (ptex[i]) SDL_DestroyTexture(ptex[i]);
    ptex[i] = t;
    ptw[i] = iw;
    pth[i] = ih;
    pFailed[i] = false;
    return true;
}

// Renders the game's own menu preview into a texture one time (static banner).
// It is stepped for ~1.4 s of game time first, so the menu has fully faded in.
static void renderPreview(int i, int iw, int ih, float S) {
    if (ptex[i]) SDL_DestroyTexture(ptex[i]);
    ptex[i] = SDL_CreateTexture(rd, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, iw, ih);
    ptw[i] = iw; pth[i] = ih;
    if (!ptex[i]) { pFailed[i] = true; return; }
    SDL_SetTextureBlendMode(ptex[i], SDL_BLENDMODE_NONE);
    SDL_Texture* prevTarget = SDL_GetRenderTarget(rd);
    if (!SDL_SetRenderTarget(rd, ptex[i])) {
        SDL_DestroyTexture(ptex[i]);
        ptex[i] = nullptr;
        pFailed[i] = true;
        return;
    }
    pFailed[i] = false;
    SDL_SetRenderDrawColor(rd, 4, 6, 14, 255);
    SDL_RenderClear(rd);
    if (i == 0) { TypingSpace::hubPrepare(rd, W, H); TypingSpace::hubRender(iw, ih, S, 14); }
    else if (i == 1) { BubbleTyper::hubPrepare(rd, W, H); BubbleTyper::hubRender(iw, ih, S, 14); }
    else { TypeOrDie::hubPrepare(rd, W, H); TypeOrDie::hubRender(iw, ih, S, 14); }
    SDL_Surface* shot = SDL_RenderReadPixels(rd, nullptr);
    SDL_SetRenderTarget(rd, prevTarget);
    if (shot) {
        std::string path = previewCachePath(i);
        if (!path.empty()) {
            std::string tmp = path + ".tmp";
            if (SDL_SavePNG(shot, tmp.c_str())) {
                std::remove(path.c_str());
                if (std::rename(tmp.c_str(), path.c_str()) != 0) std::remove(tmp.c_str());
            }
        }
        SDL_DestroySurface(shot);
    }
}

// The banner IS the game's own menu preview (the left half of its menu screen).
static void drawCard(int i) {
    float e = (i == g_sel) ? 1.0f : 0.0f;   // selected card just gets a brighter border (no animation)
    R c = cardR[i];
    const GameInfo& gi = GI[i];
    float rad = std::max(10.0f, 16.0f * U), bw = (1.5f + 2.5f * e) * U;
    rrShadow(c.x, c.y, c.w, c.h, rad, 2 * U, 6 * U, 14 * U, C(0, 0, 0, 95));
    rround(c.x, c.y, c.w, c.h, rad, C(8, 11, 28));

    float h1 = fnt[1] ? (float)TTF_GetFontHeight(fnt[1]) : 16.0f;
    float h2 = fnt[2] ? (float)TTF_GetFontHeight(fnt[2]) : 14.0f;
    float in = std::max(6.0f, 10.0f * U);
    float pillH = std::max(38.0f, 44.0f * U);
    float ax, ay, aw, ah, tx = 0, tw = 0, pillW, px, py;
    float titlePad = std::max(4.0f, 6.0f * U);
    float gapTB = std::max(2.0f, 3.0f * U);
    float gapBP = std::max(5.0f, 8.0f * U);
    bool showTag = false;
    if (land) {
        float innerH = std::max(8.0f, c.h - 2.0f * in);
        float stripWithTag = titlePad + h1 + gapTB + h2 + gapBP + pillH + titlePad * 0.5f;
        float stripNoTag   = titlePad + h1 + gapBP + pillH + titlePad * 0.5f;
        showTag = (innerH - stripWithTag) >= std::max(72.0f, innerH * 0.42f);
        float strip = showTag ? stripWithTag : stripNoTag;
        ax = c.x + in; ay = c.y + in; aw = std::max(8.0f, c.w - 2.0f * in);
        ah = std::max(8.0f, innerH - strip);
        pillW = std::min(aw, std::max(108.0f, 230.0f * U));
        px = c.x + c.w * 0.5f - pillW * 0.5f;
        py = ay + ah + strip - pillH - titlePad * 0.5f;
    } else {
        ay = c.y + in; ah = std::max(8.0f, c.h - 2.0f * in); ax = c.x + in;
        aw = std::max(8.0f, std::min((c.w - 2.0f * in) * 0.52f, ah * 0.95f));
        tx = ax + aw + std::max(10.0f, 16.0f * U);
        tw = std::max(8.0f, c.x + c.w - in - tx - 6.0f * U);
        pillW = std::min(tw, std::max(100.0f, 190.0f * U));
        px = tx;
        py = c.y + c.h - in - pillH - std::max(3.0f, 6.0f * U);
    }

    int iw = std::max(8, (int)aw), ih = std::max(8, (int)ah);
    float S = std::min(ih / 720.0f, iw / 440.0f);   // game world is 720 units tall; keep its content in view
    bool sizeClose = previewSizeClose(ptw[i], iw) && previewSizeClose(pth[i], ih);
    bool havePreview = ptex[i] && sizeClose;
    bool failedSameSize = pFailed[i] && sizeClose;
    if (!havePreview && !failedSameSize) {
        if (loadCachedPreview(i, iw, ih)) {
            pWantN[i] = 0;
        } else if (!ptex[i]) {
            // First-ever run: bake this preview now (and persist it), so no placeholder is shown.
            renderPreview(i, iw, ih, S);
            pWantN[i] = 0;
        } else {
            // Window resized: wait for the new size to settle before re-baking.
            if (pWantW[i] == iw && pWantH[i] == ih) pWantN[i]++;
            else { pWantW[i] = iw; pWantH[i] = ih; pWantN[i] = 1; }
            if (pWantN[i] >= 2) {
                pWantN[i] = 0;
                renderPreview(i, iw, ih, S);
            }
        }
    }
    float artRad = std::max(4.0f, rad - in * 0.6f);
    if (ptex[i]) {
        rrTextured(ptex[i], std::floor(ax), std::floor(ay), (float)iw, (float)ih, artRad);
    } else {
        rround(std::floor(ax), std::floor(ay), (float)iw, (float)ih, artRad, C(12, 16, 40));
    }

    if (land) {
        float tyTitle = ay + ah + titlePad + h1 * 0.5f;
        textFit(1, gi.name, c.x + c.w * 0.5f, tyTitle, aw - 6.0f, 1, Col{255, 255, 255, 255});
        if (showTag) {
            float tyTag = tyTitle + h1 * 0.5f + gapTB + h2 * 0.5f;
            textFit(2, gi.tag, c.x + c.w * 0.5f, tyTag, aw - 6.0f, 1, gi.accent);
        }
    } else {
        float y0 = ay + std::max(h1 * 0.55f, 16.0f * U);
        textFit(1, gi.name, tx, y0, tw, 0, Col{255, 255, 255, 255});
        float yTag = y0 + h1 * 0.55f + h2 * 0.6f + 2.0f;
        if (yTag + h2 * 0.5f < py - 4.0f) {
            textFit(2, gi.tag, tx, yTag, tw, 0, gi.accent);
            float yHow = yTag + h2 * 1.15f + 4.0f;
            if (yHow + h2 * 0.5f <= py - 4.0f)
                wrap(2, gi.how, tx, yHow, tw, py - 4.0f, C(210, 220, 248));
        }
    }
    rround(px, py, pillW, pillH, pillH * 0.5f, e > 0 ? Col{255, 255, 255, 255} : Col{238, 244, 255, 255});
    int playFont = (h1 + 8.0f <= pillH) ? 1 : 2;
    textFit(playFont, "PLAY", px + pillW * 0.5f, py + pillH * 0.5f, pillW - 16.0f, 1, C(15, 23, 82));
    rrStroke(c.x, c.y, c.w, c.h, rad, std::max(1.5f, bw), lerpC(C(96, 118, 192), Col{255, 255, 255, 255}, e));
}

static int hit(float x, float y) {
    for (int i = 0; i < 3; ++i)
        if (x >= cardR[i].x && x < cardR[i].x + cardR[i].w && y >= cardR[i].y && y < cardR[i].y + cardR[i].h) return i;
    return -1;
}


static void invalidate() {
    for (int k = 0; k < 3; ++k) {
        if (ptex[k]) SDL_DestroyTexture(ptex[k]);
        ptex[k] = nullptr; ptw[k] = pth[k] = 0;
        pWantW[k] = pWantH[k] = pWantN[k] = 0;
        pFailed[k] = false;
    }
    clearText();
    fontU = -1.0f;
    fontTried = false;
}

static bool e_hasFinger = false;
static SDL_FingerID e_fingerId = 0;

static void shutdown() {
    invalidate();
    for (TTF_Font*& f : fnt) { if (f) TTF_CloseFont(f); f = nullptr; }
    e_hasFinger = false;
}

static std::string e_userName = "Maestro";
static int e_down = -1;
static bool e_backDown = false;
static bool e_backHov = false;
static int e_pickOut = -1;
static bool e_closeOut = false;

static R backR;
static float headerPad = 16.f, headerH = 48.f;

static void layoutSize(int pw, int ph) {
    W = std::max(1, pw); H = std::max(1, ph);
    land = W >= H * 1.1f;
    U = land ? std::min(W / 1160.0f, H / 640.0f) : std::min(W / 680.0f, H / 1200.0f);
    U = std::max(0.82f, U);
    float pad = std::max(12.0f, 22.0f * U);
    // Keep the back button a comfortable touch target even at small portrait scales.
    float bw = std::max((land ? 140.0f : 148.0f) * U, 116.f), bh = std::max((land ? 38.0f : 40.0f) * U, 44.f);
    float headH = std::max((land ? 80.f : 72.f) * U, bh + 12.f);
    headerPad = pad; headerH = headH;
    float ip = std::max(8.0f, 14.0f * U), g = std::max(8.0f, 14.0f * U);
    float maxBW = W - 2 * pad, maxBH = H - pad - (pad + headH);
    float iw = std::max(60.0f, maxBW - 2 * ip), ih = std::max(60.0f, maxBH - 2 * ip);
    if (land) {
        float cw = std::min((iw - 2 * g) / 3.0f, ih * 0.92f);
        // Cap card height aspect ratio so 4:3 / near-square tablets don't get ultra-tall skinny strips.
        float ch = std::min(ih, std::max(cw * 1.06f, std::min(ih * 0.78f, cw * 1.45f)));
        cw = std::min(cw, ch);
        float totalW = 3 * cw + 2 * g;
        float bx = (W - totalW) * 0.5f;
        float by = (pad + headH) + (maxBH - ch) * 0.5f;
        bannerR = R{bx - ip, by - ip, totalW + 2 * ip, ch + 2 * ip};
        for (int i = 0; i < 3; ++i) cardR[i] = R{bx + i * (cw + g), by, cw, ch};
    } else {
        float ch = std::min((ih - 2 * g) / 3.0f, iw * 0.66f);
        float cw = std::min(iw, ch * 1.55f);
        ch *= 0.6f;   // phone mode: 40% shorter cards while keeping the full card width
        float totalH = 3 * ch + 2 * g;
        float bx = (W - cw) * 0.5f;
        float by = (pad + headH) + (maxBH - totalH) * 0.5f;
        bannerR = R{bx - ip, by - ip, cw + 2 * ip, totalH + 2 * ip};
        for (int i = 0; i < 3; ++i) cardR[i] = R{bx, by + i * (ch + g), cw, ch};
    }
    backR = R{W - pad - bw, pad + headH * 0.5f - bh * 0.5f, bw, bh};
}
static bool hitBack(float x, float y) {
    return x >= backR.x && x < backR.x + backR.w && y >= backR.y && y < backR.y + backR.h;
}
void embedInit(SDL_Renderer* r, int pw, int ph) {
    rd = r; e_down = -1; e_backDown = false; e_backHov = false; e_pickOut = -1; e_closeOut = false; e_hasFinger = false;
    layoutSize(pw, ph);
}
void embedOnEvent(const SDL_Event& e, float lx, float ly, bool inside) {
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN: {
        if (e.key.repeat) break;
        SDL_Keycode k = e.key.key;
        if (k == SDLK_ESCAPE || k == SDLK_AC_BACK) { e_closeOut = true; }
        else if (k == SDLK_1) { g_sel = 0; e_pickOut = 0; }
        else if (k == SDLK_2) { g_sel = 1; e_pickOut = 1; }
        else if (k == SDLK_3) { g_sel = 2; e_pickOut = 2; }
        else if (k == SDLK_RETURN || k == SDLK_KP_ENTER || k == SDLK_SPACE) { e_pickOut = g_sel; }
        else if (k == SDLK_RIGHT || k == SDLK_DOWN) g_sel = (g_sel + 1) % 3;
        else if (k == SDLK_LEFT || k == SDLK_UP) g_sel = (g_sel + 2) % 3;
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (inside) {
            int h = hit(lx, ly); if (h >= 0) g_sel = h;
            e_backHov = hitBack(lx, ly);
        } else {
            e_backHov = false;
        }
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (!e_hasFinger || e.tfinger.fingerID != e_fingerId) break;
        if (inside) {
            int h = hit(lx, ly); if (h >= 0) g_sel = h;
            e_backHov = hitBack(lx, ly);
        } else {
            e_backHov = false;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button != SDL_BUTTON_LEFT || !inside) break;
        e_backDown = hitBack(lx, ly);
        e_down = e_backDown ? -1 : hit(lx, ly);
        if (e_down >= 0) g_sel = e_down;
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button != SDL_BUTTON_LEFT) break;
        if (inside) {
            if (e_backDown && hitBack(lx, ly)) e_closeOut = true;
            else { int h = hit(lx, ly); if (h >= 0 && h == e_down) { g_sel = h; e_pickOut = h; } }
        }
        e_down = -1; e_backDown = false;
        break;
    case SDL_EVENT_FINGER_DOWN:
        if (!inside || e_hasFinger) break;
        e_hasFinger = true; e_fingerId = e.tfinger.fingerID;
        e_backDown = hitBack(lx, ly);
        e_down = e_backDown ? -1 : hit(lx, ly);
        if (e_down >= 0) g_sel = e_down;
        break;
    case SDL_EVENT_FINGER_UP:
        if (!e_hasFinger || e.tfinger.fingerID != e_fingerId) break;
        e_hasFinger = false;
        if (inside) {
            if (e_backDown && hitBack(lx, ly)) e_closeOut = true;
            else { int h = hit(lx, ly); if (h >= 0 && h == e_down) { g_sel = h; e_pickOut = h; } }
        }
        e_down = -1; e_backDown = false;
        break;
    case SDL_EVENT_FINGER_CANCELED:
        if (e_hasFinger && e.tfinger.fingerID == e_fingerId) {
            e_hasFinger = false; e_down = -1; e_backDown = false; e_backHov = false;
        }
        break;
    case SDL_EVENT_RENDER_TARGETS_RESET:
    case SDL_EVENT_RENDER_DEVICE_RESET:
        invalidate();
        TypingSpace::hubInvalidate(); BubbleTyper::hubInvalidate(); TypeOrDie::hubInvalidate();
        break;
    default: break;
    }
}
void embedDraw(SDL_Renderer* r, int pw, int ph) {
    rd = r;
    layoutSize(pw, ph);
    if (std::fabs(fontU - U) > 0.002f || fontLand != land || (!fontTried && !fnt[0])) buildFonts();
    vgrad(0, 0, (float)W, (float)H, C(8, 10, 28), C(22, 12, 52));
    float pad = headerPad, headH = headerH;
    // Exclude backR from title bounds so the header title never collides with < Back Home.
    float titleMaxRight = backR.x - std::max(12.0f, 14.0f * U);
    float titleAvailW = std::max(40.0f, titleMaxRight - pad);
    float titleY = pad + headH * 0.5f;
    int tw0 = textW(0, "TYPING ARCADE");
    if (land && W * 0.5f + tw0 * 0.5f <= titleMaxRight) {
        text(0, "TYPING ARCADE", W * 0.5f, titleY, 1, C(255, 255, 255));
    } else {
        float useW = std::min((float)tw0, titleAvailW);
        float tx0 = land ? std::max(pad, (pad + titleMaxRight - useW) * 0.5f) : pad;
        textFit(0, "TYPING ARCADE", tx0, titleY, titleAvailW, 0, C(255, 255, 255));
    }
    rround(backR.x, backR.y, backR.w, backR.h, backR.h * 0.5f,
           e_backHov ? C(75, 92, 175, 255) : C(36, 44, 108, 255));
    textFit(2, "< Back Home", backR.x + backR.w * 0.5f, backR.y + backR.h * 0.5f, backR.w - 16.0f, 1, C(235, 242, 255));
    rround(bannerR.x, bannerR.y, bannerR.w, bannerR.h, std::max(14.0f, 26.0f * U), C(24, 30, 88));
    for (int i = 0; i < 3; ++i) drawCard(i);
}
}  // namespace Hub

namespace Embed {
enum Screen { SCR_HUB = 0, SCR_SPACE = 1, SCR_BUBBLE = 2, SCR_DIE = 3 };
static Screen cur = SCR_HUB;
static SDL_Renderer* s_rd = nullptr;
static int s_pw = 900, s_ph = 680, s_fw = 1280, s_fh = 720;
static bool s_open = false;
static bool s_seenFinger = false;

static void launchGame(int idx) {
    if (!s_rd) return;
    if (idx == 0) { cur = SCR_SPACE; TypingSpace::enterEmbed(s_rd, s_fw, s_fh); }
    else if (idx == 1) { cur = SCR_BUBBLE; BubbleTyper::enterEmbed(s_rd, s_fw, s_fh); }
    else { cur = SCR_DIE; TypeOrDie::enterEmbed(s_rd, s_fw, s_fh); }
}
static void closeActiveGame() {
    if (cur == SCR_SPACE) TypingSpace::leaveEmbed();
    else if (cur == SCR_BUBBLE) BubbleTyper::leaveEmbed();
    else if (cur == SCR_DIE) TypeOrDie::leaveEmbed();
    cur = SCR_HUB;
}
void open(SDL_Renderer* rd, int pw, int ph, int fw, int fh, const std::string& playerName) {
    if (!playerName.empty()) Hub::e_userName = playerName;
    s_rd = rd; s_pw = std::max(64, pw); s_ph = std::max(64, ph);
    s_fw = std::max(64, fw); s_fh = std::max(64, fh);
    if (!s_open) {
        s_open = true;
        cur = SCR_HUB;
        Hub::embedInit(rd, s_pw, s_ph);
    }
}
void setUserName(const std::string& name) {
    if (!name.empty()) Hub::e_userName = name;
}
void close() {
    if (!s_open) return;
    closeActiveGame();
    s_open = false;
}
bool isOpen() { return s_open; }
bool inHub() { return s_open && cur == SCR_HUB; }
bool inFullscreenGame() { return s_open && cur != SCR_HUB; }
void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph, int fw, int fh) {
    if (!s_open) return;
    if (e.type == SDL_EVENT_RENDER_TARGETS_RESET || e.type == SDL_EVENT_RENDER_DEVICE_RESET) {
        Hub::invalidate();
        TypingSpace::hubInvalidate();
        BubbleTyper::hubInvalidate();
        TypeOrDie::hubInvalidate();
        if (cur == SCR_HUB) return;
    }
    if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_MOTION) s_seenFinger = true;
    if (s_seenFinger) {
        if ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
            ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID))
            return;
    }
    s_pw = std::max(64, pw); s_ph = std::max(64, ph);
    s_fw = std::max(64, fw); s_fh = std::max(64, fh);
    int ilx = (int)std::lround(lx), ily = (int)std::lround(ly);
    if (cur == SCR_HUB) {
        Hub::embedOnEvent(e, lx, ly, inside);
        if (Hub::e_closeOut) { Hub::e_closeOut = false; close(); return; }
        if (Hub::e_pickOut >= 0) { int p = Hub::e_pickOut; Hub::e_pickOut = -1; launchGame(p); }
    } else if (cur == SCR_SPACE) {
        TypingSpace::onEventEmbed(e, ilx, ily, inside);
    } else if (cur == SCR_BUBBLE) {
        BubbleTyper::onEventEmbed(e, ilx, ily, inside);
    } else {
        TypeOrDie::onEventEmbed(e, ilx, ily, inside);
    }
}
bool stepAndDraw(SDL_Renderer* rd, float dt, int pw, int ph) {
    if (!s_open) return false;
    s_rd = rd;
    if (cur == SCR_HUB) {
        s_pw = std::max(64, pw); s_ph = std::max(64, ph);
        Hub::embedDraw(rd, s_pw, s_ph);
        if (Hub::e_closeOut) { Hub::e_closeOut = false; close(); return false; }
        if (Hub::e_pickOut >= 0) { int p = Hub::e_pickOut; Hub::e_pickOut = -1; launchGame(p); }
        return true;
    }
    s_fw = std::max(64, pw); s_fh = std::max(64, ph);
    bool alive = true;
    if (cur == SCR_SPACE) alive = TypingSpace::stepAndDrawEmbed(dt, s_fw, s_fh);
    else if (cur == SCR_BUBBLE) alive = BubbleTyper::stepAndDrawEmbed(dt, s_fw, s_fh);
    else alive = TypeOrDie::stepAndDrawEmbed(dt, s_fw, s_fh);
    if (!alive) {
        cur = SCR_HUB;
        Hub::embedInit(rd, s_pw, s_ph);
    }
    return true;
}
void resetAssets() {
    Hub::shutdown();
    TypingSpace::hubInvalidate();
    BubbleTyper::hubInvalidate();
    TypeOrDie::hubInvalidate();
}
}  // namespace Embed
}  // namespace TypingArcade
