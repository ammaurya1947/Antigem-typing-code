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
#include "type_or_die.hpp"
#include "word_database.hpp"
#include "screen_difficulty.hpp"

namespace TypeOrDie {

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

static void appendQuad(std::vector<SDL_Vertex>& v, std::vector<int>& idx,
                       float x, float y, float w, float h, const SDL_FColor& col) {
    if (w <= 0.0f || h <= 0.0f || col.a <= 0.0f) return;
    int base = static_cast<int>(v.size());
    v.push_back(SDL_Vertex{{x, y}, col, {0.0f, 0.0f}});
    v.push_back(SDL_Vertex{{x + w, y}, col, {0.0f, 0.0f}});
    v.push_back(SDL_Vertex{{x + w, y + h}, col, {0.0f, 0.0f}});
    v.push_back(SDL_Vertex{{x, y + h}, col, {0.0f, 0.0f}});
    idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
    idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 3);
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
        builtScale = -1.0f;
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

static void resetAudioState() {
    for (Voice& v : g_voices) v = Voice{};
    std::memset(g_echoBuf, 0, sizeof(g_echoBuf));
    g_echoPos = 0;
    g_mus = Music{};
}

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
        if (g_mus.on && g_soundOn.load(std::memory_order_relaxed)) {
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
    if (!g_audio || !g_soundOn.load(std::memory_order_relaxed)) return;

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
    bool soundOn = g_soundOn.load(std::memory_order_relaxed);
    Color ic = soundOn ? mix(rgb(170, 192, 222), WHITE, hv) : rgb(138, 154, 182);
    const float u = 0.8f;

    fill(SDL_Rect{static_cast<int>((cx - 9.0f * u) * S), static_cast<int>(UYF(cy - 4.5f * u)), PS(5.0f * u), PS(9.0f * u)}, ic);
    float cone[8] = {(cx - 5.0f * u) * S, UYF(cy - 4.5f * u), (cx + 2.5f * u) * S, UYF(cy - 10.0f * u),
                     (cx + 2.5f * u) * S, UYF(cy + 10.0f * u), (cx - 5.0f * u) * S, UYF(cy + 4.5f * u)};
    fanPoly((cx - 1.0f) * S, UYF(cy), cone, 4, ic);

    if (soundOn) {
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
//  TYPE OR DIE
//  A meteor falls toward your crowd. Type its word before it lands.
//  SPACE skips the current word (once you started typing it).
//  Three meteors that land = the whole crowd is gone.
// =====================================================================

static const char* APP_TITLE = "Type or Die";




template <size_t N>
static constexpr int countOf(const char* const (&)[N]) { return static_cast<int>(N); }

static const char* pickWord(int level) {
    return WordDB::pickWordForLevel(level);
}

static const float LEVEL_SPEED[10]   = {1.2f, 1.6f, 2.0f, 2.3f, 2.6f, 2.9f, 3.2f, 3.5f, 3.8f, 4.2f};   // px/frame @ 800px, 60fps
static const float LEVEL_SPAWN_S[10] = {1.9f, 1.7f, 1.5f, 1.4f, 1.3f, 1.2f, 1.1f, 1.0f, 0.9f, 0.8f};
static const float LEVEL_UP_TIME = 60.0f;

// world layout (world is 720 units tall; the original ran at visualScale ~1.5)
static const float VS = 1.5f;
static const float BOX_H = 64.0f;
static const float DANGER_Y = 650.0f;
static const float GROUND_Y = 672.0f;
static const float FEET_Y = 712.0f;
static const float ROCK_RAD = 36.0f;

static const BgTheme THEME_BG = {rgb(3, 5, 16), rgb(20, 12, 46), rgb(70, 20, 38)};

static const Color ACCENT = {255, 96, 70, 255};
static const Color BLUE   = {80, 150, 255, 255};
static const Color GREEN  = {74, 222, 128, 255};

struct Rock {
    bool active = false;
    char word[16] = {0};
    int len = 0;
    int typed = 0;
    float x = 0, originX = 0, y = 0;
    float speedMult = 1.0f, seed = 0.0f;
    float rot = 0.0f, spin = 0.0f, age = 0.0f;
    float plateShake = 0.0f, lastTyped = -1.0f, trailT = 0.0f;
    float shape[10] = {};
    bool golden = false;      // rare golden meteor: bonus points and can save a lost crowd member
    int mistakes = 0;
};

// One pose of the body rig. All values are in units, relative to the person's spot.
struct Pose {
    float dx = 0, jump = 0, crouch = 0, lean = 0;
    float lfx = -7.5f, lfy = 0, rfx = 7.5f, rfy = 0;                 // feet: x offset from the hip centre, lift off the ground
    float lhx = -4.5f, lhy = 20.5f, rhx = 4.5f, rhy = 20.5f;        // hand targets, relative to each shoulder
    float headDx = 0, headDy = 0, eyeDx = 0, eyeDy = 0;
    float browUp = 0, browTilt = 0;                                  // eyebrows: raised amount, worried(-) / angry(+)
    int mouth = 0;                                                   // 0 flat smile, 1 open "o", 2 big grin
    bool eyesClosed = false, wide = false, glow = false;
};

static void blendPose(Pose& a, const Pose& b, float k) {
    auto m = [&](float& x, float y) { x += (y - x) * k; };
    m(a.dx, b.dx); m(a.jump, b.jump); m(a.crouch, b.crouch); m(a.lean, b.lean);
    m(a.lfx, b.lfx); m(a.lfy, b.lfy); m(a.rfx, b.rfx); m(a.rfy, b.rfy);
    m(a.lhx, b.lhx); m(a.lhy, b.lhy); m(a.rhx, b.rhx); m(a.rhy, b.rhy);
    m(a.headDx, b.headDx); m(a.headDy, b.headDy); m(a.eyeDx, b.eyeDx); m(a.eyeDy, b.eyeDy);
    m(a.browUp, b.browUp); m(a.browTilt, b.browTilt);
    a.mouth = b.mouth; a.eyesClosed = b.eyesClosed; a.wide = b.wide; a.glow = b.glow;
}

enum PAct { PA_IDLE, PA_WAVE, PA_CLAP, PA_DANCE, PA_JUMP, PA_FLEX, PA_LOOK, PA_WALK, PA_STRETCH,
            PA_POINT, PA_COWER, PA_PANIC, PA_PARTY, PA_COUNT };
enum PEmote { EM_NONE = -1, EM_HEART, EM_STAR, EM_NOTE, EM_EXCL, EM_QUEST, EM_SWEAT, EM_SPARK };

struct Person {
    bool alive = true;
    float cheer = 0.0f;
    float deadT = 0.0f;
    int act = PA_IDLE;
    float actT = 0.0f, actDur = 1.5f;
    float walkX = 0.0f, seed = 0.0f;
    int emote = EM_NONE;
    float emoteT = 0.0f;
    Pose pose;                 // the pose currently shown (blends towards the target)
};

struct Game {
    int screen = SC_MENU;

    int score = 0, level = 1, lives = 3, combo = 0, maxCombo = 0, best = 0;
    int words = 0, skipped = 0, finalWpm = 0;
    bool newRecord = false;

    float playTime = 0.0f;       // seconds of real play
    float tick = 0.0f;           // frames (60/s) of play, drives wobble/bob animations
    float clock = 0.0f;          // always running (UI)
    float nextSpawnTime = 0.0f;
    bool spawnPending = false;
    float bannerT = 0.0f;
    float comboPop = 0.0f;
    float xp = 0.0f;
    float scoreShown = 0.0f, scorePulse = 0.0f;
    bool fever = false;
    float sparkT = 0.0f;
    int lastScreen = -1;
    float intro = 0.0f;         // READY / GO countdown
    float overAt = 0.0f;        // clock value when the game ended (for the count-up)

    Rock rock;
    Person crowd[3];
};

struct Stats {
    int games = 0, correct = 0, wrong = 0, bestWpm = 0, bestCombo = 0, words = 0, topLevel = 0;
};

static Game G;
static Stats g_stats;

// ambient scenery
struct Cloud { float x, y, s, sp; };
struct Firefly { float x, y, ph, sp; };
static Cloud g_cloud[6];
static Firefly g_fly[14];
static float g_boltT = 0.0f;            // > 0 while a lightning bolt is visible
static float g_boltX = 0.0f;
static float g_boltNext = 6.0f;
static float g_boltPts[9] = {};
static float g_lastBolt = 0.0f;

// scorched ground left by meteors that landed
struct Crater { float x, t; };
static Crater g_crater[6];
static int g_craterNext = 0;
static float g_emberT = 0.0f;

static void addCrater(float x) {
    g_crater[g_craterNext] = Crater{x, 5.0f};
    g_craterNext = (g_craterNext + 1) % 6;
}

static float g_sceneryW = 0.0f;

static void initScenery() {
    g_sceneryW = std::max(1.0f, V.ww);
    for (Cloud& c : g_cloud) {
        c.x = frand(0.0f, g_sceneryW);
        c.y = frand(110.0f, 330.0f);
        c.s = frand(0.8f, 1.6f);
        c.sp = frand(4.0f, 14.0f);
    }
    for (Firefly& f : g_fly) {
        f.x = frand(0.0f, g_sceneryW);
        f.y = frand(560.0f, 670.0f);
        f.ph = frand(0.0f, 6.28f);
        f.sp = frand(0.6f, 1.4f);
    }
}

static void sfxThunder();

static void updateScenery(float dt, bool storm) {
    if (V.ww > 1.0f && g_sceneryW > 1.0f && std::fabs(V.ww - g_sceneryW) > 1.0f) {
        float s = V.ww / g_sceneryW;
        for (Cloud& c : g_cloud) c.x *= s;
        for (Firefly& f : g_fly) f.x *= s;
        g_sceneryW = V.ww;
    }
    for (Cloud& c : g_cloud) {
        c.x += c.sp * dt;
        if (c.x > V.ww + 200.0f) c.x = -200.0f;
    }
    for (Firefly& f : g_fly) {
        f.ph += f.sp * dt;
        if (f.x < -20.0f || f.x > V.ww + 20.0f) f.x = frand(0.0f, V.ww);
    }

    if (g_boltT > 0.0f) g_boltT -= dt;
    for (Crater& c : g_crater) if (c.t > 0.0f) c.t -= dt;

    if (storm) {
        g_boltNext -= dt;
        if (g_boltNext <= 0.0f) {
            g_boltNext = frand(9.0f, 20.0f);
            g_boltT = 0.28f;
            g_boltX = frand(0.15f, 0.85f) * V.ww;
            float x = g_boltX, y = 40.0f;
            for (int i = 0; i < 4; ++i) {
                g_boltPts[i * 2] = x;
                g_boltPts[i * 2 + 1] = y;
                x += frand(-46.0f, 46.0f);
                y += frand(100.0f, 140.0f);
            }
            g_boltPts[8] = x;
            g_whiteFlash = std::max(g_whiteFlash, 0.45f);
            sfxThunder();
        }
    }
}

static void drawClouds() {
    for (const Cloud& c : g_cloud) {
        if (c.x < -220.0f || c.x > V.ww + 220.0f) continue;
        drawShapeXY(TX_GLOW, c.x, c.y, 120.0f * c.s, 34.0f * c.s, rgb(150, 110, 190, 46));
        drawShapeXY(TX_DISC, c.x, c.y, 70.0f * c.s, 16.0f * c.s, rgb(40, 28, 66, 70));
        drawShapeXY(TX_DISC, c.x - 40.0f * c.s, c.y + 4.0f * c.s, 44.0f * c.s, 13.0f * c.s, rgb(40, 28, 66, 60));
    }
}

static void drawFireflies() {
    for (const Firefly& f : g_fly) {
        if (f.x > V.ww) continue;
        float x = f.x + std::sin(f.ph * 0.8f) * 18.0f;
        float y = f.y + std::cos(f.ph * 0.6f) * 12.0f;
        float a = 0.35f + 0.65f * std::max(0.0f, std::sin(f.ph * 2.0f));
        drawGlow(x, y, 11.0f, rgb(210, 255, 140, static_cast<Uint8>(150 * a)));
        drawDisc(x, y, 1.6f, rgb(255, 255, 210, static_cast<Uint8>(255 * a)));
    }
}

static void drawBolt() {
    if (g_boltT <= 0.0f) return;
    float a = clamp01(g_boltT / 0.28f);
    for (int i = 0; i < 4; ++i) {
        float x1 = g_boltPts[i * 2], y1 = g_boltPts[i * 2 + 1];
        float x2 = (i < 3) ? g_boltPts[(i + 1) * 2] : g_boltPts[8];
        float y2 = (i < 3) ? g_boltPts[(i + 1) * 2 + 1] : y1 + 120.0f;
        lineP(FX(x1), FY(y1), FX(x2), FY(y2), 7.0f * V.S, rgb(170, 190, 255, static_cast<Uint8>(90 * a)));
        lineP(FX(x1), FY(y1), FX(x2), FY(y2), 2.6f * V.S, rgb(255, 255, 255, static_cast<Uint8>(255 * a)));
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
    else if (k == "sound") g_soundOn.store(val != 0, std::memory_order_relaxed);
    else if (k == "games") g_stats.games = std::max(0, val);
    else if (k == "correct") g_stats.correct = std::max(0, val);
    else if (k == "wrong") g_stats.wrong = std::max(0, val);
    else if (k == "bestwpm") g_stats.bestWpm = std::max(0, val);
    else if (k == "bestcombo") g_stats.bestCombo = std::max(0, val);
    else if (k == "words") g_stats.words = std::max(0, val);
    else if (k == "toplevel") g_stats.topLevel = std::max(1, val);
}

static void writeSave() {
    char out[512];
    std::snprintf(out, sizeof(out),
                  "best %d\nlevel %d\nauto %d\nsound %d\ngames %d\ncorrect %d\nwrong %d\n"
                  "bestwpm %d\nbestcombo %d\nwords %d\ntoplevel %d\n",
                  G.best, g_set.startLevel, g_set.autoIncrease ? 1 : 0, g_soundOn.load(std::memory_order_relaxed) ? 1 : 0,
                  g_stats.games, g_stats.correct, g_stats.wrong, g_stats.bestWpm, g_stats.bestCombo,
                  g_stats.words, g_stats.topLevel);
    saveWrite(out);
}

// ---------------------------------------------------------------------
//  Sound effects
// ---------------------------------------------------------------------

static void sfxType(int idx) {
    float f = pentaHz(440.0f, idx);
    tone(6, f, f, 0.14f, 0.11f);
    tone(2, 4200, 2200, 0.02f, 0.03f);          // key click
}
static void sfxWrong() {
    tone(4, 190, 90, 0.14f, 0.16f);
    tone(1, 110, 80, 0.2f, 0.07f);
}
static void sfxComplete(int combo) {
    float r = pentaHz(523.25f, std::min(combo, 10));
    tone(5, r, r, 0.5f, 0.10f);
    tone(5, r * 1.5f, r * 1.5f, 0.55f, 0.08f, 0.07f);
    tone(7, 150, 40, 0.18f, 0.12f);
}
static void sfxCheer() {
    tone(2, 2400, 900, 0.5f, 0.07f, 0.04f, 0.08f);          // applause-like noise swell
    tone(5, 880, 880, 0.35f, 0.05f, 0.1f);
    tone(5, 1175, 1175, 0.45f, 0.05f, 0.18f);
}
static void sfxDeath() {
    tone(7, 150, 24, 0.9f, 0.34f);
    tone(2, 900, 90, 0.8f, 0.30f);
    tone(4, 260, 60, 0.6f, 0.14f);
    tone(0, 420, 120, 0.9f, 0.08f, 0.15f, 0.05f, 0.03f);     // sad wail
}
static void sfxCombo() {
    static const float n[3] = {783.99f, 987.77f, 1174.7f};
    for (int i = 0; i < 3; ++i) tone(6, n[i], n[i], 0.25f, 0.12f, i * 0.06f);
}
static void sfxSkip() {
    tone(2, 3000, 300, 0.22f, 0.10f);
    tone(0, 420, 180, 0.18f, 0.07f);
}
static void sfxGolden() {
    static const float n[5] = {1046.5f, 1318.5f, 1568.0f, 2093.0f, 2637.0f};
    for (int i = 0; i < 5; ++i) tone(5, n[i], n[i], 0.5f, 0.07f, i * 0.06f);
}
static void sfxPerfect() { tone(5, 1568.0f, 1568.0f, 0.3f, 0.06f, 0.12f); }
static void sfxThunder() {
    tone(2, 220, 40, 1.4f, 0.26f, 0.12f, 0.05f);
    tone(7, 70, 28, 1.1f, 0.18f, 0.15f);
}
static void sfxGameOver() {
    tone(4, 300, 90, 1.0f, 0.16f);
    tone(7, 100, 28, 1.0f, 0.24f, 0.1f);
    tone(5, 196, 196, 1.2f, 0.06f, 0.2f);
}
static void sfxLevelUp() {
    static const float n[5] = {523.25f, 659.25f, 783.99f, 1046.5f, 1318.5f};
    for (int i = 0; i < 5; ++i) tone(5, n[i], n[i], 0.45f, 0.08f, i * 0.085f);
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
//  Crowd behaviour: every person picks their own actions and shows emotes
// ---------------------------------------------------------------------

static const float EMOTE_TIME = 1.8f;

static void personEmote(Person& p, int e) {
    if (!p.alive) return;
    p.emote = e;
    p.emoteT = EMOTE_TIME;
}

static void initCrowd(Person* c, bool wave) {
    for (int i = 0; i < 3; ++i) {
        c[i] = Person{};
        c[i].seed = i * 1.9f + 0.4f;
        if (wave) { c[i].act = PA_WAVE; c[i].actDur = 1.7f; }
        else      { c[i].actDur = frand(0.6f, 2.0f); }
    }
}

static Person g_demoCrowd[3];    // the little crowd shown on the main menu

static void chooseAction(Person& p, int idx) {
    static const int act[8] = {PA_IDLE, PA_WAVE, PA_CLAP, PA_JUMP, PA_FLEX, PA_LOOK, PA_WALK, PA_STRETCH};
    static const int w[8]   = {26, 13, 10, 9, 8, 14, 12, 8};
    int total = 0;
    for (int v : w) total += v;

    int roll = irand(0, total - 1), pick = 0;
    for (int i = 0; i < 8; ++i) { if (roll < w[i]) { pick = i; break; } roll -= w[i]; }

    p.act = act[pick];
    p.actT = 0.0f;
    switch (p.act) {
    case PA_WAVE:    p.actDur = frand(1.6f, 2.8f); if (frand(0, 1) < 0.6f) personEmote(p, EM_HEART); break;
    case PA_CLAP:    p.actDur = frand(1.6f, 2.4f); if (frand(0, 1) < 0.5f) personEmote(p, EM_STAR); break;
    case PA_JUMP:    p.actDur = frand(1.0f, 1.6f); if (frand(0, 1) < 0.4f) personEmote(p, EM_EXCL); break;
    case PA_FLEX:    p.actDur = frand(1.5f, 2.2f); if (frand(0, 1) < 0.5f) personEmote(p, EM_SPARK); break;
    case PA_LOOK:    p.actDur = frand(2.0f, 3.2f); if (frand(0, 1) < 0.5f) personEmote(p, EM_QUEST); break;
    case PA_WALK:    p.actDur = frand(2.6f, 3.8f); break;
    case PA_STRETCH: p.actDur = frand(1.6f, 2.4f); break;
    default:         p.actDur = frand(1.4f, 3.0f); break;
    }
    if (idx == 1 && p.act == PA_IDLE && frand(0, 1) < 0.25f) personEmote(p, EM_NOTE);   // the green one hums
}


// The pose each action wants. T is a running clock (seconds) that is different for every person.
static Pose computePose(const Person& p, int idx, float T) {
    Pose o;
    const float PI = 3.14159265f;
    float sw = std::sin(T * 1.3f);

    // idle: breathing, a slight sway and a gentle look around
    o.jump = (0.5f + 0.5f * std::sin(T * 2.2f)) * 1.6f;
    o.lhx = -4.5f + sw * 0.9f; o.lhy = 20.5f + sw * 0.5f;
    o.rhx =  4.5f - sw * 0.9f; o.rhy = 20.5f - sw * 0.5f;
    o.eyeDx = std::sin(T * 0.55f) * 1.0f;
    o.headDx = o.eyeDx * 0.3f;

    if (p.cheer > 0.0f) {                                   // celebrating: big jump, both arms up
        o.jump = std::sin(p.cheer * PI) * 40.0f * VS;
        o.lhx = -9.0f; o.lhy = -19.0f; o.rhx = 9.0f; o.rhy = -19.0f;
        o.lfy = o.rfy = 5.0f * std::sin(p.cheer * PI);
        o.eyesClosed = true; o.mouth = 2; o.browUp = 1.0f;
        return o;
    }

    float t = p.actT;
    switch (p.act) {
    case PA_WAVE:
        o.rhx = 13.0f + std::sin(T * 11.0f) * 5.0f;
        o.rhy = -17.0f + std::cos(T * 11.0f) * 1.5f;
        o.headDx = 1.4f; o.mouth = 2; o.browUp = 0.6f;
        break;
    case PA_CLAP: {
        float c = 0.5f + 0.5f * std::sin(T * 13.0f);       // 0 closed .. 1 open
        float g = 0.8f + 5.0f * c;                         // half gap between the hands
        o.lhx = 6.0f - g; o.lhy = 8.0f;
        o.rhx = -(6.0f - g); o.rhy = 8.0f;
        o.mouth = 2; o.headDy = c * 0.8f; o.browUp = 0.5f;
        break;
    }
    case PA_JUMP: {
        float h = std::fabs(std::sin(T * 5.0f + idx));
        o.jump = h * 28.0f;
        o.lhx = -9.0f; o.lhy = -19.0f; o.rhx = 9.0f; o.rhy = -19.0f;
        o.lfy = o.rfy = h * 8.0f;                          // legs tuck while airborne
        o.mouth = 1; o.browUp = 1.0f;
        break;
    }
    case PA_FLEX: {
        float pulse = 0.5f + 0.5f * std::sin(T * 7.0f);
        o.lhx = -5.0f; o.lhy = -10.0f - pulse * 1.5f;
        o.rhx =  5.0f; o.rhy = -10.0f - pulse * 1.5f;
        o.mouth = 2; o.headDy = -1.0f; o.browTilt = 0.8f;
        o.lfx = -9.0f; o.rfx = 9.0f;                       // wide stance
        break;
    }
    case PA_LOOK:
        o.eyeDx = std::sin(t * 2.0f + idx) * 3.2f;
        o.headDx = o.eyeDx * 0.6f;
        o.rhx = 0.0f; o.rhy = -16.0f;                      // hand shading the eyes
        o.eyeDy = -0.4f; o.browUp = 0.4f;
        break;
    case PA_WALK: {
        float ph = T * 7.0f;
        o.dx = p.walkX;
        o.lfx = -6.0f + std::sin(ph) * 8.0f;        o.lfy = std::max(0.0f, std::cos(ph)) * 6.0f;
        o.rfx =  6.0f + std::sin(ph + PI) * 8.0f;   o.rfy = std::max(0.0f, std::cos(ph + PI)) * 6.0f;
        o.lhx = -4.5f + std::sin(ph + PI) * 5.0f;
        o.rhx =  4.5f + std::sin(ph) * 5.0f;
        o.eyeDx = (std::cos(t * 1.25f + p.seed) >= 0.0f ? 2.0f : -2.0f);   // looks where it is walking
        o.headDx = o.eyeDx * 0.5f;
        o.jump = std::fabs(std::sin(ph)) * 1.8f;
        break;
    }
    case PA_STRETCH:
        o.lhx = -5.0f; o.lhy = -21.0f; o.rhx = 5.0f; o.rhy = -21.0f;
        o.mouth = 1; o.eyesClosed = true; o.headDy = -1.6f; o.lean = -0.8f;
        break;
    case PA_POINT:
        o.rhx = 10.0f; o.rhy = -20.0f;                    // pointing at the meteor
        o.lhx = -3.0f; o.lhy = 15.0f;                      // other hand on the hip
        o.eyeDy = -2.0f; o.mouth = 1; o.headDy = -1.0f; o.browUp = 1.0f;
        break;
    case PA_COWER:
        o.crouch = 8.0f;
        o.lhx = 2.0f; o.lhy = -13.0f; o.rhx = -2.0f; o.rhy = -13.0f;   // hands over the head
        o.dx = std::sin(T * 40.0f) * 1.2f;
        o.eyesClosed = true; o.mouth = 1; o.lean = 1.2f; o.browTilt = -1.0f;
        o.lfx = -9.0f; o.rfx = 9.0f;
        break;
    case PA_PANIC: {
        float w = std::sin(T * 14.0f + idx) * 6.0f;
        o.lhx = -9.0f; o.lhy = -17.0f + w;
        o.rhx =  9.0f; o.rhy = -17.0f - w;
        o.dx = std::sin(T * 22.0f + idx) * 1.8f;
        o.lfy = std::max(0.0f, std::sin(T * 16.0f)) * 3.0f;
        o.rfy = std::max(0.0f, std::sin(T * 16.0f + PI)) * 3.0f;
        o.wide = true; o.mouth = 1; o.browUp = 1.0f; o.browTilt = -1.0f;
        break;
    }
    case PA_PARTY:
    case PA_DANCE: {
        int v = idx % 3;
        float bt = T * 6.5f;
        o.jump = std::fabs(std::sin(bt)) * 6.0f;
        o.headDy = std::sin(bt * 2.0f) * 1.4f;
        o.mouth = 2; o.glow = (p.act == PA_PARTY); o.browUp = 0.5f;
        o.lfx = -7.5f + std::sin(bt) * 4.0f;      o.lfy = std::max(0.0f, std::sin(bt)) * 5.0f;
        o.rfx =  7.5f + std::sin(bt + PI) * 4.0f; o.rfy = std::max(0.0f, std::sin(bt + PI)) * 5.0f;
        if (v == 0) {          // disco point
            o.dx = std::sin(bt * 0.5f) * 4.0f;
            o.rhx = 10.0f + std::sin(bt) * 2.0f; o.rhy = -20.0f;
            o.lhx = -3.0f; o.lhy = 15.0f;
        } else if (v == 1) {   // arm-swing shuffle
            float a = std::sin(bt);
            o.lhx = -10.0f + a * 6.0f; o.lhy = 6.0f;
            o.rhx =  10.0f - a * 6.0f; o.rhy = 6.0f;
            o.dx = a * 3.0f;
        } else {               // hands in the air
            float a = std::sin(bt * 1.5f);
            o.lhx = -9.0f + a * 4.0f; o.lhy = -19.0f;
            o.rhx =  9.0f - a * 4.0f; o.rhy = -19.0f;
        }
        break;
    }
    default: break;                                          // PA_IDLE
    }
    return o;
}

// heat: how close the meteor is (0..1). Called every frame.
static void updatePersonAction(Person& p, int idx, float dt, float heat, bool fever, float T) {
    p.actT += dt;
    p.emoteT = std::max(0.0f, p.emoteT - dt);
    if (p.emoteT <= 0.0f) p.emote = EM_NONE;

    if (!p.alive) return;

    // forced behaviours come first
    int forced = -1;
    if (heat > 0.82f && idx != 0) forced = PA_COWER;
    else if (heat > 0.40f)        forced = (idx == 0) ? PA_POINT : PA_PANIC;
    else if (fever)               forced = PA_PARTY;

    bool isForcedAct = p.act == PA_POINT || p.act == PA_COWER || p.act == PA_PANIC || p.act == PA_PARTY;

    if (forced >= 0) {
        if (p.act != forced) {
            p.act = forced;
            p.actT = 0.0f;
            if (forced == PA_COWER) personEmote(p, EM_SWEAT);
            else if (forced == PA_POINT || forced == PA_PANIC) personEmote(p, EM_EXCL);
            else if (forced == PA_PARTY) personEmote(p, EM_NOTE);
        }
    } else if (isForcedAct) {
        p.act = PA_IDLE;
        p.actT = 0.0f;
        p.actDur = 0.3f;
    } else if (p.actT >= p.actDur) {
        chooseAction(p, idx);
    }

    // walking paces left and right, otherwise they drift back to their spot
    if (p.act == PA_WALK) {
        float target = std::sin(p.actT * 1.25f + p.seed) * 38.0f;
        p.walkX += (target - p.walkX) * (1.0f - std::exp(-5.0f * dt));
    } else {
        p.walkX += (0.0f - p.walkX) * (1.0f - std::exp(-2.5f * dt));
    }

    // move smoothly into the pose the current action asks for
    blendPose(p.pose, computePose(p, idx, T), 1.0f - std::exp(-15.0f * dt));
}

// ---------------------------------------------------------------------
//  Geometry helpers
// ---------------------------------------------------------------------

static float plateW(const Rock& r) { return g_text.width(F_WORD, r.word) / V.S + 40.0f; }
static float rockCenterY(const Rock& r) { return r.y - 40.0f; }
static float crowdX(int i) { return V.ww * 0.5f + (i - 1) * 118.0f; }

// ---------------------------------------------------------------------
//  Rocks and effects
// ---------------------------------------------------------------------

static void spawnRock() {
    Rock& r = G.rock;
    r = Rock{};

    const char* w = pickWord(G.level);
    std::snprintf(r.word, sizeof(r.word), "%s", w);
    r.len = static_cast<int>(std::strlen(r.word));
    r.active = true;
    r.golden = G.level >= 2 && frand(0.0f, 1.0f) < 0.10f;

    float laneX0 = 140.0f, laneX1 = V.ww - 140.0f;
    ScreenNorm::laneBounds(V.ww, 160.0f, laneX0, laneX1);
    r.originX = frand(laneX0, laneX1);
    r.x = r.originX;
    r.y = -WORLD_H * 0.15f;
    r.speedMult = frand(0.8f, 1.2f);
    r.seed = frand(0.0f, 1000.0f);
    r.rot = frand(0.0f, 6.28f);
    r.spin = frand(-1.3f, 1.3f);
    for (float& s : r.shape) s = frand(0.82f, 1.0f);
}

static void rockChunks(float x, float y, int count, float speed) {
    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = speed * frand(0.4f, 1.0f);
        spawnFx(FK_DISC, x, y, std::cos(a) * sp, std::sin(a) * sp - 120.0f, frand(0.6f, 1.1f), frand(3.0f, 8.0f),
                mix(rgb(86, 90, 104), rgb(140, 146, 160), frand(0.0f, 1.0f)), 700.0f, 0.8f);
    }
}

static void startGame() {
    G.score = 0;
    G.level = g_set.startLevel;
    G.lives = 3;
    G.combo = 0;
    G.maxCombo = 0;
    G.words = 0;
    G.skipped = 0;
    G.playTime = 0.0f;
    G.tick = 0.0f;
    G.bannerT = 0.0f;
    G.comboPop = 0.0f;
    G.xp = 0.0f;
    G.scoreShown = 0.0f;
    G.scorePulse = 0.0f;
    G.fever = false;
    g_fade = 1.0f;
    g_feverK = 0.0f;
    G.intro = INTRO_TIME;
    sfxReady();
    g_lastBolt = 0.0f;
    for (Crater& c : g_crater) c.t = 0.0f;
    g_boltT = 0.0f;
    g_boltNext = 7.0f;
    G.newRecord = false;
    G.spawnPending = false;
    G.nextSpawnTime = 0.0f;
    initCrowd(G.crowd, true);   // everybody waves during READY

    clearFx();
    clearFloaters();
    resetScreenFx();
    typingReset();

    spawnRock();
    G.screen = SC_PLAY;
}

static void endGame() {
    G.screen = SC_OVER;
    G.rock.active = false;

    G.finalWpm = currentWpm(G.playTime);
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
    g_stats.words += G.words;
    g_stats.bestWpm = std::max(g_stats.bestWpm, G.finalWpm);
    g_stats.bestCombo = std::max(g_stats.bestCombo, G.maxCombo);
    g_stats.topLevel = std::max(g_stats.topLevel, G.level);

    sfxGameOver();
    writeSave();
}

static void toMenu() {
    G.screen = SC_MENU;
    G.rock.active = false;
    clearFx();
    clearFloaters();
    resetScreenFx();
    writeSave();
}

static void pauseGame()  { if (G.screen == SC_PLAY) G.screen = SC_PAUSE; }
static void resumeGame() { if (G.screen == SC_PAUSE) G.screen = SC_PLAY; }

static void loseLife() {
    Rock& r = G.rock;

    // the meteor slams into the ground
    float gx = r.x;
    for (int i = 0; i < 9; ++i) {
        float t = i / 8.0f;
        spawnFx(FK_GLOW, gx, rockCenterY(r) + (GROUND_Y - rockCenterY(r)) * t, 0, 0, 0.25f, 34.0f, rgb(255, 150, 60));
    }
    spawnFx(FK_GLOW, gx, GROUND_Y, 0, 0, 0.5f, 240.0f, rgb(255, 130, 50));
    spawnShock(gx, GROUND_Y, 300.0f, 0.7f, rgb(255, 120, 60));
    spawnShock(gx, GROUND_Y, 190.0f, 0.5f, WHITE);
    burst(gx, GROUND_Y, 36, 520.0f, 0.9f, 14.0f, rgb(255, 140, 50), 500.0f);
    rockChunks(gx, GROUND_Y - 10.0f, 12, 420.0f);

    addCrater(gx);
    for (int i = 0; i < 9; ++i)
        spawnFx(FK_GLOW, gx + frand(-40.0f, 40.0f), GROUND_Y - 4.0f, frand(-90.0f, 90.0f), -frand(20.0f, 90.0f), frand(0.9f, 1.5f),
                frand(24.0f, 44.0f), rgb(150, 130, 140, 150), 0.0f, 1.5f);

    G.lives--;
    g_heartHit = 1.0f;
    for (Person& cp : G.crowd) if (cp.alive) personEmote(cp, EM_EXCL);
    if (G.combo >= 3) spawnFloater(V.ww * 0.5f, 250.0f, "COMBO LOST", rgb(255, 110, 110));
    G.combo = 0;

    g_shake = 1.0f;
    g_dmgFlash = 1.0f;
    g_whiteFlash = 0.35f;
    sfxDeath();

    if (G.lives >= 0 && G.lives < 3) {
        Person& p = G.crowd[G.lives];
        p.alive = false;
        p.deadT = 0.0f;
        spawnShock(crowdX(G.lives), FEET_Y - 30.0f, 140.0f, 0.6f, rgb(255, 80, 90));
        burst(crowdX(G.lives), FEET_Y - 40.0f, 14, 300.0f, 0.7f, 10.0f, rgb(255, 90, 100), 300.0f);
        spawnFloater(crowdX(G.lives), 560.0f, "-1 LIFE", rgb(255, 90, 110), true);
    }

    r.active = false;

    if (G.lives > 0) G.spawnPending = true;   // the next meteor follows straight away, like the original
    else endGame();
}

static void rockDone() {
    G.rock.active = false;
    G.nextSpawnTime = G.playTime + LEVEL_SPAWN_S[std::max(0, std::min(9, G.level - 1))];
    G.spawnPending = true;
}

static void confetti() {
    static const Color cols[5] = {{255, 214, 80, 255}, {120, 255, 160, 255}, {120, 190, 255, 255},
                                  {255, 130, 200, 255}, {255, 255, 255, 255}};
    for (int i = 0; i < 3; ++i) {
        if (!G.crowd[i].alive) continue;
        for (int k = 0; k < 6; ++k)
            spawnFx(FK_DISC, crowdX(i) + frand(-10.0f, 10.0f), FEET_Y - 70.0f, frand(-140.0f, 140.0f),
                    -frand(260.0f, 460.0f), frand(0.9f, 1.4f), frand(2.5f, 4.5f), cols[irand(0, 4)], 520.0f, 0.5f);
    }
}

// ---------------------------------------------------------------------
//  Typing
// ---------------------------------------------------------------------

static void onSpace() {
    Rock& r = G.rock;
    if (!r.active || r.typed == 0) return;   // skip only works on a word you started

    G.skipped++;
    rockChunks(r.x, rockCenterY(r), 6, 260.0f);
    spawnFx(FK_GLOW, r.x, rockCenterY(r), 0, 0, 0.4f, 120.0f, rgb(150, 160, 190));
    spawnShock(r.x, rockCenterY(r), 90.0f, 0.4f, rgb(160, 170, 200));
    personEmote(G.crowd[irand(0, 2)], EM_QUEST);
    spawnFloater(r.x, rockCenterY(r) - 30.0f, "SKIPPED", rgb(170, 180, 205));
    sfxSkip();
    rockDone();
}

static void onLetter(char key) {
    Rock& r = G.rock;
    if (!r.active) return;

    bool matched = (r.typed == 0) ? (r.word[0] == key) : (r.word[r.typed] == key);

    if (matched) {
        typingHit(true, G.playTime);
        r.typed++;
        r.lastTyped = G.clock;
        sfxType(r.typed);

        // little sparks at the letter you just typed
        float lx = r.x - plateW(r) * 0.5f + 20.0f + g_text.widthN(F_WORD, r.word, r.typed) / V.S - 8.0f;
        float ly = r.y + BOX_H * 0.5f - 4.0f;
        for (int i = 0; i < 4; ++i)
            spawnFx(FK_SPARK, lx, ly, frand(-160.0f, 160.0f), frand(-220.0f, -60.0f), 0.35f, 7.0f, GREEN, 380.0f, 2.0f);
        spawnFx(FK_GLOW, lx, ly, 0, 0, 0.2f, 34.0f, rgb(120, 255, 170));

        if (r.typed >= r.len) {
            G.words++;
            G.combo++;
            G.maxCombo = std::max(G.maxCombo, G.combo);
            G.comboPop = 1.0f;

            bool fever = G.combo >= FEVER_COMBO;
            bool perfect = r.mistakes == 0 && r.len >= 4;

            int pts = G.combo >= 6 ? 5 : (G.combo >= 5 ? 4 : (G.combo >= 4 ? 3 : (G.combo >= 3 ? 2 : 1)));
            if (perfect) pts += 1;
            if (r.golden) pts += 5;
            if (fever) pts *= 2;
            G.score += pts;

            sfxComplete(G.combo);
            sfxCheer();
            if (perfect) sfxPerfect();

            float cy = rockCenterY(r);
            Color burstC = r.golden ? rgb(255, 214, 70) : rgb(255, 190, 70);
            spawnFx(FK_GLOW, r.x, cy, 0, 0, 0.35f, 160.0f, r.golden ? rgb(255, 230, 120) : rgb(255, 220, 140));
            spawnShock(r.x, cy, 130.0f, 0.5f, rgb(255, 230, 160));
            spawnShock(r.x, cy, 80.0f, 0.35f, WHITE);
            burst(r.x, cy, 26, 460.0f, 0.8f, 12.0f, burstC, 380.0f);
            rockChunks(r.x, cy, 10, 360.0f);
            spawnFloater(r.x, cy - 36.0f, fmt("+%d", pts), fever ? hueColor(G.clock * 2.0f) : GOLD, pts > 1);
            if (perfect) spawnFloater(r.x, cy - 66.0f, "PERFECT", rgb(130, 255, 190));

            if (r.golden) {
                sfxGolden();
                g_whiteFlash = 0.3f;
                spawnShock(r.x, cy, 280.0f, 0.8f, rgb(255, 214, 70));

                int dead = -1;
                for (int i = 0; i < 3; ++i) if (!G.crowd[i].alive) { dead = i; break; }

                if (dead >= 0) {
                    G.crowd[dead].alive = true;
                    G.crowd[dead].cheer = 1.0f;
                    personEmote(G.crowd[dead], EM_HEART);
                    G.lives = std::min(3, G.lives + 1);
                    spawnFloater(crowdX(dead), 560.0f, "CROWD SAVED!", rgb(255, 214, 70), true);
                    spawnShock(crowdX(dead), FEET_Y - 30.0f, 200.0f, 0.7f, rgb(255, 214, 70));
                    burst(crowdX(dead), FEET_Y - 40.0f, 18, 340.0f, 0.8f, 10.0f, rgb(255, 214, 70), 200.0f);
                } else {
                    spawnFloater(r.x, cy - 96.0f, "GOLDEN BONUS", rgb(255, 214, 70), true);
                }
            }

            if (G.combo % 5 == 0 && G.combo != FEVER_COMBO) {
                spawnFloater(V.ww * 0.5f, WORLD_H * 0.42f, fmt("%dX COMBO!", G.combo), GOLD, true);
                spawnShock(V.ww * 0.5f, FEET_Y - 40.0f, 360.0f, 0.8f, GOLD);
                sfxCombo();
            }

            for (Person& p : G.crowd) if (p.alive) p.cheer = 1.0f;
            {
                int who = irand(0, 2);
                personEmote(G.crowd[who], frand(0, 1) < 0.5f ? EM_STAR : EM_HEART);
                if (G.combo >= 3) personEmote(G.crowd[(who + 1) % 3], EM_SPARK);
            }
            confetti();
            rockDone();
        }
    } else if (r.typed > 0) {
        typingHit(false, G.playTime);
        sfxWrong();
        r.mistakes++;
        personEmote(G.crowd[irand(0, 2)], EM_SWEAT);

        if (G.combo >= 3) spawnFloater(V.ww * 0.5f, 250.0f, "COMBO LOST", rgb(255, 110, 110));
        G.combo = 0;

        r.plateShake = 1.0f;
        g_errFlash = 1.0f;
        g_shake = std::max(g_shake, 0.35f);

        float cy = r.y + BOX_H * 0.5f;
        burst(r.x, cy, 8, 260.0f, 0.35f, 8.0f, rgb(255, 80, 80), 300.0f);
    }
}

static void changeLevel(int d) {
    g_set.startLevel = std::max(1, std::min(MAX_LEVEL, g_set.startLevel + d));
    writeSave();
    sfxUi();
}

void gameKey(SDL_Keycode key, SDL_Keymod mod, bool repeat) {
    (void)mod;

    if (key == SDLK_ESCAPE || key == SDLK_AC_BACK) {
        if (repeat) return;
        if (G.screen == SC_PLAY) pauseGame();      // ESC: pause
        else if (G.screen == SC_OVER) toMenu();
        else g_quit = true;                        // menu, or ESC again while paused: close
        return;
    }

    if (key == SDLK_SPACE) {
        if (G.screen == SC_MENU || G.screen == SC_OVER) { if (!repeat) { sfxUi(); startGame(); } }
        else if (G.screen == SC_PAUSE) { if (!repeat) resumeGame(); }
        else if (G.screen == SC_PLAY) { if (!repeat && G.intro <= 0.0f) onSpace(); }
        return;
    }

    if (key == SDLK_RETURN) {
        if (repeat) return;
        if (G.screen == SC_MENU || G.screen == SC_OVER) { sfxUi(); startGame(); }
        else if (G.screen == SC_PAUSE) resumeGame();
        return;
    }

    if (G.screen == SC_MENU) {
        if (key == SDLK_LEFT || key == SDLK_MINUS) changeLevel(-1);
        if (key == SDLK_RIGHT || key == SDLK_EQUALS || key == SDLK_PLUS) changeLevel(+1);
        return;
    }

    if (G.screen != SC_PLAY || G.intro > 0.0f) return;

    // the original lowercases every key, so Shift / Caps Lock make no difference here
    if (key >= 'a' && key <= 'z') onLetter(static_cast<char>(key));
}

void gamePause() { pauseGame(); }

void gameActivate(int id) {
    switch (id) {
    case B_START:
    case B_RETRY:  sfxUi(); startGame(); break;
    case B_LVL_DN: changeLevel(-1); break;
    case B_LVL_UP: changeLevel(+1); break;
    case B_AUTO:   g_set.autoIncrease = !g_set.autoIncrease; writeSave(); sfxUi(); break;
    case B_SOUND:  g_soundOn.store(!g_soundOn.load(std::memory_order_relaxed), std::memory_order_relaxed); writeSave(); sfxUi(); break;
    case B_CLOSE:  g_quit = true; break;
    case B_RESUME: sfxUi(); resumeGame(); break;
    case B_MENU:   sfxUi(); toMenu(); break;
    default: break;
    }
}

// ---------------------------------------------------------------------
//  Update
// ---------------------------------------------------------------------

static void updatePlay(float dt) {
    G.playTime += dt;
    G.tick += 60.0f * dt;

    if (g_set.autoIncrease && G.level < MAX_LEVEL) {
        float into = G.playTime - (G.level - g_set.startLevel) * LEVEL_UP_TIME;
        G.xp = approach(G.xp, clamp01(into / LEVEL_UP_TIME), 8.0f, dt);

        if (G.playTime > (G.level - g_set.startLevel + 1) * LEVEL_UP_TIME) {
            G.level++;
            G.bannerT = 1.4f;
            G.xp = 0.0f;
            g_lvlFlash = 1.0f;
            for (Person& cp : G.crowd) personEmote(cp, EM_SPARK);
            spawnShock(V.ww * 0.5f, WORLD_H * 0.5f, 420.0f, 0.8f, GOLD);
            sfxLevelUp();
        }
    }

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

    g_lastBolt = g_boltT;

    for (Person& p : G.crowd) {
        if (p.cheer > 0.0f) p.cheer = std::max(0.0f, p.cheer - 0.05f * 60.0f * dt);
        if (!p.alive) p.deadT += dt;
    }

    Rock& r = G.rock;
    if (r.active) {
        r.age += dt;
        r.rot += r.spin * dt;
        r.plateShake = std::max(0.0f, r.plateShake - dt * 5.0f);

        float speed = LEVEL_SPEED[std::max(0, std::min(9, G.level - 1))] * (WORLD_H / 800.0f) * 60.0f;   // units / second
        r.y += speed * r.speedMult * dt;
        float laneX0 = 140.0f, laneX1 = V.ww - 140.0f;
        ScreenNorm::laneBounds(V.ww, 160.0f, laneX0, laneX1);
        r.originX = clampf(r.originX, laneX0, laneX1);
        r.x = clampf(r.originX + std::sin(G.tick * 0.03f + r.seed) * 10.0f * VS, 60.0f, std::max(60.0f, V.ww - 60.0f));

        // fiery trail behind the meteor
        r.trailT -= dt;
        if (r.trailT <= 0.0f) {
            r.trailT = 0.025f;
            float cy = rockCenterY(r);
            Color a = r.golden ? rgb(255, 214, 70) : rgb(255, 120, 40);
            Color b2 = r.golden ? rgb(255, 250, 200) : rgb(255, 220, 90);
            spawnFx(FK_GLOW, r.x + frand(-9.0f, 9.0f), cy - 12.0f, frand(-14.0f, 14.0f), -frand(20.0f, 70.0f), 0.5f,
                    frand(18.0f, 30.0f), mix(a, b2, frand(0.0f, 1.0f)), 0.0f, 1.0f);
            if (frand(0.0f, 1.0f) < 0.35f)
                spawnFx(FK_DISC, r.x + frand(-8.0f, 8.0f), cy - 18.0f, frand(-10.0f, 10.0f), -frand(10.0f, 40.0f), 1.0f,
                        frand(9.0f, 16.0f), rgb(60, 50, 64, 130), 0.0f, 0.8f);
            if (frand(0.0f, 1.0f) < 0.5f)
                spawnFx(FK_SPARK, r.x + frand(-14.0f, 14.0f), cy, frand(-60.0f, 60.0f), -frand(80.0f, 200.0f), 0.4f,
                        6.0f, b2, 0.0f, 1.5f);
        }

        if (r.y + BOX_H >= DANGER_Y) {
            loseLife();
            return;
        }
    }

    if (!G.rock.active && G.spawnPending && G.playTime >= G.nextSpawnTime) {
        spawnRock();
        G.spawnPending = false;
    }
}

void gameUpdate(float dt) {
    G.clock += dt;
    G.comboPop = std::max(0.0f, G.comboPop - dt * 2.6f);
    G.bannerT = std::max(0.0f, G.bannerT - dt);

    if (G.lastScreen != G.screen) {
        uiAnimReset();
        G.lastScreen = G.screen;
    }
    uiAnimUpdate(dt);

    musicSet(G.screen == SC_MENU || G.screen == SC_PLAY, 1,
             G.screen == SC_PLAY ? (G.fever ? 1.0f : 0.15f + std::min(G.level, 10) * 0.04f) : 0.0f);

    float boost = 1.0f;
    if (G.screen == SC_PLAY) boost = 1.0f + (G.level - 1) * 0.04f;
    if (G.screen == SC_PAUSE) boost = 0.0f;

    updateBgStars(dt, boost);

    if (G.screen == SC_PAUSE) return;

    {
        // crowd behaviour (menu uses its own little demo crowd)
        float heat = 0.0f;
        bool fever = false;
        Person* crowd = G.crowd;
        if (G.screen == SC_MENU) {
            crowd = g_demoCrowd;
            float fall = std::fmod(G.clock * 60.0f, 120.0f);
            heat = clamp01((fall - 50.0f) / 70.0f) * 0.9f;
        } else if (G.rock.active && G.screen == SC_PLAY) {
            heat = clamp01((G.rock.y + BOX_H - (DANGER_Y - 260.0f)) / 260.0f);
            fever = G.fever;
        } else if (G.screen == SC_PLAY) {
            fever = G.fever;
        }
        for (int i = 0; i < 3; ++i) updatePersonAction(crowd[i], i, dt, heat, fever, G.clock + i * 0.9f);
    }

    updateScenery(dt, G.screen == SC_PLAY && G.level >= 2);
    updateFx(dt);
    updateFloaters(dt);
    updateScreenFx(dt);
    feverUpdate(G.screen == SC_PLAY && G.fever, dt);

    G.scoreShown = approach(G.scoreShown, static_cast<float>(G.score), 9.0f, dt);
    if (std::fabs(G.scoreShown - G.score) < 0.5f) G.scoreShown = static_cast<float>(G.score);
    G.scorePulse = clamp01((G.score - G.scoreShown) / 12.0f);

    if (G.screen == SC_MENU) {          // embers drifting up behind the menu
        g_emberT -= dt;
        if (g_emberT <= 0.0f) {
            g_emberT = 0.07f;
            spawnFx(FK_GLOW, frand(0.0f, V.ww), WORLD_H + 8.0f, frand(-20.0f, 20.0f), -frand(40.0f, 110.0f), 3.0f,
                    frand(8.0f, 16.0f), mix(rgb(255, 120, 50), rgb(255, 210, 90), frand(0.0f, 1.0f)), 0.0f, 0.2f);
        }
    }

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
    } else {
        for (Person& p : G.crowd) {
            if (p.cheer > 0.0f) p.cheer = std::max(0.0f, p.cheer - 0.05f * 60.0f * dt);
            if (!p.alive) p.deadT += dt;
        }
    }
}

// ---------------------------------------------------------------------
//  Drawing: scenery
// ---------------------------------------------------------------------

static void drawRidge(float seed, float baseY, float amp, Color c) {
    if (c.a == 0) return;
    const int N = 40;
    float step = V.ww / (N - 1);
    float bot = std::max(UYF(WORLD_H + 4.0f), static_cast<float>(V.H));
    const SDL_FColor fc{c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a * g_uiAlpha / 255.0f};
    SDL_Vertex v[N * 2];
    int idx[(N - 1) * 6];

    for (int i = 0; i < N; ++i) {
        float x = i * step;
        float n = std::sin(x * 0.011f + seed) * 0.6f + std::sin(x * 0.029f + seed * 2.3f) * 0.4f;
        float y = baseY - amp * (0.5f + 0.5f * n);
        float px = x * V.S;
        v[i * 2 + 0] = SDL_Vertex{{px, UYF(y)}, fc, {0.0f, 0.0f}};
        v[i * 2 + 1] = SDL_Vertex{{px, bot}, fc, {0.0f, 0.0f}};
    }
    int k = 0;
    for (int i = 0; i < N - 1; ++i) {
        int a = i * 2;
        idx[k++] = a; idx[k++] = a + 2; idx[k++] = a + 3;
        idx[k++] = a; idx[k++] = a + 3; idx[k++] = a + 1;
    }
    SDL_RenderGeometry(g_rd, nullptr, v, N * 2, idx, k);
}

static void drawScenery() {
    // moon
    float mx = V.ww * 0.82f, my = 150.0f;
    drawGlow(mx, my, 230.0f, rgb(170, 190, 255, 36), false);
    drawGlow(mx, my, 110.0f, rgb(220, 230, 255, 60), false);
    drawDisc(mx, my, 50.0f, rgb(233, 237, 250), false);
    drawDisc(mx - 16.0f, my - 10.0f, 11.0f, rgb(208, 214, 234), false);
    drawDisc(mx + 14.0f, my + 14.0f, 8.0f, rgb(210, 216, 236), false);
    drawDisc(mx + 18.0f, my - 22.0f, 6.0f, rgb(212, 218, 238), false);

    drawClouds();
    drawRidge(1.3f, 560.0f, 130.0f, rgb(26, 16, 44));
    drawRidge(4.7f, 620.0f, 90.0f, rgb(18, 10, 30));

    // ground
    const int strips = 8;
    int y0 = UY(GROUND_Y);
    int h = V.H - y0;
    for (int i = 0; i < strips; ++i) {
        float t = static_cast<float>(i) / (strips - 1);
        Color c = mix(rgb(44, 22, 34), rgb(10, 6, 12), t);
        int sy = y0 + h * i / strips;
        int sh = h * (i + 1) / strips - h * i / strips + 1;
        fill(SDL_Rect{0, sy, V.W, sh}, c);
    }
    fill(SDL_Rect{0, y0, V.W, std::max(2, PS(2.5f))}, rgb(150, 70, 80, 120));

    // scorched craters from meteors that landed
    for (const Crater& c : g_crater) {
        if (c.t <= 0.0f) continue;
        float k = clamp01(c.t / 5.0f);
        drawShapeXY(TX_DISC, c.x, GROUND_Y + 12.0f, 62.0f, 10.0f, rgb(8, 4, 8, static_cast<Uint8>(150 * k)));
        drawShapeXY(TX_THIN, c.x, GROUND_Y + 12.0f, 62.0f, 10.0f, rgb(255, 130, 60, static_cast<Uint8>(200 * k * k)));
        drawGlow(c.x, GROUND_Y + 10.0f, 70.0f, rgb(255, 110, 40, static_cast<Uint8>(80 * k * k)));
    }
}

static void drawDangerZone(float heat) {
    // pulsing red haze along the ground, stronger when a meteor is close
    float pulse = 0.5f + 0.5f * std::sin(g_bgTime * 6.0f);
    int y0 = UY(DANGER_Y - 60.0f);
    int h = V.H - y0;
    const int strips = 10;

    for (int i = 0; i < strips; ++i) {
        float t = static_cast<float>(i) / (strips - 1);
        float a = (0.02f + 0.20f * t) * (0.5f + 0.7f * heat + 0.2f * pulse * heat);
        int sy = y0 + h * i / strips;
        int sh = h * (i + 1) / strips - h * i / strips;
        fill(SDL_Rect{0, sy, V.W, sh}, withAlpha(rgb(239, 68, 68), a));
    }

    // dashed danger line (batched into one draw call)
    float a = 0.30f + 0.5f * heat * pulse;
    static std::vector<SDL_Vertex> dv;
    static std::vector<int> di;
    dv.clear(); di.clear();
    const SDL_FColor dcol{1.0f, 90.0f / 255.0f, 80.0f / 255.0f, clamp01(a) * g_uiAlpha};
    float dy = static_cast<float>(UY(DANGER_Y));
    float dw = static_cast<float>(PS(20));
    float dh = static_cast<float>(std::max(1, PS(2)));
    for (float x = 8.0f; x < V.ww; x += 36.0f)
        appendQuad(dv, di, static_cast<float>(UX(x)), dy, dw, dh, dcol);
    if (!di.empty()) SDL_RenderGeometry(g_rd, nullptr, dv.data(), static_cast<int>(dv.size()), di.data(), static_cast<int>(di.size()));
}

// ---------------------------------------------------------------------
//  Drawing: meteor and word plate
// ---------------------------------------------------------------------

static void drawMeteor(const Rock& r, float heat) {
    float cx = r.x, cy = rockCenterY(r);
    float rad = ROCK_RAD;

    // glow of burning air
    Color glowA = r.golden ? rgb(255, 205, 60) : rgb(255, 110, 40);
    Color glowB = r.golden ? rgb(255, 240, 150) : rgb(255, 190, 80);
    glowA.a = static_cast<Uint8>(70 + 110 * heat + (r.golden ? 40 : 0));
    glowB.a = static_cast<Uint8>(60 + 60 * heat);
    drawGlow(cx, cy, rad * (2.7f + 0.8f * heat), glowA);
    drawGlow(cx, cy - rad * 0.7f, rad * 1.6f, glowB);

    const int n = 10;
    float pts[20];
    Color base = mix(rgb(86, 90, 106), rgb(150, 64, 44), heat * 0.55f);
    if (r.golden) base = mix(rgb(176, 136, 40), rgb(255, 205, 70), 0.5f + 0.5f * std::sin(g_bgTime * 5.0f));

    for (int i = 0; i < n; ++i) {
        float a = i * 6.2831853f / n + r.rot;
        float rr = rad * r.shape[i];
        pts[i * 2] = FX(cx + std::cos(a) * rr);
        pts[i * 2 + 1] = FY(cy + std::sin(a) * rr);
    }
    fanPoly(FX(cx), FY(cy), pts, n, base);

    // lit side (light comes from the upper left)
    for (int i = 0; i < n; ++i) {
        float a = i * 6.2831853f / n + r.rot;
        float rr = rad * r.shape[i] * 0.74f;
        pts[i * 2] = FX(cx - rad * 0.12f + std::cos(a) * rr);
        pts[i * 2 + 1] = FY(cy - rad * 0.15f + std::sin(a) * rr);
    }
    fanPoly(FX(cx - rad * 0.12f), FY(cy - rad * 0.15f), pts, n, mix(base, r.golden ? rgb(255, 245, 190) : rgb(205, 210, 226), 0.35f));

    // craters rotate with the rock
    for (int i = 0; i < 3; ++i) {
        float a = r.rot + i * 2.1f + 0.6f;
        float d = rad * (0.38f + 0.12f * i);
        float px = cx + std::cos(a) * d, py = cy + std::sin(a) * d;
        drawDisc(px, py, rad * (0.20f - 0.03f * i), rgb(50, 52, 64, 210));
        drawDisc(px - 1.5f, py - 1.5f, rad * (0.12f - 0.02f * i), rgb(64, 66, 80, 200));
    }

    // glowing cracks when it is about to land
    if (heat > 0.25f) {
        for (int i = 0; i < 3; ++i) {
            float a = r.rot * 0.7f + i * 2.4f;
            lineP(FX(cx), FY(cy), FX(cx + std::cos(a) * rad * 0.85f), FY(cy + std::sin(a) * rad * 0.85f),
                  2.2f * V.S, rgb(255, 150, 50, static_cast<Uint8>(230 * heat)));
        }
    }

    drawDisc(cx - rad * 0.45f, cy - rad * 0.5f, rad * 0.10f, rgb(255, 255, 255, 140));
}

static void drawReticle(float cx, float cy, float rad) {
    float pl = 0.92f + 0.08f * std::sin(G.clock * 8.0f);
    drawRing(cx, cy, rad * pl, rgb(80, 150, 255, 210));

    for (int i = 0; i < 4; ++i) {
        float a = G.clock * 1.4f + i * 1.5708f;
        float x1 = cx + std::cos(a) * rad * 0.78f, y1 = cy + std::sin(a) * rad * 0.78f;
        float x2 = cx + std::cos(a) * rad * 1.22f, y2 = cy + std::sin(a) * rad * 1.22f;
        lineP(FX(x1), FY(y1), FX(x2), FY(y2), 3.0f * V.S, rgb(120, 190, 255, 230));
    }
}

static void drawPlate(const Rock& r, float heat) {
    const bool isActive = r.typed > 0;
    const bool isDanger = r.y > DANGER_Y - 130.0f;

    Color fillC = isActive ? rgb(18, 40, 108, 238) : (isDanger ? rgb(112, 20, 28, 242) : rgb(18, 26, 46, 232));
    Color edge  = isActive ? rgb(80, 150, 255)      : (isDanger ? rgb(255, 80, 80)       : rgb(78, 94, 124));

    float w = plateW(r);
    float shake = std::sin(G.clock * 70.0f) * 7.0f * r.plateShake;
    float left = r.x - w * 0.5f + shake;

    if (r.golden) {
        fillC = isActive ? rgb(54, 40, 8, 238) : rgb(44, 32, 6, 238);
        edge = rgb(255, 205, 70);
        drawGlow(r.x, r.y + BOX_H * 0.5f, w * 0.7f, rgb(255, 205, 60, static_cast<Uint8>(44 + 20 * std::sin(g_bgTime * 6.0f))));
    }
    if (r.plateShake > 0.0f) edge = mix(edge, rgb(255, 60, 60), r.plateShake);
    if (isActive) drawGlow(r.x, r.y + BOX_H * 0.5f, w * 0.75f, rgb(70, 140, 255, 55));
    if (isDanger) drawGlow(r.x, r.y + BOX_H * 0.5f, w * 0.7f, rgb(255, 60, 60, static_cast<Uint8>(40 + 50 * heat)));

    SDL_Rect box = SDL_Rect{static_cast<int>(FX(left)), static_cast<int>(FY(r.y)), PS(w), PS(BOX_H)};
    panel(box, PS(16), fillC, edge, std::max(1, PS(3)));

    // progress bar
    float barX = left + 12.0f, barY = r.y + BOX_H - 15.0f, barW = w - 24.0f;
    fill(SDL_Rect{static_cast<int>(FX(barX)), static_cast<int>(FY(barY)), PS(barW), PS(6.0f)}, rgb(10, 16, 30));
    fill(SDL_Rect{static_cast<int>(FX(barX)), static_cast<int>(FY(barY)),
                  static_cast<int>(PS(barW) * (static_cast<float>(r.typed) / r.len)), PS(6.0f)}, GREEN);

    // word: typed part green, rest light; the newest letter hops
    int tx = static_cast<int>(FX(left + 20.0f));
    int base = static_cast<int>(FY(r.y + BOX_H * 0.5f - 6.0f)) - g_text.height(F_WORD) / 2;

    for (int i = 0; i < r.len; ++i) {
        int yy = base;
        if (i == r.typed - 1 && G.clock - r.lastTyped < 0.12f)
            yy -= static_cast<int>(PS(5.0f) * (1.0f - (G.clock - r.lastTyped) / 0.12f));

        Color c = i < r.typed ? GREEN : rgb(228, 234, 244);
        g_text.drawChar(F_WORD, r.word[i], tx + 1, yy + 2, rgb(0, 0, 0, 120));
        tx += g_text.drawChar(F_WORD, r.word[i], tx, yy, c);
    }
}

static void drawLandingMarker(const Rock& r, float heat) {
    // faint line from the meteor down to its landing spot + a pulsing target on the ground
    float pulse = 0.5f + 0.5f * std::sin(G.clock * 7.0f);
    float a = 0.10f + 0.55f * heat;

    static std::vector<SDL_Vertex> lv;
    static std::vector<int> li;
    lv.clear(); li.clear();
    const SDL_FColor lcol{1.0f, 90.0f / 255.0f, 80.0f / 255.0f, clamp01(a * 0.5f) * g_uiAlpha};
    float lx = static_cast<float>(static_cast<int>(FX(r.x)) - 1);
    float lh = static_cast<float>(PS(10));
    for (float y = r.y + BOX_H + 6.0f; y < GROUND_Y - 6.0f; y += 24.0f)
        appendQuad(lv, li, lx, static_cast<float>(static_cast<int>(FY(y))), 2.0f, lh, lcol);
    if (!li.empty()) SDL_RenderGeometry(g_rd, nullptr, lv.data(), static_cast<int>(lv.size()), li.data(), static_cast<int>(li.size()));

    // the meteor's shadow grows as it comes down
    float sh = 14.0f + 40.0f * heat;
    drawShapeXY(TX_DISC, r.x, GROUND_Y + 10.0f, sh, sh * 0.2f, rgb(0, 0, 0, static_cast<Uint8>(60 + 90 * heat)));

    float rx = 46.0f + 16.0f * heat + 4.0f * pulse;
    drawShapeXY(TX_RING, r.x, GROUND_Y + 8.0f, rx, rx * 0.26f, withAlpha(rgb(255, 80, 70), a + 0.15f * pulse));
    drawShapeXY(TX_RING, r.x, GROUND_Y + 8.0f, rx * 0.55f, rx * 0.14f, withAlpha(rgb(255, 150, 90), a));
}

// ---------------------------------------------------------------------
//  Drawing: crowd
// ---------------------------------------------------------------------

// Little speech bubble with an icon above a person's head.
static void drawEmote(float x, float y, int emote, float k) {
    if (emote < 0 || k <= 0.0f) return;

    float age = 1.0f - k;                                   // 0 -> 1
    float pop = smooth01(age / 0.12f);
    float fade = k < 0.25f ? k / 0.25f : 1.0f;
    float s = (0.4f + 0.6f * pop) * (1.0f + 0.05f * std::sin(age * 18.0f));
    float bx = x + 20.0f, by = y - 26.0f - age * 10.0f;
    float old = g_uiAlpha;
    g_uiAlpha = old * fade;

    // tail + bubble
    float tail[6] = {FX(bx - 11.0f * s), FY(by + 11.0f * s), FX(bx - 3.0f * s), FY(by + 11.0f * s), FX(bx - 20.0f * s), FY(by + 22.0f * s)};
    fanPoly(FX(bx - 11.0f * s), FY(by + 14.0f * s), tail, 3, rgb(246, 248, 255, 235));
    SDL_Rect r{static_cast<int>(FX(bx - 17.0f * s)), static_cast<int>(FY(by - 14.0f * s)), PS(34.0f * s), PS(28.0f * s)};
    fillRound(r, PS(12.0f * s), rgb(246, 248, 255, 235));

    float u = 7.5f * s;
    switch (emote) {
    case EM_HEART: {
        Color c = rgb(255, 80, 120);
        drawDisc(bx - u * 0.45f, by - u * 0.25f, u * 0.55f, c);
        drawDisc(bx + u * 0.45f, by - u * 0.25f, u * 0.55f, c);
        float t3[6] = {FX(bx - u * 0.98f), FY(by - u * 0.05f), FX(bx + u * 0.98f), FY(by - u * 0.05f), FX(bx), FY(by + u * 0.95f)};
        fanPoly(FX(bx), FY(by + u * 0.15f), t3, 3, c);
        break;
    }
    case EM_STAR:
    case EM_SPARK: {
        float st[20];
        int pts = emote == EM_STAR ? 5 : 4;
        for (int i = 0; i < pts * 2; ++i) {
            float a = -1.5707963f + i * 3.1415927f / pts;
            float rr = (i % 2 == 0) ? u * 1.1f : u * (emote == EM_STAR ? 0.5f : 0.3f);
            st[i * 2] = FX(bx + std::cos(a) * rr);
            st[i * 2 + 1] = FY(by + std::sin(a) * rr);
        }
        fanPoly(FX(bx), FY(by), st, pts * 2, emote == EM_STAR ? rgb(255, 200, 40) : rgb(120, 190, 255));
        break;
    }
    case EM_NOTE: {
        Color c = rgb(130, 90, 220);
        drawDisc(bx - u * 0.3f, by + u * 0.55f, u * 0.42f, c);
        lineP(FX(bx + u * 0.08f), FY(by + u * 0.45f), FX(bx + u * 0.08f), FY(by - u * 0.9f), 2.2f * V.S, c);
        lineP(FX(bx + u * 0.08f), FY(by - u * 0.9f), FX(bx + u * 0.7f), FY(by - u * 0.4f), 2.2f * V.S, c);
        break;
    }
    case EM_EXCL: {
        Color c = rgb(235, 60, 60);
        lineP(FX(bx), FY(by - u * 0.9f), FX(bx), FY(by + u * 0.25f), 3.6f * V.S, c);
        drawDisc(bx, by + u * 0.8f, u * 0.28f, c);
        break;
    }
    case EM_QUEST:
        drawText(F_HUDS, "?", bx, by, rgb(60, 110, 230), 1, true);
        break;
    case EM_SWEAT: {
        Color c = rgb(70, 150, 255);
        drawDisc(bx, by + u * 0.25f, u * 0.62f, c);
        float t3[6] = {FX(bx - u * 0.5f), FY(by + u * 0.1f), FX(bx + u * 0.5f), FY(by + u * 0.1f), FX(bx), FY(by - u * 0.95f)};
        fanPoly(FX(bx), FY(by - u * 0.1f), t3, 3, c);
        break;
    }
    default: break;
    }

    g_uiAlpha = old;
}





// ---------------------------------------------------------------------
//  Drawing: HUD
// ---------------------------------------------------------------------

static void drawHud() {
    drawStatsHud(G.level, static_cast<int>(std::lround(G.scoreShown)), G.best, G.combo, G.lives, 3, G.scorePulse, G.comboPop);

    // "Nx COMBO" badge under the bar (stays centered while scaling/popping)
    if (G.combo >= 3) {
        const char* t = fmt("%dx COMBO", G.combo);
        float w = g_text.width(F_BODY, t) / V.S + 30.0f;
        float cx = V.ww * 0.5f;
        float cy = HUD_H + 23.0f;
        float s = 1.0f + 0.06f * G.comboPop;
        float sw = w * s;
        float sh = 34.0f * s;
        drawGlow(cx, cy, w * 0.9f * s, rgb(255, 190, 40, static_cast<Uint8>(30 + 60 * G.comboPop)), false);
        SDL_Rect r = URect(cx - sw * 0.5f, cy - sh * 0.5f, sw, sh);
        panel(r, PS(sh * 0.5f), rgb(12, 16, 30, 242), rgb(251, 191, 36, 130), std::max(1, PS(1.5f)));
        drawText(F_BODY, t, cx, cy, rgb(251, 191, 36), 1);
    }

    drawFeverBadge(G.clock, PAD + 66.0f, HUD_H + 24.0f);
}

// ---------------------------------------------------------------------
//  Drawing: screens
// ---------------------------------------------------------------------

static void drawGameOver() {

    float pw = std::min(900.0f, V.ww - 60.0f), ph = 540.0f;
    float px = (V.ww - pw) * 0.5f, py = (WORLD_H - ph) * 0.5f;

    panel(URect(px, py, pw, ph), PS(34), rgb(12, 12, 30, 252), withAlpha(ACCENT, 0.7f), std::max(1, PS(2)));

    float lx = px + pw * 0.27f;
    drawText(F_H1, "GAME OVER", lx, py + 76.0f, RED, 1, false, 4.0f);
    drawText(F_SMALL, "THE CROWD IS GONE", lx, py + 116.0f, GREY, 1, false, 3.0f);
    drawText(F_LABEL, "FINAL SCORE", lx, py + 190.0f, GREY, 1, false, 2.0f);
    drawText(F_TITLE, fmt("%d", cu(G.score)), lx, py + 256.0f, WHITE, 1);

    if (G.newRecord) {
        float pulse = 0.75f + 0.25f * std::sin(G.clock * 6.0f);
        drawGlow(lx, py + 322.0f, 120.0f, withAlpha(GOLD, 0.25f * pulse), false);
        drawText(F_BTN, "NEW BEST!", lx, py + 322.0f, withAlpha(GOLD, pulse), 1, false, 2.0f);
    }

    float x1 = px + pw * 0.54f, x2 = px + pw - 46.0f, y = py + 78.0f, gap = 48.0f;

    statRow(x1, x2, y, "WPM",           fmt("%d", cu(G.finalWpm)), WHITE);            y += gap;
    statRow(x1, x2, y, "Accuracy",      fmt("%d%%", cu(currentAcc())), WHITE);        y += gap;
    statRow(x1, x2, y, "Words Typed",   fmt("%d", cu(G.words)), WHITE);               y += gap;
    statRow(x1, x2, y, "Words Skipped", fmt("%d", cu(G.skipped)), rgb(170, 180, 205)); y += gap;
    statRow(x1, x2, y, "Highest Combo", fmt("x%d", cu(G.maxCombo)), GOLD);            y += gap;
    statRow(x1, x2, y, "Level Reached", fmt("%d", cu(G.level)), BLUE);                y += gap;
    statRow(x1, x2, y, "Best Score",    fmt("%d", cu(G.best)), ACCENT);

    drawButton(B_RETRY, px + pw * 0.5f - 350.0f, py + 450.0f, 320.0f, 70.0f, "TRY AGAIN", rgb(37, 99, 235), WHITE);
    drawButton(B_MENU,  px + pw * 0.5f + 30.0f,  py + 450.0f, 320.0f, 70.0f, "MAIN MENU", rgb(60, 24, 34), WHITE, F_BODY);
}

// Two-bone IK: from a joint at (sx,sy) to a target; returns the middle joint (elbow / knee).
// 'outward' is -1 for the left side and +1 for the right side: the bend points away from the body.
static void ik2(float sx, float sy, float tx, float ty, float l1, float l2, float outward,
                float& mx, float& my, float& ex, float& ey) {
    float dx = tx - sx, dy = ty - sy;
    float d = std::sqrt(dx * dx + dy * dy);
    float maxd = l1 + l2 - 0.15f;
    if (d > maxd) { dx *= maxd / d; dy *= maxd / d; d = maxd; }
    if (d < 1.0f) { d = 1.0f; dx = 0.0f; dy = 1.0f; }

    float a = (l1 * l1 - l2 * l2 + d * d) / (2.0f * d);
    float h = std::sqrt(std::max(0.0f, l1 * l1 - a * a));
    float ux = dx / d, uy = dy / d;
    float bx = sx + ux * a, by = sy + uy * a;

    float c1x = bx - uy * h, c1y = by + ux * h;     // the two possible bend points
    float c2x = bx + uy * h, c2y = by - ux * h;
    float s1 = (c1x - bx) * outward + (c1y - by) * 0.45f;   // prefer outward and downward
    float s2 = (c2x - bx) * outward + (c2y - by) * 0.45f;
    if (s1 >= s2) { mx = c1x; my = c1y; } else { mx = c2x; my = c2y; }

    ex = sx + dx;
    ey = sy + dy;
}

static void drawPerson(float x, float baseY, int idx, const Person& p, float tick) {
    static const Color shirt[3] = {{96, 165, 250, 255}, {74, 222, 128, 255}, {251, 191, 36, 255}};
    static const Color hair[3]  = {{46, 30, 24, 255}, {20, 20, 28, 255}, {190, 90, 40, 255}};
    const float sc = 1.35f;

    if (!p.alive) {
        // tombstone
        float t = clamp01(p.deadT / 0.4f);
        float gy = baseY - 4.0f;
        drawShapeXY(TX_DISC, x, gy, 30.0f, 7.0f, rgb(0, 0, 0, 110), true);
        SDL_Rect st{static_cast<int>(FX(x - 22.0f)), static_cast<int>(FY(gy - 54.0f * t)), PS(44.0f), PS(54.0f * t)};
        fillRound(st, PS(18), rgb(104, 110, 130));
        fillRound(SDL_Rect{st.x + PS(3), st.y + PS(3), st.w - PS(6), st.h - PS(3)}, PS(15), rgb(132, 138, 158));
        if (t > 0.8f) {
            lineP(FX(x), FY(gy - 44.0f), FX(x), FY(gy - 20.0f), 4.0f * V.S, rgb(70, 74, 92));
            lineP(FX(x - 8.0f), FY(gy - 36.0f), FX(x + 8.0f), FY(gy - 36.0f), 4.0f * V.S, rgb(70, 74, 92));
            // soul drifting up
            float up = std::fmod(p.deadT * 40.0f, 60.0f);
            drawGlow(x, gy - 64.0f - up, 22.0f, rgb(190, 220, 255, static_cast<Uint8>(110 * (1.0f - up / 60.0f))));
        }
        return;
    }

    float T = tick / 60.0f + idx * 0.9f;
    const Pose& o = p.pose;
    Color body = shirt[idx % 3];
    Color skin = rgb(253, 224, 190);
    Color pants = rgb(48, 58, 84);

    // ---- skeleton positions (world units) ----
    float cx = x + o.dx;                                        // body centre
    float groundY = baseY - 4.0f;
    float hipH = (20.2f - o.crouch) * sc;                       // hip height above the feet
    float hipY = groundY - o.jump - hipH;
    float shoulderY = hipY - (25.0f - o.crouch * 0.35f) * sc;
    float sx = cx + o.lean * sc;                                // shoulder centre
    float shY = shoulderY + 2.5f;
    float shL = sx - 6.0f * sc, shR = sx + 6.0f * sc;
    float hipL = cx - 3.4f * sc, hipR = cx + 3.4f * sc;
    float headY = shoulderY - 15.0f * sc + o.headDy * sc;
    float hx = sx + o.headDx * sc;
    float hr = 12.5f * sc;

    float th = 6.4f * sc * V.S;     // limb thickness in pixels
    float L1 = 11.0f * sc, L2 = 11.0f * sc;

    // soft shadow on the ground
    drawShapeXY(TX_DISC, x, groundY, 22.0f * sc * (1.0f - 0.25f * clamp01(o.jump / 60.0f)), 5.0f * sc, rgb(0, 0, 0, 120), true);
    if (o.glow) drawGlow(cx, shoulderY, 70.0f, hueColor(T * 0.6f + idx * 0.3f));

    // ---- legs ----
    auto leg = [&](float hipX, float footDx, float lift, float outward) {
        float fx = cx + footDx * sc, fy = groundY - o.jump * 0.0f - lift * sc;
        float kx, ky, ex, ey;
        ik2(hipX, hipY, fx, fy, L1, L2, outward, kx, ky, ex, ey);
        lineP(FX(hipX), FY(hipY), FX(kx), FY(ky), th, pants);
        lineP(FX(kx), FY(ky), FX(ex), FY(ey), th * 0.95f, pants);
        drawDisc(kx, ky, 3.2f * sc, pants);
        drawShapeXY(TX_DISC, ex + outward * 1.2f * sc, ey, 5.2f * sc, 3.0f * sc, rgb(30, 34, 48));   // shoe
    };
    leg(hipL, o.lfx, o.lfy, -1.0f);
    leg(hipR, o.rfx, o.rfy, +1.0f);

    // ---- torso: a trapezoid from the shoulders to the hips ----
    {
        float q[8] = {FX(shL - 1.0f * sc), FY(shoulderY + 1.0f), FX(shR + 1.0f * sc), FY(shoulderY + 1.0f),
                      FX(hipR + 1.0f * sc), FY(hipY + 1.0f), FX(hipL - 1.0f * sc), FY(hipY + 1.0f)};
        fanPoly(FX((sx + cx) * 0.5f), FY((shoulderY + hipY) * 0.5f), q, 4, body);
        drawDisc(shL, shY - 1.0f, 3.6f * sc, body);
        drawDisc(shR, shY - 1.0f, 3.6f * sc, body);
        drawDisc(hipL, hipY, 3.6f * sc, body);
        drawDisc(hipR, hipY, 3.6f * sc, body);
        lineP(FX(sx - 3.0f * sc), FY(shoulderY + 4.0f), FX(cx - 3.0f * sc), FY(hipY - 2.0f), 3.0f * sc * V.S, mix(body, WHITE, 0.25f));
        lineP(FX(cx - 4.0f * sc), FY(hipY + 1.0f), FX(cx + 4.0f * sc), FY(hipY + 1.0f), 2.4f * sc * V.S, mix(pants, rgb(0, 0, 0), 0.3f));   // belt
    }
    lineP(FX(sx), FY(shoulderY), FX(hx), FY(headY + hr * 0.6f), 4.0f * sc * V.S, skin);                         // neck

    // ---- arms (arms with the hand at head height are drawn in front of the head) ----
    struct ArmPts { float ex, ey, hx, hy; bool front; };
    auto armPts = [&](float shX, float tx, float ty, float outward) {
        ArmPts a;
        ik2(shX, shY, shX + tx * sc, shY + ty * sc, L1, L2, outward, a.ex, a.ey, a.hx, a.hy);
        a.front = (ty < -8.0f);
        return a;
    };
    ArmPts armL = armPts(shL, o.lhx, o.lhy, -1.0f);
    ArmPts armR = armPts(shR, o.rhx, o.rhy, +1.0f);

    auto drawArm = [&](const ArmPts& a, float shX) {
        lineP(FX(shX), FY(shY), FX(a.ex), FY(a.ey), th * 0.88f, body);
        lineP(FX(a.ex), FY(a.ey), FX(a.hx), FY(a.hy), th * 0.82f, body);
        drawDisc(a.ex, a.ey, 2.9f * sc, body);
        drawDisc(a.hx, a.hy, 3.5f * sc, skin);
        if (o.glow) {
            Color gc = hueColor(T * 0.9f + a.hx * 0.02f + idx * 0.3f);
            drawGlow(a.hx, a.hy - 4.0f, 18.0f, gc);
            drawDisc(a.hx, a.hy - 4.0f, 3.0f, WHITE);
        }
    };
    if (!armL.front) drawArm(armL, shL);
    if (!armR.front) drawArm(armR, shR);

    // ---- head ----
    Color hairC = hair[idx % 3];
    drawDisc(hx, headY - 1.5f, hr + 1.5f, hairC);
    drawDisc(hx, headY + 1.5f, hr, skin);
    drawDisc(hx, headY - hr * 0.55f, hr * 0.95f, hairC);
    drawDisc(hx, headY + hr * 0.15f, hr * 0.92f, skin);

    float ey = headY + hr * 0.10f + o.eyeDy;
    float ex1 = hx - 4.6f * sc, ex2 = hx + 4.6f * sc;
    bool blink = std::fmod(T * 0.9f + p.seed * 3.0f, 4.3f) < 0.13f;

    if (o.eyesClosed || blink) {
        lineP(FX(ex1 - 2.2f), FY(ey + 0.6f), FX(ex1 + 2.2f), FY(ey - (o.eyesClosed ? 1.6f : 0.0f)), 2.0f * V.S, rgb(40, 30, 30));
        lineP(FX(ex2 + 2.2f), FY(ey + 0.6f), FX(ex2 - 2.2f), FY(ey - (o.eyesClosed ? 1.6f : 0.0f)), 2.0f * V.S, rgb(40, 30, 30));
    } else if (o.wide) {
        drawDisc(ex1, ey, 3.2f * sc, WHITE);
        drawDisc(ex2, ey, 3.2f * sc, WHITE);
        drawDisc(ex1 + o.eyeDx, ey, 1.5f * sc, rgb(30, 30, 40));
        drawDisc(ex2 + o.eyeDx, ey, 1.5f * sc, rgb(30, 30, 40));
    } else {
        drawDisc(ex1, ey, 2.4f * sc, WHITE);
        drawDisc(ex2, ey, 2.4f * sc, WHITE);
        drawDisc(ex1 + o.eyeDx * 0.7f, ey + o.eyeDy * 0.3f, 1.5f * sc, rgb(30, 30, 40));
        drawDisc(ex2 + o.eyeDx * 0.7f, ey + o.eyeDy * 0.3f, 1.5f * sc, rgb(30, 30, 40));
    }

    // eyebrows
    {
        float by = ey - 5.2f * sc - o.browUp * 1.6f * sc;
        float tilt = o.browTilt * 1.7f;
        Color bc = mix(hairC, rgb(20, 14, 12), 0.5f);
        lineP(FX(ex1 - 3.2f * sc), FY(by - tilt), FX(ex1 + 2.8f * sc), FY(by + tilt), 1.9f * V.S, bc);
        lineP(FX(ex2 + 3.2f * sc), FY(by - tilt), FX(ex2 - 2.8f * sc), FY(by + tilt), 1.9f * V.S, bc);
    }

    // mouth
    float my = headY + hr * 0.62f;
    if (o.mouth == 1) {
        drawDisc(hx + o.eyeDx * 0.4f, my, 3.0f * sc, rgb(110, 30, 40));
    } else if (o.mouth == 2) {
        drawShapeXY(TX_DISC, hx, my - 1.0f, 4.4f * sc, 3.0f * sc, rgb(120, 40, 50));
        fill(SDL_Rect{static_cast<int>(FX(hx - 3.2f * sc)), static_cast<int>(FY(my - 4.0f * sc)), PS(6.4f * sc), std::max(1, PS(1.8f * sc))}, WHITE);
    } else {
        lineP(FX(hx - 3.0f * sc), FY(my + 0.4f), FX(hx + 3.0f * sc), FY(my + 0.4f), 1.8f * V.S, rgb(150, 70, 70));
        lineP(FX(hx - 3.0f * sc), FY(my + 0.4f), FX(hx - 4.2f * sc), FY(my - 0.8f), 1.6f * V.S, rgb(150, 70, 70));
        lineP(FX(hx + 3.0f * sc), FY(my + 0.4f), FX(hx + 4.2f * sc), FY(my - 0.8f), 1.6f * V.S, rgb(150, 70, 70));
    }

    if (armL.front) drawArm(armL, shL);
    if (armR.front) drawArm(armR, shR);

    // emote bubble
    if (p.emote >= 0 && p.emoteT > 0.0f) drawEmote(hx, headY - hr - 6.0f, p.emote, p.emoteT / EMOTE_TIME);
}

static void drawMenuLeft() {
    float t = G.clock;
    float leftW = V.ww * 0.52f;
    float lcx = leftW * 0.5f;

    uiBegin(0.0f);

    // title with fire glow
    drawGlow(lcx, 180.0f, 300.0f, rgb(255, 70, 40, 46), false);
    drawGradText(F_TITLE, "TYPE OR", lcx, 108.0f, rgb(255, 255, 255), rgb(170, 184, 205));
    drawGradText(F_BIG, "DIE", lcx, 196.0f, rgb(255, 96, 70), rgb(200, 30, 36));
    drawText(F_SMALL, "SURVIVAL TYPING ARCADE", lcx, 262.0f, GREY, 1, false, 5.0f);

    // looping meteor + the crowd below it (keep "typing" plate clearly above jumping crowd)
    float fall = std::fmod(t * 60.0f, 120.0f);
    Rock demo;
    demo.x = lcx;
    demo.y = 362.0f + fall * 0.68f;
    demo.rot = t * 1.1f;
    for (float& s : demo.shape) s = 0.9f;
    std::snprintf(demo.word, sizeof(demo.word), "%s", "typing");
    demo.len = 6;
    demo.typed = static_cast<int>(fall / 18.0f) % 7;

    drawMeteor(demo, clamp01((fall - 50.0f) / 70.0f));
    drawPlate(demo, 0.0f);

    for (int i = 0; i < 3; ++i) drawPerson(lcx + (i - 1) * 96.0f, 660.0f, i, g_demoCrowd[i], t * 60.0f);
    fill(URect(lcx - 210.0f, 660.0f, 420.0f, 2.0f), rgb(150, 70, 80, 120));

    uiEnd();

    drawFx();

}

static void drawMenu() {
    float t = G.clock;
    float leftW = V.ww * 0.52f;
    float lcx = leftW * 0.5f;

    (void)lcx;
    (void)t;
    drawMenuLeft();

    int total = g_stats.correct + g_stats.wrong;
    int acc = total > 0 ? static_cast<int>(std::lround(g_stats.correct * 100.0 / total)) : 0;

    const char* labels[6] = {"GAMES", "BEST WPM", "ACCURACY", "WORDS", "BEST COMBO", "TOP LEVEL"};
    const char* values[6] = {fmt("%d", g_stats.games), fmt("%d", g_stats.bestWpm), fmt("%d%%", acc),
                             fmt("%d", g_stats.words), fmt("x%d", g_stats.bestCombo), fmt("%d", g_stats.topLevel)};

    drawMenuPanel(ACCENT, rgb(210, 50, 44), "START SURVIVAL", labels, values);
}

void gameDraw() {
    drawBackdrop(rgb(150, 50, 90, 46), rgb(70, 60, 190, 40));

    if (G.screen == SC_MENU) {
        V.shakeX = V.shakeY = 0.0f;
        drawMenu();
        drawTopButtons();
        return;
    }

    applyShake();

    drawScenery();
    drawBolt();

    float heat = 0.0f;
    if (G.rock.active) heat = clamp01((G.rock.y + BOX_H - (DANGER_Y - 260.0f)) / 260.0f);

    drawDangerZone(heat);

    if (G.rock.active) drawLandingMarker(G.rock, heat);

    for (int i = 0; i < 3; ++i) drawPerson(crowdX(i), FEET_Y, i, G.crowd[i], G.tick);
    drawFireflies();

    if (G.screen != SC_OVER) drawFx();   // flames and sparks under the meteor

    if (G.rock.active) {
        drawMeteor(G.rock, heat);
        if (G.rock.typed > 0) drawReticle(G.rock.x, rockCenterY(G.rock), ROCK_RAD * 1.55f);
        drawPlate(G.rock, heat);
    }

    drawFloaters(HUD_H + 14.0f);

    V.shakeX = V.shakeY = 0.0f;
    drawFeverAura(G.clock);
    drawScreenOverlays(false);

    if (G.screen == SC_PLAY) {
        drawHud();
        if (G.bannerT > 0.0f) drawBanner(fmt("LEVEL %d", G.level), 1.0f - G.bannerT / 1.4f, 120.0f, ACCENT);
        drawCountdown(G.intro, ACCENT);
        drawTopButtons();
    } else if (G.screen == SC_PAUSE) {
        drawHud();
        g_btns.clear();
        drawPausePanel(ACCENT);
        drawTopButtons();
    } else {
        g_btns.clear();
        drawDim(0.84f * uiEase());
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
    saveOpen("TypingMaestro", "TypeOrDie", "type_or_die.txt");
    saveRead(onSaveLine);
    initBgStars();
    initScenery();
    initCrowd(g_demoCrowd, false);
    initCrowd(G.crowd, false);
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
    bool rebuild = !g_hubReady || nW != g_hubW || nH != g_hubH || std::fabs(Sn - g_text.builtScale) > 0.002f;
    V.W = nW; V.H = nH; V.S = Sn; V.ww = nW / Sn; V.yOff = 0.0f; V.shakeX = V.shakeY = 0.0f;
    g_hubSn = Sn;
    if (rebuild) {
        if (!g_hubReady) { gameInit(); G.screen = SC_MENU; G.lastScreen = SC_MENU; g_uiT = 1.0f; }
        clearRoundCache();
        g_text.build(Sn, false);
        if (!g_assetsBaked) { bakeShapes(); g_assetsBaked = true; }
        if (!g_bg || !g_bgValid) gameRebuild();
        g_hubW = nW; g_hubH = nH; g_hubReady = true;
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
    drawBackdrop(rgb(150, 50, 90, 46), rgb(70, 60, 190, 40));
    drawMenuLeft();
    SDL_SetRenderScale(g_rd, 1.0f, 1.0f);
    V.W = g_hubW; V.H = g_hubH; V.ww = V.W / V.S;
}

static bool e_assetsDirty = false;
static bool e_hasFinger = false;
static SDL_FingerID e_fingerId = 0;
static int e_lastKeyCh = 0;
static Uint64 e_lastKeyTs = 0;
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
    resetAudioState();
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
    e_assetsDirty = false;
    e_hasFinger = false;
    e_lastKeyCh = 0;
    e_lastKeyTs = 0;
    e_dtSmooth = 1.0f / 60.0f;
    e_lastHid = -1;
    g_btns.clear();
    g_pressed = -1;
    g_ptrX = g_ptrY = -1;
}
void leaveEmbed() {
    gameShutdown();
    G.screen = SC_MENU;
    G.lastScreen = SC_MENU;
    g_uiT = 1.0f;
    g_feverK = 0.0f;
    G.rock.active = false;
    clearFx();
    clearFloaters();
    resetScreenFx();
    if (g_audio) { SDL_DestroyAudioStream(g_audio); g_audio = nullptr; }
    resetAudioState();
    g_btns.clear();
    g_pressed = -1;
    e_hasFinger = false;
    e_lastKeyCh = 0;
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
    case SDL_EVENT_TEXT_INPUT:
        if (G.screen == SC_PLAY && G.intro <= 0.0f && e.text.text) {
            for (const unsigned char* p = reinterpret_cast<const unsigned char*>(e.text.text); *p; ++p) {
                char c = static_cast<char>(std::tolower(*p));
                if (c == ' ' || (c >= 'a' && c <= 'z')) {
                    if (c == e_lastKeyCh && e.text.timestamp >= e_lastKeyTs &&
                        (e.text.timestamp - e_lastKeyTs) < 50000000ULL) {
                        e_lastKeyCh = 0;
                        continue;
                    }
                    if (c == ' ') onSpace();
                    else onLetter(c);
                }
            }
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        if (G.screen == SC_PLAY && G.intro <= 0.0f && !e.key.repeat) {
            if (e.key.key == SDLK_SPACE) { e_lastKeyCh = ' '; e_lastKeyTs = e.key.timestamp; }
            else if (e.key.key >= 'a' && e.key.key <= 'z') { e_lastKeyCh = static_cast<char>(e.key.key); e_lastKeyTs = e.key.timestamp; }
        }
        gameKey(e.key.key, e.key.mod, e.key.repeat);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (inside) { g_ptrX = lx; g_ptrY = ay; }
        else { g_ptrX = g_ptrY = -1; }
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (!e_hasFinger || e.tfinger.fingerID != e_fingerId) break;
        if (inside) { g_ptrX = lx; g_ptrY = ay; }
        else { g_ptrX = g_ptrY = -1; }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && inside)
            g_pressed = hitBtn(lx, ay);
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT) {
            int id = inside ? hitBtn(lx, ay) : -1;
            if (id >= 0 && id == g_pressed) gameActivate(id);
            g_pressed = -1;
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        if (!inside || e_hasFinger) break;
        e_hasFinger = true;
        e_fingerId = e.tfinger.fingerID;
        g_ptrX = lx; g_ptrY = ay; g_pressed = hitBtn(lx, ay);
        break;
    case SDL_EVENT_FINGER_UP:
        if (!e_hasFinger || e.tfinger.fingerID != e_fingerId) break;
        e_hasFinger = false;
        if (inside) {
            int id = hitBtn(lx, ay);
            if (id >= 0 && id == g_pressed) gameActivate(id);
        }
        g_pressed = -1;
        g_ptrX = g_ptrY = -1;
        break;
    case SDL_EVENT_FINGER_CANCELED:
        if (e_hasFinger && e.tfinger.fingerID == e_fingerId) {
            e_hasFinger = false;
            g_pressed = -1;
            g_ptrX = g_ptrY = -1;
        }
        break;
    default: break;
    }
}
bool stepAndDrawEmbed(float rawDt, int pw, int ph) {
    float clamped = std::max(0.0005f, std::min(0.05f, rawDt));
    e_dtSmooth = e_dtSmooth * 0.75f + clamped * 0.25f;
    float dt = (std::fabs(clamped - e_dtSmooth) > 0.02f) ? clamped : e_dtSmooth;
    auto sm = ScreenNorm::compute(pw, ph);
    V.W = std::max(1, pw); V.H = std::max(1, ph);
    V.S = sm.scale; V.ww = sm.worldW; V.yOff = sm.yOffset;
    bool needTextRebuild = std::fabs(V.S - g_text.builtScale) > 0.002f;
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

}  // namespace TypeOrDie
