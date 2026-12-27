#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>
#include "bubble_typer.hpp"
#include "screen_difficulty.hpp"

namespace BubbleTyper {

// =====================================================================
//  COLORS + MATH
// =====================================================================

struct Color {
    Uint8 r, g, b, a;
};

static Color rgb(Uint8 r, Uint8 g, Uint8 b, Uint8 a = 255) { return {r, g, b, a}; }

static const Color WHITE = {255, 255, 255, 255};
static const Color GREY  = {150, 158, 178, 255};
static const Color DIM   = {122, 143, 169, 255};
static const Color GOLD  = {255, 204, 0, 255};
static const Color RED   = {255, 59, 48, 255};

// UI animation state: every UI primitive fades by g_uiAlpha and non-world drawing slides by g_uiOffY.
static float g_uiAlpha = 1.0f;
static float g_uiOffY = 0.0f;
static float g_dt = 1.0f / 60.0f;       // last frame time, for easing inside draw code
static inline Uint8 ua(Uint8 a) { return static_cast<Uint8>(a * g_uiAlpha); }

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float clamp01(float v) { return clampf(v, 0.0f, 1.0f); }

// Frame-rate independent exponential smoothing.
static float approach(float cur, float target, float rate, float dt) {
    return cur + (target - cur) * (1.0f - std::exp(-rate * dt));
}

static Uint8 lerpU8(Uint8 a, Uint8 b, float t) {
    return static_cast<Uint8>(std::lround(a + (b - a) * t));
}

static Color mix(Color a, Color b, float t) {
    t = clamp01(t);
    return {lerpU8(a.r, b.r, t), lerpU8(a.g, b.g, t), lerpU8(a.b, b.b, t), lerpU8(a.a, b.a, t)};
}

static Color withAlpha(Color c, float a01) {
    c.a = static_cast<Uint8>(std::lround(clamp01(a01) * 255.0f));
    return c;
}

static bool inside(int x, int y, const SDL_Rect& r) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static std::mt19937& rng() {
    static std::mt19937 g(static_cast<unsigned>(SDL_GetTicks()) ^ 0x9E3779B9u);
    return g;
}

static float frand(float lo, float hi) {
    static std::uniform_real_distribution<float> dist(0.0f, 1.0f);
    return lo + (hi - lo) * dist(rng());
}
static int irand(int lo, int hi) {
    static std::uniform_int_distribution<int> dist;
    return dist(rng(), std::uniform_int_distribution<int>::param_type(lo, hi));
}

// printf into a small rotating buffer pool (no heap allocations per frame)
static const char* fmt(const char* f, ...) {
    static char pool[16][96];
    static int idx = 0;
    char* out = pool[idx++ & 15];

    va_list ap;
    va_start(ap, f);
    std::vsnprintf(out, 96, f, ap);
    va_end(ap);
    return out;
}

// =====================================================================
//  VIEW  (world is 720 units tall, width follows the screen)
// =====================================================================

static const float WORLD_H = 720.0f;

struct View {
    int W = 1280, H = 720;
    float S = 1.0f;          // pixels per world unit
    float ww = 1280.0f;      // world width in units
    float yOff = 0.0f;       // vertical centering on tall/portrait displays
    float shakeX = 0.0f, shakeY = 0.0f;
};

static View V;

static int PS(float u) { return static_cast<int>(std::lround(u * V.S)); }
static int UX(float x) { return PS(x); }
static int UY(float y) { return PS(y) + static_cast<int>(V.yOff + g_uiOffY); }
static float UYF(float y) { return y * V.S + V.yOff + g_uiOffY; }
static int WX(float x) { return PS(x) + static_cast<int>(V.shakeX); }
static int WY(float y) { return PS(y) + static_cast<int>(V.yOff + V.shakeY); }
static float FX(float x) { return x * V.S + V.shakeX; }   // smooth (float) world -> pixel
static float FY(float y) { return y * V.S + V.yOff + V.shakeY; }

static SDL_Rect URect(float x, float y, float w, float h) {
    return SDL_Rect{UX(x), UY(y), PS(w), PS(h)};
}

// =====================================================================
//  2D PRIMITIVES
// =====================================================================

static SDL_Renderer* g_rd = nullptr;

static inline SDL_FRect toF(const SDL_Rect& r) {
    return SDL_FRect{static_cast<float>(r.x), static_cast<float>(r.y),
                     static_cast<float>(r.w), static_cast<float>(r.h)};
}

static inline void blit(SDL_Texture* t, const SDL_Rect* src, const SDL_Rect& dst) {
    const SDL_FRect d = toF(dst);
    if (src) {
        const SDL_FRect sr = toF(*src);
        SDL_RenderTexture(g_rd, t, &sr, &d);
    } else {
        SDL_RenderTexture(g_rd, t, nullptr, &d);
    }
}

static void fill(const SDL_Rect& r, Color c) {
    if (c.a == 0 || r.w <= 0 || r.h <= 0) return;
    const SDL_FRect fr = toF(r);
    SDL_SetRenderDrawColor(g_rd, c.r, c.g, c.b, ua(c.a));
    SDL_RenderFillRect(g_rd, &fr);
}

// Anti-aliased corner and perimeter-ring textures (one per radius / bw), tinted with color-mod.
static const size_t ROUND_CACHE_MAX = 64;
static const size_t RING_CACHE_MAX  = 64;

template <typename Key>
struct TexLruCache {
    std::list<std::pair<Key, SDL_Texture*>> order;
    std::unordered_map<Key, typename std::list<std::pair<Key, SDL_Texture*>>::iterator> map;
    size_t maxEntries = 64;

    SDL_Texture* get(Key k) {
        auto it = map.find(k);
        if (it == map.end()) return nullptr;
        order.splice(order.begin(), order, it->second);
        return it->second->second;
    }
    void put(Key k, SDL_Texture* tex) {
        auto it = map.find(k);
        if (it != map.end()) {
            if (it->second->second && it->second->second != tex) SDL_DestroyTexture(it->second->second);
            it->second->second = tex;
            order.splice(order.begin(), order, it->second);
            return;
        }
        while (order.size() >= maxEntries) {
            auto last = order.back();
            if (last.second) SDL_DestroyTexture(last.second);
            map.erase(last.first);
            order.pop_back();
        }
        order.emplace_front(k, tex);
        map[k] = order.begin();
    }
    void clear() {
        for (auto& kv : order) if (kv.second) SDL_DestroyTexture(kv.second);
        order.clear();
        map.clear();
    }
    void drop() {
        order.clear();
        map.clear();
    }
};

static TexLruCache<int> g_round{{}, {}, ROUND_CACHE_MAX};
static TexLruCache<uint64_t> g_ring{{}, {}, RING_CACHE_MAX};

static void clearRoundCache() {
    g_round.clear();
    g_ring.clear();
}
static void dropRoundCache() {
    g_round.drop();
    g_ring.drop();
}

static SDL_Texture* roundTexture(int r) {
    if (r < 1) return nullptr;
    if (SDL_Texture* cached = g_round.get(r)) return cached;

    int s = r * 2;
    SDL_Surface* surf = SDL_CreateSurface(s, s, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return nullptr;

    for (int py = 0; py < s; ++py) {
        Uint8* row = static_cast<Uint8*>(surf->pixels) + py * surf->pitch;
        for (int px = 0; px < s; ++px) {
            float dx = px + 0.5f - r;
            float dy = py + 0.5f - r;
            float cover = clamp01(r - std::sqrt(dx * dx + dy * dy) + 0.5f);
            Uint8* p = row + px * 4;
            p[0] = p[1] = p[2] = 255;
            p[3] = static_cast<Uint8>(std::lround(cover * 255.0f));
        }
    }

    SDL_Texture* tex = SDL_CreateTextureFromSurface(g_rd, surf);
    SDL_DestroySurface(surf);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        g_round.put(r, tex);
    }
    return tex;
}

static SDL_Texture* ringTexture(int r, int bw) {
    if (r < 1 || bw < 1) return nullptr;
    uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(r)) << 16) | static_cast<uint32_t>(bw);
    if (SDL_Texture* cached = g_ring.get(key)) return cached;

    int s = r * 2;
    SDL_Surface* surf = SDL_CreateSurface(s, s, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return nullptr;

    for (int py = 0; py < s; ++py) {
        Uint8* row = static_cast<Uint8*>(surf->pixels) + py * surf->pitch;
        for (int px = 0; px < s; ++px) {
            float dx = px + 0.5f - r;
            float dy = py + 0.5f - r;
            float dist = r - std::sqrt(dx * dx + dy * dy);
            float outerCov = clamp01(dist + 0.5f);
            float innerCov = (r > bw) ? clamp01((dist - static_cast<float>(bw)) + 0.5f) : 0.0f;
            float cover = std::max(0.0f, outerCov - innerCov);
            Uint8* p = row + px * 4;
            p[0] = p[1] = p[2] = 255;
            p[3] = static_cast<Uint8>(std::lround(cover * 255.0f));
        }
    }

    SDL_Texture* tex = SDL_CreateTextureFromSurface(g_rd, surf);
    SDL_DestroySurface(surf);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        g_ring.put(key, tex);
    }
    return tex;
}

static void fillRound(const SDL_Rect& rc, int radius, Color c) {
    if (c.a == 0 || rc.w <= 0 || rc.h <= 0) return;

    int r = std::min(radius, std::min(rc.w, rc.h) / 2);
    SDL_Texture* tex = r > 0 ? roundTexture(r) : nullptr;

    if (!tex) {
        fill(rc, c);
        return;
    }

    fill(SDL_Rect{rc.x + r, rc.y, rc.w - 2 * r, rc.h}, c);
    fill(SDL_Rect{rc.x, rc.y + r, r, rc.h - 2 * r}, c);
    fill(SDL_Rect{rc.x + rc.w - r, rc.y + r, r, rc.h - 2 * r}, c);

    SDL_SetTextureColorMod(tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(tex, ua(c.a));

    SDL_Rect s0{0, 0, r, r}, s1{r, 0, r, r}, s2{0, r, r, r}, s3{r, r, r, r};
    SDL_Rect d0{rc.x, rc.y, r, r};
    SDL_Rect d1{rc.x + rc.w - r, rc.y, r, r};
    SDL_Rect d2{rc.x, rc.y + rc.h - r, r, r};
    SDL_Rect d3{rc.x + rc.w - r, rc.y + rc.h - r, r, r};

    blit(tex, &s0, d0);
    blit(tex, &s1, d1);
    blit(tex, &s2, d2);
    blit(tex, &s3, d3);
}

// Perimeter-only anti-aliased rounded stroke (never fills behind translucent card interiors).
static void strokeRound(const SDL_Rect& rc, int radius, Color borderC, int bw) {
    if (borderC.a == 0 || rc.w <= 0 || rc.h <= 0) return;
    bw = std::max(1, std::min(bw, std::min(rc.w, rc.h) / 2));
    int r = std::max(0, std::min(radius, std::min(rc.w, rc.h) / 2));
    if (r <= 0) {
        fill(SDL_Rect{rc.x, rc.y, rc.w, bw}, borderC);
        fill(SDL_Rect{rc.x, rc.y + rc.h - bw, rc.w, bw}, borderC);
        fill(SDL_Rect{rc.x, rc.y + bw, bw, std::max(0, rc.h - 2 * bw)}, borderC);
        fill(SDL_Rect{rc.x + rc.w - bw, rc.y + bw, bw, std::max(0, rc.h - 2 * bw)}, borderC);
        return;
    }
    SDL_Texture* tex = ringTexture(r, bw);
    if (tex) {
        SDL_SetTextureColorMod(tex, borderC.r, borderC.g, borderC.b);
        SDL_SetTextureAlphaMod(tex, ua(borderC.a));
        SDL_Rect s0{0, 0, r, r}, s1{r, 0, r, r}, s2{0, r, r, r}, s3{r, r, r, r};
        blit(tex, &s0, SDL_Rect{rc.x, rc.y, r, r});
        blit(tex, &s1, SDL_Rect{rc.x + rc.w - r, rc.y, r, r});
        blit(tex, &s2, SDL_Rect{rc.x, rc.y + rc.h - r, r, r});
        blit(tex, &s3, SDL_Rect{rc.x + rc.w - r, rc.y + rc.h - r, r, r});
    }
    fill(SDL_Rect{rc.x + r, rc.y, std::max(0, rc.w - 2 * r), bw}, borderC);
    fill(SDL_Rect{rc.x + r, rc.y + rc.h - bw, std::max(0, rc.w - 2 * r), bw}, borderC);
    fill(SDL_Rect{rc.x, rc.y + r, bw, std::max(0, rc.h - 2 * r)}, borderC);
    fill(SDL_Rect{rc.x + rc.w - bw, rc.y + r, bw, std::max(0, rc.h - 2 * r)}, borderC);
}

static void panel(const SDL_Rect& rc, int radius, Color fillC, Color borderC, int bw) {
    if (rc.w <= 0 || rc.h <= 0) return;
    bw = std::max(1, std::min(bw, std::min(rc.w, rc.h) / 2));
    int r = std::max(0, std::min(radius, std::min(rc.w, rc.h) / 2));
    SDL_Rect in{rc.x + bw, rc.y + bw, std::max(0, rc.w - 2 * bw), std::max(0, rc.h - 2 * bw)};
    fillRound(in, std::max(0, r - bw), fillC);
    strokeRound(rc, r, borderC, bw);
}

// ---------------------------------------------------------------------
//  Baked shape textures: disc, ring, glass body, soft glow.
//  Created ONCE; drawn tinted + scaled, so shapes are always smooth.
// ---------------------------------------------------------------------

enum TexId { TX_DISC, TX_RING, TX_BODY, TX_GLOW, TX_THIN, TX_COUNT };

static SDL_Texture* g_tex[TX_COUNT] = {};

static float coverAt(float d, float r, float pix) { return clamp01((r - d) / pix + 0.5f); }

template <class F>
static SDL_Texture* bakeShape(int size, SDL_BlendMode bm, F shader) {
    SDL_Surface* surf = SDL_CreateSurface(size, size, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return nullptr;

    const float pix = 2.0f / size;

    for (int py = 0; py < size; ++py) {
        Uint8* row = static_cast<Uint8*>(surf->pixels) + py * surf->pitch;
        for (int px = 0; px < size; ++px) {
            float nx = (px + 0.5f) * pix - 1.0f;
            float ny = (py + 0.5f) * pix - 1.0f;
            Color c = shader(nx, ny, pix);
            Uint8* p = row + px * 4;
            p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = c.a;
        }
    }

    SDL_Texture* t = SDL_CreateTextureFromSurface(g_rd, surf);
    SDL_DestroySurface(surf);
    if (t) SDL_SetTextureBlendMode(t, bm);
    return t;
}

static void freeShapes() {
    for (SDL_Texture*& t : g_tex) {
        if (t) SDL_DestroyTexture(t);
        t = nullptr;
    }
}

static void bakeShapes() {
    freeShapes();

    g_tex[TX_DISC] = bakeShape(128, SDL_BLENDMODE_BLEND, [](float x, float y, float pix) {
        float d = std::sqrt(x * x + y * y);
        return Color{255, 255, 255, static_cast<Uint8>(std::lround(coverAt(d, 1.0f, pix) * 255.0f))};
    });

    g_tex[TX_RING] = bakeShape(128, SDL_BLENDMODE_BLEND, [](float x, float y, float pix) {
        float d = std::sqrt(x * x + y * y);
        float a = coverAt(d, 1.0f, pix) * (1.0f - coverAt(d, 0.90f, pix));
        return Color{255, 255, 255, static_cast<Uint8>(std::lround(a * 255.0f))};
    });

    g_tex[TX_THIN] = bakeShape(256, SDL_BLENDMODE_BLEND, [](float x, float y, float pix) {
        float d = std::sqrt(x * x + y * y);
        float a = coverAt(d, 1.0f, pix) * (1.0f - coverAt(d, 0.965f, pix));
        return Color{255, 255, 255, static_cast<Uint8>(std::lround(a * 255.0f))};
    });

    // glassy dark body with a soft highlight (colour-mod does NOT tint it: it is
    // meant to be drawn with WHITE tint, the coloured rim is a separate ring)
    g_tex[TX_BODY] = bakeShape(128, SDL_BLENDMODE_BLEND, [](float x, float y, float pix) {
        float d = std::sqrt(x * x + y * y);
        float cover = coverAt(d, 1.0f, pix);
        float a1 = cover * (0.30f + 0.42f * d * d);                       // dark glass
        float hx = x + 0.28f, hy = y + 0.28f;
        float h = 0.20f * clamp01(1.0f - std::sqrt(hx * hx + hy * hy) / 0.62f) * cover;
        float outA = a1 + h * (1.0f - a1);
        if (outA <= 0.0001f) return Color{0, 0, 0, 0};
        float outC = (255.0f * h * (1.0f - a1)) / outA;
        return Color{static_cast<Uint8>(outC), static_cast<Uint8>(outC), static_cast<Uint8>(outC),
                     static_cast<Uint8>(std::lround(outA * 255.0f))};
    });

    g_tex[TX_GLOW] = bakeShape(128, SDL_BLENDMODE_ADD, [](float x, float y, float pix) {
        float d = std::sqrt(x * x + y * y);
        float k = clamp01(1.0f - d);
        float a = k * k * coverAt(d, 1.0f, pix);
        return Color{255, 255, 255, static_cast<Uint8>(std::lround(a * 255.0f))};
    });
}

// Centered textured square at world position, radius in world units.
static void drawShape(int id, float cx, float cy, float rU, Color c, bool world = true) {
    SDL_Texture* t = g_tex[id];
    if (!t || c.a == 0 || rU <= 0.0f) return;

    float px = world ? FX(cx) : cx * V.S;
    float py = world ? FY(cy) : UYF(cy);
    float r = rU * V.S;

    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, ua(c.a));
    SDL_FRect d{px - r, py - r, r * 2.0f, r * 2.0f};
    SDL_RenderTexture(g_rd, t, nullptr, &d);
}

// Ellipse version (used for squash & stretch).
static void drawShapeXY(int id, float cx, float cy, float rxU, float ryU, Color c, bool world = true) {
    SDL_Texture* t = g_tex[id];
    if (!t || c.a == 0 || rxU <= 0.0f || ryU <= 0.0f) return;

    float px = world ? FX(cx) : cx * V.S;
    float py = world ? FY(cy) : UYF(cy);

    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, ua(c.a));
    SDL_FRect d{px - rxU * V.S, py - ryU * V.S, rxU * 2.0f * V.S, ryU * 2.0f * V.S};
    SDL_RenderTexture(g_rd, t, nullptr, &d);
}

static void drawDisc(float cx, float cy, float rU, Color c, bool world = true) { drawShape(TX_DISC, cx, cy, rU, c, world); }
static void drawRing(float cx, float cy, float rU, Color c, bool world = true) { drawShape(TX_RING, cx, cy, rU, c, world); }
static void drawGlow(float cx, float cy, float rU, Color c, bool world = true) { drawShape(TX_GLOW, cx, cy, rU, c, world); }

// Convex polygon / star-shaped polygon, fanned from (cx, cy). Points are PIXELS.
static void fanPoly(float cx, float cy, const float* pts, int n, Color c) {
    if (n < 3 || n > 31 || c.a == 0) return;

    SDL_Vertex v[32];
    int idx[96];
    const SDL_FColor fc{c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a * g_uiAlpha / 255.0f};

    v[0].position = SDL_FPoint{cx, cy};
    v[0].color = fc;
    v[0].tex_coord = SDL_FPoint{0, 0};

    for (int i = 0; i < n; ++i) {
        v[i + 1].position = SDL_FPoint{pts[i * 2], pts[i * 2 + 1]};
        v[i + 1].color = fc;
        v[i + 1].tex_coord = SDL_FPoint{0, 0};
    }

    int k = 0;
    for (int i = 0; i < n; ++i) {
        idx[k++] = 0;
        idx[k++] = 1 + i;
        idx[k++] = 1 + (i + 1) % n;
    }

    SDL_RenderGeometry(g_rd, nullptr, v, n + 1, idx, k);
}

// Thick line with round caps. All in pixels.
static void lineP(float x1, float y1, float x2, float y2, float th, Color c) {
    if (c.a == 0) return;

    float dx = x2 - x1, dy = y2 - y1;
    float len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.001f) return;

    float nx = -dy / len * th * 0.5f;
    float ny = dx / len * th * 0.5f;

    float pts[8] = {x1 + nx, y1 + ny, x2 + nx, y2 + ny, x2 - nx, y2 - ny, x1 - nx, y1 - ny};
    fanPoly((x1 + x2) * 0.5f, (y1 + y2) * 0.5f, pts, 4, c);
}

// =====================================================================
//  TEXT  (one glyph atlas per font -> zero per-frame texture creation)
// =====================================================================

enum FontSlot {
    F_TITLE, F_H1, F_HUD, F_HUDS, F_LABEL, F_WORD, F_LETTER, F_BTN, F_BODY, F_SMALL, F_POP, F_BIG,
    F_COUNT
};

struct FontDef {
    int base;
    int style;
};

static const FontDef FONT_DEFS[F_COUNT] = {
    {76, TTF_STYLE_BOLD},   // F_TITLE
    {40, TTF_STYLE_BOLD},   // F_H1
    {32, TTF_STYLE_BOLD},   // F_HUD
    {24, TTF_STYLE_BOLD},   // F_HUDS
    {15, TTF_STYLE_BOLD},   // F_LABEL
    {30, TTF_STYLE_BOLD},   // F_WORD
    {40, TTF_STYLE_BOLD},   // F_LETTER
    {26, TTF_STYLE_BOLD},   // F_BTN
    {21, 0},                // F_BODY
    {17, 0},                // F_SMALL
    {36, TTF_STYLE_BOLD},   // F_POP
    {120, TTF_STYLE_BOLD}   // F_BIG
};

static TTF_Font* loadFont(int size) {
    const char* paths[] = {
        "/system/fonts/Roboto-Regular.ttf",
        "/system/fonts/NotoSans-Regular.ttf",
        "/system/fonts/DroidSans.ttf",
        "Roboto-Regular.ttf",
        "NotoSans-Regular.ttf",
        "font.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "C:/Windows/Fonts/arial.ttf",
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/Library/Fonts/Arial.ttf"
    };

    for (const char* path : paths) {
        TTF_Font* font = TTF_OpenFont(path, static_cast<float>(size));
        if (font) return font;
    }

    return nullptr;
}

struct FontAtlas {
    SDL_Texture* tex = nullptr;
    int cellW = 0, cellH = 0, cols = 16;
    int gw[95] = {};
    int adv[95] = {};
    int height = 0;
};

class TextEngine {
public:
    float builtScale = -1.0f;

    void build(float scale, bool includeBig = true) {
        clear();
        builtScale = scale;

        for (int i = 0; i < F_COUNT; ++i) {
            if (i == F_BIG && !includeBig) continue;
            buildSlot(i, scale);
        }
    }

    void ensureBig(float scale) {
        if (fa_[F_BIG].tex) return;
        if (std::fabs(scale - builtScale) > 0.002f) {
            build(scale, true);
            return;
        }
        buildSlot(F_BIG, scale);
    }

    bool hasFont(FontSlot f) const { return fa_[f].tex != nullptr; }

    void clear() {
        for (FontAtlas& a : fa_) {
            if (a.tex) SDL_DestroyTexture(a.tex);
            a = FontAtlas{};
        }
    }
    void drop() {
        for (FontAtlas& a : fa_) a = FontAtlas{};
    }

    int height(FontSlot f) const { return fa_[f].height; }

    int width(FontSlot f, const char* s, int spacing = 0) const {
        const FontAtlas& a = fa_[f];
        int w = 0;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
            if (*p >= 32 && *p <= 126) w += a.adv[*p - 32] + spacing;
        }
        return std::max(0, w - spacing);
    }

    // Advance of the first n characters.
    int widthN(FontSlot f, const char* s, int n) const {
        const FontAtlas& a = fa_[f];
        int w = 0;
        for (int i = 0; i < n && s[i]; ++i) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            if (c >= 32 && c <= 126) w += a.adv[c - 32];
        }
        return w;
    }

    // Draw one character, returns its advance.
    int drawChar(FontSlot f, char ch, int x, int y, Color c) const {
        const FontAtlas& a = fa_[f];
        unsigned char u = static_cast<unsigned char>(ch);
        if (!a.tex || u < 32 || u > 126) return 0;

        int idx = u - 32;

        if (a.gw[idx] > 0 && c.a > 0) {
            SDL_Rect src{(idx % a.cols) * a.cellW, (idx / a.cols) * a.cellH, a.gw[idx], a.cellH};
            SDL_Rect dst{x, y, a.gw[idx], a.cellH};
            SDL_SetTextureColorMod(a.tex, c.r, c.g, c.b);
            SDL_SetTextureAlphaMod(a.tex, ua(c.a));
            blit(a.tex, &src, dst);
        }

        return a.adv[idx];
    }

    // Draw one character scaled, returns its scaled advance.
    int drawCharScaled(FontSlot f, char ch, int x, int y, float scale, Color c) const {
        const FontAtlas& a = fa_[f];
        unsigned char u = static_cast<unsigned char>(ch);
        if (!a.tex || u < 32 || u > 126) return 0;

        int idx = u - 32;

        if (a.gw[idx] > 0 && c.a > 0) {
            SDL_FRect src{static_cast<float>((idx % a.cols) * a.cellW), static_cast<float>((idx / a.cols) * a.cellH),
                          static_cast<float>(a.gw[idx]), static_cast<float>(a.cellH)};
            SDL_FRect dst{static_cast<float>(x), static_cast<float>(y), a.gw[idx] * scale, a.cellH * scale};
            SDL_SetTextureColorMod(a.tex, c.r, c.g, c.b);
            SDL_SetTextureAlphaMod(a.tex, ua(c.a));
            SDL_RenderTexture(g_rd, a.tex, &src, &dst);
        }

        return static_cast<int>(std::lround(a.adv[idx] * scale));
    }

    void draw(FontSlot f, const char* s, int x, int y, Color c, int spacing = 0) const {
        for (const char* p = s; *p; ++p) x += drawChar(f, *p, x, y, c) + spacing;
    }

private:
    FontAtlas fa_[F_COUNT];

    void buildSlot(int i, float scale) {
        int size = std::max(8, static_cast<int>(std::lround(FONT_DEFS[i].base * scale)));
        TTF_Font* font = loadFont(size);
        if (!font) return;

        TTF_SetFontStyle(font, FONT_DEFS[i].style);
        buildAtlas(fa_[i], font);
        TTF_CloseFont(font);
    }

    void buildAtlas(FontAtlas& a, TTF_Font* font) {
        a.height = TTF_GetFontHeight(font);

        SDL_Surface* glyphs[95] = {};
        SDL_Color white{255, 255, 255, 255};

        int cellW = 1;

        for (int c = 32; c <= 126; ++c) {
            int idx = c - 32;
            int minx, maxx, miny, maxy, adv = 0;

            if (!TTF_GetGlyphMetrics(font, static_cast<Uint32>(c), &minx, &maxx, &miny, &maxy, &adv)) adv = 0;
            a.adv[idx] = adv;

            if (c != ' ') {
                glyphs[idx] = TTF_RenderGlyph_Blended(font, static_cast<Uint32>(c), white);
                if (glyphs[idx]) {
                    a.gw[idx] = glyphs[idx]->w;
                    cellW = std::max(cellW, glyphs[idx]->w);
                }
            }
        }

        a.cellW = cellW;
        a.cellH = a.height;

        int rows = (95 + a.cols - 1) / a.cols;

        SDL_Surface* atlas = SDL_CreateSurface(a.cols * a.cellW, rows * a.cellH, SDL_PIXELFORMAT_ARGB8888);

        if (atlas) {
            SDL_ClearSurface(atlas, 0.0f, 0.0f, 0.0f, 0.0f);

            for (int idx = 0; idx < 95; ++idx) {
                if (!glyphs[idx]) continue;

                SDL_SetSurfaceBlendMode(glyphs[idx], SDL_BLENDMODE_NONE);
                SDL_Rect dst{(idx % a.cols) * a.cellW, (idx / a.cols) * a.cellH, 0, 0};
                SDL_BlitSurface(glyphs[idx], nullptr, atlas, &dst);
            }

            a.tex = SDL_CreateTextureFromSurface(g_rd, atlas);
            if (a.tex) SDL_SetTextureBlendMode(a.tex, SDL_BLENDMODE_BLEND);
            SDL_DestroySurface(atlas);
        }

        for (SDL_Surface* s : glyphs)
            if (s) SDL_DestroySurface(s);
    }
};

static TextEngine g_text;

// anchor: 0 = left, 1 = center, 2 = right. Positions in design units (cy = vertical center).
static void drawText(FontSlot f, const char* s, float xu, float cyu, Color c, int anchor = 0,
                     bool world = false, float spacingU = 0.0f) {
    int sp = PS(spacingU);
    int w = g_text.width(f, s, sp);
    int h = g_text.height(f);

    int x = world ? WX(xu) : UX(xu);
    if (anchor == 1) x -= w / 2;
    else if (anchor == 2) x -= w;

    g_text.draw(f, s, x, (world ? WY(cyu) : UY(cyu)) - h / 2, c, sp);
}

// =====================================================================
//  SOUND  (small synthesizer: no audio files)
//  kinds: 0 sine, 1 square, 2 filtered noise, 3 triangle, 4 sawtooth,
//         5 bell (FM), 6 pluck (decaying harmonics), 7 sub thump (pitch drop)
//  Output goes through a short echo and a soft limiter, and a small
//  procedural music sequencer can play a quiet loop under the game.
// =====================================================================

struct Voice {
    bool on = false;
    int kind = 0;
    float t = 0, delay = 0, dur = 0.1f, f0 = 440, f1 = 440, vol = 0.2f, phase = 0, phase2 = 0, lp = 0;
    float attack = 0.004f, vib = 0.0f;
};

struct Music {
    bool on = false;
    int style = 0;            // 0 bubbles (bright), 1 meteors (tense), 2 space (driving)
    float intensity = 0.0f;   // 0..1, fever / high levels
    float acc = 0.0f;
    int step = 0;
};

static SDL_AudioStream* g_audio = nullptr;
static int g_audioRate = 44100;
static Voice g_voices[48];
static Music g_mus;
static uint32_t g_noise = 22222u;
static std::atomic<bool> g_soundOn{true};

static const int ECHO_LEN = 9000;
static float g_echoBuf[ECHO_LEN] = {};
static int g_echoPos = 0;

static void addVoiceRaw(int kind, float f0, float f1, float dur, float vol, float delay, float attack, float vib) {
    for (Voice& v : g_voices) {
        if (!v.on) {
            v.on = true; v.kind = kind; v.t = 0; v.delay = delay; v.dur = std::max(0.01f, dur);
            v.f0 = f0; v.f1 = f1; v.vol = vol; v.phase = 0; v.phase2 = 0; v.lp = 0;
            v.attack = attack; v.vib = vib;
            return;
        }
    }
}

static float semitone(float root, float semis) { return root * std::pow(2.0f, semis / 12.0f); }

// One 8th-note step of the background loop (called from the audio callback).
static void musicStep() {
    static const float ROOT[3] = {261.63f, 220.0f, 164.81f};
    static const float BPM_[3] = {1.0f, 1.0f, 1.0f};
    (void)BPM_;
    static const int SCALE_MAJ[5] = {0, 2, 4, 7, 9};
    static const int SCALE_MIN[5] = {0, 3, 5, 7, 10};
    static const int BARS[3][4] = {{0, -3, -7, -5}, {0, -4, -7, -2}, {0, -4, -2, -7}};

    const int st = std::max(0, std::min(2, g_mus.style));
    const int* scale = st == 0 ? SCALE_MAJ : SCALE_MIN;
    const int bar = (g_mus.step / 8) % 4;
    const int s8 = g_mus.step % 8;
    const float root = ROOT[st];
    const float off = static_cast<float>(BARS[st][bar]);
    const float I = g_mus.intensity;
    const float stepLen = 60.0f / (st == 0 ? 98.0f : (st == 1 ? 108.0f : 118.0f)) * 0.5f;

    if (s8 == 0 || s8 == 4)
        addVoiceRaw(3, semitone(root, off) * 0.5f, semitone(root, off) * 0.5f, stepLen * 3.2f, 0.050f, 0.0f, 0.01f, 0.0f);

    if (I > 0.5f && (s8 == 0 || s8 == 4))
        addVoiceRaw(7, 120.0f, 45.0f, 0.16f, 0.060f, 0.0f, 0.002f, 0.0f);

    if (s8 % 2 == 0 || I > 0.4f) {
        static const int PAT[8] = {0, 2, 1, 3, 2, 4, 3, 1};
        int deg = PAT[(s8 + bar * 3) % 8];
        float oct = (s8 == 3 || s8 == 7) ? 2.0f : 1.0f;
        float f = semitone(root, off + static_cast<float>(scale[deg])) * oct;
        addVoiceRaw(6, f, f, stepLen * 2.4f, 0.030f, 0.0f, 0.002f, 0.0f);
    }

    if (I > 0.6f) addVoiceRaw(2, 6500.0f, 6500.0f, 0.035f, 0.018f, 0.0f, 0.001f, 0.0f);

    g_mus.step++;
}

static void renderAudio(Sint16* out, int n) {
    const float dt = 1.0f / g_audioRate;

    for (int i = 0; i < n; ++i) {
        // music sequencer
        if (g_mus.on && g_soundOn) {
            const int st = std::max(0, std::min(2, g_mus.style));
            float stepLen = 60.0f / (st == 0 ? 98.0f : (st == 1 ? 108.0f : 118.0f)) * 0.5f;
            stepLen /= (1.0f + 0.18f * g_mus.intensity);
            g_mus.acc += dt;
            if (g_mus.acc >= stepLen) {
                g_mus.acc -= stepLen;
                musicStep();
            }
        }

        float mixv = 0.0f;

        for (Voice& v : g_voices) {
            if (!v.on) continue;

            if (v.delay > 0.0f) {
                v.delay -= dt;
                continue;
            }

            float u = v.t / v.dur;
            if (u >= 1.0f) {
                v.on = false;
                continue;
            }

            float env;
            if (v.kind == 5 || v.kind == 6) env = std::exp(-4.2f * u) * (1.0f - u);
            else                            env = (1.0f - u) * (1.0f - u);
            if (v.t < v.attack) env *= v.t / v.attack;

            float f = v.f0 + (v.f1 - v.f0) * u;
            if (v.kind == 7) f = v.f1 + (v.f0 - v.f1) * std::exp(-7.0f * u);
            if (v.vib > 0.0f) f *= 1.0f + v.vib * std::sin(6.2831853f * 6.0f * v.t);

            float s;
            if (v.kind == 2) {
                g_noise = g_noise * 1664525u + 1013904223u;
                float r = (static_cast<float>(g_noise >> 8) / 8388608.0f) - 1.0f;
                v.lp += (r - v.lp) * clampf(f / g_audioRate * 6.2831853f, 0.01f, 1.0f);
                s = v.lp * 2.4f;
            } else {
                v.phase += f * dt;
                v.phase -= std::floor(v.phase);

                switch (v.kind) {
                case 0: s = std::sin(6.2831853f * v.phase); break;
                case 1: s = (v.phase < 0.5f ? 0.55f : -0.55f); break;
                case 3: s = 4.0f * std::fabs(v.phase - 0.5f) - 1.0f; break;
                case 4: s = (v.phase * 2.0f - 1.0f) * 0.65f; break;
                case 5: {
                    v.phase2 += f * 3.5f * dt;
                    v.phase2 -= std::floor(v.phase2);
                    float idx = 2.4f * std::exp(-5.0f * u);
                    s = std::sin(6.2831853f * v.phase + idx * std::sin(6.2831853f * v.phase2));
                    break;
                }
                case 6: {
                    float p = 6.2831853f * v.phase;
                    float bright = 1.0f - u;
                    s = (std::sin(p) + 0.45f * bright * std::sin(2.0f * p) + 0.22f * bright * std::sin(3.0f * p)) * 0.75f;
                    break;
                }
                case 7: s = std::sin(6.2831853f * v.phase); break;
                default: s = std::sin(6.2831853f * v.phase); break;
                }
            }

            mixv += s * env * v.vol;
            v.t += dt;
        }

        // short echo gives the effects some space
        float wet = g_echoBuf[g_echoPos];
        g_echoBuf[g_echoPos] = mixv * 0.45f + wet * 0.38f;
        g_echoPos = (g_echoPos + 1) % ECHO_LEN;
        mixv += wet * 0.30f;

        // soft limiter: loud moments never clip
        float lim = mixv / (1.0f + std::fabs(mixv) * 0.9f);
        out[i] = static_cast<Sint16>(clampf(lim * 1.5f, -1.0f, 1.0f) * 30000.0f);
    }
}

// SDL3 pulls audio through a stream: when the device wants more, we mix exactly
// that many samples and push them in small chunks.
static void SDLCALL audioCallback(void*, SDL_AudioStream* stream, int additional, int) {
    Sint16 buf[1024];
    int need = additional / static_cast<int>(sizeof(Sint16));

    while (need > 0) {
        int n = std::min(need, 1024);
        renderAudio(buf, n);
        SDL_PutAudioStreamData(stream, buf, n * static_cast<int>(sizeof(Sint16)));
        need -= n;
    }
}

static void initAudio() {
    SDL_AudioSpec want{};
    want.freq = 44100;
    want.format = SDL_AUDIO_S16;
    want.channels = 1;

    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");

    g_audioRate = want.freq;
    g_audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &want, audioCallback, nullptr);

    if (g_audio) SDL_ResumeAudioStreamDevice(g_audio);
}

static void tone(int kind, float f0, float f1, float dur, float vol, float delay = 0.0f,
                 float attack = 0.004f, float vib = 0.0f) {
    if (!g_audio || !g_soundOn) return;

    SDL_LockAudioStream(g_audio);
    addVoiceRaw(kind, f0, f1, dur, vol, delay, attack, vib);
    SDL_UnlockAudioStream(g_audio);
}

// Background music control (safe to call every frame).
static void musicSet(bool on, int style, float intensity) {
    if (!g_audio) return;

    SDL_LockAudioStream(g_audio);
    if (on && !g_mus.on) { g_mus.step = 0; g_mus.acc = 0.0f; }
    g_mus.on = on;
    g_mus.style = style;
    g_mus.intensity = clamp01(intensity);
    SDL_UnlockAudioStream(g_audio);
}

// Pentatonic helper: nth note of a major pentatonic scale (n can be any int), root in Hz.
static float pentaHz(float root, int n) {
    static const int S[5] = {0, 2, 4, 7, 9};
    int oct = n >= 0 ? n / 5 : -((-n + 4) / 5);
    int idx = n - oct * 5;
    return semitone(root, static_cast<float>(S[idx] + 12 * oct));
}

static void sfxUi()    { tone(0, 700, 980, 0.05f, 0.10f); tone(5, 1400, 1400, 0.10f, 0.03f, 0.01f); }
static void sfxHover() { tone(0, 1250, 1250, 0.025f, 0.035f); }

// =====================================================================
//  SAVE  (plain "key value" text file in the app's pref folder)
// =====================================================================

static std::string g_savePath;

static void saveOpen(const char* org, const char* app, const char* file) {
    char* pref = SDL_GetPrefPath(org, app);
    if (!pref) return;
    g_savePath = std::string(pref) + file;
    SDL_free(pref);
}

static void saveRead(void (*onLine)(const char* key, int val)) {
    if (g_savePath.empty()) return;

    size_t fileSize = 0;
    void* mem = SDL_LoadFile(g_savePath.c_str(), &fileSize);
    if (!mem) return;

    std::string data(static_cast<const char*>(mem), fileSize);
    SDL_free(mem);

    size_t pos = 0;
    while (pos < data.size()) {
        size_t end = data.find('\n', pos);
        if (end == std::string::npos) end = data.size();

        std::string line = data.substr(pos, end - pos);
        pos = end + 1;

        char key[64] = {0};
        int val = 0;
        if (std::sscanf(line.c_str(), "%63s %d", key, &val) == 2) onLine(key, val);
    }
}

static void saveWrite(const char* text) {
    if (g_savePath.empty()) return;
    SDL_SaveFile(g_savePath.c_str(), text, std::strlen(text));
}

// =====================================================================
//  BUTTONS  (mouse / touch)
// =====================================================================

struct Btn {
    int id;
    SDL_Rect r;
    SDL_Rect vis;
};

static float g_hov[32] = {};     // 0..1 hover amount per button id (eased by the runner)
static float g_tog[32] = {};     // 0..1 switch position per toggle id
static std::vector<Btn> g_btns;
static float g_press[32] = {};
static int g_pressed = -1;
static int g_ptrX = -1, g_ptrY = -1;   // last pointer position in pixels (-1 = none) for hover effects

static SDL_Rect minTouchRect(const SDL_Rect& r, int minW = 44, int minH = 44) {
    int ex = std::max(0, (minW - r.w + 1) / 2);
    int ey = std::max(0, (minH - r.h + 1) / 2);
    return SDL_Rect{r.x - ex, r.y - ey, r.w + ex * 2, r.h + ey * 2};
}

static void addBtn(int id, SDL_Rect r, SDL_Rect vis = SDL_Rect{0, 0, 0, 0}) {
    if (vis.w <= 0 || vis.h <= 0) vis = r;
    g_btns.push_back(Btn{id, r, vis});
}

static int hitBtn(int x, int y) {
    // Prefer direct visual hits first so expanded touch targets never steal taps from neighbors.
    for (int i = static_cast<int>(g_btns.size()) - 1; i >= 0; --i)
        if (inside(x, y, g_btns[i].vis)) return g_btns[i].id;
    int bestId = -1;
    int bestDist = 0x7FFFFFFF;
    for (int i = static_cast<int>(g_btns.size()) - 1; i >= 0; --i) {
        const SDL_Rect& r = g_btns[i].r;
        if (!inside(x, y, r)) continue;
        int cx = g_btns[i].vis.x + g_btns[i].vis.w / 2;
        int cy = g_btns[i].vis.y + g_btns[i].vis.h / 2;
        int dx = x - cx, dy = y - cy;
        int d2 = dx * dx + dy * dy;
        if (d2 < bestDist) { bestDist = d2; bestId = g_btns[i].id; }
    }
    return bestId;
}

static void drawButton(int id, float x, float y, float w, float h, const char* label,
                       Color fillC, Color textC, FontSlot font = F_BTN) {
    float pr = (id >= 0 && id < 32) ? g_press[id] : 0.0f;
    float hv = (id >= 0 && id < 32) ? g_hov[id] : 0.0f;
    float k = 1.0f - 0.05f * pr + 0.025f * hv;

    float nw = w * k, nh = h * k;
    float nx = x + (w - nw) * 0.5f, ny = y + (h - nh) * 0.5f - 1.5f * hv;

    if (hv > 0.01f) drawGlow(x + w * 0.5f, y + h * 0.5f, w * 0.62f, withAlpha(mix(fillC, WHITE, 0.45f), 0.20f * hv), false);

    SDL_Rect r = URect(nx, ny, nw, nh);
    Color f = mix(fillC, WHITE, 0.10f * pr + 0.07f * hv);

    panel(r, PS(14), f, withAlpha(mix(fillC, WHITE, 0.55f + 0.25f * hv), 0.55f + 0.30f * hv), std::max(1, PS(2)));
    // soft sheen on the upper half
    fillRound(SDL_Rect{r.x + PS(3), r.y + PS(3), r.w - PS(6), r.h / 2 - PS(2)}, PS(11), withAlpha(WHITE, 0.07f + 0.06f * pr + 0.03f * hv));
    drawText(font, label, x + w * 0.5f, y + h * 0.5f - 1.5f * hv, textC, 1);

    SDL_Rect vis = URect(x, y, w, h);
    addBtn(id, minTouchRect(vis, 44, 44), vis);
}

// Compact on/off row with an animated switch.
static void drawToggle(int id, float x, float y, float w, const char* label, bool on, Color accent) {
    const float h = 38.0f;
    float& a = g_tog[id];
    a = a + ((on ? 1.0f : 0.0f) - a) * (1.0f - std::exp(-14.0f * g_dt));

    float hv = g_hov[id];
    fillRound(URect(x, y, w, h), PS(12), mix(rgb(16, 22, 44, 225), rgb(30, 42, 74, 240), hv));
    drawText(F_SMALL, label, x + 16.0f, y + h * 0.5f, mix(rgb(150, 160, 185), WHITE, 0.4f + 0.4f * a), 0);

    const float sw = 46.0f, sh = 24.0f;
    float sx = x + w - 16.0f - sw, sy = y + (h - sh) * 0.5f;

    fillRound(URect(sx, sy, sw, sh), PS(sh * 0.5f), mix(rgb(52, 60, 86), accent, a));
    float kx = sx + 12.0f + (sw - 24.0f) * a;
    drawGlow(kx, y + h * 0.5f, 18.0f, withAlpha(accent, 0.35f * a), false);
    drawDisc(kx, y + h * 0.5f, 9.5f, WHITE, false);

    SDL_Rect vis = URect(x, y, w, h);
    addBtn(id, minTouchRect(vis, 44, 44), vis);
}

static bool g_quit = false;

// =====================================================================
//  SHARED GAME LAYER
//  background, parallax stars, glow particles, shockwaves, floating text,
//  screen effects, typing stats and HUD helpers
// =====================================================================

enum Screen { SC_MENU, SC_PLAY, SC_PAUSE, SC_OVER };

enum BtnId {
    B_START, B_LVL_DN, B_LVL_UP, B_AUTO, B_SOUND, B_CLOSE,
    B_RESUME, B_MENU, B_RETRY,
    B_INFO0   // B_INFO0 .. B_INFO0 + 6: clickable demo items in a menu
};

struct Settings {
    int startLevel = 1;
    bool autoIncrease = true;
};

static const int MAX_LEVEL = 10;
static Settings g_set;

static const bool g_fxLow = false; // effects are always at full quality
static float g_bgTime = 0.0f;      // always-running clock for background animation

static float smooth01(float t) {
    t = clamp01(t);
    return t * t * (3.0f - 2.0f * t);
}

static Color scaleAlpha(Color c, float k) {
    c.a = static_cast<Uint8>(std::lround(clamp01(k) * c.a));
    return c;
}

// ---------------------------------------------------------------------
//  Background gradient (tiny texture, stretched = smooth, no banding)
// ---------------------------------------------------------------------

struct BgTheme {
    Color top, mid, bot;
};

static SDL_Texture* g_bg = nullptr;

static void freeBackground() {
    if (g_bg) SDL_DestroyTexture(g_bg);
    g_bg = nullptr;
}

static void bakeBackground(const BgTheme& T) {
    freeBackground();

    const int w = 96, h = 256;
    SDL_Surface* surf = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return;

    for (int y = 0; y < h; ++y) {
        float t = static_cast<float>(y) / (h - 1);
        Color base = t < 0.55f ? mix(T.top, T.mid, t / 0.55f) : mix(T.mid, T.bot, (t - 0.55f) / 0.45f);

        Uint8* row = static_cast<Uint8*>(surf->pixels) + y * surf->pitch;
        for (int x = 0; x < w; ++x) {
            float dx = (static_cast<float>(x) / (w - 1) - 0.5f) * 2.0f;
            float dy = (t - 0.5f) * 2.0f;
            float vig = 1.0f - 0.30f * (dx * dx * 0.7f + dy * dy * 0.3f);

            Uint8* p = row + x * 4;
            p[0] = static_cast<Uint8>(base.r * vig);
            p[1] = static_cast<Uint8>(base.g * vig);
            p[2] = static_cast<Uint8>(base.b * vig);
            p[3] = 255;
        }
    }

    g_bg = SDL_CreateTextureFromSurface(g_rd, surf);
    SDL_DestroySurface(surf);
}

// ---------------------------------------------------------------------
//  Parallax stars + shooting stars
// ---------------------------------------------------------------------

struct BgStar {
    float x, y, z, tw;
};

struct Shooter {
    bool on = false;
    float x = 0, y = 0, vx = 0, vy = 0, life = 0;
};

static BgStar g_bgStars[110];
static Shooter g_shoot;

static void initBgStars() {
    for (BgStar& s : g_bgStars) {
        s.x = frand(0.0f, 1.0f);
        s.y = frand(0.0f, 1.0f);
        s.z = frand(0.0f, 1.0f);
        s.tw = frand(0.0f, 6.2831853f);
    }
}

static void updateBgStars(float dt, float boost) {
    g_bgTime += dt;

    for (BgStar& s : g_bgStars) {
        s.y += (0.012f + 0.040f * s.z * s.z) * boost * dt;
        if (s.y > 1.0f) {
            s.y -= 1.0f;
            s.x = frand(0.0f, 1.0f);
        }
    }

    if (!g_fxLow && boost > 0.0f) {
        if (!g_shoot.on) {
            if (frand(0.0f, 1.0f) < dt * 0.12f) {
                g_shoot.on = true;
                g_shoot.x = frand(0.1f, 0.9f) * V.ww;
                g_shoot.y = frand(0.0f, 0.3f) * WORLD_H;
                g_shoot.vx = frand(-700.0f, -380.0f);
                g_shoot.vy = frand(280.0f, 460.0f);
                g_shoot.life = 0.7f;
            }
        } else {
            g_shoot.x += g_shoot.vx * dt;
            g_shoot.y += g_shoot.vy * dt;
            g_shoot.life -= dt;
            if (g_shoot.life <= 0.0f) g_shoot.on = false;
        }
    }
}

static void drawBackdrop(Color nebA, Color nebB) {
    if (g_bg) { SDL_FRect full{0.0f, 0.0f, (float)V.W, (float)V.H}; SDL_RenderTexture(g_rd, g_bg, nullptr, &full); }
    else {
        SDL_SetRenderDrawColor(g_rd, 4, 6, 12, 255);
        { SDL_FRect full{0.0f, 0.0f, (float)V.W, (float)V.H}; SDL_RenderFillRect(g_rd, &full); }
    }

    // slow drifting colour clouds
    if (!g_fxLow) {
        float t = g_bgTime;
        drawGlow(V.ww * (0.25f + 0.05f * std::sin(t * 0.07f)), 220.0f + 20.0f * std::sin(t * 0.05f), 330.0f, nebA, false);
        drawGlow(V.ww * (0.78f + 0.04f * std::cos(t * 0.06f)), 470.0f + 24.0f * std::cos(t * 0.04f), 360.0f, nebB, false);
    }

    int count = g_fxLow ? 55 : 110;
    SDL_Vertex verts[110 * 4];
    int indices[110 * 6];
    int vi = 0, ii = 0;
    for (int i = 0; i < count; ++i) {
        const BgStar& s = g_bgStars[i];
        float sz = std::max(1.0f, std::floor((1.0f + s.z) * V.S * 1.2f));
        float tw = 0.6f + 0.4f * std::sin(g_bgTime * (1.5f + s.z) + s.tw);
        float af = ((110.0f + 60.0f * s.z) * tw * g_uiAlpha) / 255.0f;
        SDL_FColor col{210.0f / 255.0f, 226.0f / 255.0f, 1.0f, af};
        float x0 = std::floor(s.x * V.W);
        float y0 = std::floor(s.y * V.H);
        float x1 = x0 + sz, y1 = y0 + sz;
        verts[vi + 0] = SDL_Vertex{{x0, y0}, col, {0.0f, 0.0f}};
        verts[vi + 1] = SDL_Vertex{{x1, y0}, col, {0.0f, 0.0f}};
        verts[vi + 2] = SDL_Vertex{{x1, y1}, col, {0.0f, 0.0f}};
        verts[vi + 3] = SDL_Vertex{{x0, y1}, col, {0.0f, 0.0f}};
        indices[ii + 0] = vi + 0; indices[ii + 1] = vi + 1; indices[ii + 2] = vi + 2;
        indices[ii + 3] = vi + 0; indices[ii + 4] = vi + 2; indices[ii + 5] = vi + 3;
        vi += 4;
        ii += 6;
    }
    if (ii > 0) SDL_RenderGeometry(g_rd, nullptr, verts, vi, indices, ii);

    if (g_shoot.on) {
        float a = clamp01(g_shoot.life / 0.7f);
        float tx = g_shoot.x - g_shoot.vx * 0.09f, ty = g_shoot.y - g_shoot.vy * 0.09f;
        lineP(tx * V.S, UYF(ty), g_shoot.x * V.S, UYF(g_shoot.y), 2.2f * V.S, rgb(220, 235, 255, static_cast<Uint8>(150 * a)));
        drawGlow(g_shoot.x, g_shoot.y, 10.0f, rgb(220, 235, 255, static_cast<Uint8>(200 * a)), false);
    }
}

// ---------------------------------------------------------------------
//  Particles, shockwaves, floating text
// ---------------------------------------------------------------------

enum FxKind { FK_GLOW, FK_DISC, FK_SPARK, FK_SHOCK, FK_BUBBLE };

struct Fx {
    bool on = false;
    int kind = FK_GLOW;
    float x = 0, y = 0, vx = 0, vy = 0, ay = 0, drag = 1.5f;
    float life = 0, maxLife = 1, size = 10;
    Color c = {255, 255, 255, 255};
};

static const int FX_MAX = 700;
static Fx g_fx[FX_MAX];

static void spawnFx(int kind, float x, float y, float vx, float vy, float life, float size, Color c,
                    float ay = 0.0f, float drag = 1.5f) {
    static int cursor = 0;

    if (g_fxLow && kind != FK_SHOCK && (cursor & 1)) {   // half the particles in LOW mode
        ++cursor;
        return;
    }

    for (int tries = 0; tries < FX_MAX; ++tries) {
        Fx& f = g_fx[cursor];
        cursor = (cursor + 1) % FX_MAX;

        if (!f.on) {
            f.on = true; f.kind = kind; f.x = x; f.y = y; f.vx = vx; f.vy = vy; f.ay = ay; f.drag = drag;
            f.life = f.maxLife = life; f.size = size; f.c = c;
            return;
        }
    }
}

static void spawnShock(float x, float y, float maxR, float dur, Color c) {
    spawnFx(FK_SHOCK, x, y, 0, 0, dur, maxR, c);
}

// radial burst of glowing sparks + a few soft blobs
static void burst(float x, float y, int count, float speed, float life, float size, Color c, float gravity = 0.0f) {
    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = speed * frand(0.35f, 1.0f);
        spawnFx(i % 3 == 0 ? FK_GLOW : FK_SPARK, x, y, std::cos(a) * sp, std::sin(a) * sp,
                life * frand(0.6f, 1.0f), size * frand(0.6f, 1.2f), mix(c, WHITE, frand(0.0f, 0.4f)), gravity, 2.2f);
    }
}

static void clearFx() {
    for (Fx& f : g_fx) f.on = false;
}

static void updateFx(float dt) {
    for (Fx& f : g_fx) {
        if (!f.on) continue;

        f.life -= dt;
        if (f.life <= 0.0f) { f.on = false; continue; }

        f.vy += f.ay * dt;
        f.x += f.vx * dt;
        f.y += f.vy * dt;

        float drag = std::max(0.0f, 1.0f - f.drag * dt);
        f.vx *= drag;
        f.vy *= drag;
    }
}

static void drawFx() {
    for (const Fx& f : g_fx) {
        if (!f.on) continue;

        float k = f.life / f.maxLife;   // 1 -> 0

        switch (f.kind) {
        case FK_GLOW:
            drawGlow(f.x, f.y, f.size * (0.4f + 0.6f * k), scaleAlpha(f.c, k));
            break;
        case FK_DISC:
            drawDisc(f.x, f.y, f.size * (0.5f + 0.5f * k), scaleAlpha(f.c, k));
            break;
        case FK_SPARK: {
            float tx = f.x - f.vx * 0.05f, ty = f.y - f.vy * 0.05f;
            lineP(FX(tx), FY(ty), FX(f.x), FY(f.y), std::max(1.0f, f.size * 0.35f * V.S * k), scaleAlpha(f.c, k));
            drawGlow(f.x, f.y, f.size * 0.9f * k, scaleAlpha(f.c, k * 0.6f));
            break;
        }
        case FK_SHOCK: {
            float e = 1.0f - k;
            float radius = f.size * (0.2f + 0.8f * (1.0f - (1.0f - e) * (1.0f - e)));
            drawShape(TX_THIN, f.x, f.y, radius, scaleAlpha(f.c, 0.95f * k));
            drawShape(TX_THIN, f.x, f.y, radius * 0.94f, scaleAlpha(f.c, 0.35f * k));
            break;
        }
        case FK_BUBBLE: {   // tiny rising bubble (pop droplets)
            drawRing(f.x, f.y, f.size, scaleAlpha(f.c, 0.9f * k));
            drawDisc(f.x - f.size * 0.3f, f.y - f.size * 0.3f, f.size * 0.2f, scaleAlpha(WHITE, 0.6f * k));
            break;
        }
        default: break;
        }
    }
}

struct Floater {
    bool on = false;
    float x = 0, y = 0, t = 0, dur = 1.0f;
    char text[28] = {0};
    Color c = {255, 255, 255, 255};
    bool big = false;
};

static Floater g_fl[16];

static void spawnFloater(float x, float y, const char* text, Color c, bool big = false) {
    static int cursor = 0;

    Floater& f = g_fl[cursor];
    cursor = (cursor + 1) % 16;

    f.on = true;
    f.x = x; f.y = y; f.t = 0.0f;
    f.dur = big ? 1.5f : 1.0f;
    f.big = big;
    f.c = c;
    std::snprintf(f.text, sizeof(f.text), "%s", text);
}

static void clearFloaters() {
    for (Floater& f : g_fl) f.on = false;
}

static void updateFloaters(float dt) {
    for (Floater& f : g_fl) {
        if (!f.on) continue;
        f.t += dt;
        f.y -= (f.big ? 24.0f : 55.0f) * dt;
        if (f.t >= f.dur) f.on = false;
    }
}

static void drawFloaters(float minY) {
    for (const Floater& f : g_fl) {
        if (!f.on) continue;

        float k = f.t / f.dur;
        float a = k < 0.15f ? k / 0.15f : (k > 0.65f ? (1.0f - k) / 0.35f : 1.0f);

        FontSlot font = f.big ? F_POP : F_BTN;
        int w = g_text.width(font, f.text);
        int h = g_text.height(font);

        int x = WX(f.x) - w / 2;
        x = std::max(PS(8), std::min(V.W - PS(8) - w, x));
        int fy = std::max(WY(f.y), UY(minY));

        g_text.draw(font, f.text, x + 2, fy - h / 2 + 2, rgb(0, 0, 0, static_cast<Uint8>(140 * clamp01(a))));
        g_text.draw(font, f.text, x, fy - h / 2, scaleAlpha(f.c, a));
    }
}

// ---------------------------------------------------------------------
//  Screen effects
// ---------------------------------------------------------------------

static float g_fade = 0.0f;        // black fade-in when a game starts
static float g_heartHit = 0.0f;    // 1 -> 0 after a life is lost (the lost heart pops)
static float g_overE = 1.0f;       // 0 -> 1 count-up of the game-over numbers
static int cu(int v) { return static_cast<int>(std::lround(v * g_overE)); }
static float g_shake = 0.0f;       // 0..1
static float g_dmgFlash = 0.0f;    // red vignette
static float g_errFlash = 0.0f;    // quick red tint after a wrong key
static float g_lvlFlash = 0.0f;    // white flash
static float g_whiteFlash = 0.0f;  // big white flash (explosions)

static void resetScreenFx() {
    g_shake = g_dmgFlash = g_errFlash = g_lvlFlash = g_whiteFlash = g_heartHit = 0.0f;
}

static void updateScreenFx(float dt) {
    g_shake = std::max(0.0f, g_shake - dt * 2.4f);
    g_dmgFlash = std::max(0.0f, g_dmgFlash - dt * 2.2f);
    g_errFlash = std::max(0.0f, g_errFlash - dt * 4.0f);
    g_lvlFlash = std::max(0.0f, g_lvlFlash - dt * 2.2f);
    g_heartHit = std::max(0.0f, g_heartHit - dt * 1.8f);
    g_whiteFlash = std::max(0.0f, g_whiteFlash - dt * 3.0f);
}

static void applyShake() {
    V.shakeX = V.shakeY = 0.0f;
    if (g_shake > 0.0f && !g_fxLow) {
        V.shakeX = frand(-1.0f, 1.0f) * g_shake * PS(9);
        V.shakeY = frand(-1.0f, 1.0f) * g_shake * PS(9);
    }
}

static void drawScreenOverlays(bool heartbeat) {
    V.shakeX = V.shakeY = 0.0f;

    float vig = g_dmgFlash;
    if (heartbeat) vig = std::max(vig, 0.25f + 0.2f * std::sin(g_bgTime * 5.0f));

    if (vig > 0.0f) {
        Color c = rgb(255, 30, 50, static_cast<Uint8>(std::lround(90.0f * clamp01(vig))));
        int e = PS(40);
        fill(SDL_Rect{0, 0, V.W, e}, c);
        fill(SDL_Rect{0, V.H - e, V.W, e}, c);
        fill(SDL_Rect{0, 0, e, V.H}, c);
        fill(SDL_Rect{V.W - e, 0, e, V.H}, c);
    }

    if (g_errFlash > 0.0f) fill(SDL_Rect{0, 0, V.W, V.H}, rgb(255, 40, 60, static_cast<Uint8>(34.0f * g_errFlash)));
    if (g_lvlFlash > 0.0f) fill(SDL_Rect{0, 0, V.W, V.H}, rgb(255, 255, 255, static_cast<Uint8>(40.0f * g_lvlFlash)));
    if (g_whiteFlash > 0.0f) fill(SDL_Rect{0, 0, V.W, V.H}, rgb(255, 255, 255, static_cast<Uint8>(110.0f * g_whiteFlash)));
    if (g_fade > 0.0f) fill(SDL_Rect{0, 0, V.W, V.H}, rgb(2, 4, 10, static_cast<Uint8>(255.0f * g_fade)));
}

// ---------------------------------------------------------------------
//  Typing statistics (WPM / accuracy)
// ---------------------------------------------------------------------

struct TypeStats {
    int correct = 0, wrong = 0;
    float startTime = -1.0f;
};

static TypeStats g_ts;

static void typingReset() { g_ts = TypeStats{}; }

static void typingHit(bool ok, float playTime) {
    if (ok) {
        if (g_ts.startTime < 0.0f) g_ts.startTime = playTime;
        g_ts.correct++;
    } else {
        g_ts.wrong++;
    }
}

static int currentWpm(float playTime) {
    if (g_ts.startTime < 0.0f || g_ts.correct < 3) return 0;
    float minutes = std::max(playTime - g_ts.startTime, 4.0f) / 60.0f;
    return static_cast<int>(std::lround((g_ts.correct / 5.0f) / minutes));
}

static int currentAcc() {
    int total = g_ts.correct + g_ts.wrong;
    return total > 0 ? static_cast<int>(std::lround(g_ts.correct * 100.0 / total)) : 100;
}

// ---------------------------------------------------------------------
//  HUD helpers
// ---------------------------------------------------------------------

static const float HUD_H = 54.0f;
static const float PAD = 28.0f;
static const Color GREEN_OK = {74, 222, 128, 255};

static void drawBarFrac(float x, float y, float w, float h, float frac, Color c) {
    SDL_Rect track = URect(x, y, w, h);
    fillRound(track, PS(h * 0.5f), rgb(255, 255, 255, 28));
    if (frac > 0.0f)
        fillRound(SDL_Rect{track.x, track.y, std::max(PS(h), static_cast<int>(track.w * clamp01(frac))), track.h},
                  PS(h * 0.5f), withAlpha(c, 0.95f));
}

static void drawHeart(float x, float y, float size, bool full) {
    Color c = full ? rgb(255, 80, 120) : rgb(80, 60, 80);
    float r = size * 0.28f;

    if (full) drawGlow(x, y + r * 0.3f, size * 0.85f, rgb(255, 60, 100), false);

    drawDisc(x - r * 0.95f, y - r * 0.55f, r, c, false);
    drawDisc(x + r * 0.95f, y - r * 0.55f, r, c, false);

    float p[6] = {
        (x - r * 1.88f) * V.S, UYF(y - r * 0.30f),
        (x + r * 1.88f) * V.S, UYF(y - r * 0.30f),
        x * V.S,               UYF(y + r * 2.15f)
    };
    fanPoly(x * V.S, UYF(y + r * 0.35f), p, 3, c);

    if (full) drawDisc(x - r * 1.2f, y - r * 0.95f, r * 0.28f, rgb(255, 255, 255, 170), false);
}

static void drawDim(float alpha) {
    fill(SDL_Rect{0, 0, V.W, V.H}, rgb(2, 4, 10, static_cast<Uint8>(alpha * 255.0f)));
}

static void drawGradText(FontSlot f, const char* s, float cx, float cy, Color a, Color b) {
    float sc = 1.0f;
    FontSlot rf = f;
    if (f == F_BIG && !g_text.hasFont(F_BIG)) {
        rf = F_TITLE;
        sc = static_cast<float>(FONT_DEFS[F_BIG].base) / static_cast<float>(FONT_DEFS[F_TITLE].base);
    }
    int total = static_cast<int>(std::lround(g_text.width(rf, s) * sc));
    int x = UX(cx) - total / 2;
    int y = UY(cy) - static_cast<int>(std::lround(g_text.height(rf) * sc)) / 2;

    int run = 0;
    for (int i = 0; s[i]; ++i) {
        float t = total > 0 ? static_cast<float>(run) / total : 0.0f;
        float wave = 0.5f + 0.5f * std::sin(g_bgTime * 2.4f - t * 5.5f);   // a soft highlight sweeps along the title
        wave = wave * wave * wave * wave;
        int adv = (sc == 1.0f)
            ? g_text.drawChar(rf, s[i], x, y, mix(mix(a, b, t), WHITE, 0.42f * wave))
            : g_text.drawCharScaled(rf, s[i], x, y, sc, mix(mix(a, b, t), WHITE, 0.42f * wave));
        x += adv;
        run += adv;
    }
}

static void statRow(float x1, float x2, float y, const char* label, const char* value, Color vc) {
    drawText(F_BODY, label, x1, y, GREY, 0);
    drawText(F_BTN, value, x2, y, vc, 2);
    fill(URect(x1, y + 24.0f, x2 - x1, 1.0f), rgb(255, 255, 255, 22));
}

// Level-up style banner. t01: 0 -> 1 over the banner lifetime.
static void drawBanner(const char* text, float t01, float y, Color accent) {
    float a = t01 < 0.2f ? t01 / 0.2f : (t01 > 0.8f ? (1.0f - t01) / 0.2f : 1.0f);
    a = clamp01(a);

    float w = g_text.width(F_H1, text) / V.S + 80.0f;
    float cx = V.ww * 0.5f;

    drawGlow(cx, y + 33.0f, w * 0.9f, scaleAlpha(accent, 0.30f * a), false);
    SDL_Rect r = URect(cx - w * 0.5f, y, w, 66.0f);
    panel(r, PS(33), rgb(10, 14, 30, static_cast<Uint8>(240 * a)), scaleAlpha(accent, 0.75f * a), std::max(1, PS(2)));
    drawText(F_H1, text, cx, y + 33.0f, scaleAlpha(WHITE, a), 1, false, 3.0f);
}

// =====================================================================
//  UI ANIMATION  (fade + slide when a screen or panel appears)
// =====================================================================

static float g_uiT = 1.0f;      // 0 -> 1 after a screen change

static void uiAnimReset() { g_uiT = 0.0f; }
static void uiAnimUpdate(float dt) {
    g_uiT = std::min(1.0f, g_uiT + dt / 0.34f);
    g_fade = std::max(0.0f, g_fade - dt * 2.6f);
}

static float uiEase() {
    float t = clamp01(g_uiT);
    return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}

static void uiBegin(float slideUnits) {
    float e = uiEase();
    g_uiAlpha = e;
    g_uiOffY = (1.0f - e) * PS(slideUnits);
}

static void uiEnd() {
    g_uiAlpha = 1.0f;
    g_uiOffY = 0.0f;
}

// =====================================================================
//  FEVER  (combo >= 10: double points, rainbow aura)
// =====================================================================

static const int FEVER_COMBO = 10;
static float g_feverK = 0.0f;   // smooth 0..1 intensity

static Color hueColor(float h) {
    h -= std::floor(h);
    float r = clamp01(std::fabs(h * 6.0f - 3.0f) - 1.0f);
    float g = clamp01(2.0f - std::fabs(h * 6.0f - 2.0f));
    float b = clamp01(2.0f - std::fabs(h * 6.0f - 4.0f));
    r = 0.35f + 0.65f * r; g = 0.35f + 0.65f * g; b = 0.35f + 0.65f * b;
    return rgb(static_cast<Uint8>(r * 255), static_cast<Uint8>(g * 255), static_cast<Uint8>(b * 255));
}

static void feverUpdate(bool on, float dt) {
    g_feverK = approach(g_feverK, on ? 1.0f : 0.0f, 4.0f, dt);
}

static void drawFeverAura(float clock) {
    if (g_feverK < 0.02f) return;

    float k = g_feverK;
    float pulse = 0.75f + 0.25f * std::sin(clock * 6.0f);

    for (int i = 0; i < 6; ++i) {
        Color c = hueColor(clock * 0.4f + i * 0.06f);
        Uint8 a = static_cast<Uint8>(std::lround((80.0f - i * 11.0f) * k * pulse));
        int t = PS(8.0f + i * 7.0f);
        int prev = i == 0 ? 0 : PS(8.0f + (i - 1) * 7.0f);
        c.a = a;
        fill(SDL_Rect{0, V.H - t, V.W, t - prev}, c);
        fill(SDL_Rect{0, prev, V.W, t - prev}, c);
        fill(SDL_Rect{prev, 0, t - prev, V.H}, c);
        fill(SDL_Rect{V.W - t, 0, t - prev, V.H}, c);
    }
}

static void drawFeverBadge(float clock, float cx, float y) {
    if (g_feverK < 0.05f) return;

    float k = g_feverK;
    float s = 1.0f + 0.04f * std::sin(clock * 9.0f);
    Color c = hueColor(clock * 0.5f);

    drawGlow(cx, y, 110.0f, scaleAlpha(c, 0.45f * k), false);
    SDL_Rect r = URect(cx - 62.0f * s, y - 15.0f * s, 124.0f * s, 30.0f * s);
    panel(r, PS(15), rgb(10, 12, 28, static_cast<Uint8>(235 * k)), scaleAlpha(c, 0.95f * k), std::max(1, PS(1.8f)));
    drawText(F_LABEL, "FEVER  x2", cx, y, scaleAlpha(WHITE, k), 1, false, 2.5f);
}

// =====================================================================
//  TOP BAR (same in every game): close button on the left, stats cells,
//  speaker icon on the right.
// =====================================================================

static const float TOPBTN_W = 42.0f;
static const float TOPBTN_H = 36.0f;
static const float TOPBTN_Y = 9.0f;

static void drawCloseButton() {
    float x = PAD, y = TOPBTN_Y, w = TOPBTN_W, h = TOPBTN_H;
    SDL_Rect r = URect(x, y, w, h);
    int pxPad = PS(8);
    addBtn(B_CLOSE, minTouchRect(SDL_Rect{r.x - pxPad, r.y - pxPad, r.w + pxPad * 2, r.h + pxPad * 2}, 44, 44), r);

    float pr = g_press[B_CLOSE], hv = g_hov[B_CLOSE];
    float S = V.S;
    float cx = x + w * 0.5f, cy = y + h * 0.5f;

    if (hv > 0.01f) drawGlow(cx, cy, 40.0f, rgb(255, 70, 80, static_cast<Uint8>(120 * hv)), false);

    panel(r, PS(12), rgb(110, 18, 34, static_cast<Uint8>(150 + 50 * hv + 40 * pr)),
          mix(rgb(190, 58, 72), rgb(255, 112, 118), hv), std::max(1, PS(1.6f)));
    fillRound(SDL_Rect{r.x + PS(2.5f), r.y + PS(2.5f), r.w - PS(5.0f), r.h / 2 - PS(2.0f)}, PS(9), rgb(255, 255, 255, static_cast<Uint8>(16 + 14 * hv)));

    // the cross spins a quarter turn while hovered and ends in the same pose
    float s = 6.6f;
    float base = 0.7853982f + hv * 1.5707963f;
    Color c = mix(rgb(255, 150, 152), WHITE, clamp01(hv * 0.6f + pr * 0.5f));

    for (int k = 0; k < 2; ++k) {
        float a = base + k * 1.5707963f;
        float dx = std::cos(a) * s, dy = std::sin(a) * s;
        lineP((cx - dx) * S, UYF(cy - dy), (cx + dx) * S, UYF(cy + dy), 2.7f * S, c);
        drawDisc(cx - dx, cy - dy, 1.35f, c, false);
        drawDisc(cx + dx, cy + dy, 1.35f, c, false);
    }
}

// Speaker icon: waves when sound is on, red slash when muted.
static void drawMuteButton() {
    float x = V.ww - PAD - TOPBTN_W, y = TOPBTN_Y, w = TOPBTN_W, h = TOPBTN_H;
    SDL_Rect r = URect(x, y, w, h);
    int pxPad = PS(8);
    addBtn(B_SOUND, minTouchRect(SDL_Rect{r.x - pxPad, r.y - pxPad, r.w + pxPad * 2, r.h + pxPad * 2}, 44, 44), r);

    float pr = g_press[B_SOUND], hv = g_hov[B_SOUND];
    float S = V.S;

    if (hv > 0.01f) drawGlow(x + w * 0.5f, y + h * 0.5f, 38.0f, rgb(110, 160, 255, static_cast<Uint8>(80 * hv)), false);

    panel(r, PS(12), mix(rgb(18, 24, 38), rgb(40, 54, 86), clamp01(hv * 0.7f + pr * 0.5f)),
          mix(rgb(40, 54, 82), rgb(100, 130, 190), hv), std::max(1, PS(1.6f)));
    fillRound(SDL_Rect{r.x + PS(2.5f), r.y + PS(2.5f), r.w - PS(5.0f), r.h / 2 - PS(2.0f)}, PS(9), rgb(255, 255, 255, 10));

    float cx = x + w * 0.5f - 4.0f, cy = y + h * 0.5f;
    Color ic = g_soundOn ? mix(rgb(170, 192, 222), WHITE, hv) : rgb(138, 154, 182);
    const float u = 0.8f;

    fill(SDL_Rect{static_cast<int>((cx - 9.0f * u) * S), static_cast<int>(UYF(cy - 4.5f * u)), PS(5.0f * u), PS(9.0f * u)}, ic);
    float cone[8] = {(cx - 5.0f * u) * S, UYF(cy - 4.5f * u), (cx + 2.5f * u) * S, UYF(cy - 10.0f * u),
                     (cx + 2.5f * u) * S, UYF(cy + 10.0f * u), (cx - 5.0f * u) * S, UYF(cy + 4.5f * u)};
    fanPoly((cx - 1.0f) * S, UYF(cy), cone, 4, ic);

    if (g_soundOn) {
        for (int wv = 0; wv < 2; ++wv) {
            float rad = (7.0f + wv * 5.5f) * u;
            float px = 0, py = 0;
            for (int k = 0; k <= 5; ++k) {
                float a = -0.75f + k * 0.3f;
                float qx = cx + 3.0f * u + std::cos(a) * rad, qy = cy + std::sin(a) * rad;
                if (k > 0) lineP(px * S, UYF(py), qx * S, UYF(qy), 1.9f * S, ic);
                px = qx;
                py = qy;
            }
        }
    } else {
        lineP((cx + 5.5f) * S, UYF(cy - 6.0f), (cx + 14.0f) * S, UYF(cy + 6.0f), 2.2f * S, rgb(255, 96, 96));
        lineP((cx + 5.5f) * S, UYF(cy + 6.0f), (cx + 14.0f) * S, UYF(cy - 6.0f), 2.2f * S, rgb(255, 96, 96));
    }
}

static void drawTopButtons() {
    drawCloseButton();
    drawMuteButton();
}

static void hudText(FontSlot f, const char* s, float cx, float cy, Color c, float spacing = 0.0f) {
    drawText(f, s, cx + 1.5f, cy + 2.0f, rgb(0, 0, 0, 170), 1, false, spacing);   // text-shadow like the web HUD
    drawText(f, s, cx, cy, c, 1, false, spacing);
}

// LEVEL / SCORE / BEST / COMBO / LIVES, spread between the close and speaker buttons.
// LEVEL / SCORE / BEST / COMBO / LIVES in one slim row between the close and speaker buttons.
// LEVEL / SCORE / BEST / COMBO / LIVES in one slim row between the close and speaker buttons.
static void drawStatsHud(int level, int scoreShown, int best, int combo, int lives, int maxLives,
                         float scorePulse = 0.0f, float comboPop = 0.0f) {
    float rawLeft = PAD + TOPBTN_W + 22.0f;
    float rawRight = V.ww - PAD - TOPBTN_W - 22.0f;
    float span = std::min(rawRight - rawLeft, 1120.0f);
    float left = (rawLeft + rawRight - span) * 0.5f;
    float right = left + span;
    float step = (right - left) / 5.0f;
    Color lbl = rgb(134, 156, 188);

    auto cell = [&](int i, const char* label, const char* value, Color vc, bool pop) {
        float cx = left + step * (i + 0.5f);
        hudText(F_LABEL, label, cx, 14.0f, lbl, 1.3f);
        hudText(pop ? F_HUD : F_HUDS, value, cx, pop ? 34.0f : 35.0f, vc);
    };

    cell(0, "LEVEL", fmt("%d", level), WHITE, false);
    cell(1, "SCORE", fmt("%d", scoreShown), mix(WHITE, GOLD, clamp01(scorePulse)), scorePulse > 0.3f);
    cell(2, "BEST",  fmt("%d", std::max(best, scoreShown)), WHITE, false);
    cell(3, "COMBO", fmt("%dx", combo), combo > 4 ? GOLD : WHITE, comboPop > 0.45f);

    float lx = left + step * 4.5f;
    hudText(F_LABEL, "LIVES", lx, 14.0f, lbl, 1.3f);
    for (int i = 0; i < maxLives; ++i)
        drawHeart(lx + (i - (maxLives - 1) * 0.5f) * 22.0f, 35.0f, 19.0f, i < lives);

    // the heart that was just lost swells, turns red and fades away
    if (g_heartHit > 0.02f && lives >= 0 && lives < maxLives) {
        float k = g_heartHit;
        float x = lx + (lives - (maxLives - 1) * 0.5f) * 22.0f;
        float old = g_uiAlpha;
        g_uiAlpha = old * k;
        drawGlow(x, 35.0f, 34.0f, rgb(255, 40, 70), false);
        drawHeart(x, 35.0f, 19.0f + (1.0f - k) * 26.0f, true);
        g_uiAlpha = old;
    }
}

// =====================================================================
//  SHARED MENU PANEL + PAUSE PANEL
// =====================================================================

// Wraps text inside maxW (units). Returns the number of lines drawn (or measured when render == false).
static int drawWrapped(FontSlot f, const char* text, float x, float y, float maxW, float lineH, Color c, bool render = true) {
    static std::string line, word, trial;
    line.clear();
    word.clear();
    int lines = 0;

    auto flush = [&]() {
        if (line.empty()) return;
        if (render) drawText(f, line.c_str(), x, y + lines * lineH, c, 0);
        lines++;
        line.clear();
    };

    for (const char* p = text;; ++p) {
        if (*p == ' ' || *p == 0) {
            if (!word.empty()) {
                if (line.empty()) {
                    trial = word;
                } else {
                    trial = line;
                    trial += ' ';
                    trial += word;
                }
                if (!line.empty() && g_text.width(f, trial.c_str()) / V.S > maxW) {
                    flush();
                    line = word;
                } else {
                    line = trial;
                }
                word.clear();
            }
            if (*p == 0) break;
        } else {
            word += *p;
        }
    }

    flush();
    return lines;
}

// Right-hand panel of every main menu: starting level, increase mode, start, lifetime stats.
static void drawMenuPanel(Color accent, Color startFill, const char* startLabel,
                          const char* const labels[6], const char* const values[6]) {
    float areaX = V.ww * 0.52f;
    float areaW = V.ww - areaX - PAD;
    float rw = std::min(areaW, 560.0f);
    float rx = areaX + (areaW - rw) * 0.5f;
    float cx = rx + rw * 0.5f;
    const float T = 118.0f;      // top of the panel (the panel is centred on the screen)

    uiBegin(24.0f);

    panel(URect(rx, T, rw, 452.0f), PS(28), rgb(10, 14, 34, 238), scaleAlpha(accent, 0.55f), std::max(1, PS(2)));

    drawText(F_LABEL, "STARTING LEVEL", cx, T + 30.0f, accent, 1, false, 3.0f);
    drawButton(B_LVL_DN, cx - 130.0f, T + 48.0f, 56.0f, 46.0f, "-", rgb(25, 32, 58), WHITE, F_H1);
    drawText(F_H1, fmt("%d", g_set.startLevel), cx, T + 71.0f, WHITE, 1);
    drawButton(B_LVL_UP, cx + 74.0f, T + 48.0f, 56.0f, 46.0f, "+", rgb(25, 32, 58), WHITE, F_H1);

    drawToggle(B_AUTO, cx - 150.0f, T + 110.0f, 300.0f, "Gradually increase level", g_set.autoIncrease, accent);

    drawGlow(cx, T + 200.0f, 180.0f + 10.0f * std::sin(g_bgTime * 3.0f), scaleAlpha(startFill, 0.20f + 0.08f * std::sin(g_bgTime * 3.0f)), false);
    drawButton(B_START, cx - 150.0f, T + 166.0f, 300.0f, 66.0f, startLabel, startFill, WHITE);

    drawText(F_SMALL, "SPACE  start        ESC  close", cx, T + 254.0f, GREY, 1);

    fill(URect(rx + 28.0f, T + 278.0f, rw - 56.0f, 1.0f), rgb(255, 255, 255, 30));
    drawText(F_LABEL, "YOUR STATS", cx, T + 300.0f, GOLD, 1, false, 3.0f);

    // six compact stat cells
    float cellW = (rw - 28.0f * 2.0f - 16.0f) / 3.0f;
    for (int i = 0; i < 6; ++i) {
        float cxl = rx + 28.0f + (i % 3) * (cellW + 8.0f);
        float cyt = T + 318.0f + (i / 3) * 62.0f;
        fillRound(URect(cxl, cyt, cellW, 54.0f), PS(11), rgb(255, 255, 255, 12));
        drawText(F_BODY, values[i], cxl + cellW * 0.5f, cyt + 19.0f, WHITE, 1);
        drawText(F_LABEL, labels[i], cxl + cellW * 0.5f, cyt + 40.0f, rgb(140, 162, 194), 1, false, 1.0f);
    }

    uiEnd();
}

// Pause overlay (same in every game).
static void drawPausePanel(Color accent) {
    float e = uiEase();
    drawDim(0.62f * e);
    float cx = V.ww * 0.5f;

    uiBegin(30.0f);

    panel(URect(cx - 250.0f, 120.0f, 500.0f, 420.0f), PS(30), rgb(8, 12, 30, 245), scaleAlpha(accent, 0.65f), std::max(1, PS(2)));

    drawText(F_TITLE, "PAUSED", cx, 204.0f, WHITE, 1, false, 8.0f);
    drawText(F_BODY, "SPACE to resume    ESC again to close", cx, 268.0f, GREY, 1);

    drawButton(B_RESUME, cx - 160.0f, 316.0f, 320.0f, 70.0f, "RESUME", mix(accent, rgb(0, 0, 0), 0.45f), WHITE);
    drawButton(B_MENU,   cx - 160.0f, 404.0f, 320.0f, 62.0f, "MAIN MENU", rgb(28, 34, 62), WHITE, F_BODY);

    uiEnd();
}

// =====================================================================
//  READY / GO COUNTDOWN  (1.7 s, same timing as Typing Space)
// =====================================================================

static const float INTRO_TIME = 1.7f;

static void drawCountdown(float intro, Color accent) {
    if (intro <= 0.0f) return;

    bool go = intro < 0.8f;
    float t = go ? intro / 0.8f : (intro - 0.8f) / 0.9f;     // 1 -> 0 inside each phase
    float e = 1.0f - t;                                      // 0 -> 1
    float a = go ? clamp01(t * 1.5f) : clamp01(e * 7.0f);
    float cx = V.ww * 0.5f, cy = WORLD_H * 0.42f;
    Color c = go ? GOLD : WHITE;

    drawGlow(cx, cy, 250.0f + 70.0f * e, scaleAlpha(go ? GOLD : accent, 0.30f * a), false);
    drawShape(TX_THIN, cx, cy, 60.0f + 300.0f * e, scaleAlpha(c, 0.55f * (1.0f - e) * a), false);
    drawShape(TX_THIN, cx, cy, 40.0f + 220.0f * e, scaleAlpha(c, 0.35f * (1.0f - e) * a), false);
    drawText(F_BIG, go ? "GO!" : "READY", cx, cy - (go ? 10.0f * e : 0.0f), withAlpha(c, a), 1, false, 8.0f);
}

// =====================================================================
//  BUBBLE TYPER
//  Type the letter on each bubble before it escapes off the top.
//  Letters are CASE SENSITIVE (hold Shift for capitals).
//  Special bubbles: NUKE, SLOW, SHIELD, 2X, HEART and the rainbow JACKPOT.
// =====================================================================

static const char* APP_TITLE = "Bubble Typer";

// Visually ambiguous characters are excluded: C, I, O, S, V, X, Z
static const char LOWER_SET[] = "abdefghjklmnpqrtuwy";
static const char UPPER_SET[] = "ABDEFGHJKLMNPQRTUWY";
static const int  SET_LEN = 19;

enum BType { BT_NORMAL, BT_NUKE, BT_SLOW, BT_SHIELD, BT_DOUBLE, BT_HEAL, BT_JACKPOT, BT_CHAIN, BT_VORTEX, BT_PHANTOM, BT_COUNT };

static const float ESC_Y = 34.0f;          // bubbles that reach this height have escaped
static const float POWER_TIME = 5.0f;

static const BgTheme THEME_BG = {rgb(5, 7, 24), rgb(15, 10, 46), rgb(3, 14, 34)};

static Color typeColor(int t) {
    switch (t) {
    case BT_NUKE:    return rgb(255, 69, 58);
    case BT_SLOW:    return rgb(60, 235, 160);
    case BT_SHIELD:  return rgb(255, 204, 0);
    case BT_DOUBLE:  return rgb(190, 100, 255);
    case BT_HEAL:    return rgb(255, 80, 130);
    case BT_JACKPOT: return hueColor(g_bgTime * 0.55f);   // rainbow
    case BT_CHAIN:   return rgb(70, 165, 255);
    case BT_VORTEX:  return rgb(255, 140, 40);
    case BT_PHANTOM: return rgb(205, 205, 245);
    default:         return rgb(0, 243, 255);
    }
}

static const char* typeName(int t) {
    static const char* n[BT_COUNT] = {"BUBBLE", "NUKE", "SLOW-MO", "SHIELD", "2X POINTS", "EXTRA LIFE", "JACKPOT", "CHAIN", "VORTEX", "PHANTOM"};
    return n[t];
}

struct Bubble {
    float x = 0, originX = 0, y = 0;
    float radius = 33, speed = 60, wobble = 0.03f, seed = 0, age = 0, phase = 0, amp = 33.0f;
    float dieIn = -1.0f;      // >= 0: queued to pop (nuke chain)
    float oy = 0.0f;          // vertical wobble currently applied to y
    float dieTotal = 0.0f, pullX = 0.0f, pullY = 0.0f, pullR0 = 0.0f, pullA0 = 0.0f;   // vortex pull
    bool pulled = false;
    float trailT = 0.0f;      // jackpot sparkle trail timer
    float flash = 0.0f;
    char ch = 'a';
    int type = BT_NORMAL;
    Color color = {0, 243, 255, 255};
};

struct Game {
    int screen = SC_MENU;

    int score = 0, combo = 0, level = 1, lives = 4, maxCombo = 0;
    int best = 0, popped = 0, livesLost = 0;
    bool newRecord = false;

    float time = 0.0f;          // seconds of actual play (stops while paused)
    float lastPop = 0.0f, lastSpawn = 0.0f, levelTimer = 0.0f;
    float slowUntil = 0.0f, shieldUntil = 0.0f, doubleUntil = 0.0f;
    float speedK = 1.0f;        // smooth slow-motion factor
    float clock = 0.0f;         // UI animation clock (always runs)
    float comboPop = 0.0f, bannerT = 0.0f, xp = 0.0f, snowT = 0.0f;
    int sinceSpecial = 0;
    float lastStrong = -100.0f;   // game time of the last nuke / chain / vortex / jackpot
    int finalWpm = 0;
    int infoSel = 0;            // menu: which demo bubble is explained
    float scoreShown = 0.0f, scorePulse = 0.0f;   // smooth score count-up
    bool fever = false;
    float sparkT = 0.0f;
    int lastScreen = -1;
    float intro = 0.0f;         // READY / GO countdown
    float overAt = 0.0f;        // clock value when the game ended (for the count-up)

    std::vector<Bubble> bubbles;
};

// persistent statistics
struct Stats {
    int games = 0, correct = 0, wrong = 0, bestWpm = 0, bestCombo = 0, popped = 0, topLevel = 0;
};

static Game G;
static Stats g_stats;

// short-lived lightning bolts (chain bubble, double-points crackle)
struct Bolt { bool on = false; float x1 = 0, y1 = 0, x2 = 0, y2 = 0, t = 0, maxT = 0.4f; Color c = {120, 190, 255, 255}; };
static Bolt g_bolt[24];

static float hashf(int n) {
    uint32_t x = static_cast<uint32_t>(n) * 747796405u + 2891336453u;
    x = ((x >> ((x >> 28) + 4)) ^ x) * 277803737u;
    x = (x >> 22) ^ x;
    return static_cast<float>(x & 0xFFFF) / 65535.0f;
}

// jagged lightning line between two points (alpha 0..1)
static void boltLine(float x1, float y1, float x2, float y2, Color c, float a, float seedT, bool world = true) {
    auto PX = [&](float x) { return world ? FX(x) : x * V.S; };
    auto PY = [&](float y) { return world ? FY(y) : UYF(y); };
    const int seg = 7;
    float dx = x2 - x1, dy = y2 - y1;
    float len = std::sqrt(dx * dx + dy * dy) + 0.001f;
    float nx = -dy / len, ny = dx / len;
    float px = x1, py = y1;

    for (int i = 1; i <= seg; ++i) {
        float t = static_cast<float>(i) / seg;
        float off = (i < seg) ? (hashf(i * 7 + static_cast<int>(seedT * 28.0f)) - 0.5f) * std::min(30.0f, len * 0.4f) : 0.0f;
        float x = x1 + dx * t + nx * off, y = y1 + dy * t + ny * off;
        lineP(PX(px), PY(py), PX(x), PY(y), 5.0f * V.S, scaleAlpha(c, 0.35f * a));
        lineP(PX(px), PY(py), PX(x), PY(y), 1.8f * V.S, scaleAlpha(WHITE, a));
        px = x;
        py = y;
    }
}

static void spawnBolt(float x1, float y1, float x2, float y2, Color c) {
    static int cursor = 0;
    Bolt& bo = g_bolt[cursor];
    cursor = (cursor + 1) % 24;
    bo.on = true; bo.x1 = x1; bo.y1 = y1; bo.x2 = x2; bo.y2 = y2; bo.t = 0.0f; bo.maxT = 0.38f; bo.c = c;
}

static void clearBolts() { for (Bolt& bo : g_bolt) bo.on = false; }

static void updateBolts(float dt) {
    for (Bolt& bo : g_bolt) {
        if (!bo.on) continue;
        bo.t += dt;
        if (bo.t >= bo.maxT) bo.on = false;
    }
}

static void drawBolts() {
    for (const Bolt& bo : g_bolt) {
        if (!bo.on) continue;
        float a = 1.0f - bo.t / bo.maxT;
        boltLine(bo.x1, bo.y1, bo.x2, bo.y2, bo.c, a, bo.t);
        drawGlow(bo.x2, bo.y2, 30.0f * a, scaleAlpha(bo.c, 0.7f * a));
    }
}

// faint background bubbles that drift upwards (decoration only)
struct Amb { float x, y, r, sp, ph; };
static Amb g_amb[26];
static float g_ambW = 0.0f;

static void initAmb() {
    g_ambW = std::max(1.0f, V.ww);
    for (Amb& a : g_amb) {
        a.x = frand(0.0f, g_ambW);
        a.y = frand(0.0f, WORLD_H);
        a.r = frand(5.0f, 22.0f);
        a.sp = frand(10.0f, 34.0f);
        a.ph = frand(0.0f, 6.28f);
    }
}

static void updateAmb(float dt) {
    if (V.ww > 1.0f && g_ambW > 1.0f && std::fabs(V.ww - g_ambW) > 1.0f) {
        float s = V.ww / g_ambW;
        for (Amb& a : g_amb) a.x *= s;
        g_ambW = V.ww;
    }
    for (Amb& a : g_amb) {
        a.y -= a.sp * dt;
        a.x += std::sin(g_bgTime * 0.8f + a.ph) * 7.0f * dt;
        if (a.y < -30.0f) { a.y = WORLD_H + 30.0f; a.x = frand(0.0f, V.ww); }
        else if (a.x < -30.0f || a.x > V.ww + 30.0f) { a.x = frand(0.0f, V.ww); }
    }
}

static void drawAmb() {
    for (const Amb& a : g_amb) {
        if (a.x > V.ww + 30.0f) continue;
        drawShape(TX_THIN, a.x, a.y, a.r, rgb(130, 210, 255, static_cast<Uint8>(34 + a.r * 1.6f)));
        drawDisc(a.x - a.r * 0.35f, a.y - a.r * 0.35f, a.r * 0.14f, rgb(255, 255, 255, 60));
    }
}

// ---------------------------------------------------------------------
//  Save
// ---------------------------------------------------------------------

static void onSaveLine(const char* key, int val) {
    std::string k = key;
    if (k == "best") G.best = std::max(0, val);
    else if (k == "level") g_set.startLevel = std::max(1, std::min(MAX_LEVEL, val));
    else if (k == "auto") g_set.autoIncrease = val != 0;
    else if (k == "sound") g_soundOn = val != 0;
    else if (k == "games") g_stats.games = std::max(0, val);
    else if (k == "correct") g_stats.correct = std::max(0, val);
    else if (k == "wrong") g_stats.wrong = std::max(0, val);
    else if (k == "bestwpm") g_stats.bestWpm = std::max(0, val);
    else if (k == "bestcombo") g_stats.bestCombo = std::max(0, val);
    else if (k == "popped") g_stats.popped = std::max(0, val);
    else if (k == "toplevel") g_stats.topLevel = std::max(0, val);
}

static void writeSave() {
    char out[512];
    std::snprintf(out, sizeof(out),
                  "best %d\nlevel %d\nauto %d\nsound %d\ngames %d\ncorrect %d\nwrong %d\n"
                  "bestwpm %d\nbestcombo %d\npopped %d\ntoplevel %d\n",
                  G.best, g_set.startLevel, g_set.autoIncrease ? 1 : 0, g_soundOn ? 1 : 0,
                  g_stats.games, g_stats.correct, g_stats.wrong, g_stats.bestWpm, g_stats.bestCombo,
                  g_stats.popped, g_stats.topLevel);
    saveWrite(out);
}

// ---------------------------------------------------------------------
//  Sound effects
// ---------------------------------------------------------------------

static void sfxHit(int combo) {
    float f = pentaHz(392.0f, std::min(combo, 12));
    tone(6, f, f, 0.24f, 0.14f);
    tone(5, f * 2.0f, f * 2.0f, 0.12f, 0.035f, 0.01f);
    tone(2, 3200, 900, 0.05f, 0.05f);                       // the "pop"
}
static void sfxMiss() {
    tone(4, 170, 85, 0.17f, 0.14f);
    tone(1, 96, 64, 0.22f, 0.07f);
}
static void sfxNuke() {
    tone(7, 170, 26, 0.75f, 0.32f);
    tone(2, 1800, 110, 0.65f, 0.28f);
    tone(4, 95, 24, 0.55f, 0.14f);
    tone(5, 330, 330, 0.9f, 0.05f, 0.14f);
}
static void sfxSlow() {
    tone(0, 1000, 180, 0.55f, 0.13f, 0.0f, 0.03f);
    tone(5, 880, 660, 0.75f, 0.06f, 0.05f);
}
static void sfxShield() {
    tone(5, 440, 440, 0.75f, 0.09f);
    tone(5, 660, 660, 0.75f, 0.08f, 0.07f);
    tone(3, 110, 110, 0.5f, 0.07f);
}
static void sfxDouble() {
    static const float n[4] = {523.25f, 659.25f, 783.99f, 1046.5f};
    for (int i = 0; i < 4; ++i) tone(6, n[i], n[i], 0.28f, 0.12f, i * 0.055f);
}
static void sfxHeal() {
    tone(5, 523.25f, 523.25f, 0.6f, 0.08f, 0.0f, 0.004f, 0.01f);
    tone(5, 659.25f, 659.25f, 0.6f, 0.08f, 0.09f, 0.004f, 0.01f);
    tone(5, 783.99f, 783.99f, 0.8f, 0.08f, 0.18f, 0.004f, 0.01f);
}
static void sfxJackpot() {
    tone(5, 1318.5f, 1318.5f, 0.55f, 0.10f);
    tone(5, 1760.0f, 1760.0f, 0.75f, 0.10f, 0.07f);
    for (int i = 0; i < 6; ++i) { float f0 = 1500.0f + frand(0.0f, 900.0f); tone(5, f0, f0, 0.16f, 0.045f, 0.12f + i * 0.05f); }
}
static void sfxChain() {
    for (int i = 0; i < 4; ++i) {
        tone(4, 1800 - i * 220, 300, 0.08f, 0.10f, i * 0.07f);
        tone(2, 6000, 2500, 0.05f, 0.08f, i * 0.07f);
    }
    tone(5, 880, 880, 0.3f, 0.05f, 0.05f);
}
static void sfxVortex() {
    tone(0, 1200, 90, 0.9f, 0.14f, 0.0f, 0.05f, 0.04f);
    tone(7, 110, 30, 0.8f, 0.24f, 0.1f);
    tone(2, 800, 80, 0.8f, 0.14f, 0.0f, 0.1f);
}
static void sfxPhantom() {
    tone(0, 520, 380, 0.7f, 0.10f, 0.0f, 0.06f, 0.06f);
    tone(0, 780, 560, 0.7f, 0.06f, 0.1f, 0.06f, 0.06f);
    tone(5, 262, 262, 0.7f, 0.05f, 0.05f);
}
static void sfxBlock() {
    tone(1, 320, 160, 0.14f, 0.15f);
    tone(5, 900, 900, 0.22f, 0.08f);
}
static void sfxEscape() {
    tone(7, 140, 40, 0.35f, 0.26f);
    tone(2, 700, 150, 0.3f, 0.16f);
    tone(4, 220, 110, 0.25f, 0.10f);
}
static void sfxGameOver() {
    tone(4, 330, 110, 0.9f, 0.16f);
    tone(7, 110, 30, 0.9f, 0.22f, 0.1f);
    tone(5, 220, 220, 1.1f, 0.06f, 0.2f);
}
static void sfxLevelUp() {
    static const float n[5] = {523.25f, 659.25f, 783.99f, 1046.5f, 1318.5f};
    for (int i = 0; i < 5; ++i) tone(5, n[i], n[i], 0.45f, 0.08f, i * 0.085f);
}
static void sfxCombo() {
    static const float n[3] = {783.99f, 987.77f, 1174.7f};
    for (int i = 0; i < 3; ++i) tone(6, n[i], n[i], 0.25f, 0.12f, i * 0.06f);
}
static void sfxFever() {
    static const float n[4] = {523.25f, 659.25f, 783.99f, 1046.5f};
    for (int i = 0; i < 4; ++i) tone(5, n[i], n[i], 0.7f, 0.09f, i * 0.07f);
    tone(0, 200, 1400, 0.5f, 0.10f, 0.0f, 0.05f);
    tone(7, 130, 40, 0.3f, 0.2f);
}
static void sfxFeverEnd() { tone(0, 900, 200, 0.4f, 0.10f); }
static void sfxReady()    { tone(5, 659.25f, 659.25f, 0.35f, 0.07f); }
static void sfxGo()       { tone(0, 500, 1400, 0.3f, 0.12f, 0.0f, 0.02f); tone(5, 880, 880, 0.4f, 0.07f, 0.12f); }

// ---------------------------------------------------------------------
//  Helpers
// ---------------------------------------------------------------------

static int effectiveLevel(int lvl) {
    static const int map[8] = {3, 5, 7, 8, 9, 10, 11, 12};
    if (lvl <= 8) return map[std::max(1, lvl) - 1];
    return 12 + (lvl - 8);
}

static char randChar() {
    int i = irand(0, SET_LEN - 1);
    if (G.level <= 2) return LOWER_SET[i];
    return frand(0.0f, 1.0f) > 0.25f ? LOWER_SET[i] : UPPER_SET[i];
}

static int chooseType() {
    // Power-ups are rare: at least 3 plain bubbles always separate two special ones.
    if (G.sinceSpecial < 3) {
        G.sinceSpecial++;
        return BT_NORMAL;
    }

    float roll = frand(0.0f, 1.0f);
    int t = BT_NORMAL;

    if      (roll < 0.015f) t = BT_NUKE;
    else if (roll < 0.040f) t = BT_SLOW;
    else if (roll < 0.065f) t = BT_SHIELD;
    else if (roll < 0.090f) t = BT_DOUBLE;
    else if (roll < 0.103f) t = BT_HEAL;
    else if (roll < 0.113f) t = BT_JACKPOT;
    else if (roll < 0.125f) t = BT_CHAIN;
    else if (roll < 0.135f) t = BT_VORTEX;
    else if (roll < 0.165f) t = BT_PHANTOM;

    if (t == BT_HEAL && G.lives >= 4) t = BT_NORMAL;            // no heart while at full health

    // the strong kinds are at least 25 seconds apart
    bool strong = t == BT_NUKE || t == BT_CHAIN || t == BT_VORTEX || t == BT_JACKPOT;
    if (strong && G.time - G.lastStrong < 25.0f) t = BT_NORMAL;
    if (strong && t != BT_NORMAL) G.lastStrong = G.time;

    // after a long dry spell hand out one mild power-up
    if (t == BT_NORMAL && G.sinceSpecial >= 12) {
        static const int mild[4] = {BT_SLOW, BT_SHIELD, BT_DOUBLE, BT_PHANTOM};
        t = mild[irand(0, 3)];
    }

    G.sinceSpecial = (t == BT_NORMAL) ? G.sinceSpecial + 1 : 0;
    return t;
}

static void spawnBubble() {
    Bubble b;
    b.type = chooseType();
    b.color = typeColor(b.type);
    b.radius = 33.0f;

    float effLvl = static_cast<float>(effectiveLevel(G.level));
    float basePerFrame = 0.6f + effLvl * 0.25f;
    b.speed = basePerFrame * frand(0.8f, 1.2f) * (WORLD_H / 800.0f) * 60.0f;   // units / second

    b.wobble = frand(0.02f, 0.06f);
    b.seed = frand(0.0f, 1000.0f);

    // every kind moves at its own pace
    static const float SPEED_K[BT_COUNT] = {1.0f, 1.08f, 0.75f, 0.85f, 1.1f, 0.9f, 1.25f, 1.0f, 0.62f, 0.9f};
    b.speed *= SPEED_K[b.type];
    if (b.type == BT_JACKPOT) b.wobble = frand(0.07f, 0.10f);
    b.phase = frand(0.0f, 6.2831853f);

    float buf = b.radius + 20.0f;
    float laneX0 = buf, laneX1 = V.ww - buf;
    ScreenNorm::laneBounds(V.ww, buf, laneX0, laneX1);
    b.originX = frand(laneX0, laneX1);
    b.x = b.originX;
    b.y = WORLD_H + b.radius + 20.0f;
    b.ch = randChar();

    // little splash where the bubble appears
    for (int i = 0; i < 4; ++i)
        spawnFx(FK_BUBBLE, b.x + frand(-16.0f, 16.0f), WORLD_H - 6.0f, frand(-50.0f, 50.0f), -frand(70.0f, 150.0f),
                frand(0.4f, 0.8f), frand(3.0f, 6.0f), b.color, -20.0f, 1.0f);

    G.bubbles.push_back(b);
}

static void popEffects(const Bubble& b, float power) {
    Color c = b.color;

    spawnFx(FK_GLOW, b.x, b.y, 0, 0, 0.28f, b.radius * 2.6f, mix(c, WHITE, 0.55f));
    spawnShock(b.x, b.y, b.radius * 2.5f * power, 0.45f, mix(c, WHITE, 0.4f));
    burst(b.x, b.y, static_cast<int>(16 * power), 320.0f, 0.55f, 12.0f, c, 140.0f);

    for (int i = 0; i < 7; ++i)
        spawnFx(FK_BUBBLE, b.x + frand(-14, 14), b.y + frand(-14, 14), frand(-110, 110), frand(-190, -40),
                frand(0.55f, 1.0f), frand(4.0f, 10.0f), c, -40.0f, 1.2f);
}

static void startGame() {
    G.score = 0;
    G.combo = 0;
    G.maxCombo = 0;
    G.popped = 0;
    G.livesLost = 0;
    G.level = g_set.startLevel;
    G.lives = 4;
    G.time = 0.0f;
    G.lastPop = 0.0f;
    G.lastSpawn = 0.0f;
    G.levelTimer = 0.0f;
    G.slowUntil = G.shieldUntil = G.doubleUntil = 0.0f;
    G.speedK = 1.0f;
    G.comboPop = 0.0f;
    G.bannerT = 0.0f;
    G.xp = 0.0f;
    G.sinceSpecial = 0;
    G.lastStrong = -100.0f;
    G.newRecord = false;
    G.scoreShown = 0.0f;
    G.scorePulse = 0.0f;
    G.fever = false;
    G.bubbles.clear();
    clearBolts();
    g_fade = 1.0f;
    g_feverK = 0.0f;
    G.intro = INTRO_TIME;
    sfxReady();

    clearFx();
    clearFloaters();
    resetScreenFx();
    typingReset();

    G.screen = SC_PLAY;
}

static void endGame() {
    G.screen = SC_OVER;
    sfxGameOver();

    g_shake = 1.0f;
    g_dmgFlash = 1.0f;

    G.finalWpm = currentWpm(G.time);
    G.newRecord = G.score > G.best;
    if (G.newRecord) G.best = G.score;
    G.overAt = G.clock;
    if (G.newRecord) {
        for (int i = 0; i < 70; ++i)
            spawnFx(FK_DISC, frand(0.0f, V.ww), -10.0f, frand(-90.0f, 90.0f), frand(60.0f, 240.0f), 3.0f, frand(3.0f, 5.5f),
                    hueColor(frand(0.0f, 1.0f)), 260.0f, 0.5f);
    }

    g_stats.games++;
    g_stats.correct += g_ts.correct;
    g_stats.wrong += g_ts.wrong;
    g_stats.popped += G.popped;
    g_stats.bestWpm = std::max(g_stats.bestWpm, G.finalWpm);
    g_stats.bestCombo = std::max(g_stats.bestCombo, G.maxCombo);
    g_stats.topLevel = std::max(g_stats.topLevel, G.level);

    writeSave();
}

static void toMenu() {
    G.screen = SC_MENU;
    G.bubbles.clear();
    clearFx();
    clearFloaters();
    resetScreenFx();
    writeSave();
}

static void pauseGame()  { if (G.screen == SC_PLAY) G.screen = SC_PAUSE; }
static void resumeGame() { if (G.screen == SC_PAUSE) G.screen = SC_PLAY; }

// ---------------------------------------------------------------------
//  Typing
// ---------------------------------------------------------------------

static void popBubbleScored(const Bubble& t, int pts, Color c) {
    G.score += pts;
    spawnFloater(t.x, t.y - t.radius, fmt("+%d", pts), c);
}

static void onChar(char key) {
    // every matching bubble that is still on screen: take the one closest to the top
    int target = -1;
    for (int i = 0; i < static_cast<int>(G.bubbles.size()); ++i) {
        const Bubble& b = G.bubbles[i];
        if (b.ch == key && b.y > ESC_Y && b.y < WORLD_H + b.radius && b.dieIn < 0.0f && (target < 0 || b.y < G.bubbles[target].y)) target = i;
    }

    if (target < 0) {
        if (G.combo >= 3) spawnFloater(V.ww * 0.5f, WORLD_H - 150.0f, "COMBO LOST", rgb(255, 110, 110));
        G.combo = 0;
        g_errFlash = 1.0f;
        typingHit(false, G.time);
        sfxMiss();
        return;
    }

    Bubble t = G.bubbles[target];
    G.bubbles.erase(G.bubbles.begin() + target);

    popEffects(t, 1.0f);
    G.lastPop = G.time;

    typingHit(true, G.time);
    G.popped++;
    G.combo++;
    G.maxCombo = std::max(G.maxCombo, G.combo);
    G.comboPop = 1.0f;

    int cap = std::min(G.combo, 8);
    bool doubled = G.time < G.doubleUntil;
    bool fever = G.combo >= FEVER_COMBO;

    int mult = (doubled ? 2 : 1) * (fever ? 2 : 1);
    int pts = (t.type == BT_JACKPOT ? 100 : 10 * cap) * mult;
    if (t.type == BT_PHANTOM) pts += 50 * mult;
    Color pc = fever ? hueColor(G.clock * 2.0f) : (doubled ? rgb(215, 150, 255) : GOLD);
    popBubbleScored(t, pts, pc);

    if (G.combo % 5 == 0 && G.combo != FEVER_COMBO) {
        spawnFloater(V.ww * 0.5f, WORLD_H * 0.5f, fmt("%dX COMBO!", G.combo), GOLD, true);
        spawnShock(t.x, t.y, 180.0f, 0.6f, GOLD);
        sfxCombo();
    }

    switch (t.type) {
    case BT_NUKE: {
        sfxNuke();
        g_shake = 1.0f;
        g_whiteFlash = 0.8f;
        spawnShock(t.x, t.y, 260.0f, 0.7f, rgb(255, 90, 70));
        spawnShock(t.x, t.y, 180.0f, 0.5f, WHITE);
        spawnFx(FK_GLOW, t.x, t.y, 0, 0, 0.45f, 300.0f, rgb(255, 130, 70));
        spawnFloater(t.x, t.y - 50.0f, "NUKE!", typeColor(BT_NUKE), true);

        for (Bubble& b : G.bubbles) {
            float dx = b.x - t.x, dy = b.y - t.y;
            float dist = std::sqrt(dx * dx + dy * dy);

            if (dist <= 240.0f && b.dieIn < 0.0f) {
                b.dieIn = 0.04f + dist / 900.0f;   // ripple outward
                b.flash = 1.0f;
                G.score += 5 * cap * mult;
            }
        }
        break;
    }
    case BT_SLOW:
        sfxSlow();
        G.slowUntil = G.time + POWER_TIME;
        spawnShock(t.x, t.y, 220.0f, 0.7f, typeColor(BT_SLOW));
        spawnFloater(t.x, t.y - 50.0f, "SLOW MOTION", typeColor(BT_SLOW), true);
        break;
    case BT_SHIELD:
        sfxShield();
        G.shieldUntil = G.time + POWER_TIME;
        spawnShock(t.x, t.y, 220.0f, 0.7f, typeColor(BT_SHIELD));
        spawnFloater(t.x, t.y - 50.0f, "SHIELD UP", typeColor(BT_SHIELD), true);
        break;
    case BT_DOUBLE:
        sfxDouble();
        G.doubleUntil = G.time + POWER_TIME;
        spawnShock(t.x, t.y, 220.0f, 0.7f, typeColor(BT_DOUBLE));
        spawnFloater(t.x, t.y - 50.0f, "DOUBLE POINTS", typeColor(BT_DOUBLE), true);
        break;
    case BT_HEAL:
        sfxHeal();
        if (G.lives < 4) G.lives++;
        spawnShock(t.x, t.y, 200.0f, 0.7f, typeColor(BT_HEAL));
        spawnFloater(t.x, t.y - 50.0f, "+1 LIFE", typeColor(BT_HEAL), true);
        break;
    case BT_CHAIN: {
        sfxChain();
        g_whiteFlash = 0.18f;
        spawnShock(t.x, t.y, 200.0f, 0.5f, typeColor(BT_CHAIN));
        spawnFloater(t.x, t.y - 50.0f, "CHAIN!", typeColor(BT_CHAIN), true);

        float cx = t.x, cy = t.y;
        int linked = 0;
        for (int hop = 0; hop < 2; ++hop) {
            int best = -1;
            float bd = 1.0e9f;
            for (int i = 0; i < static_cast<int>(G.bubbles.size()); ++i) {
                const Bubble& n = G.bubbles[i];
                if (n.dieIn >= 0.0f || n.y <= ESC_Y) continue;
                float dx = n.x - cx, dy = n.y - cy, d = dx * dx + dy * dy;
                if (d < bd) { bd = d; best = i; }
            }
            if (best < 0 || bd > 230.0f * 230.0f) break;       // only bubbles that are close by

            Bubble& n = G.bubbles[best];
            n.dieIn = 0.10f + hop * 0.13f;
            n.flash = 1.0f;
            spawnBolt(cx, cy, n.x, n.y, typeColor(BT_CHAIN));
            int link = 10 * cap * mult;
            G.score += link;
            spawnFloater(n.x, n.y - 36.0f, fmt("+%d", link), typeColor(BT_CHAIN));
            cx = n.x;
            cy = n.y;
            linked++;
        }
        if (linked == 0) G.score += 15 * mult;     // nothing close to chain to: small bonus
        break;
    }
    case BT_VORTEX: {
        sfxVortex();
        g_shake = 0.7f;
        g_whiteFlash = 0.2f;
        spawnShock(t.x, t.y, 420.0f, 0.9f, typeColor(BT_VORTEX));
        spawnShock(t.x, t.y, 280.0f, 0.7f, rgb(255, 220, 140));
        spawnFx(FK_GLOW, t.x, t.y, 0, 0, 0.8f, 260.0f, rgb(255, 150, 60));
        spawnFloater(t.x, t.y - 50.0f, "VORTEX!", typeColor(BT_VORTEX), true);

        // it only reaches the closest few bubbles (reuses scratch vector)
        static std::vector<std::pair<float, int>> near;
        near.clear();
        for (int i = 0; i < static_cast<int>(G.bubbles.size()); ++i) {
            const Bubble& n = G.bubbles[i];
            if (n.dieIn >= 0.0f) continue;
            float dx = n.x - t.x, dy = n.y - t.y;
            float dist = std::sqrt(dx * dx + dy * dy);
            if (dist <= 300.0f) near.push_back({dist, i});
        }
        std::sort(near.begin(), near.end());

        for (size_t q = 0; q < near.size() && q < 5; ++q) {
            Bubble& n = G.bubbles[near[q].second];
            float dx = n.x - t.x, dy = n.y - t.y;
            n.pulled = true;
            n.pullX = t.x; n.pullY = t.y;
            n.pullR0 = near[q].first;
            n.pullA0 = std::atan2(dy, dx);
            n.dieTotal = n.dieIn = 0.55f + near[q].first / 1200.0f;
            n.flash = 0.6f;
            G.score += 5 * cap * mult;
        }
        break;
    }
    case BT_PHANTOM:
        sfxPhantom();
        spawnFloater(t.x, t.y - 50.0f, "BOO!  +50", typeColor(BT_PHANTOM), true);
        for (int i = 0; i < 12; ++i)
            spawnFx(FK_GLOW, t.x + frand(-20.0f, 20.0f), t.y + frand(-10.0f, 20.0f), frand(-30.0f, 30.0f), -frand(60.0f, 180.0f),
                    frand(0.8f, 1.4f), frand(14.0f, 26.0f), rgb(225, 225, 255), 0.0f, 1.0f);
        break;
    case BT_JACKPOT:
        sfxJackpot();
        g_whiteFlash = 0.25f;
        spawnShock(t.x, t.y, 300.0f, 0.8f, hueColor(G.clock));
        spawnShock(t.x, t.y, 200.0f, 0.6f, hueColor(G.clock + 0.4f));
        spawnFloater(t.x, t.y - 50.0f, "JACKPOT!", hueColor(G.clock * 2.0f), true);
        for (int i = 0; i < 16; ++i)
            spawnFx(FK_DISC, t.x, t.y, frand(-280.0f, 280.0f), -frand(220.0f, 520.0f), frand(0.9f, 1.4f), frand(4.0f, 7.0f),
                    rgb(255, 214, 64), 720.0f, 0.3f);
        break;
    default:
        sfxHit(G.combo);
        break;
    }
}

// Letter of a key press: Shift XOR CapsLock gives the capital, exactly like a browser's e.key.
static char keyToChar(SDL_Keycode key, SDL_Keymod mod) {
    if (key < 'a' || key > 'z') return 0;
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    bool caps = (mod & SDL_KMOD_CAPS) != 0;
    return (shift != caps) ? static_cast<char>(key - 'a' + 'A') : static_cast<char>(key);
}

static void changeLevel(int d) {
    g_set.startLevel = std::max(1, std::min(MAX_LEVEL, g_set.startLevel + d));
    writeSave();
    sfxUi();
}

void gameKey(SDL_Keycode key, SDL_Keymod mod, bool repeat) {
    if (key == SDLK_ESCAPE || key == SDLK_AC_BACK) {
        if (repeat) return;
        if (G.screen == SC_PLAY) pauseGame();      // ESC: pause
        else if (G.screen == SC_OVER) toMenu();
        else g_quit = true;                        // menu, or ESC again while paused: close
        return;
    }

    if (key == SDLK_SPACE || key == SDLK_RETURN) {
        if (repeat) return;
        if (G.screen == SC_MENU || G.screen == SC_OVER) { sfxUi(); startGame(); }
        else if (G.screen == SC_PAUSE) resumeGame();
        return;
    }

    if (G.screen == SC_MENU) {
        if (key == SDLK_LEFT || key == SDLK_MINUS)  changeLevel(-1);
        if (key == SDLK_RIGHT || key == SDLK_EQUALS || key == SDLK_PLUS) changeLevel(+1);
        return;
    }

    if (G.screen != SC_PLAY || G.intro > 0.0f) return;

    char c = keyToChar(key, mod);
    if (c) onChar(c);
}

void gamePause() { pauseGame(); }

void gameActivate(int id) {
    switch (id) {
    case B_START:
    case B_RETRY:  sfxUi(); startGame(); break;
    case B_LVL_DN: changeLevel(-1); break;
    case B_LVL_UP: changeLevel(+1); break;
    case B_AUTO:   g_set.autoIncrease = !g_set.autoIncrease; writeSave(); sfxUi(); break;
    case B_SOUND:  g_soundOn = !g_soundOn; writeSave(); sfxUi(); break;
    case B_CLOSE:  g_quit = true; break;
    case B_RESUME: sfxUi(); resumeGame(); break;
    case B_MENU:   sfxUi(); toMenu(); break;
    default:
        if (id >= B_INFO0 && id < B_INFO0 + BT_COUNT) { G.infoSel = id - B_INFO0; sfxUi(); }
        break;
    }
}

// ---------------------------------------------------------------------
//  Update
// ---------------------------------------------------------------------

static void loseLife(float x) {
    G.lives--;
    G.livesLost++;
    if (G.combo >= 3) spawnFloater(V.ww * 0.5f, WORLD_H - 150.0f, "COMBO LOST", rgb(255, 110, 110));
    G.combo = 0;
    g_shake = 0.8f;
    g_dmgFlash = 1.0f;
    sfxEscape();
    g_heartHit = 1.0f;
    spawnFloater(x, HUD_H + 36.0f, "-1 LIFE", rgb(255, 90, 110), true);
    spawnShock(x, ESC_Y, 120.0f, 0.5f, rgb(255, 80, 90));
    burst(x, ESC_Y, 12, 260.0f, 0.5f, 10.0f, rgb(255, 90, 100), 200.0f);
}

static void updatePlay(float dt) {
    G.time += dt;

    if (g_set.autoIncrease) {
        G.levelTimer += dt;
        G.xp = approach(G.xp, G.levelTimer / 60.0f, 8.0f, dt);

        if (G.levelTimer >= 60.0f) {
            G.levelTimer -= 60.0f;
            G.level++;
            G.xp = 0.0f;
            G.bannerT = 1.4f;
            g_lvlFlash = 1.0f;
            spawnShock(V.ww * 0.5f, WORLD_H * 0.5f, 420.0f, 0.8f, GOLD);
            sfxLevelUp();
        }
    }

    if (G.combo > 0 && G.time - G.lastPop > 3.0f) G.combo = 0;

    // FEVER: combo 10+ = double points and a rainbow aura
    bool nowFever = G.combo >= FEVER_COMBO;
    if (nowFever && !G.fever) {
        spawnFloater(V.ww * 0.5f, WORLD_H * 0.40f, "FEVER!  x2", hueColor(G.clock), true);
        spawnShock(V.ww * 0.5f, WORLD_H * 0.5f, 520.0f, 0.9f, hueColor(G.clock));
        spawnShock(V.ww * 0.5f, WORLD_H * 0.5f, 380.0f, 0.7f, hueColor(G.clock + 0.3f));
        g_lvlFlash = 1.0f;
        sfxFever();
    } else if (!nowFever && G.fever) {
        spawnFloater(V.ww * 0.5f, WORLD_H * 0.45f, "FEVER OVER", rgb(190, 200, 225));
        sfxFeverEnd();
    }
    G.fever = nowFever;

    if (G.fever) {
        G.sparkT -= dt;
        if (G.sparkT <= 0.0f) {
            G.sparkT = 0.045f;
            spawnFx(FK_GLOW, frand(0.0f, V.ww), WORLD_H + 10.0f, frand(-30.0f, 30.0f), -frand(140.0f, 300.0f), 1.3f,
                    frand(10.0f, 20.0f), hueColor(frand(0.0f, 1.0f)));
        }
    }

    const bool slowed = G.time < G.slowUntil;
    const bool shielded = G.time < G.shieldUntil;

    G.speedK = approach(G.speedK, slowed ? 0.35f : 1.0f, 7.0f, dt);

    // falling snow while time is slowed
    if (slowed) {
        G.snowT -= dt;
        if (G.snowT <= 0.0f) {
            G.snowT = 0.05f;
            spawnFx(FK_DISC, frand(0.0f, V.ww), HUD_H, frand(-12.0f, 12.0f), frand(60.0f, 120.0f), 2.5f,
                    frand(1.5f, 3.2f), rgb(210, 245, 255), 0.0f, 0.1f);
        }
    }

    float effLvl = static_cast<float>(effectiveLevel(G.level));
    float spawnDelay = std::max(0.5f, 2.2f - effLvl * 0.1f);
    if (G.fever) spawnDelay *= 0.8f;                         // fever brings more bubbles
    if (G.time - G.lastSpawn > spawnDelay) {
        spawnBubble();
        G.lastSpawn = G.time;
    }

    for (int i = static_cast<int>(G.bubbles.size()) - 1; i >= 0; --i) {
        Bubble& b = G.bubbles[i];

        b.age += dt;
        b.flash = std::max(0.0f, b.flash - dt * 4.0f);

        if (b.dieIn >= 0.0f) {          // queued by a nuke / chain / vortex: hold or spiral in, then pop
            b.dieIn -= dt;

            if (b.pulled) {              // vortex: spiral towards the centre
                float p = clamp01(1.0f - b.dieIn / std::max(0.01f, b.dieTotal));
                float e = p * p * (3.0f - 2.0f * p);
                float rr = b.pullR0 * (1.0f - e);
                float ang = b.pullA0 + e * 7.0f;
                b.x = b.pullX + std::cos(ang) * rr;
                b.y = b.pullY + std::sin(ang) * rr;
                if (frand(0.0f, 1.0f) < 0.4f)
                    spawnFx(FK_GLOW, b.x, b.y, 0, 0, 0.35f, 16.0f, rgb(255, 170, 70));
            }

            if (b.dieIn <= 0.0f) {
                popEffects(b, 0.8f);
                G.popped++;
                float f0 = pentaHz(523.25f, irand(0, 7));
                tone(6, f0, f0, 0.14f, 0.07f);
                G.bubbles.erase(G.bubbles.begin() + i);
            }
            continue;
        }

        b.seed += b.wobble * 60.0f * dt;

        // each kind has its own way of moving
        float t = b.age;
        float ox = std::sin(b.seed) * b.amp, oy = 0.0f;
        switch (b.type) {
        case BT_NUKE: {      // unstable: shakes more and more as it rises
            float unrest = 1.0f - clamp01(b.y / WORLD_H);
            ox = std::sin(b.seed) * 22.0f + std::sin(t * 41.0f) * (1.2f + 4.0f * unrest);
            break;
        }
        case BT_SLOW:    ox = std::sin(b.seed * 0.6f) * 45.0f; break;                    // heavy, lazy drift
        case BT_SHIELD:  ox = std::sin(b.seed * 0.5f) * 55.0f; break;                    // wide smooth sway
        case BT_DOUBLE: {    // sharp zig-zag
            float ph = t * 1.5f + b.phase;
            float tri = 2.0f * std::fabs(2.0f * (ph - std::floor(ph + 0.5f))) - 1.0f;
            ox = tri * 62.0f;
            break;
        }
        case BT_HEAL:    ox = std::sin(b.seed) * 28.0f; break;
        case BT_JACKPOT: ox = std::sin(t * 2.2f + b.phase) * 80.0f; oy = std::sin(t * 4.4f + b.phase) * 22.0f; break;   // figure eight
        case BT_CHAIN:   ox = std::cos(t * 2.6f + b.phase) * 36.0f; oy = std::sin(t * 2.6f + b.phase) * 22.0f; break;     // loops
        case BT_VORTEX:  ox = std::sin(b.seed * 0.5f) * 22.0f; break;
        case BT_PHANTOM: ox = std::sin(b.seed * 0.8f) * 40.0f + std::sin(t * 5.0f) * 7.0f; break;
        default: break;
        }

        b.x = clampf(b.originX + ox, b.radius, V.ww - b.radius);
        b.y += oy - b.oy;
        b.oy = oy;
        b.y -= b.speed * G.speedK * dt;

        // ambient effects that belong to each kind
        b.trailT -= dt;
        if (b.trailT <= 0.0f) {
            switch (b.type) {
            case BT_NUKE:
                b.trailT = 0.04f;
                spawnFx(FK_SPARK, b.x + b.radius * 0.25f, b.y - b.radius - 8.0f, frand(-70.0f, 70.0f), -frand(60.0f, 190.0f), 0.35f, 6.0f,
                        rgb(255, 190, 70), 300.0f, 1.5f);
                break;
            case BT_SLOW:
                b.trailT = 0.07f;
                spawnFx(FK_GLOW, b.x + frand(-b.radius, b.radius), b.y + b.radius * 0.5f, frand(-10.0f, 10.0f), frand(20.0f, 50.0f), 1.0f,
                        frand(16.0f, 26.0f), rgb(150, 235, 255, 110), 0.0f, 1.0f);
                spawnFx(FK_DISC, b.x + frand(-b.radius, b.radius), b.y, frand(-12.0f, 12.0f), frand(30.0f, 70.0f), 1.2f,
                        frand(1.5f, 2.8f), rgb(225, 250, 255), 0.0f, 0.2f);
                break;
            case BT_HEAL:
                b.trailT = 0.18f;
                spawnFx(FK_DISC, b.x + frand(-14.0f, 14.0f), b.y - b.radius * 0.6f, frand(-14.0f, 14.0f), -frand(40.0f, 90.0f), 1.0f,
                        frand(3.0f, 5.0f), rgb(255, 110, 160), 0.0f, 0.3f);
                break;
            case BT_JACKPOT:
                b.trailT = 0.03f;
                spawnFx(FK_GLOW, b.x + frand(-8.0f, 8.0f), b.y + 10.0f, frand(-20.0f, 20.0f), frand(20.0f, 70.0f), 0.7f,
                        frand(10.0f, 16.0f), hueColor(frand(0.0f, 1.0f)), 0.0f, 1.0f);
                break;
            case BT_CHAIN:
                b.trailT = 0.09f;
                spawnFx(FK_SPARK, b.x + frand(-b.radius, b.radius), b.y + frand(-b.radius, b.radius), frand(-90.0f, 90.0f), frand(-90.0f, 90.0f),
                        0.25f, 6.0f, rgb(130, 200, 255), 0.0f, 2.0f);
                break;
            case BT_VORTEX: {
                b.trailT = 0.05f;
                float a = frand(0.0f, 6.2831853f);
                float r0 = b.radius * 2.0f;
                spawnFx(FK_GLOW, b.x + std::cos(a) * r0, b.y + std::sin(a) * r0, -std::cos(a) * 110.0f, -std::sin(a) * 110.0f, 0.5f,
                        12.0f, rgb(255, 160, 60), 0.0f, 0.5f);
                break;
            }
            case BT_PHANTOM:
                b.trailT = 0.12f;
                spawnFx(FK_GLOW, b.x + frand(-14.0f, 14.0f), b.y + b.radius * 0.7f, frand(-12.0f, 12.0f), frand(10.0f, 40.0f), 1.0f,
                        frand(14.0f, 22.0f), rgb(215, 215, 255, 90), 0.0f, 1.0f);
                break;
            default:
                b.trailT = 0.2f;
                break;
            }
        }

        if (b.y <= ESC_Y) {
            Bubble gone = b;
            G.bubbles.erase(G.bubbles.begin() + i);

            if (gone.type == BT_JACKPOT) {          // a missed jackpot costs nothing
                spawnFx(FK_GLOW, gone.x, ESC_Y, 0, 0, 0.3f, 60.0f, rgb(255, 214, 64));
                spawnFloater(gone.x, HUD_H + 30.0f, "MISSED", rgb(190, 200, 225));
            } else if (shielded) {
                spawnShock(gone.x, HUD_H, 110.0f, 0.5f, typeColor(BT_SHIELD));
                burst(gone.x, HUD_H, 10, 220.0f, 0.4f, 9.0f, typeColor(BT_SHIELD), 120.0f);
                spawnFloater(gone.x, HUD_H + 40.0f, "BLOCKED", typeColor(BT_SHIELD));
                sfxBlock();
            } else {
                loseLife(gone.x);
                if (G.lives <= 0) {
                    endGame();
                    return;
                }
            }
        }
    }
}

void gameUpdate(float dt) {
    G.clock += dt;
    updateBolts(dt);
    G.comboPop = std::max(0.0f, G.comboPop - dt * 2.6f);
    G.bannerT = std::max(0.0f, G.bannerT - dt);

    if (G.lastScreen != G.screen) {
        uiAnimReset();
        G.lastScreen = G.screen;
    }
    uiAnimUpdate(dt);

    // music: on in the menu and while playing, quiet while paused or on the result screen
    musicSet(G.screen == SC_MENU || G.screen == SC_PLAY, 0,
             G.screen == SC_PLAY ? (G.fever ? 1.0f : 0.15f + std::min(G.level, 10) * 0.04f) : 0.0f);

    float boost = 1.0f;
    if (G.screen == SC_PLAY) boost = 1.0f + (G.level - 1) * 0.04f;
    if (G.screen == SC_PAUSE) boost = 0.0f;

    updateBgStars(dt, boost);

    if (G.screen == SC_PAUSE) return;

    updateAmb(dt);
    updateFx(dt);
    updateFloaters(dt);
    updateScreenFx(dt);
    feverUpdate(G.screen == SC_PLAY && G.fever, dt);

    // smooth score count-up
    G.scoreShown = approach(G.scoreShown, static_cast<float>(G.score), 9.0f, dt);
    if (std::fabs(G.scoreShown - G.score) < 0.5f) G.scoreShown = static_cast<float>(G.score);
    G.scorePulse = clamp01((G.score - G.scoreShown) / 40.0f);

    if (G.screen == SC_PLAY) {
        if (G.intro > 0.0f) {
            float before = G.intro;
            G.intro -= dt;
            if (before > 0.8f && G.intro <= 0.8f) {
                sfxGo();
                spawnShock(V.ww * 0.5f, WORLD_H * 0.42f, 360.0f, 0.7f, GOLD);
            }
        } else {
            updatePlay(dt);
        }
    }
}

// ---------------------------------------------------------------------
//  Drawing: power-up icons and bubbles
// ---------------------------------------------------------------------

static void drawPowerIcon(int type, float cx, float cy, float s, float alpha, bool world) {
    auto PX = [&](float x) { return world ? FX(x) : x * V.S; };
    auto PY = [&](float y) { return world ? FY(y) : UYF(y); };

    auto L = [&](float x1, float y1, float x2, float y2, float th, Color c) {
        lineP(PX(cx + x1 * s), PY(cy + y1 * s), PX(cx + x2 * s), PY(cy + y2 * s), th * s * V.S, scaleAlpha(c, alpha));
    };
    auto D = [&](float x, float y, float r, Color c) { drawDisc(cx + x * s, cy + y * s, r * s, scaleAlpha(c, alpha), world); };
    auto GL = [&](float x, float y, float r, Color c) { drawGlow(cx + x * s, cy + y * s, r * s, scaleAlpha(c, alpha), world); };
    auto POLY = [&](const float* rel, int n, float ccx, float ccy, Color c) {
        float px[24];
        for (int i = 0; i < n; ++i) {
            px[i * 2] = PX(cx + rel[i * 2] * s);
            px[i * 2 + 1] = PY(cy + rel[i * 2 + 1] * s);
        }
        fanPoly(PX(cx + ccx * s), PY(cy + ccy * s), px, n, scaleAlpha(c, alpha));
    };

    float pulse = 0.5f + 0.5f * std::sin(G.clock * 7.0f);

    switch (type) {
    case BT_NUKE:
        D(0.0f, 0.2f, 0.62f, rgb(34, 36, 48));
        D(-0.2f, 0.0f, 0.18f, rgb(255, 255, 255, 90));
        L(0.28f, -0.34f, 0.5f, -0.74f, 0.16f, rgb(170, 130, 80));
        GL(0.55f, -0.8f, 0.55f + 0.2f * pulse, rgb(255, 170, 60));
        D(0.55f, -0.8f, 0.15f, rgb(255, 240, 180));
        break;
    case BT_SLOW:
        for (int k = 0; k < 3; ++k) {
            float a = k * 1.0471976f + 0.2618f;
            float dx = std::cos(a) * 0.86f, dy = std::sin(a) * 0.86f;
            L(-dx, -dy, dx, dy, 0.17f, rgb(215, 248, 255));
        }
        D(0.0f, 0.0f, 0.22f, WHITE);
        break;
    case BT_SHIELD: {
        const float o[10] = {-0.74f, -0.66f, 0.74f, -0.66f, 0.74f, 0.10f, 0.0f, 0.92f, -0.74f, 0.10f};
        const float in[10] = {-0.50f, -0.44f, 0.50f, -0.44f, 0.50f, 0.06f, 0.0f, 0.64f, -0.50f, 0.06f};
        POLY(o, 5, 0.0f, 0.0f, rgb(255, 214, 40));
        POLY(in, 5, 0.0f, 0.0f, rgb(190, 130, 10));
        L(0.0f, -0.36f, 0.0f, 0.50f, 0.13f, rgb(255, 236, 150));
        L(-0.34f, -0.04f, 0.34f, -0.04f, 0.13f, rgb(255, 236, 150));
        break;
    }
    case BT_DOUBLE: {
        const float a[6] = {0.24f, -0.96f, -0.50f, 0.10f, 0.08f, 0.10f};
        const float b[6] = {-0.08f, -0.10f, 0.52f, -0.10f, -0.24f, 0.96f};
        GL(0.0f, 0.0f, 1.1f, rgb(190, 100, 255));
        POLY(a, 3, -0.06f, -0.25f, rgb(255, 240, 150));
        POLY(b, 3, 0.07f, 0.25f, rgb(255, 240, 150));
        break;
    }
    case BT_HEAL: {
        const float t[6] = {-0.70f, -0.04f, 0.70f, -0.04f, 0.0f, 0.82f};
        D(-0.34f, -0.22f, 0.40f, rgb(255, 92, 140));
        D(0.34f, -0.22f, 0.40f, rgb(255, 92, 140));
        POLY(t, 3, 0.0f, 0.22f, rgb(255, 92, 140));
        D(-0.5f, -0.42f, 0.12f, rgb(255, 255, 255, 180));
        break;
    }
    case BT_JACKPOT: {
        float st[20];
        float rot = G.clock * 1.4f;
        for (int i = 0; i < 10; ++i) {
            float a = rot - 1.5707963f + i * 0.6283185f;
            float r = (i % 2 == 0) ? 0.98f : 0.42f;
            st[i * 2] = std::cos(a) * r;
            st[i * 2 + 1] = std::sin(a) * r;
        }
        GL(0.0f, 0.0f, 1.3f, hueColor(G.clock * 0.8f));
        POLY(st, 10, 0.0f, 0.0f, rgb(255, 232, 110));
        D(0.0f, 0.0f, 0.2f, WHITE);
        break;
    }
    case BT_CHAIN: {
        D(-0.62f, 0.42f, 0.22f, rgb(150, 210, 255));
        D(0.0f, -0.46f, 0.22f, rgb(150, 210, 255));
        D(0.62f, 0.42f, 0.22f, rgb(150, 210, 255));
        L(-0.62f, 0.42f, -0.12f, -0.08f, 0.14f, WHITE);
        L(-0.12f, -0.08f, 0.12f, 0.06f, 0.14f, WHITE);
        L(0.12f, 0.06f, 0.62f, 0.42f, 0.14f, WHITE);
        L(0.0f, -0.46f, -0.12f, -0.08f, 0.14f, WHITE);
        GL(0.0f, 0.0f, 1.0f, rgb(90, 170, 255));
        break;
    }
    case BT_VORTEX: {
        float px = 0.0f, py = 0.0f;
        for (int k = 0; k <= 22; ++k) {
            float a = k * 0.55f + G.clock * 3.0f;
            float r = 0.05f + k * 0.04f;
            float qx = std::cos(a) * r, qy = std::sin(a) * r;
            if (k > 0) L(px, py, qx, qy, 0.17f, rgb(255, 205, 120));
            px = qx;
            py = qy;
        }
        D(0.0f, 0.0f, 0.15f, WHITE);
        break;
    }
    case BT_PHANTOM: {
        const float g[14] = {-0.58f, -0.05f, 0.58f, -0.05f, 0.58f, 0.82f, 0.29f, 0.58f, 0.0f, 0.84f, -0.29f, 0.58f, -0.58f, 0.82f};
        D(0.0f, -0.12f, 0.58f, rgb(238, 238, 255));
        POLY(g, 7, 0.0f, 0.3f, rgb(238, 238, 255));
        D(-0.2f, -0.18f, 0.1f, rgb(40, 40, 70));
        D(0.2f, -0.18f, 0.1f, rgb(40, 40, 70));
        D(0.0f, 0.12f, 0.08f, rgb(60, 60, 90));
        break;
    }
    default:
        break;
    }
}

static void drawBadge(int type, float cx, float cy, float R, float alpha, bool world) {
    Color c = typeColor(type);
    drawGlow(cx, cy, R * 2.0f, scaleAlpha(c, 0.55f * alpha), world);
    drawDisc(cx, cy, R, scaleAlpha(rgb(8, 10, 22), 0.92f * alpha), world);
    drawRing(cx, cy, R, scaleAlpha(c, alpha), world);
    drawPowerIcon(type, cx, cy, R * 0.62f, alpha, world);
}

static void drawBubble(const Bubble& b, bool world = true) {
    float spawn = smooth01(b.age / 0.35f);
    float sc = 0.55f + 0.45f * spawn;
    float alpha = spawn;
    float pulse = 0.5f + 0.5f * std::sin(b.age * 5.0f + b.phase);

    Color base = (b.type == BT_JACKPOT) ? hueColor(g_bgTime * 0.6f + b.phase) : b.color;
    Color tint = mix(base, WHITE, b.flash * 0.8f);
    bool special = b.type != BT_NORMAL;

    // gentle squash & stretch while floating
    float sq = std::sin(b.age * 3.0f + b.phase) * 0.035f;
    float rx = b.radius * sc * (1.0f + sq);
    float ry = b.radius * sc * (1.0f - sq);

    // heal bubbles beat like a heart
    if (b.type == BT_HEAL) {
        float sb = std::max(0.0f, std::sin(b.age * 6.5f));
        float sb2 = sb * sb;
        float beat = 1.0f + 0.09f * (sb2 * sb2 * sb2);
        rx *= beat;
        ry *= beat;
    }

    // phantom bubbles fade in and out of sight
    float letterA = alpha;
    if (b.type == BT_PHANTOM) {
        float ghost = 0.16f + 0.84f * smooth01(0.5f + 0.5f * std::sin(b.age * 2.2f + b.phase));
        alpha *= ghost;
        letterA = alpha / std::max(0.01f, ghost) * (0.30f + 0.70f * ghost);   // the letter stays readable
    }

    // power-up bubbles: strong pulsing aura + orbiting sparkles
    drawGlow(b.x, b.y, b.radius * sc * (special ? 2.1f : 1.55f), scaleAlpha(tint, (special ? 0.42f + 0.18f * pulse : 0.26f) * alpha), world);

    if (special) {
        for (int i = 0; i < 4; ++i) {
            float a = b.age * 2.2f + i * 1.5708f + b.phase;
            float orbit = b.radius * sc * 1.28f;
            drawGlow(b.x + std::cos(a) * orbit, b.y + std::sin(a) * orbit, 7.0f, scaleAlpha(mix(tint, WHITE, 0.5f), 0.9f * alpha), world);
        }
        drawRing(b.x, b.y, b.radius * sc * (1.18f + 0.10f * pulse), scaleAlpha(tint, 0.35f * alpha), world);
    }

    // translucent tinted fill, dark glass shading, rim, specular
    drawShapeXY(TX_DISC, b.x, b.y, rx, ry, scaleAlpha(mix(tint, rgb(0, 0, 0), special ? 0.45f : 0.7f), (special ? 0.62f : 0.45f) * alpha), world);
    drawShapeXY(TX_BODY, b.x, b.y, rx, ry, scaleAlpha(WHITE, alpha), world);
    drawShapeXY(TX_RING, b.x, b.y, rx, ry, scaleAlpha(tint, alpha), world);
    drawShapeXY(TX_RING, b.x, b.y, rx * 1.03f, ry * 1.03f, scaleAlpha(tint, 0.28f * alpha), world);

    drawGlow(b.x - rx * 0.38f, b.y - ry * 0.42f, rx * 0.34f, scaleAlpha(WHITE, 0.55f * alpha), world);
    {   // a small shine travels around the rim
        float ga = b.age * 1.6f + b.phase;
        drawGlow(b.x + std::cos(ga) * rx * 0.80f, b.y + std::sin(ga) * ry * 0.80f, rx * 0.20f, scaleAlpha(WHITE, 0.32f * alpha), world);
    }
    drawDisc(b.x - rx * 0.40f, b.y - ry * 0.44f, rx * 0.10f, scaleAlpha(WHITE, 0.85f * alpha), world);

    // the letter
    char s[2] = {b.ch, 0};
    drawText(F_LETTER, s, b.x + 1.5f, b.y + 3.0f, rgb(0, 0, 0, static_cast<Uint8>(150 * letterA)), 1, world);
    drawText(F_LETTER, s, b.x, b.y + 1.0f, scaleAlpha(WHITE, letterA), 1, world);

    // ---- effects unique to each kind ----
    {
        auto PX = [&](float x) { return world ? FX(x) : x * V.S; };
        auto PY = [&](float y) { return world ? FY(y) : UYF(y); };
        float tt = b.age;
        float R = b.radius * sc;
        switch (b.type) {
        case BT_NUKE: {   // burning fuse
            float flick = 0.6f + 0.4f * std::sin(tt * 40.0f);
            float fx = b.x + rx * 0.28f, fy = b.y - ry - 9.0f;
            lineP(PX(b.x + rx * 0.1f), PY(b.y - ry + 2.0f), PX(fx), PY(fy), 2.4f * V.S, scaleAlpha(rgb(190, 150, 90), alpha));
            drawGlow(fx, fy, 14.0f + 8.0f * flick, scaleAlpha(rgb(255, 190, 70), alpha), world);
            drawDisc(fx, fy, 2.6f, scaleAlpha(rgb(255, 245, 190), alpha), world);
            break;
        }
        case BT_SLOW:   // frost crystals circle it
            for (int k = 0; k < 6; ++k) {
                float a = tt * 0.7f + k * 1.0471976f;
                float x1 = b.x + std::cos(a) * R * 1.12f, y1 = b.y + std::sin(a) * R * 1.12f;
                float x2 = b.x + std::cos(a) * R * 1.34f, y2 = b.y + std::sin(a) * R * 1.34f;
                lineP(PX(x1), PY(y1), PX(x2), PY(y2), 2.6f * V.S, scaleAlpha(rgb(215, 248, 255), 0.9f * alpha));
                drawGlow(x2, y2, 6.0f, scaleAlpha(rgb(200, 245, 255), 0.8f * alpha), world);
            }
            break;
        case BT_SHIELD:   // three golden plates orbit
            for (int k = 0; k < 3; ++k) {
                float a = tt * 1.8f + k * 2.0943951f;
                float cx = b.x + std::cos(a) * R * 1.3f, cy = b.y + std::sin(a) * R * 1.3f;
                float ca = std::cos(a), sa = std::sin(a);
                float pts[8];
                const float sx[4] = {-5.0f, 0.0f, 5.0f, 0.0f};     // tangent / radial kite
                const float sy[4] = {0.0f, -9.0f, 0.0f, 9.0f};
                for (int q = 0; q < 4; ++q) {
                    float lx = sx[q] * 1.2f, ly = sy[q];
                    pts[q * 2] = PX(cx + (-sa) * lx + ca * ly);
                    pts[q * 2 + 1] = PY(cy + ca * lx + sa * ly);
                }
                fanPoly(PX(cx), PY(cy), pts, 4, scaleAlpha(rgb(255, 214, 60), alpha));
                drawGlow(cx, cy, 11.0f, scaleAlpha(rgb(255, 220, 120), 0.7f * alpha), world);
            }
            break;
        case BT_DOUBLE:   // crackling lightning
            for (int k = 0; k < 2; ++k) {
                float a = hashf(static_cast<int>(tt * 9.0f) * 3 + k) * 6.2831853f;
                boltLine(b.x + std::cos(a) * R * 0.95f, b.y + std::sin(a) * R * 0.95f,
                         b.x + std::cos(a + 0.4f) * R * 1.9f, b.y + std::sin(a + 0.4f) * R * 1.9f,
                         rgb(220, 160, 255), 0.85f * alpha, tt + k, world);
            }
            break;
        case BT_JACKPOT:   // spinning coins
            for (int k = 0; k < 3; ++k) {
                float a = tt * 3.2f + k * 2.0943951f;
                float cx = b.x + std::cos(a) * R * 1.35f, cy = b.y + std::sin(a) * R * 0.95f;
                float squash = std::fabs(std::cos(tt * 8.0f + k));
                drawShapeXY(TX_DISC, cx, cy, 6.5f * (0.25f + 0.75f * squash), 6.5f, scaleAlpha(rgb(255, 214, 64), alpha), world);
                drawGlow(cx, cy, 9.0f, scaleAlpha(rgb(255, 235, 140), 0.6f * alpha), world);
            }
            break;
        case BT_CHAIN: {   // two sparks orbit and arc to each other
            float a1 = tt * 3.0f, a2 = a1 + 3.14159f;
            float x1 = b.x + std::cos(a1) * R * 1.3f, y1 = b.y + std::sin(a1) * R * 1.3f;
            float x2 = b.x + std::cos(a2) * R * 1.3f, y2 = b.y + std::sin(a2) * R * 1.3f;
            drawGlow(x1, y1, 10.0f, scaleAlpha(rgb(150, 210, 255), alpha), world);
            drawGlow(x2, y2, 10.0f, scaleAlpha(rgb(150, 210, 255), alpha), world);
            boltLine(x1, y1, x2, y2, rgb(130, 195, 255), 0.55f * alpha, tt, world);
            break;
        }
        case BT_VORTEX:   // swirling spiral arms
            for (int k = 0; k < 3; ++k) {
                float px = 0.0f, py = 0.0f;
                for (int s2 = 0; s2 <= 10; ++s2) {
                    float u = s2 / 10.0f;
                    float a = tt * 2.6f + k * 2.0943951f + u * 2.4f;
                    float r = R * (0.3f + 0.9f * u);
                    float qx = b.x + std::cos(a) * r, qy = b.y + std::sin(a) * r;
                    if (s2 > 0) lineP(PX(px), PY(py), PX(qx), PY(qy), 2.4f * V.S, scaleAlpha(rgb(255, 170, 70), (0.25f + 0.55f * u) * alpha));
                    px = qx;
                    py = qy;
                }
            }
            break;
        case BT_PHANTOM:   // wispy ghost tails
            for (int k = -1; k <= 1; ++k) {
                float wx = b.x + k * R * 0.5f + std::sin(tt * 4.0f + k) * 5.0f;
                lineP(PX(wx), PY(b.y + R * 0.9f), PX(wx + std::sin(tt * 5.0f + k * 2.0f) * 8.0f), PY(b.y + R * 1.6f),
                      3.0f * V.S, scaleAlpha(rgb(220, 220, 255), 0.35f * alpha));
            }
            break;
        default:
            break;
        }
    }

    // icon badge hanging off the upper-right edge
    if (special) drawBadge(b.type, b.x + rx * 0.80f, b.y - ry * 0.86f, 21.0f * sc, alpha, world);
}

// ---------------------------------------------------------------------
//  Drawing: HUD
// ---------------------------------------------------------------------

static void drawPowerPill(int type, float cx, float cy, float remaining) {
    Color c = typeColor(type);
    float w = 168.0f;

    SDL_Rect r = URect(cx - w * 0.5f, cy - 21.0f, w, 42.0f);
    panel(r, PS(21), rgb(8, 12, 28, 215), scaleAlpha(c, 0.85f), std::max(1, PS(1.5f)));

    drawBadge(type, cx - w * 0.5f + 22.0f, cy, 16.0f, 1.0f, false);
    drawText(F_LABEL, typeName(type), cx - w * 0.5f + 46.0f, cy - 6.0f, c, 0, false, 1.0f);
    drawBarFrac(cx - w * 0.5f + 46.0f, cy + 6.0f, w - 62.0f, 5.0f, remaining / POWER_TIME, c);
}

static void drawHud() {
    drawStatsHud(G.level, static_cast<int>(std::lround(G.scoreShown)), G.best, G.combo, G.lives, 4, G.scorePulse, G.comboPop);

    // active power-ups
    int active[3];
    float left[3];
    int n = 0;
    if (G.time < G.slowUntil)   { active[n] = BT_SLOW;   left[n++] = G.slowUntil - G.time; }
    if (G.time < G.shieldUntil) { active[n] = BT_SHIELD; left[n++] = G.shieldUntil - G.time; }
    if (G.time < G.doubleUntil) { active[n] = BT_DOUBLE; left[n++] = G.doubleUntil - G.time; }

    for (int i = 0; i < n; ++i)
        drawPowerPill(active[i], V.ww * 0.5f + (i - (n - 1) * 0.5f) * 180.0f, HUD_H + 28.0f, left[i]);

    drawFeverBadge(G.clock, PAD + 66.0f, HUD_H + 24.0f);
}

static void drawWorldOverlays() {
    // frost while slow-mo is active
    if (G.time < G.slowUntil) {
        float k = clamp01((G.slowUntil - G.time) / 0.6f);
        float pulse = 0.5f + 0.5f * std::sin(G.clock * 4.0f);
        fill(SDL_Rect{0, 0, V.W, V.H}, rgb(70, 170, 255, static_cast<Uint8>((16 + 8 * pulse) * k)));
        for (int i = 0; i < 6; ++i) {
            Uint8 a = static_cast<Uint8>((46 - i * 7) * k);
            fill(SDL_Rect{PS(i * 9.0f), 0, PS(9), V.H}, rgb(120, 220, 255, a));
            fill(SDL_Rect{V.W - PS((i + 1) * 9.0f), 0, PS(9), V.H}, rgb(120, 220, 255, a));
        }
    }

    // golden barrier under the HUD while the shield is up
    if (G.time < G.shieldUntil) {
        float k = clamp01((G.shieldUntil - G.time) / 0.6f);
        float pulse = 0.5f + 0.5f * std::sin(G.clock * 6.0f);
        Color gold = typeColor(BT_SHIELD);

        fill(SDL_Rect{0, UY(HUD_H), V.W, PS(34)}, scaleAlpha(gold, (0.10f + 0.06f * pulse) * k));
        fill(SDL_Rect{0, UY(HUD_H), V.W, std::max(2, PS(3))}, scaleAlpha(mix(gold, WHITE, 0.4f), 0.9f * k));

        for (float x = 20.0f; x < V.ww; x += 48.0f) {
            float ph = std::sin(G.clock * 5.0f + x * 0.05f);
            drawGlow(x, HUD_H + 2.0f, 16.0f, scaleAlpha(gold, (0.35f + 0.25f * ph) * k), false);
        }
    }
}

static void drawComboBig() {
    if (G.combo < 2) return;

    float cx = V.ww * 0.5f;
    float cy = WORLD_H - 56.0f;
    float pop = G.comboPop;

    drawGlow(cx, cy, 110.0f + 40.0f * pop, rgb(255, 204, 0, static_cast<Uint8>(40 + 70 * pop)), false);
    drawText(F_LABEL, "COMBO", cx, cy - 26.0f, withAlpha(GOLD, 0.8f), 1, false, 3.0f);
    drawText(pop > 0.25f ? F_TITLE : F_H1, fmt("x%d", G.combo), cx, cy + 6.0f - pop * 3.0f,
             mix(rgb(255, 214, 80), WHITE, pop), 1);
}

// ---------------------------------------------------------------------
//  Drawing: screens
// ---------------------------------------------------------------------

static void drawGameOver() {

    float pw = std::min(900.0f, V.ww - 60.0f), ph = 540.0f;
    float px = (V.ww - pw) * 0.5f, py = (WORLD_H - ph) * 0.5f;
    Color accent = typeColor(BT_NORMAL);

    panel(URect(px, py, pw, ph), PS(34), rgb(8, 12, 32, 252), scaleAlpha(accent, 0.7f), std::max(1, PS(2)));

    float lx = px + pw * 0.27f;
    drawText(F_H1, "GAME OVER", lx, py + 76.0f, RED, 1, false, 4.0f);
    drawText(F_SMALL, "BUBBLE TYPER", lx, py + 116.0f, GREY, 1, false, 3.0f);
    drawText(F_LABEL, "FINAL SCORE", lx, py + 190.0f, GREY, 1, false, 2.0f);
    drawText(F_TITLE, fmt("%d", cu(G.score)), lx, py + 256.0f, WHITE, 1);

    if (G.newRecord) {
        float pulse = 0.75f + 0.25f * std::sin(G.clock * 6.0f);
        drawGlow(lx, py + 322.0f, 120.0f, withAlpha(GOLD, 0.25f * pulse), false);
        drawText(F_BTN, "NEW BEST!", lx, py + 322.0f, withAlpha(GOLD, pulse), 1, false, 2.0f);
    }

    float x1 = px + pw * 0.54f, x2 = px + pw - 46.0f, y = py + 78.0f, gap = 48.0f;

    statRow(x1, x2, y, "WPM",             fmt("%d", cu(G.finalWpm)), WHITE);               y += gap;
    statRow(x1, x2, y, "Accuracy",        fmt("%d%%", cu(currentAcc())), WHITE);           y += gap;
    statRow(x1, x2, y, "Bubbles Popped",  fmt("%d", cu(G.popped)), WHITE);                 y += gap;
    statRow(x1, x2, y, "Lives Lost",      fmt("%d", cu(G.livesLost)), rgb(255, 110, 130)); y += gap;
    statRow(x1, x2, y, "Highest Combo",   fmt("x%d", cu(G.maxCombo)), GOLD);               y += gap;
    statRow(x1, x2, y, "Level Reached",   fmt("%d", cu(G.level)), typeColor(BT_SLOW));     y += gap;
    statRow(x1, x2, y, "Best Score",      fmt("%d", cu(G.best)), accent);

    drawButton(B_RETRY, px + pw * 0.5f - 350.0f, py + 450.0f, 320.0f, 70.0f, "PLAY AGAIN", rgb(0, 105, 220), WHITE);
    drawButton(B_MENU,  px + pw * 0.5f + 30.0f,  py + 450.0f, 320.0f, 70.0f, "MAIN MENU", rgb(48, 22, 34), WHITE, F_BODY);
}

static const char* typePower(int t) {
    static const char* p[BT_COUNT] = {
        "Pop it to score. Combo 10 = FEVER x2.",
        "Blasts every bubble around it.",
        "Slows time for 5 seconds.",
        "No life is lost for 5 seconds.",
        "Double points for 5 seconds.",
        "Restores one life (up to 4).",
        "Worth +100 points!",
        "Lightning jumps to 2 close bubbles.",
        "Pulls the 5 nearest bubbles in.",
        "Fades in and out. Worth +50 points."
    };
    return p[t];
}

static const char* typeHow(int t) {
    static const char* h[BT_COUNT] = {
        "Type its letter before it escapes. SHIFT for capitals.",
        "Type its letter - it shakes before it goes off.",
        "Type its letter to catch up.",
        "Type its letter - escaping bubbles are blocked.",
        "Zig-zags and crackles. Type it, then pop fast.",
        "Beats like a heart. Type it to grab it.",
        "It zips in a figure eight - type it quickly.",
        "Type its letter - the bolts finish the nearby ones.",
        "Type its letter - the nearest ones spiral in and pop.",
        "Type its letter even when it fades away."
    };
    return h[t];
}

static void drawMenuLeft() {
    float t = G.clock;
    float leftW = V.ww * 0.52f;
    float lcx = leftW * 0.5f;
    Color accent = typeColor(BT_NORMAL);

    drawAmb();

    // left side fades in; nothing slides, because the demo bubbles use screen coordinates
    uiBegin(0.0f);

    drawGlow(lcx, 140.0f, 260.0f, rgb(0, 160, 255, 40), false);
    drawGradText(F_TITLE, "BUBBLE", lcx, 96.0f, rgb(255, 255, 255), rgb(150, 235, 255));
    drawGradText(F_TITLE, "TYPER", lcx, 174.0f, rgb(0, 243, 255), rgb(190, 100, 255));
    drawText(F_SMALL, "ARCADE TYPING POPPER", lcx, 226.0f, GREY, 1, false, 5.0f);
    drawText(F_LABEL, "Hover or tap a bubble to see what it does", lcx, 256.0f, rgb(140, 162, 194), 1);

    // demo bubbles: hover (mouse) previews, click / tap keeps the selection; clamp inside leftW
    const float padX = 52.0f;
    const float stepX = std::min(88.0f, std::max(0.0f, leftW - padX * 2.0f) / 4.0f);
    const float hitR = std::max(18.0f, std::min(40.0f, stepX * 0.5f));
    int hover = -1;
    for (int i = 0; i < BT_COUNT; ++i) {
        float x = clampf(lcx + ((i % 5) - 2.0f) * stepX, padX, std::max(padX, leftW - padX));
        float y = i < 5 ? 330.0f : 416.0f;
        y += std::sin(t * 1.6f + i * 0.9f) * 5.0f;

        float dx = g_ptrX - x * V.S, dy = g_ptrY - UYF(y);
        bool over = g_ptrX >= 0 && std::sqrt(dx * dx + dy * dy) < hitR * V.S;
        if (over) hover = i;

        bool sel = (i == G.infoSel && hover < 0) || over;

        Bubble d;
        d.type = i;
        d.color = typeColor(i);
        d.ch = LOWER_SET[(i * 3) % SET_LEN];
        d.age = 5.0f + t;
        d.phase = i * 1.1f;
        d.radius = over ? 36.0f : 30.0f;
        d.x = x;
        d.y = y;

        if (sel) {
            float pulse = 0.5f + 0.5f * std::sin(t * 6.0f);
            drawShape(TX_THIN, x, y, 46.0f + 3.0f * pulse, scaleAlpha(d.color, 0.85f), false);
            drawGlow(x, y, 62.0f, scaleAlpha(d.color, 0.30f), false);
        }

        drawBubble(d, false);
        SDL_Rect vis = URect(x - hitR, y - hitR, hitR * 2.0f, hitR * 2.0f);
        addBtn(B_INFO0 + i, minTouchRect(vis, 44, 44), vis);
    }

    // compact info card for the hovered / selected bubble
    int shown = hover >= 0 ? hover : G.infoSel;
    Color tc = typeColor(shown);

    float cardW = std::min(360.0f, leftW - PAD * 2.0f);
    float tw = cardW - 48.0f;
    const float lineH = 18.0f;
    int m1 = drawWrapped(F_LABEL, typePower(shown), 0.0f, 0.0f, tw, lineH, WHITE, false);
    int m2 = drawWrapped(F_LABEL, typeHow(shown),   0.0f, 0.0f, tw, lineH, WHITE, false);
    float cardH = std::max(116.0f, 60.0f + (m1 + m2) * lineH + 18.0f);
    float cardX = lcx - cardW * 0.5f, cardY = 494.0f;
    if (cardY + cardH > WORLD_H - 16.0f) cardY = WORLD_H - 16.0f - cardH;
    panel(URect(cardX, cardY, cardW, cardH), PS(20), rgb(10, 14, 34, 238), scaleAlpha(tc, 0.75f), std::max(1, PS(1.6f)));

    if (shown == BT_NORMAL) {
        drawDisc(cardX + 30.0f, cardY + 26.0f, 14.0f, rgb(8, 10, 22), false);
        drawRing(cardX + 30.0f, cardY + 26.0f, 14.0f, tc, false);
    } else {
        drawBadge(shown, cardX + 30.0f, cardY + 26.0f, 15.0f, 1.0f, false);
    }
    drawText(F_BODY, typeName(shown), cardX + 54.0f, cardY + 26.0f, tc, 0, false, 1.5f);

    float tx = cardX + 28.0f;
    drawDisc(cardX + 16.0f, cardY + 60.0f, 3.5f, GOLD, false);
    int n1 = drawWrapped(F_LABEL, typePower(shown), tx, cardY + 60.0f, tw, lineH, WHITE);

    float hy = cardY + 60.0f + n1 * lineH + 8.0f;
    drawDisc(cardX + 16.0f, hy, 3.5f, accent, false);
    drawWrapped(F_LABEL, typeHow(shown), tx, hy, tw, lineH, rgb(190, 200, 224));

    uiEnd();

}

static void drawMenu() {
    float t = G.clock;
    float leftW = V.ww * 0.52f;
    float lcx = leftW * 0.5f;
    Color accent = typeColor(BT_NORMAL);

    (void)lcx;
    (void)t;
    drawMenuLeft();

    // right: shared menu panel
    int total = g_stats.correct + g_stats.wrong;
    int acc = total > 0 ? static_cast<int>(std::lround(g_stats.correct * 100.0 / total)) : 0;

    const char* labels[6] = {"GAMES", "BEST WPM", "ACCURACY", "POPPED", "BEST COMBO", "TOP LEVEL"};
    const char* values[6] = {fmt("%d", g_stats.games), fmt("%d", g_stats.bestWpm), fmt("%d%%", acc),
                             fmt("%d", g_stats.popped), fmt("x%d", g_stats.bestCombo), fmt("%d", g_stats.topLevel)};

    drawMenuPanel(accent, rgb(0, 112, 235), "LAUNCH GAME", labels, values);
}

void gameDraw() {
    drawBackdrop(rgb(110, 60, 190, 52), rgb(0, 150, 200, 42));

    if (G.screen == SC_MENU) {
        V.shakeX = V.shakeY = 0.0f;
        drawMenu();
        drawTopButtons();
        return;
    }

    applyShake();

    drawAmb();
    drawWorldOverlays();
    for (const Bubble& b : G.bubbles) drawBubble(b);
    drawBolts();
    if (G.screen != SC_OVER) drawFx();
    drawFloaters(HUD_H + 14.0f);

    V.shakeX = V.shakeY = 0.0f;

    if (G.screen == SC_PLAY || G.screen == SC_PAUSE) drawComboBig();

    drawFeverAura(G.clock);
    drawScreenOverlays(G.screen == SC_PLAY && G.lives == 1);

    if (G.screen == SC_PLAY) {
        drawHud();
        if (G.bannerT > 0.0f) drawBanner(fmt("LEVEL %d", G.level), 1.0f - G.bannerT / 1.4f, 120.0f, GOLD);
        drawCountdown(G.intro, typeColor(BT_NORMAL));
        drawTopButtons();
    } else if (G.screen == SC_PAUSE) {
        drawHud();
        g_btns.clear();   // only the overlay and the top buttons are clickable while paused
        drawPausePanel(typeColor(BT_NORMAL));
        drawTopButtons();
    } else {
        g_btns.clear();
        drawDim(0.82f * uiEase());
        {
            float t = clamp01((G.clock - G.overAt - 0.25f) / 0.9f);
            g_overE = 1.0f - (1.0f - t) * (1.0f - t);
        }
        uiBegin(28.0f);
        drawGameOver();
        uiEnd();
        drawFx();   // confetti on top of the panel
        drawTopButtons();
    }
}

static bool g_hubReady = false;
static bool g_assetsBaked = false;
static bool g_bgValid = false;
static int g_hubW = 0, g_hubH = 0;
static float g_hubSn = 1.0f;

void gameRebuild() { bakeBackground(THEME_BG); g_bgValid = (g_bg != nullptr); }

void gameInit() {
    saveOpen("TypingMaestro", "BubbleTyper", "bubble_typer.txt");
    saveRead(onSaveLine);
    G.bubbles.reserve(64);
    initBgStars();
    initAmb();
}

void gameShutdown() { writeSave(); }

// =====================================================================
//  APP RUNNER  (window, renderer, main loop, input routing)
//  Each game above provides: gameInit, gameKey, gameActivate, gameUpdate,
//  gameDraw, gamePause, gameShutdown.
// =====================================================================


// ---- hub banner: this game's own menu preview (left half of its menu) ----
// Everything heavy (text atlas except 120px F_BIG, sprites, background) is baked ONCE here at
// the game's real screen scale and reused by run(), so starting and returning are instant.
static SDL_Renderer* g_boundRd = nullptr;
static bool e_hasFinger = false;
static SDL_FingerID e_fingerId = 0;
static int e_lastKeyCh = 0;
static Uint64 e_lastKeyTs = 0;

static void resetGpuAssetState(bool destroyTex) {
    if (destroyTex) {
        clearRoundCache();
        g_text.clear();
        freeShapes();
        if (g_bg) SDL_DestroyTexture(g_bg);
    } else {
        dropRoundCache();
        g_text.drop();
        for (SDL_Texture*& t : g_tex) t = nullptr;
    }
    g_bg = nullptr;
    g_hubReady = false;
    g_assetsBaked = false;
    g_bgValid = false;
    g_text.builtScale = -1.0f;
    g_boundRd = nullptr;
}
void hubInvalidate() {
    resetGpuAssetState(g_boundRd != nullptr);
}
void hubPrepare(SDL_Renderer* rdr, int nW, int nH) {
    if (g_boundRd && g_boundRd != rdr) resetGpuAssetState(false);
    g_rd = rdr;
    g_boundRd = rdr;
    g_ptrX = g_ptrY = -1;
    float Sn = nH / WORLD_H;
    bool rebuild = !g_hubReady || std::fabs(Sn - g_text.builtScale) > 0.002f;
    V.W = nW; V.H = nH; V.S = Sn; V.ww = nW / Sn; V.yOff = 0.0f; V.shakeX = V.shakeY = 0.0f;
    g_hubSn = Sn;
    if (rebuild) {
        if (!g_hubReady) { gameInit(); G.screen = SC_MENU; G.lastScreen = SC_MENU; g_uiT = 1.0f; }
        clearRoundCache();
        g_text.build(Sn, false);
        if (!g_assetsBaked) { bakeShapes(); g_assetsBaked = true; }
        if (!g_bg || !g_bgValid) gameRebuild();
        g_hubW = nW; g_hubH = nH; g_hubReady = true;
    } else {
        g_hubW = nW; g_hubH = nH;
    }
}
void hubRender(int iw, int ih, float Sp, int steps) {
    float k = Sp / g_hubSn;
    SDL_SetRenderScale(g_rd, k, k);
    V.W = std::max(1, (int)(iw / k)); V.H = std::max(1, (int)(ih / k)); V.S = g_hubSn;
    V.yOff = 0.0f; V.shakeX = V.shakeY = 0.0f;
    V.ww = (V.W / V.S) / 0.52f;
    for (int i = 0; i < steps; ++i) {
        g_dt = 0.1f;
        gameUpdate(0.1f);
    }
    g_btns.clear();
    drawBackdrop(rgb(110, 60, 190, 52), rgb(0, 150, 200, 42));
    drawMenuLeft();
    SDL_SetRenderScale(g_rd, 1.0f, 1.0f);
    V.W = g_hubW; V.H = g_hubH; V.ww = V.W / V.S;
}

static bool e_assetsDirty = false;
static float e_dtSmooth = 1.0f / 60.0f;
static int e_lastHid = -1;
void enterEmbed(SDL_Renderer* rd, int pw, int ph) {
    if (g_boundRd && g_boundRd != rd) resetGpuAssetState(false);
    g_rd = rd;
    g_boundRd = rd;
    g_quit = false;
    SDL_SetRenderDrawBlendMode(g_rd, SDL_BLENDMODE_BLEND);
    auto sm = ScreenNorm::compute(pw, ph);
    V.W = std::max(1, pw); V.H = std::max(1, ph);
    V.S = sm.scale; V.ww = sm.worldW; V.yOff = sm.yOffset;
    initAudio();
    if (!g_assetsBaked) { bakeShapes(); g_assetsBaked = true; }
    if (std::fabs(V.S - g_text.builtScale) > 0.002f) {
        clearRoundCache();
        g_text.build(V.S, true);
    } else {
        g_text.ensureBig(V.S);
    }
    if (!g_bg || !g_bgValid) gameRebuild();
    G.screen = SC_MENU;
    gameInit();
    g_btns.clear();
    e_assetsDirty = false;
    e_hasFinger = false;
    e_lastKeyCh = 0;
    e_lastKeyTs = 0;
    e_dtSmooth = 1.0f / 60.0f;
    e_lastHid = -1;
    g_pressed = -1;
    g_ptrX = g_ptrY = -1;
}
void leaveEmbed() {
    gameShutdown();
    G.screen = SC_MENU;
    G.lastScreen = SC_MENU;
    g_uiT = 1.0f;
    g_feverK = 0.0f;
    G.bubbles.clear();
    clearBolts();
    clearFx();
    clearFloaters();
    resetScreenFx();
    if (g_audio) { SDL_DestroyAudioStream(g_audio); g_audio = nullptr; }
    for (Voice& v : g_voices) v = Voice{};
    std::memset(g_echoBuf, 0, sizeof(g_echoBuf));
    g_echoPos = 0;
    g_mus = Music{};
    g_btns.clear();
    g_pressed = -1;
    e_hasFinger = false;
    e_lastKeyCh = 0;
    e_lastKeyTs = 0;
    g_rd = nullptr;
}
void onEventEmbed(const SDL_Event& e, int lx, int ly, bool inside) {
    int ay = ly;
    switch (e.type) {
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_HIDDEN:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        gamePause();
        break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
    case SDL_EVENT_RENDER_TARGETS_RESET:
        e_assetsDirty = true;
        break;
    case SDL_EVENT_KEY_DOWN: {
        char kc = keyToChar(e.key.key, e.key.mod);
        if (kc && !e.key.repeat && G.screen == SC_PLAY) {
            e_lastKeyCh = (unsigned char)kc;
            e_lastKeyTs = e.key.timestamp;
        }
        gameKey(e.key.key, e.key.mod, e.key.repeat);
        break;
    }
    case SDL_EVENT_TEXT_INPUT:
        if (G.screen == SC_PLAY && e.text.text) {
            Uint64 now = e.text.timestamp ? e.text.timestamp : SDL_GetTicksNS();
            for (const unsigned char* p = reinterpret_cast<const unsigned char*>(e.text.text); *p; ++p) {
                if (!std::isalpha(*p)) continue;
                char ch = static_cast<char>(*p);
                // Avoid double-processing when physical keys deliver both KEY_DOWN and TEXT_INPUT.
                if (e_lastKeyCh == (unsigned char)ch && now >= e_lastKeyTs && (now - e_lastKeyTs) < 50000000ULL) {
                    e_lastKeyCh = 0;
                    continue;
                }
                onChar(ch);
            }
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (e_hasFinger) break;
        if (inside) { g_ptrX = lx; g_ptrY = ay; }
        else { g_ptrX = g_ptrY = -1; }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e_hasFinger) break;
        if (e.button.button == SDL_BUTTON_LEFT && inside)
            g_pressed = hitBtn(lx, ay);
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e_hasFinger) break;
        if (e.button.button == SDL_BUTTON_LEFT) {
            int id = inside ? hitBtn(lx, ay) : -1;
            if (id >= 0 && id == g_pressed) gameActivate(id);
            g_pressed = -1;
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        if (e_hasFinger) break;
        if (inside) {
            e_hasFinger = true;
            e_fingerId = e.tfinger.fingerID;
            g_ptrX = lx; g_ptrY = ay; g_pressed = hitBtn(lx, ay);
        }
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (!e_hasFinger || e.tfinger.fingerID != e_fingerId) break;
        if (inside) { g_ptrX = lx; g_ptrY = ay; }
        else { g_ptrX = g_ptrY = -1; }
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        if (!e_hasFinger || e.tfinger.fingerID != e_fingerId) break;
        if (e.type == SDL_EVENT_FINGER_UP && inside) {
            int id = hitBtn(lx, ay);
            if (id >= 0 && id == g_pressed) gameActivate(id);
        }
        e_hasFinger = false;
        g_pressed = -1;
        g_ptrX = g_ptrY = -1;
        break;
    default: break;
    }
}
bool stepAndDrawEmbed(float rawDt, int pw, int ph) {
    float clamped = std::isfinite(rawDt) ? std::max(0.0005f, std::min(0.05f, rawDt)) : (1.0f / 60.0f);
    e_dtSmooth = e_dtSmooth * 0.75f + clamped * 0.25f;
    float dt = (std::fabs(clamped - e_dtSmooth) > 0.02f) ? clamped : e_dtSmooth;
    auto sm = ScreenNorm::compute(pw, ph);
    V.W = std::max(1, pw); V.H = std::max(1, ph);
    V.S = sm.scale; V.ww = sm.worldW; V.yOff = sm.yOffset;
    bool needTextRebuild = (std::fabs(V.S - g_text.builtScale) > 0.002f);
    if (e_assetsDirty) {
        e_assetsDirty = false;
        resetGpuAssetState(g_boundRd != nullptr);
        g_boundRd = g_rd;
        bakeShapes();
        g_assetsBaked = true;
        g_text.build(V.S, true);
        gameRebuild();
    } else if (needTextRebuild) {
        clearRoundCache();
        g_text.build(V.S, true);
        gameRebuild();
    }
    g_dt = dt;
    {
        int hid = g_ptrX >= 0 ? hitBtn(g_ptrX, g_ptrY) : -1;
        if (hid >= 0 && hid != e_lastHid) sfxHover();
        e_lastHid = hid;
        for (int i = 0; i < 32; ++i) {
            float target = (i == hid) ? 1.0f : 0.0f;
            g_hov[i] += (target - g_hov[i]) * (1.0f - std::exp(-16.0f * dt));
            if (g_hov[i] < 0.002f) g_hov[i] = 0.0f;
        }
    }
    gameUpdate(dt);
    for (int i = 0; i < 32; ++i) {
        float target = (g_pressed == i) ? 1.0f : 0.0f;
        g_press[i] = approach(g_press[i], target, 24.0f, dt);
        if (g_press[i] < 0.003f) g_press[i] = 0.0f;
    }
    g_btns.clear();
    gameDraw();
    if (g_quit) { leaveEmbed(); return false; }
    return true;
}

}  // namespace BubbleTyper
