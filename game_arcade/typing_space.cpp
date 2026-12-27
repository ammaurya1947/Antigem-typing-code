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
#include <utility>
#include <vector>
#include "typing_space.hpp"
#include "word_database.hpp"
#include "screen_difficulty.hpp"

namespace TypingSpace {

// =====================================================================
//  TYPING SPACE  v2  -  ZType-style typing shooter  (SDL3 + SDL3_ttf)
//
//  * Always LANDSCAPE + FULLSCREEN.
//  * Made for a PHYSICAL keyboard: no on-screen keyboard is ever opened,
//    no screen space is reserved for one. Touch/mouse can still tap to
//    lock an enemy and press buttons.
//  * Smooth: every sprite / glow / background is baked ONCE at startup,
//    all text comes from glyph atlases (no per-frame texture creation,
//    no per-frame allocations), fixed object pools, delta-time movement.
//  * Original vector art + synthesized sounds (no asset files needed).
//
//  Enemies: SCOUT, DART, BULWARK, CRYSTAL, WASP, MINE, GHOST - each one moves,
//           explodes and sounds different. Levels are earned with XP.
//
//  Keys:  A-Z type | Backspace | Tab next target | Esc pause
//         Enter (retry / resume) | 1 2 3 pick a mode in menu
// =====================================================================

// =====================================================================
//  COLORS + MATH
// =====================================================================

struct Color {
    Uint8 r, g, b, a;
};

static Color rgb(Uint8 r, Uint8 g, Uint8 b, Uint8 a = 255) { return {r, g, b, a}; }

static const Color WHITE = {255, 255, 255, 255};
static const Color RED   = {255, 70, 90, 255};
static const Color GREY  = {150, 158, 178, 255};
static const Color GOLD  = {255, 220, 90, 255};

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static float clamp01(float v) { return clampf(v, 0.0f, 1.0f); }

static float smoothstep01(float t) {
    t = clamp01(t);
    return t * t * (3.0f - 2.0f * t);
}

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

static Color scaleAlpha(Color c, float k) {
    c.a = static_cast<Uint8>(std::lround(c.a * clamp01(k)));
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
    if (hi <= lo) return lo;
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
//  2D PRIMITIVES
// =====================================================================

static SDL_Renderer* g_rd = nullptr;

// SDL3 renders with float rects. All layout math stays on whole pixels
// (crisp text / edges), so these helpers just convert at the draw call.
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

// UI animation state: UI primitives fade by g_uiAlpha and non-world drawing slides by g_uiOffY.
static float g_uiAlpha = 1.0f;
static float g_uiOffY = 0.0f;
static float g_dt = 1.0f / 60.0f;
static inline Uint8 ua(Uint8 a) { return static_cast<Uint8>(a * g_uiAlpha); }

static float g_uiT = 1.0f;       // 0 -> 1 after a screen change
static float g_fade = 0.0f;      // black fade-in when a game starts
static float g_heartHit = 0.0f;  // 1 -> 0 after a heart is lost (the lost heart pops)
static float g_overE = 1.0f;     // 0 -> 1 count-up of the game-over numbers
static int cu(int v) { return static_cast<int>(std::lround(v * g_overE)); }
static float g_feverK = 0.0f;    // smooth fever intensity 0..1
static const int FEVER_COMBO = 10;

static Color hueColor(float h) {
    h -= std::floor(h);
    float r = clamp01(std::fabs(h * 6.0f - 3.0f) - 1.0f);
    float g = clamp01(2.0f - std::fabs(h * 6.0f - 2.0f));
    float b = clamp01(2.0f - std::fabs(h * 6.0f - 4.0f));
    r = 0.35f + 0.65f * r; g = 0.35f + 0.65f * g; b = 0.35f + 0.65f * b;
    return rgb(static_cast<Uint8>(r * 255), static_cast<Uint8>(g * 255), static_cast<Uint8>(b * 255));
}

static void fill(const SDL_Rect& r, Color c) {
    if (c.a == 0 || r.w <= 0 || r.h <= 0) return;
    const SDL_FRect fr = toF(r);
    SDL_SetRenderDrawColor(g_rd, c.r, c.g, c.b, ua(c.a));
    SDL_RenderFillRect(g_rd, &fr);
}

// Anti-aliased corner and perimeter-ring textures (LRU-capped, tinted with color-mod).
static constexpr size_t MAX_ROUND_CACHE = 96;
static constexpr size_t MAX_RING_CACHE  = 96;

template <typename K>
struct TexLru {
    std::list<std::pair<K, SDL_Texture*>> order;
    std::unordered_map<K, typename std::list<std::pair<K, SDL_Texture*>>::iterator> map;
    size_t cap;

    explicit TexLru(size_t c) : cap(c) {}

    bool get(const K& key, SDL_Texture*& out) {
        auto it = map.find(key);
        if (it == map.end()) return false;
        order.splice(order.begin(), order, it->second);
        out = it->second->second;
        return true;
    }

    void put(const K& key, SDL_Texture* tex) {
        auto it = map.find(key);
        if (it != map.end()) {
            if (it->second->second && it->second->second != tex) SDL_DestroyTexture(it->second->second);
            it->second->second = tex;
            order.splice(order.begin(), order, it->second);
            return;
        }
        while (order.size() >= cap && !order.empty()) {
            auto& back = order.back();
            if (back.second) SDL_DestroyTexture(back.second);
            map.erase(back.first);
            order.pop_back();
        }
        order.emplace_front(key, tex);
        map[key] = order.begin();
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

static TexLru<int> g_round(MAX_ROUND_CACHE);
static TexLru<uint64_t> g_ring(MAX_RING_CACHE);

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
    SDL_Texture* cached = nullptr;
    if (g_round.get(r, cached)) return cached;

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
    uint64_t key = (static_cast<uint64_t>(static_cast<uint32_t>(r)) << 32) | static_cast<uint32_t>(bw);
    SDL_Texture* cached = nullptr;
    if (g_ring.get(key, cached)) return cached;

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

// =====================================================================
//  VECTOR SPRITES  (signed-distance shapes, baked ONCE at startup)
// =====================================================================

enum SpriteId {
    SP_SHIP_BODY, SP_SHIP_DETAIL,
    SP_NORMAL_BODY, SP_NORMAL_DETAIL,
    SP_FAST_BODY, SP_FAST_DETAIL,
    SP_TANK_BODY, SP_TANK_DETAIL,
    SP_SPECIAL_BODY, SP_SPECIAL_DETAIL,
    SP_ZIG_BODY, SP_ZIG_DETAIL,
    SP_MINE_BODY, SP_MINE_DETAIL,
    SP_GHOST_BODY, SP_GHOST_DETAIL,
    SP_GUN_BODY, SP_GUN_DETAIL,
    SP_SPLIT_BODY, SP_SPLIT_DETAIL,
    SP_DRONE_BODY, SP_DRONE_DETAIL,
    SP_RAM_BODY, SP_RAM_DETAIL,
    SP_BLINK_BODY, SP_BLINK_DETAIL,
    SP_BOLT, SP_RETICLE, SP_RING, SP_HEART, SP_CLOCK,
    SP_COUNT
};

enum PrimKind { P_ELLIPSE, P_RRECT, P_TRI, P_CAPSULE, P_RHOMBUS };

struct Prim {
    int kind = P_ELLIPSE;
    float v[6] = {0, 0, 0, 0, 0, 0};
    float thick = 0.0f;
    Color col = {255, 255, 255, 255};
};

static Prim pE(float cx, float cy, float rx, float ry, float thick, Color c) {
    Prim p; p.kind = P_ELLIPSE; p.v[0] = cx; p.v[1] = cy; p.v[2] = rx; p.v[3] = ry; p.thick = thick; p.col = c; return p;
}
static Prim pR(float x, float y, float w, float h, float r, float thick, Color c) {
    Prim p; p.kind = P_RRECT; p.v[0] = x; p.v[1] = y; p.v[2] = w; p.v[3] = h; p.v[4] = r; p.thick = thick; p.col = c; return p;
}
static Prim pT(float x1, float y1, float x2, float y2, float x3, float y3, Color c) {
    Prim p; p.kind = P_TRI; p.v[0] = x1; p.v[1] = y1; p.v[2] = x2; p.v[3] = y2; p.v[4] = x3; p.v[5] = y3; p.col = c; return p;
}
static Prim pC(float x1, float y1, float x2, float y2, float half, Color c) {
    Prim p; p.kind = P_CAPSULE; p.v[0] = x1; p.v[1] = y1; p.v[2] = x2; p.v[3] = y2; p.v[4] = half; p.col = c; return p;
}
static Prim pD(float cx, float cy, float hw, float hh, Color c) {
    Prim p; p.kind = P_RHOMBUS; p.v[0] = cx; p.v[1] = cy; p.v[2] = hw; p.v[3] = hh; p.col = c; return p;
}

static float sdEllipse(float px, float py, float rx, float ry) {
    float k0 = std::hypot(px / rx, py / ry);
    float k1 = std::hypot(px / (rx * rx), py / (ry * ry));
    if (k1 < 1e-6f) return -std::min(rx, ry);
    return k0 * (k0 - 1.0f) / k1;
}

static float sdRRect(float px, float py, float cx, float cy, float hw, float hh, float r) {
    float qx = std::fabs(px - cx) - (hw - r);
    float qy = std::fabs(py - cy) - (hh - r);
    return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
}

static float sdSegment(float px, float py, float x1, float y1, float x2, float y2) {
    float pax = px - x1, pay = py - y1, bax = x2 - x1, bay = y2 - y1;
    float h = clampf((pax * bax + pay * bay) / (bax * bax + bay * bay), 0.0f, 1.0f);
    return std::hypot(pax - bax * h, pay - bay * h);
}

static float sdTri(float px, float py, const float* t) {
    float e0x = t[2] - t[0], e0y = t[3] - t[1];
    float e1x = t[4] - t[2], e1y = t[5] - t[3];
    float e2x = t[0] - t[4], e2y = t[1] - t[5];
    float v0x = px - t[0], v0y = py - t[1];
    float v1x = px - t[2], v1y = py - t[3];
    float v2x = px - t[4], v2y = py - t[5];

    float h0 = clampf((v0x * e0x + v0y * e0y) / (e0x * e0x + e0y * e0y), 0.0f, 1.0f);
    float h1 = clampf((v1x * e1x + v1y * e1y) / (e1x * e1x + e1y * e1y), 0.0f, 1.0f);
    float h2 = clampf((v2x * e2x + v2y * e2y) / (e2x * e2x + e2y * e2y), 0.0f, 1.0f);

    float q0x = v0x - e0x * h0, q0y = v0y - e0y * h0;
    float q1x = v1x - e1x * h1, q1y = v1y - e1y * h1;
    float q2x = v2x - e2x * h2, q2y = v2y - e2y * h2;

    float s = (e0x * e2y - e0y * e2x) >= 0.0f ? 1.0f : -1.0f;

    float d0 = q0x * q0x + q0y * q0y, s0 = s * (v0x * e0y - v0y * e0x);
    float d1 = q1x * q1x + q1y * q1y, s1 = s * (v1x * e1y - v1y * e1x);
    float d2 = q2x * q2x + q2y * q2y, s2 = s * (v2x * e2y - v2y * e2x);

    float dd = std::min(d0, std::min(d1, d2));
    float ss = std::min(s0, std::min(s1, s2));

    return -std::sqrt(dd) * (ss >= 0.0f ? 1.0f : -1.0f);
}

static float sdRhombus(float px, float py, float bx, float by) {
    px = std::fabs(px);
    py = std::fabs(py);
    float ndotBB = bx * bx - by * by;
    float ndotPB = px * bx - py * by;
    float h = clampf((-2.0f * ndotPB + ndotBB) / (bx * bx + by * by), -1.0f, 1.0f);
    float qx = px - 0.5f * bx * (1.0f - h);
    float qy = py - 0.5f * by * (1.0f + h);
    float d = std::hypot(qx, qy);
    return d * ((px * by + py * bx - bx * by) >= 0.0f ? 1.0f : -1.0f);
}

static float primDistance(const Prim& p, float x, float y) {
    float d = 0.0f;

    switch (p.kind) {
    case P_ELLIPSE: d = sdEllipse(x - p.v[0], y - p.v[1], p.v[2], p.v[3]); break;
    case P_RRECT:   d = sdRRect(x, y, p.v[0] + p.v[2] * 0.5f, p.v[1] + p.v[3] * 0.5f, p.v[2] * 0.5f, p.v[3] * 0.5f, p.v[4]); break;
    case P_TRI:     d = sdTri(x, y, p.v); break;
    case P_CAPSULE: d = sdSegment(x, y, p.v[0], p.v[1], p.v[2], p.v[3]) - p.v[4]; break;
    case P_RHOMBUS: d = sdRhombus(x - p.v[0], y - p.v[1], p.v[2], p.v[3]); break;
    }

    if (p.thick > 0.0f) d = std::fabs(d + p.thick * 0.5f) - p.thick * 0.5f;
    return d;
}

// Body sprites are drawn in white/grey shades and tinted at draw time.
// Detail sprites keep their own baked colors.
static std::vector<Prim> buildSprite(int id) {
    std::vector<Prim> v;
    const Color W = rgb(255, 255, 255);
    const Color G1 = rgb(208, 208, 222);
    const Color G2 = rgb(150, 150, 170);
    const Color G3 = rgb(110, 110, 132);

    switch (id) {
    case SP_SHIP_BODY:
        v.push_back(pT(0.42f, 0.42f, 0.03f, 0.92f, 0.42f, 0.84f, G1));
        v.push_back(pT(0.58f, 0.42f, 0.97f, 0.92f, 0.58f, 0.84f, G1));
        v.push_back(pT(0.36f, 0.62f, 0.14f, 0.96f, 0.40f, 0.90f, G2));
        v.push_back(pT(0.64f, 0.62f, 0.86f, 0.96f, 0.60f, 0.90f, G2));
        v.push_back(pD(0.50f, 0.50f, 0.17f, 0.47f, W));
        v.push_back(pR(0.40f, 0.80f, 0.20f, 0.14f, 0.04f, 0, G3));
        break;

    case SP_SHIP_DETAIL:
        v.push_back(pE(0.50f, 0.41f, 0.075f, 0.15f, 0, rgb(120, 228, 255)));
        v.push_back(pE(0.485f, 0.36f, 0.022f, 0.055f, 0, rgb(255, 255, 255)));
        v.push_back(pC(0.16f, 0.83f, 0.34f, 0.70f, 0.018f, rgb(255, 255, 255, 200)));
        v.push_back(pC(0.84f, 0.83f, 0.66f, 0.70f, 0.018f, rgb(255, 255, 255, 200)));
        v.push_back(pC(0.50f, 0.58f, 0.50f, 0.78f, 0.014f, rgb(255, 255, 255, 120)));
        break;

    case SP_NORMAL_BODY:
        v.push_back(pC(0.28f, 0.70f, 0.19f, 0.92f, 0.03f, G1));
        v.push_back(pC(0.72f, 0.70f, 0.81f, 0.92f, 0.03f, G1));
        v.push_back(pR(0.05f, 0.30f, 0.90f, 0.42f, 0.21f, 0, W));
        v.push_back(pE(0.50f, 0.34f, 0.27f, 0.25f, 0, rgb(236, 236, 248)));
        v.push_back(pR(0.11f, 0.56f, 0.78f, 0.12f, 0.06f, 0, G2));
        v.push_back(pC(0.50f, 0.12f, 0.50f, 0.20f, 0.02f, G1));
        v.push_back(pE(0.50f, 0.10f, 0.035f, 0.035f, 0, W));
        break;

    case SP_NORMAL_DETAIL:
        v.push_back(pE(0.50f, 0.36f, 0.115f, 0.115f, 0, rgb(255, 70, 90)));
        v.push_back(pE(0.47f, 0.33f, 0.03f, 0.03f, 0, WHITE));
        v.push_back(pE(0.26f, 0.62f, 0.03f, 0.03f, 0, rgb(255, 240, 150)));
        v.push_back(pE(0.50f, 0.63f, 0.03f, 0.03f, 0, rgb(255, 240, 150)));
        v.push_back(pE(0.74f, 0.62f, 0.03f, 0.03f, 0, rgb(255, 240, 150)));
        break;

    case SP_FAST_BODY:   // dart pointing down
        v.push_back(pT(0.50f, 0.98f, 0.07f, 0.08f, 0.93f, 0.08f, W));
        v.push_back(pT(0.50f, 0.76f, 0.29f, 0.22f, 0.71f, 0.22f, G2));
        v.push_back(pT(0.07f, 0.08f, 0.00f, 0.34f, 0.30f, 0.20f, G1));
        v.push_back(pT(0.93f, 0.08f, 1.00f, 0.34f, 0.70f, 0.20f, G1));
        v.push_back(pC(0.50f, 0.20f, 0.50f, 0.60f, 0.02f, G3));
        break;

    case SP_FAST_DETAIL:
        v.push_back(pE(0.27f, 0.17f, 0.065f, 0.065f, 0, rgb(255, 225, 90)));
        v.push_back(pE(0.73f, 0.17f, 0.065f, 0.065f, 0, rgb(255, 225, 90)));
        v.push_back(pE(0.50f, 0.38f, 0.05f, 0.09f, 0, WHITE));
        break;

    case SP_TANK_BODY:
        v.push_back(pE(0.50f, 0.50f, 0.47f, 0.43f, 0, W));
        v.push_back(pE(0.50f, 0.50f, 0.36f, 0.32f, 0.06f, G2));
        v.push_back(pC(0.50f, 0.08f, 0.50f, 0.24f, 0.05f, G1));
        v.push_back(pC(0.50f, 0.76f, 0.50f, 0.92f, 0.05f, G1));
        v.push_back(pC(0.05f, 0.50f, 0.18f, 0.50f, 0.05f, G1));
        v.push_back(pC(0.82f, 0.50f, 0.95f, 0.50f, 0.05f, G1));
        v.push_back(pC(0.20f, 0.24f, 0.30f, 0.32f, 0.04f, G2));
        v.push_back(pC(0.80f, 0.24f, 0.70f, 0.32f, 0.04f, G2));
        break;

    case SP_TANK_DETAIL:
        v.push_back(pR(0.30f, 0.44f, 0.40f, 0.12f, 0.06f, 0, rgb(255, 150, 40)));
        v.push_back(pR(0.34f, 0.47f, 0.32f, 0.06f, 0.03f, 0, rgb(255, 235, 160)));
        v.push_back(pR(0.16f, 0.62f, 0.09f, 0.20f, 0.04f, 0, rgb(96, 96, 112)));
        v.push_back(pR(0.75f, 0.62f, 0.09f, 0.20f, 0.04f, 0, rgb(96, 96, 112)));
        break;

    case SP_SPECIAL_BODY:
        v.push_back(pD(0.50f, 0.50f, 0.48f, 0.09f, G1));
        v.push_back(pD(0.50f, 0.50f, 0.09f, 0.48f, G1));
        v.push_back(pD(0.50f, 0.50f, 0.33f, 0.45f, W));
        v.push_back(pD(0.50f, 0.50f, 0.20f, 0.30f, G2));
        break;

    case SP_SPECIAL_DETAIL:
        v.push_back(pE(0.50f, 0.50f, 0.24f, 0.24f, 0.03f, rgb(255, 215, 90)));
        v.push_back(pE(0.50f, 0.50f, 0.08f, 0.08f, 0, WHITE));
        break;

    case SP_ZIG_BODY:   // wasp
        v.push_back(pT(0.34f, 0.40f, 0.01f, 0.14f, 0.32f, 0.66f, G1));
        v.push_back(pT(0.66f, 0.40f, 0.99f, 0.14f, 0.68f, 0.66f, G1));
        v.push_back(pT(0.34f, 0.48f, 0.05f, 0.42f, 0.34f, 0.70f, G2));
        v.push_back(pT(0.66f, 0.48f, 0.95f, 0.42f, 0.66f, 0.70f, G2));
        v.push_back(pE(0.50f, 0.50f, 0.19f, 0.31f, 0, W));
        v.push_back(pT(0.42f, 0.78f, 0.58f, 0.78f, 0.50f, 0.99f, G2));
        v.push_back(pC(0.33f, 0.52f, 0.67f, 0.52f, 0.025f, G2));
        v.push_back(pC(0.34f, 0.64f, 0.66f, 0.64f, 0.025f, G2));
        break;

    case SP_ZIG_DETAIL:
        v.push_back(pE(0.42f, 0.34f, 0.05f, 0.06f, 0, rgb(210, 255, 90)));
        v.push_back(pE(0.58f, 0.34f, 0.05f, 0.06f, 0, rgb(210, 255, 90)));
        v.push_back(pC(0.40f, 0.20f, 0.36f, 0.08f, 0.012f, rgb(255, 255, 255, 200)));
        v.push_back(pC(0.60f, 0.20f, 0.64f, 0.08f, 0.012f, rgb(255, 255, 255, 200)));
        break;

    case SP_MINE_BODY:   // spiked mine
        for (int k = 0; k < 8; ++k) {
            float a = k * 3.14159265f / 4.0f;
            v.push_back(pC(0.5f + std::cos(a) * 0.26f, 0.5f + std::sin(a) * 0.26f,
                           0.5f + std::cos(a) * 0.46f, 0.5f + std::sin(a) * 0.46f, 0.045f, G1));
        }
        v.push_back(pE(0.50f, 0.50f, 0.31f, 0.31f, 0, W));
        v.push_back(pE(0.50f, 0.50f, 0.24f, 0.24f, 0.05f, G2));
        break;

    case SP_MINE_DETAIL:
        v.push_back(pE(0.50f, 0.50f, 0.11f, 0.11f, 0, rgb(255, 60, 60)));
        v.push_back(pE(0.47f, 0.47f, 0.03f, 0.03f, 0, WHITE));
        v.push_back(pE(0.50f, 0.50f, 0.17f, 0.17f, 0.02f, rgb(255, 190, 190, 200)));
        break;

    case SP_GHOST_BODY:
        v.push_back(pE(0.50f, 0.40f, 0.31f, 0.30f, 0, W));
        v.push_back(pR(0.19f, 0.40f, 0.62f, 0.40f, 0.03f, 0, W));
        v.push_back(pE(0.28f, 0.80f, 0.095f, 0.11f, 0, W));
        v.push_back(pE(0.50f, 0.82f, 0.095f, 0.11f, 0, W));
        v.push_back(pE(0.72f, 0.80f, 0.095f, 0.11f, 0, W));
        v.push_back(pE(0.50f, 0.40f, 0.30f, 0.29f, 0.03f, G1));
        break;

    case SP_GHOST_DETAIL:
        v.push_back(pE(0.40f, 0.42f, 0.055f, 0.08f, 0, rgb(30, 20, 60)));
        v.push_back(pE(0.60f, 0.42f, 0.055f, 0.08f, 0, rgb(30, 20, 60)));
        v.push_back(pE(0.50f, 0.62f, 0.05f, 0.065f, 0, rgb(30, 20, 60)));
        break;

    // ---- GUNSHIP: wide hull with two cannons pointing down ----
    case SP_GUN_BODY:
        v.push_back(pT(0.05f, 0.24f, 0.30f, 0.52f, 0.05f, 0.60f, G1));
        v.push_back(pT(0.95f, 0.24f, 0.70f, 0.52f, 0.95f, 0.60f, G1));
        v.push_back(pR(0.14f, 0.26f, 0.72f, 0.32f, 0.10f, 0, W));
        v.push_back(pE(0.50f, 0.30f, 0.20f, 0.18f, 0, W));
        v.push_back(pC(0.22f, 0.52f, 0.22f, 0.93f, 0.055f, G1));
        v.push_back(pC(0.78f, 0.52f, 0.78f, 0.93f, 0.055f, G1));
        v.push_back(pC(0.22f, 0.80f, 0.22f, 0.93f, 0.075f, W));
        v.push_back(pC(0.78f, 0.80f, 0.78f, 0.93f, 0.075f, W));
        v.push_back(pR(0.14f, 0.26f, 0.72f, 0.32f, 0.10f, 0.025f, G1));
        break;

    case SP_GUN_DETAIL:
        v.push_back(pE(0.50f, 0.32f, 0.10f, 0.07f, 0, rgb(30, 50, 80)));
        v.push_back(pE(0.28f, 0.42f, 0.04f, 0.04f, 0, rgb(255, 70, 70)));
        v.push_back(pE(0.72f, 0.42f, 0.04f, 0.04f, 0, rgb(255, 70, 70)));
        v.push_back(pE(0.22f, 0.94f, 0.045f, 0.03f, 0, rgb(255, 90, 90)));
        v.push_back(pE(0.78f, 0.94f, 0.045f, 0.03f, 0, rgb(255, 90, 90)));
        v.push_back(pC(0.30f, 0.52f, 0.70f, 0.52f, 0.012f, rgb(255, 255, 255, 140)));
        break;

    // ---- SPLITTER: two lobes joined by a glowing seam ----
    case SP_SPLIT_BODY:
        v.push_back(pE(0.34f, 0.50f, 0.28f, 0.36f, 0, W));
        v.push_back(pE(0.66f, 0.50f, 0.28f, 0.36f, 0, W));
        v.push_back(pE(0.34f, 0.50f, 0.27f, 0.35f, 0.03f, G1));
        v.push_back(pE(0.66f, 0.50f, 0.27f, 0.35f, 0.03f, G1));
        v.push_back(pC(0.50f, 0.16f, 0.50f, 0.84f, 0.02f, G1));
        break;

    case SP_SPLIT_DETAIL:
        v.push_back(pC(0.50f, 0.20f, 0.50f, 0.80f, 0.014f, rgb(255, 255, 255, 220)));
        v.push_back(pE(0.34f, 0.46f, 0.045f, 0.06f, 0, rgb(20, 60, 70)));
        v.push_back(pE(0.66f, 0.46f, 0.045f, 0.06f, 0, rgb(20, 60, 70)));
        v.push_back(pE(0.50f, 0.50f, 0.05f, 0.05f, 0, WHITE));
        break;

    // ---- DRONE: tiny round scout from a splitter ----
    case SP_DRONE_BODY:
        v.push_back(pC(0.06f, 0.50f, 0.26f, 0.50f, 0.07f, G1));
        v.push_back(pC(0.94f, 0.50f, 0.74f, 0.50f, 0.07f, G1));
        v.push_back(pE(0.50f, 0.50f, 0.30f, 0.30f, 0, W));
        v.push_back(pE(0.50f, 0.50f, 0.29f, 0.29f, 0.04f, G1));
        break;

    case SP_DRONE_DETAIL:
        v.push_back(pE(0.50f, 0.50f, 0.12f, 0.12f, 0, rgb(255, 60, 60)));
        v.push_back(pE(0.47f, 0.47f, 0.035f, 0.035f, 0, WHITE));
        break;

    // ---- RAMMER: arrowhead diving at the ship ----
    case SP_RAM_BODY:
        v.push_back(pT(0.10f, 0.10f, 0.90f, 0.10f, 0.50f, 0.97f, W));
        v.push_back(pT(0.10f, 0.10f, 0.00f, 0.40f, 0.30f, 0.34f, G1));
        v.push_back(pT(0.90f, 0.10f, 1.00f, 0.40f, 0.70f, 0.34f, G1));
        v.push_back(pC(0.50f, 0.18f, 0.50f, 0.80f, 0.025f, G1));
        v.push_back(pT(0.10f, 0.10f, 0.90f, 0.10f, 0.50f, 0.97f, G1));
        v.push_back(pT(0.16f, 0.13f, 0.84f, 0.13f, 0.50f, 0.90f, W));
        break;

    case SP_RAM_DETAIL:
        v.push_back(pR(0.34f, 0.30f, 0.32f, 0.07f, 0.03f, 0, rgb(255, 60, 160)));
        v.push_back(pE(0.50f, 0.07f, 0.16f, 0.07f, 0, rgb(255, 180, 60)));
        v.push_back(pE(0.50f, 0.06f, 0.09f, 0.04f, 0, WHITE));
        break;

    // ---- BLINKER: a star inside a ring that flickers between places ----
    case SP_BLINK_BODY:
        v.push_back(pE(0.50f, 0.50f, 0.37f, 0.37f, 0.035f, G1));
        v.push_back(pT(0.50f, 0.06f, 0.62f, 0.50f, 0.38f, 0.50f, W));
        v.push_back(pT(0.50f, 0.94f, 0.62f, 0.50f, 0.38f, 0.50f, W));
        v.push_back(pT(0.06f, 0.50f, 0.50f, 0.38f, 0.50f, 0.62f, W));
        v.push_back(pT(0.94f, 0.50f, 0.50f, 0.38f, 0.50f, 0.62f, W));
        v.push_back(pE(0.50f, 0.50f, 0.17f, 0.17f, 0, W));
        v.push_back(pE(0.50f, 0.50f, 0.16f, 0.16f, 0.03f, G1));
        break;

    case SP_BLINK_DETAIL:
        v.push_back(pE(0.50f, 0.50f, 0.09f, 0.09f, 0, rgb(140, 70, 255)));
        v.push_back(pE(0.47f, 0.47f, 0.03f, 0.03f, 0, WHITE));
        break;

    case SP_BOLT:
        v.push_back(pC(0.50f, 0.10f, 0.50f, 0.90f, 0.30f, rgb(255, 255, 255, 110)));
        v.push_back(pC(0.50f, 0.14f, 0.50f, 0.86f, 0.13f, WHITE));
        break;

    case SP_RETICLE:
        for (int sx = 0; sx < 2; ++sx) {
            for (int sy = 0; sy < 2; ++sy) {
                float x = sx ? 0.92f : 0.08f;
                float y = sy ? 0.92f : 0.08f;
                float dx = sx ? -0.22f : 0.22f;
                float dy = sy ? -0.22f : 0.22f;
                v.push_back(pC(x, y, x + dx, y, 0.032f, W));
                v.push_back(pC(x, y, x, y + dy, 0.032f, W));
            }
        }
        break;

    case SP_RING:
        v.push_back(pE(0.50f, 0.50f, 0.47f, 0.47f, 0.07f, W));
        break;

    case SP_HEART:
        v.push_back(pE(0.30f, 0.36f, 0.23f, 0.23f, 0, W));
        v.push_back(pE(0.70f, 0.36f, 0.23f, 0.23f, 0, W));
        v.push_back(pT(0.08f, 0.44f, 0.92f, 0.44f, 0.50f, 0.92f, W));
        break;

    case SP_CLOCK:
        v.push_back(pE(0.50f, 0.52f, 0.40f, 0.40f, 0.10f, W));
        v.push_back(pC(0.50f, 0.52f, 0.50f, 0.30f, 0.045f, W));
        v.push_back(pC(0.50f, 0.52f, 0.66f, 0.60f, 0.045f, W));
        v.push_back(pR(0.42f, 0.04f, 0.16f, 0.09f, 0.03f, 0, W));
        break;
    }

    return v;
}

static SDL_Texture* rasterize(const std::vector<Prim>& prims, int size, bool additive) {
    SDL_Surface* surf = SDL_CreateSurface(size, size, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return nullptr;

    for (int py = 0; py < size; ++py) {
        Uint8* row = static_cast<Uint8*>(surf->pixels) + py * surf->pitch;

        for (int px = 0; px < size; ++px) {
            float x = (px + 0.5f) / size;
            float y = (py + 0.5f) / size;

            float R = 0, G = 0, B = 0, A = 0;   // premultiplied

            for (const Prim& p : prims) {
                float cov = clamp01(0.5f - primDistance(p, x, y) * size);
                if (cov <= 0.0f) continue;

                float a = cov * (p.col.a / 255.0f);
                R = (p.col.r / 255.0f) * a + R * (1.0f - a);
                G = (p.col.g / 255.0f) * a + G * (1.0f - a);
                B = (p.col.b / 255.0f) * a + B * (1.0f - a);
                A = a + A * (1.0f - a);
            }

            Uint8* o = row + px * 4;

            if (A > 0.0001f) {
                o[0] = static_cast<Uint8>(std::lround(clamp01(R / A) * 255.0f));
                o[1] = static_cast<Uint8>(std::lround(clamp01(G / A) * 255.0f));
                o[2] = static_cast<Uint8>(std::lround(clamp01(B / A) * 255.0f));
                o[3] = static_cast<Uint8>(std::lround(clamp01(A) * 255.0f));
            } else {
                o[0] = o[1] = o[2] = o[3] = 0;
            }
        }
    }

    SDL_Texture* tex = SDL_CreateTextureFromSurface(g_rd, surf);
    SDL_DestroySurface(surf);
    if (tex) SDL_SetTextureBlendMode(tex, additive ? SDL_BLENDMODE_ADD : SDL_BLENDMODE_BLEND);
    return tex;
}

static SDL_Texture* g_sprite[SP_COUNT] = {};
static SDL_Texture* g_glow = nullptr;

static SDL_Texture* makeGlow() {
    const int s = 64;
    SDL_Surface* surf = SDL_CreateSurface(s, s, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return nullptr;

    for (int py = 0; py < s; ++py) {
        Uint8* row = static_cast<Uint8*>(surf->pixels) + py * surf->pitch;
        for (int px = 0; px < s; ++px) {
            float dx = (px + 0.5f - s / 2.0f) / (s / 2.0f);
            float dy = (py + 0.5f - s / 2.0f) / (s / 2.0f);
            float d = clamp01(std::sqrt(dx * dx + dy * dy));
            float a = (1.0f - d);
            a = a * a;
            Uint8* p = row + px * 4;
            p[0] = p[1] = p[2] = 255;
            p[3] = static_cast<Uint8>(std::lround(a * 255.0f));
        }
    }

    SDL_Texture* t = SDL_CreateTextureFromSurface(g_rd, surf);
    SDL_DestroySurface(surf);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_ADD);
    return t;
}

static void freeAssets() {
    for (SDL_Texture*& t : g_sprite) {
        if (t) SDL_DestroyTexture(t);
        t = nullptr;
    }

    if (g_glow) SDL_DestroyTexture(g_glow);
    g_glow = nullptr;
}

// All art is generated here, once (also after a GPU context loss).
static void bakeAssets() {
    freeAssets();

    for (int i = 0; i < SP_COUNT; ++i) {
        bool additive = (i == SP_BOLT || i == SP_RING);
        int size = (i == SP_RING) ? 128 : (i == SP_TANK_BODY || i == SP_TANK_DETAIL) ? 192 : 160;
        g_sprite[i] = rasterize(buildSprite(i), size, additive);
    }

    g_glow = makeGlow();
}

// =====================================================================
//  VIEW  (world = 720 units tall, width follows the screen aspect)
// =====================================================================

struct View {
    float S = 1.0f;         // pixels per unit
    int W = 0, H = 0;
    float ww = 1280.0f;     // world width in units
    float yOff = 0.0f;                    // vertical centering on tall/portrait displays
    float shakeX = 0.0f, shakeY = 0.0f;   // pixels, world layer only
};

static View V;

static const float WORLD_H = 720.0f;

static int PS(float u) { return static_cast<int>(std::lround(u * V.S)); }
static int UX(float x) { return PS(x); }
static int UY(float y) { return PS(y) + static_cast<int>(V.yOff + g_uiOffY); }
static int WX(float x) { return PS(x) + static_cast<int>(V.shakeX); }
static int WY(float y) { return PS(y) + static_cast<int>(V.yOff + V.shakeY); }

static SDL_Rect URect(float x, float y, float w, float h) {
    return SDL_Rect{UX(x), UY(y), PS(w), PS(h)};
}

static void drawSprite(int id, float cx, float cy, float wU, float hU, Color tint,
                       float alpha, float angleDeg, bool world = true) {
    SDL_Texture* t = g_sprite[id];
    if (!t) return;

    SDL_SetTextureColorMod(t, tint.r, tint.g, tint.b);
    SDL_SetTextureAlphaMod(t, static_cast<Uint8>(std::lround(tint.a * clamp01(alpha) * g_uiAlpha)));

    int px = world ? WX(cx) : UX(cx);
    int py = world ? WY(cy) : UY(cy);

    SDL_Rect dst{px - PS(wU) / 2, py - PS(hU) / 2, PS(wU), PS(hU)};

    if (angleDeg == 0.0f) blit(t, nullptr, dst);
    else {
        const SDL_FRect fd = toF(dst);
        SDL_RenderTextureRotated(g_rd, t, nullptr, &fd, static_cast<double>(angleDeg), nullptr, SDL_FLIP_NONE);
    }
}

static void drawGlow(float cx, float cy, float radiusU, Color c, float intensity, bool world = true) {
    if (!g_glow || intensity <= 0.0f) return;

    SDL_SetTextureColorMod(g_glow, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(g_glow, static_cast<Uint8>(std::lround(clamp01(intensity) * 255.0f * g_uiAlpha)));

    int r = std::max(1, PS(radiusU));
    int px = world ? WX(cx) : UX(cx);
    int py = world ? WY(cy) : UY(cy);

    SDL_Rect dst{px - r, py - r, r * 2, r * 2};
    blit(g_glow, nullptr, dst);
}

// =====================================================================
//  TEXT  (one glyph atlas per font -> zero per-frame texture creation)
// =====================================================================

enum FontSlot {
    F_TITLE, F_H1, F_HUD, F_HUDS, F_LABEL, F_WORD, F_INPUT, F_BTN, F_BODY, F_SMALL, F_POP, F_BIG,
    F_COUNT
};

struct FontDef {
    int base;
    int style;
};

static const FontDef FONT_DEFS[F_COUNT] = {
    {76, TTF_STYLE_BOLD},   // F_TITLE
    {40, TTF_STYLE_BOLD},   // F_H1
    {36, TTF_STYLE_BOLD},   // F_HUD
    {26, TTF_STYLE_BOLD},   // F_HUDS
    {15, 0},                // F_LABEL
    {30, TTF_STYLE_BOLD},   // F_WORD
    {44, TTF_STYLE_BOLD},   // F_INPUT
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
    bool builtBig = false;

    void build(float scale, bool includeBig = true) {
        clear();
        builtScale = scale;
        builtBig = includeBig;

        for (int i = 0; i < F_COUNT; ++i) {
            if (i == F_BIG && !includeBig) continue;
            int size = std::max(8, static_cast<int>(std::lround(FONT_DEFS[i].base * scale)));
            TTF_Font* font = loadFont(size);
            if (!font) continue;

            TTF_SetFontStyle(font, FONT_DEFS[i].style);
            buildAtlas(fa_[i], font);
            TTF_CloseFont(font);
        }
    }

    void ensureBig() {
        if (builtBig || builtScale <= 0.0f) return;
        if (fa_[F_BIG].tex) {
            SDL_DestroyTexture(fa_[F_BIG].tex);
            fa_[F_BIG] = FontAtlas{};
        }
        int size = std::max(8, static_cast<int>(std::lround(FONT_DEFS[F_BIG].base * builtScale)));
        TTF_Font* font = loadFont(size);
        if (font) {
            TTF_SetFontStyle(font, FONT_DEFS[F_BIG].style);
            buildAtlas(fa_[F_BIG], font);
            TTF_CloseFont(font);
        }
        builtBig = true;
    }

    void clear() {
        for (FontAtlas& a : fa_) {
            if (a.tex) SDL_DestroyTexture(a.tex);
            a = FontAtlas{};
        }
        builtBig = false;
    }

    void drop() {
        for (FontAtlas& a : fa_) a = FontAtlas{};
        builtBig = false;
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

    // Advance up to (not including) character index n - handy for carets.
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

    void draw(FontSlot f, const char* s, int x, int y, Color c, int spacing = 0) const {
        for (const char* p = s; *p; ++p) x += drawChar(f, *p, x, y, c) + spacing;
    }

private:
    FontAtlas fa_[F_COUNT];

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
//  THEMES + BACKGROUND
// =====================================================================

struct Theme {
    const char* name;
    Color bgTop, bgBot, primary, secondary;
    Color enemy[12];
};

static const Theme THEMES[1] = {
    {"NEON",   {4, 6, 22, 255},   {14, 10, 46, 255}, {0, 255, 170, 255}, {0, 210, 255, 255},
     {{130, 150, 255, 255}, {255, 214, 10, 255}, {255, 110, 60, 255}, {210, 120, 255, 255},
      {120, 255, 120, 255}, {255, 80, 110, 255}, {170, 200, 255, 255},
      {235, 70, 70, 255}, {60, 230, 220, 255}, {200, 255, 90, 255}, {255, 70, 200, 255}, {235, 240, 255, 255}}}
};

struct Settings {
    bool sound = true;
    int startLevel = 1;
    bool autoIncrease = true;
};

static const int MAX_START_LEVEL = 10;

static Settings g_set;
static std::atomic<bool> g_soundOn{true};
static SDL_Texture* g_bg = nullptr;
static int g_bgW = 0, g_bgH = 0;

// Static background (gradient + nebulae + vignette) baked once at half resolution.
// Create every corner texture we can need up-front (no first-use hitch later).
static void prewarmRound() {
    for (int r = 1; r <= std::min(80, PS(42.0f)); ++r) roundTexture(r);
}

static void bakeBackground() {
    if (g_bg) SDL_DestroyTexture(g_bg);
    g_bg = nullptr;
    g_bgW = g_bgH = 0;

    int bw = std::max(64, V.W / 2);
    int bh = std::max(64, V.H / 2);

    SDL_Surface* surf = SDL_CreateSurface(bw, bh, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return;

    const Theme& T = THEMES[0];

    struct Blob { float x, y, r, k; Color c; };
    const Blob blobs[3] = {
        {0.18f, 0.32f, 0.62f, 0.20f, T.primary},
        {0.84f, 0.70f, 0.66f, 0.17f, T.secondary},
        {0.56f, 0.06f, 0.50f, 0.10f, mix(T.primary, T.secondary, 0.5f)}
    };

    for (int y = 0; y < bh; ++y) {
        Uint8* row = static_cast<Uint8*>(surf->pixels) + y * surf->pitch;
        float ty = static_cast<float>(y) / bh;
        Color base = mix(T.bgTop, T.bgBot, ty);

        for (int x = 0; x < bw; ++x) {
            float r = base.r, g = base.g, b = base.b;

            for (const Blob& bl : blobs) {
                float dx = (x - bl.x * bw) / bh;
                float dy = (y - bl.y * bh) / bh;
                float d2 = (dx * dx + dy * dy) / (bl.r * bl.r);

                if (d2 < 5.0f) {
                    float k = bl.k * std::exp(-d2 * 2.2f);
                    r += bl.c.r * k;
                    g += bl.c.g * k;
                    b += bl.c.b * k;
                }
            }

            // vignette
            float nx = (static_cast<float>(x) / bw - 0.5f) * 2.0f;
            float ny = (ty - 0.5f) * 2.0f;
            float vig = 1.0f - 0.28f * clamp01((nx * nx * 0.55f + ny * ny * 0.75f) - 0.15f);

            Uint8* o = row + x * 4;
            o[0] = static_cast<Uint8>(clampf(r * vig, 0.0f, 255.0f));
            o[1] = static_cast<Uint8>(clampf(g * vig, 0.0f, 255.0f));
            o[2] = static_cast<Uint8>(clampf(b * vig, 0.0f, 255.0f));
            o[3] = 255;
        }
    }

    g_bg = SDL_CreateTextureFromSurface(g_rd, surf);
    SDL_DestroySurface(surf);
    if (g_bg) { g_bgW = V.W; g_bgH = V.H; }
}

// =====================================================================
//  SAVE DATA
// =====================================================================

enum Mode { MODE_CLASSIC, MODE_COUNT };

struct Stats {
    int gamesPlayed = 0;
    int wordsTyped = 0;
    int charsTyped = 0;
    int totalCorrect = 0;
    int totalWrong = 0;
    int bestWpm = 0;
    int highScore[MODE_COUNT] = {0};
    int highCombo = 0;
    int enemiesDestroyed = 0;
    int highLevel = 1;
};

static Stats g_stats;
static std::string g_savePath;

static void loadSave() {
    char* pref = SDL_GetPrefPath("TypingMaestro", "TypingSpace");
    if (!pref) return;

    g_savePath = std::string(pref) + "typing_space.txt";
    SDL_free(pref);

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
        if (std::sscanf(line.c_str(), "%63s %d", key, &val) != 2) continue;

        std::string k = key;
        if (k == "sound") { g_set.sound = val != 0; g_soundOn.store(g_set.sound, std::memory_order_relaxed); }
        else if (k == "startlevel") g_set.startLevel = std::max(1, std::min(MAX_START_LEVEL, val));
        else if (k == "autoinc") g_set.autoIncrease = val != 0;
        else if (k == "games") g_stats.gamesPlayed = std::max(0, val);
        else if (k == "words") g_stats.wordsTyped = std::max(0, val);
        else if (k == "chars") g_stats.charsTyped = std::max(0, val);
        else if (k == "correct") g_stats.totalCorrect = std::max(0, val);
        else if (k == "wrong") g_stats.totalWrong = std::max(0, val);
        else if (k == "bestwpm") g_stats.bestWpm = std::max(0, val);
        else if (k == "score0") g_stats.highScore[0] = std::max(0, val);
        else if (k == "combo") g_stats.highCombo = std::max(0, val);
        else if (k == "destroyed") g_stats.enemiesDestroyed = std::max(0, val);
        else if (k == "level") g_stats.highLevel = std::max(1, val);
    }
}

static void writeSave() {
    if (g_savePath.empty()) return;

    char out[1024];
    std::snprintf(out, sizeof(out),
        "sound %d\nstartlevel %d\nautoinc %d\ngames %d\nwords %d\nchars %d\ncorrect %d\nwrong %d\n"
        "bestwpm %d\nscore0 %d\ncombo %d\ndestroyed %d\nlevel %d\n",
        g_set.sound ? 1 : 0, g_set.startLevel, g_set.autoIncrease ? 1 : 0,
        g_stats.gamesPlayed, g_stats.wordsTyped, g_stats.charsTyped,
        g_stats.totalCorrect, g_stats.totalWrong, g_stats.bestWpm,
        g_stats.highScore[0],
        g_stats.highCombo, g_stats.enemiesDestroyed, g_stats.highLevel);

    SDL_SaveFile(g_savePath.c_str(), out, std::strlen(out));
}

// =====================================================================
//  SOUND  (small synthesizer, no audio files)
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

static void sfxTick(int idx = 0) {
    float f = pentaHz(523.25f, idx % 12);
    tone(6, f, f, 0.12f, 0.10f);
    tone(2, 4500, 2400, 0.02f, 0.03f);
}
static void sfxWrong() {
    tone(4, 180, 85, 0.15f, 0.15f);
    tone(1, 105, 70, 0.20f, 0.07f);
}
// Laser pitch depends on the enemy type being shot (0 scout .. 6 ghost).
static void sfxLaser(int type = 0) {
    static const float pitch[7] = {1.0f, 1.35f, 0.7f, 1.6f, 1.2f, 0.85f, 1.1f};
    float k = pitch[(type >= 0 && type < 7) ? type : 0];
    tone(4, 1700 * k, 220 * k, 0.17f, 0.07f);
    tone(0, 1000 * k, 180 * k, 0.20f, 0.10f);
    tone(2, 7000, 3000, 0.04f, 0.04f);
}

// Every enemy type has its own explosion sound.
static void sfxExplodeType(int type) {
    switch (type) {
    case 1:   // dart: quick electric zap
        tone(4, 2600, 400, 0.12f, 0.10f);
        tone(5, 3200, 3200, 0.14f, 0.05f);
        tone(2, 6500, 5000, 0.09f, 0.09f);
        break;
    case 2:   // bulwark: long deep rumble + secondary blasts
        tone(7, 140, 26, 0.95f, 0.36f);
        tone(2, 500, 90, 0.9f, 0.30f);
        tone(2, 700, 140, 0.35f, 0.22f, 0.16f);
        tone(2, 600, 120, 0.35f, 0.20f, 0.32f);
        break;
    case 3:   // crystal: glassy chime
        tone(5, 1318.5f, 1318.5f, 0.55f, 0.10f);
        tone(5, 1760.0f, 1760.0f, 0.55f, 0.10f, 0.07f);
        tone(5, 2093.0f, 2093.0f, 0.6f, 0.09f, 0.14f);
        tone(5, 2637.0f, 2637.0f, 0.7f, 0.08f, 0.22f);
        break;
    case 4:   // wasp: buzzing crackle
        tone(4, 600, 1600, 0.08f, 0.11f, 0.0f, 0.004f, 0.04f);
        tone(4, 1600, 300, 0.15f, 0.11f, 0.07f, 0.004f, 0.04f);
        tone(2, 5200, 3000, 0.20f, 0.11f);
        break;
    case 5:   // mine: heavy thump + shockwave whoomph
        tone(7, 130, 24, 0.7f, 0.40f);
        tone(2, 1200, 120, 0.6f, 0.30f);
        tone(2, 300, 60, 0.9f, 0.22f, 0.05f);
        break;
    case 6:   // ghost: airy descending whoosh
        tone(0, 1000, 160, 0.7f, 0.12f, 0.0f, 0.04f, 0.02f);
        tone(5, 1350, 540, 0.7f, 0.05f, 0.05f);
        tone(2, 1800, 300, 0.55f, 0.08f);
        break;
    case 7:   // gunship: heavy blast with secondary booms
        tone(7, 130, 24, 0.9f, 0.38f);
        tone(2, 700, 100, 0.8f, 0.30f);
        tone(2, 900, 150, 0.3f, 0.22f, 0.18f);
        tone(5, 220, 220, 0.8f, 0.06f, 0.1f);
        break;
    case 8:   // splitter: pop that splits in two
        tone(2, 2400, 400, 0.16f, 0.14f);
        tone(7, 180, 50, 0.3f, 0.2f);
        break;
    case 9:   // drone: tiny pop
        tone(2, 4000, 1200, 0.08f, 0.10f);
        tone(0, 900, 300, 0.1f, 0.06f);
        break;
    case 10:  // rammer: screech and crash
        tone(4, 1400, 200, 0.3f, 0.12f);
        tone(7, 150, 28, 0.6f, 0.30f);
        tone(2, 1600, 200, 0.4f, 0.22f);
        break;
    case 11:  // blinker: electric fizzle
        tone(0, 2400, 300, 0.25f, 0.10f);
        tone(5, 1760, 1760, 0.3f, 0.07f, 0.03f);
        tone(2, 6000, 2000, 0.14f, 0.08f);
        break;
    default:  // scout: classic boom
        tone(7, 150, 30, 0.55f, 0.28f);
        tone(2, 1500, 160, 0.5f, 0.24f);
        break;
    }
}

static void sfxArmor()   { tone(1, 320, 200, 0.10f, 0.16f); tone(5, 1400, 1400, 0.14f, 0.08f); tone(2, 2200, 1500, 0.06f, 0.08f); }
static void sfxNewType() { tone(5, 700, 700, 0.3f, 0.08f); tone(5, 1050, 1050, 0.4f, 0.08f, 0.09f); }
static void sfxDamage()  { tone(7, 120, 28, 0.5f, 0.34f); tone(2, 900, 100, 0.4f, 0.26f); tone(4, 200, 70, 0.3f, 0.12f); }
static void sfxCombo()   { static const float n[3] = {783.99f, 987.77f, 1174.7f}; for (int i = 0; i < 3; ++i) tone(6, n[i], n[i], 0.25f, 0.12f, i * 0.06f); }
static void sfxLevel()   { static const float n[5] = {523.25f, 659.25f, 783.99f, 1046.5f, 1318.5f}; for (int i = 0; i < 5; ++i) tone(5, n[i], n[i], 0.45f, 0.08f, i * 0.085f); }
static void sfxOver()    { tone(4, 330, 110, 1.0f, 0.15f); tone(7, 100, 28, 1.0f, 0.24f, 0.1f); tone(5, 196, 196, 1.2f, 0.06f, 0.2f); }
static void sfxUi()      { tone(0, 700, 980, 0.05f, 0.10f); tone(5, 1400, 1400, 0.10f, 0.03f, 0.01f); }
static void sfxGo()      { tone(0, 500, 1400, 0.3f, 0.12f, 0.0f, 0.02f); tone(5, 880, 880, 0.4f, 0.07f, 0.12f); }
static void sfxFever()   { static const float n[4] = {523.25f, 659.25f, 783.99f, 1046.5f}; for (int i = 0; i < 4; ++i) tone(5, n[i], n[i], 0.7f, 0.09f, i * 0.07f); tone(0, 200, 1400, 0.5f, 0.10f, 0.0f, 0.05f); tone(7, 130, 40, 0.3f, 0.2f); }
static void sfxFeverEnd(){ tone(0, 900, 200, 0.4f, 0.10f); }
static void sfxEnemyShot() { tone(4, 620, 160, 0.30f, 0.10f); tone(0, 1100, 260, 0.26f, 0.08f); tone(2, 3500, 800, 0.08f, 0.06f); }
static void sfxCharge()    { tone(0, 300, 1100, 0.55f, 0.07f, 0.0f, 0.2f); }
static void sfxBlink()     { tone(0, 2200, 500, 0.14f, 0.09f); tone(5, 1800, 1800, 0.18f, 0.05f, 0.04f); }
static void sfxSplit()     { tone(2, 2600, 500, 0.12f, 0.12f); tone(0, 400, 900, 0.14f, 0.09f); tone(0, 400, 700, 0.14f, 0.09f, 0.05f); }
static void sfxHover()   { tone(0, 1250, 1250, 0.025f, 0.035f); }

// =====================================================================
//  WORDS  (lowercase a-z only)
// =====================================================================




template <size_t N>
static constexpr int countOf(const char* const (&)[N]) { return static_cast<int>(N); }

static bool validWord(const char* w) {
    if (!*w) return false;
    for (; *w; ++w)
        if (*w < 'a' || *w > 'z') return false;
    return true;
}

// =====================================================================
//  GAME DATA
// =====================================================================

enum Screen { SC_MENU, SC_PLAY, SC_PAUSE, SC_OVER };
// 12 enemy types - each has its own look, movement, explosion and sound.
enum EnemyType { ET_NORMAL, ET_FAST, ET_TANK, ET_SPECIAL, ET_ZIGZAG, ET_MINE, ET_GHOST,
                 ET_GUNSHIP, ET_SPLITTER, ET_DRONE, ET_RAMMER, ET_BLINKER, ET_COUNT };

static const char*  ENEMY_NAMES[ET_COUNT]  = {"SCOUT", "DART", "BULWARK", "CRYSTAL", "WASP", "MINE", "GHOST", "GUNSHIP", "SPLITTER", "DRONE", "RAMMER", "BLINKER"};
static const float  ENEMY_SIZE[ET_COUNT]   = {82.0f, 64.0f, 124.0f, 90.0f, 76.0f, 84.0f, 88.0f, 118.0f, 100.0f, 54.0f, 72.0f, 80.0f};
static const float  ENEMY_SPEED[ET_COUNT]  = {36.0f, 68.0f, 22.0f, 44.0f, 46.0f, 26.0f, 40.0f, 30.0f, 30.0f, 56.0f, 30.0f, 34.0f};
static const float  ENEMY_SCORE[ET_COUNT]  = {1.0f, 1.5f, 2.5f, 5.0f, 1.6f, 1.8f, 2.0f, 3.0f, 2.2f, 0.8f, 2.4f, 2.4f};
static const int    ENEMY_XP[ET_COUNT]     = {10, 12, 30, 25, 14, 14, 16, 26, 20, 6, 18, 18};
static const int    ENEMY_UNLOCK[ET_COUNT] = {1, 1, 4, 2, 1, 2, 3, 5, 3, 99, 4, 6};      // first level it can appear (the drone only comes from a splitter)
static const float  ENEMY_WEIGHT[ET_COUNT] = {40.0f, 22.0f, 14.0f, 5.0f, 18.0f, 14.0f, 14.0f, 9.0f, 11.0f, 0.0f, 11.0f, 11.0f};

static const int SPRITE_BODY[ET_COUNT]   = {SP_NORMAL_BODY, SP_FAST_BODY, SP_TANK_BODY, SP_SPECIAL_BODY, SP_ZIG_BODY, SP_MINE_BODY, SP_GHOST_BODY,
                                         SP_GUN_BODY, SP_SPLIT_BODY, SP_DRONE_BODY, SP_RAM_BODY, SP_BLINK_BODY};
static const int SPRITE_DETAIL[ET_COUNT] = {SP_NORMAL_DETAIL, SP_FAST_DETAIL, SP_TANK_DETAIL, SP_SPECIAL_DETAIL, SP_ZIG_DETAIL, SP_MINE_DETAIL, SP_GHOST_DETAIL,
                                           SP_GUN_DETAIL, SP_SPLIT_DETAIL, SP_DRONE_DETAIL, SP_RAM_DETAIL, SP_BLINK_DETAIL};

static const float HUD_H = 56.0f;
static const float PAD = 40.0f;

static const int MAX_ENEMIES = 16;
static const int MAX_PROJ = 16;
static const int MAX_PART = 360;
static const int MAX_RINGS = 24;
static const int MAX_FLOAT = 24;
static const int MAX_DELAYED = 12;

struct Enemy {
    bool active = false;
    int type = ET_NORMAL;
    unsigned id = 0;
    float x = 0, y = 0, baseX = 0, speed = 0, size = 70;
    char word[16] = {0};
    int len = 0;
    int typed = 0;
    int health = 1, maxHealth = 1;
    bool selected = false, doomed = false;
    float age = 0, hitFlash = 0, dying = -1.0f, phase = 0, wobble = 0, freq = 2.2f;
    float aux = 0;     // type specific timer / speed (gunship shot timer, blinker timer, drone drift)
    int state = 0;     // gunship: 0 arriving, 1 hovering
};

// plasma shots fired by gunships
struct EnemyShot {
    bool active = false;
    float x = 0, y = 0, vx = 0, vy = 0;
    unsigned ownerId = 0;
};

struct Projectile {
    bool active = false;
    float x = 0, y = 0;
    int target = -1;
    unsigned targetId = 0;
    float trailX[7] = {}, trailY[7] = {};
    int trailN = 0;
    float angle = 0;
};

struct Particle {
    bool active = false;
    float x = 0, y = 0, vx = 0, vy = 0, life = 0, maxLife = 1, size = 10;
    float ay = 0, jit = 0, drag = 1.6f;   // gravity, random jitter (electric), air drag
    Color col = {255, 255, 255, 255};
};

// Delayed secondary explosions (bulwark chain blasts)
struct Delayed {
    bool active = false;
    float t = 0, x = 0, y = 0, size = 40;
    Color col = {255, 160, 60, 255};
};

struct Ring {
    bool active = false;
    float x = 0, y = 0, t = 0, dur = 0.5f, maxR = 100;
    Color col = {255, 255, 255, 255};
};

struct Floater {
    bool active = false;
    float x = 0, y = 0, t = 0, dur = 1.0f;
    char text[24] = {0};
    Color col = {255, 255, 255, 255};
    bool big = false;
};

struct Star {
    float x, y, z, tw;
};

struct ShootingStar {
    bool active = false;
    float x = 0, y = 0, vx = 0, vy = 0, life = 0;
};

struct Game {
    Mode mode = MODE_CLASSIC;
    bool timeUp = false;   // unused (kept for the result screen)
    bool committed = false;
    bool newBest = false;

    Enemy en[MAX_ENEMIES];
    Projectile pr[MAX_PROJ];
    Particle pa[MAX_PART];
    Ring rg[MAX_RINGS];
    Floater fl[MAX_FLOAT];
    Delayed dl[MAX_DELAYED];

    int xp = 0;
    float xpShown = 0;
    unsigned typeSeen = 0;
    int lastType = -1;
    int levelUnlock = -1;

    int score = 0, combo = 0, maxCombo = 0, hp = 3, maxHp = 3, level = 1, killed = 0, wordsDone = 0;
    float scoreShown = 0.0f, scorePulse = 0.0f, sparkT = 0.0f;
    EnemyShot es[6];
    bool fever = false;
    float overAt = 0.0f;
    int correct = 0, wrong = 0;
    int wpmPeak = 0, wpmSamples = 0;
    float wpmSum = 0, wpmT = 0;

    float typeTime = 0, timeLeft = 90.0f, spawnTimer = 1.0f, intro = 1.7f;
    bool started = false;
    int target = -1;
    unsigned nextId = 1;

    float shake = 0, dmgFlash = 0, errFlash = 0, comboPop = 0, levelBanner = 0, levelFlash = 0;
    float shipHit = 0, shipAngle = 0, shipBob = 0, muzzle = 0, trailT = 0, danger = 0;
    int shipAim = -1;

    float shipY = WORLD_H - 84.0f;

    int finalWpm = 0, avgWpm = 0;
};

static Game G;
static Screen g_screen = SC_MENU;
static Star g_stars[110];
static ShootingStar g_shoot;
static float g_bgTime = 0.0f;

static bool fxLow() { return false; }   // effects are always at full quality

static float shipX() { return V.ww * 0.5f; }

// =====================================================================
//  GAME LOGIC
// =====================================================================

static int currentWpm() {
    float t = std::max(G.typeTime, 3.0f);
    return static_cast<int>(G.correct / 5.0f / (t / 60.0f));
}

static int currentAcc() {
    int total = G.correct + G.wrong;
    return total == 0 ? 100 : static_cast<int>(std::lround(G.correct * 100.0 / total));
}

// ---- Level progression -------------------------------------------------
// Levels are earned with XP (every kill gives XP based on the enemy, more with
// a combo). Each level needs a bit more XP than the last. Difficulty follows a
// smooth curve (no sudden jumps) and also creeps up a little inside a level.

static int xpNeed(int level) { return 70 + (level - 1) * 24; }

static float levelProgress() { return clamp01(G.xp / static_cast<float>(xpNeed(G.level))); }

static float speedScale() {
    float s = 1.0f + 1.1f * (1.0f - std::exp(-(G.level - 1) / 8.0f));
    s *= 1.0f + 0.05f * levelProgress();
    return s;
}

static float spawnInterval() {
    float base = 0.9f + 1.6f * std::exp(-(G.level - 1) / 7.0f);
    return base;
}

static int maxOnScreen() {
    return std::min(3 + (G.level - 1) / 2, 9);
}

static bool wordInUse(const char* w) {
    for (const Enemy& e : G.en)
        if (e.active && std::strcmp(e.word, w) == 0) return true;
    return false;
}

static bool firstLetterInUse(char c) {
    for (const Enemy& e : G.en)
        if (e.active && !e.doomed && e.dying < 0 && e.typed == 0 && e.word[0] == c) return true;
    return false;
}

// tier: 0 easy, 1 medium, 2 hard.  Returns a pointer to a static string.
static const char* pickWord(int tier, int minLen, int maxLen) {
    const char* best = nullptr;

    for (int tries = 0; tries < 48; ++tries) {
        const char* w = WordDB::pickWord(tier, minLen, maxLen);
        int len = static_cast<int>(std::strlen(w));

        if (len < minLen || len > maxLen || !validWord(w) || wordInUse(w)) continue;

        best = w;
        if (!firstLetterInUse(w[0])) return w;   // prefer a unique first letter
    }

    if (best) return best;

    for (int tries = 0; tries < 60; ++tries) {
        const char* w = WordDB::pickWord(tier, 3, 12);
        if (validWord(w) && !wordInUse(w) && std::strlen(w) < 15) return w;
    }

    return "space";
}

static int tierForLevel() {
    float hardP = clampf((G.level - 5) * 0.06f, 0.0f, 0.60f);
    float medP = clampf(0.10f + (G.level - 1) * 0.09f, 0.10f, 0.65f);
    float r = frand(0.0f, 1.0f);

    if (r < hardP) return 2;
    if (r < hardP + medP) return 1;
    return 0;
}

static Color enemyColor(int type) { return THEMES[0].enemy[type]; }

static void setWord(Enemy& e, const char* w) {
    std::strncpy(e.word, w, sizeof(e.word) - 1);
    e.word[sizeof(e.word) - 1] = 0;
    e.len = static_cast<int>(std::strlen(e.word));
    e.typed = 0;
}

static void spawnParticleEx(float x, float y, float vx, float vy, float life, float size, Color c,
                            float ay, float jit, float drag) {
    for (Particle& p : G.pa) {
        if (!p.active) {
            p.active = true; p.x = x; p.y = y; p.vx = vx; p.vy = vy;
            p.life = p.maxLife = life; p.size = size; p.col = c;
            p.ay = ay; p.jit = jit; p.drag = drag;
            return;
        }
    }
}

static void spawnParticle(float x, float y, float vx, float vy, float life, float size, Color c) {
    spawnParticleEx(x, y, vx, vy, life, size, c, 0.0f, 0.0f, 1.6f);
}

static void spawnRing(float x, float y, float maxR, float dur, Color c) {
    for (Ring& r : G.rg) {
        if (!r.active) {
            r.active = true; r.x = x; r.y = y; r.t = 0; r.dur = dur; r.maxR = maxR; r.col = c;
            return;
        }
    }
}

static void spawnFloater(float x, float y, const char* text, Color c, bool big) {
    for (Floater& f : G.fl) {
        if (!f.active) {
            f.active = true; f.x = x; f.y = y; f.t = 0; f.dur = big ? 1.5f : 0.9f;
            std::strncpy(f.text, text, sizeof(f.text) - 1);
            f.text[sizeof(f.text) - 1] = 0;
            f.col = c; f.big = big;
            return;
        }
    }
}

static int fxCount(int n) { return fxLow() ? std::max(4, n / 2) : n; }

static void flashAt(float x, float y, float size) {
    spawnParticle(x, y, 0, 0, 0.16f, size * 2.6f, rgb(255, 255, 255));
}

// Generic burst (scout, damage, armor hits)
static void explode(float x, float y, float size, Color c) {
    int count = static_cast<int>(fxCount(20) * (0.75f + size / 220.0f));

    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = frand(70.0f, 380.0f);
        Color pc = mix(c, rgb(255, 240, 200), frand(0.0f, 0.8f));
        spawnParticle(x, y, std::cos(a) * sp, std::sin(a) * sp, frand(0.35f, 0.8f), frand(12.0f, 28.0f), pc);
    }

    spawnRing(x, y, size * 1.5f, 0.45f, c);
    if (!fxLow()) spawnRing(x, y, size * 0.9f, 0.3f, rgb(255, 255, 255));

    flashAt(x, y, size);
}

// DART: fast bright sparks that fly far and vanish quickly.
static void explodeFast(float x, float y, float size, Color c) {
    int count = fxCount(20);

    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = frand(300.0f, 700.0f);
        Color pc = mix(c, WHITE, frand(0.2f, 0.9f));
        spawnParticleEx(x, y, std::cos(a) * sp, std::sin(a) * sp, frand(0.16f, 0.36f), frand(7.0f, 13.0f), pc, 0.0f, 0.0f, 3.2f);
    }

    spawnRing(x, y, size * 1.15f, 0.22f, c);
    flashAt(x, y, size * 0.8f);
}

// Small blast used for the bulwark's chain explosions.
static void miniBoom(float x, float y, float size, Color c) {
    int count = fxCount(12);

    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = frand(60.0f, 260.0f);
        spawnParticle(x, y, std::cos(a) * sp, std::sin(a) * sp, frand(0.3f, 0.6f), frand(14.0f, 26.0f),
                      mix(c, rgb(255, 230, 160), frand(0.0f, 0.7f)));
    }

    spawnRing(x, y, size * 1.2f, 0.35f, c);
    flashAt(x, y, size * 0.8f);
}

// BULWARK: huge fireball, two rings, screen shake and chain blasts.
static void explodeTank(float x, float y, float size, Color c) {
    int count = fxCount(38);

    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = frand(40.0f, 320.0f);
        Color pc = mix(rgb(255, 120, 40), rgb(255, 230, 150), frand(0.0f, 1.0f));
        if (frand(0.0f, 1.0f) < 0.25f) pc = mix(c, rgb(90, 30, 20), 0.5f);
        spawnParticleEx(x, y, std::cos(a) * sp, std::sin(a) * sp, frand(0.5f, 1.1f), frand(20.0f, 40.0f), pc, 30.0f, 0.0f, 1.3f);
    }

    spawnRing(x, y, size * 1.9f, 0.65f, rgb(255, 150, 60));
    spawnRing(x, y, size * 1.1f, 0.40f, WHITE);
    flashAt(x, y, size * 1.4f);

    G.shake = std::max(G.shake, 0.75f);

    static const float delays[3] = {0.10f, 0.22f, 0.34f};

    for (int k = 0, n = 0; k < MAX_DELAYED && n < 3; ++k) {
        Delayed& d = G.dl[k];
        if (d.active) continue;

        d.active = true;
        d.t = delays[n];
        d.x = x + frand(-size * 0.4f, size * 0.4f);
        d.y = y + frand(-size * 0.4f, size * 0.4f);
        d.size = size * 0.5f;
        d.col = mix(rgb(255, 140, 50), c, 0.3f);
        ++n;
    }
}

// CRYSTAL: slow drifting glitter, golden rings.
static void explodeSpecial(float x, float y, float size, Color c) {
    int count = fxCount(44);

    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = frand(30.0f, 220.0f);
        Color pc = (i % 3 == 0) ? WHITE : ((i % 3 == 1) ? rgb(255, 215, 90) : c);
        spawnParticleEx(x, y, std::cos(a) * sp, std::sin(a) * sp, frand(0.9f, 1.5f), frand(7.0f, 15.0f), pc, 18.0f, 0.0f, 0.9f);
    }

    spawnRing(x, y, size * 1.7f, 0.75f, rgb(255, 215, 90));
    spawnRing(x, y, size * 1.0f, 0.50f, c);
    flashAt(x, y, size * 0.9f);
}

// WASP: crackling electric burst (jittery particles).
static void explodeZig(float x, float y, float size, Color c) {
    int count = fxCount(16);

    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = frand(150.0f, 440.0f);
        Color pc = mix(c, WHITE, frand(0.3f, 0.9f));
        spawnParticleEx(x, y, std::cos(a) * sp, std::sin(a) * sp, frand(0.25f, 0.55f), frand(8.0f, 15.0f), pc, 0.0f, 1500.0f, 2.2f);
    }

    spawnRing(x, y, size * 1.3f, 0.30f, c);
    spawnRing(x, y, size * 0.8f, 0.20f, WHITE);
    flashAt(x, y, size);
}

// MINE: big fireball + huge expanding shockwave ring.
static void explodeMine(float x, float y, float size, Color c) {
    int count = fxCount(28);

    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = frand(80.0f, 440.0f);
        Color pc = mix(rgb(255, 90, 40), rgb(255, 220, 130), frand(0.0f, 1.0f));
        spawnParticle(x, y, std::cos(a) * sp, std::sin(a) * sp, frand(0.4f, 0.9f), frand(16.0f, 34.0f), pc);
    }

    spawnRing(x, y, 320.0f, 0.75f, WHITE);
    spawnRing(x, y, size * 1.4f, 0.45f, c);
    flashAt(x, y, size * 1.6f);

    G.shake = std::max(G.shake, 0.55f);
}

// GHOST: soft purple vapor that rises and fades, no hard ring.
static void explodeGhost(float x, float y, float size, Color c) {
    int count = fxCount(24);

    for (int i = 0; i < count; ++i) {
        float a = frand(0.0f, 6.2831853f);
        float sp = frand(15.0f, 110.0f);
        Color pc = mix(c, rgb(200, 150, 255), frand(0.0f, 0.7f));
        spawnParticleEx(x, y, std::cos(a) * sp, std::sin(a) * sp - 30.0f, frand(0.8f, 1.5f), frand(16.0f, 32.0f), pc, -70.0f, 0.0f, 0.9f);
    }

    // rising "soul"
    spawnParticleEx(x, y, 0.0f, -70.0f, 1.2f, size * 0.9f, rgb(255, 255, 255), -30.0f, 0.0f, 0.6f);
    spawnRing(x, y, size * 1.1f, 0.6f, mix(c, WHITE, 0.4f));
}

static void explodeType(int type, float x, float y, float size, Color c) {
    switch (type) {
    case ET_FAST:    explodeFast(x, y, size, c); break;
    case ET_TANK:    explodeTank(x, y, size, c); break;
    case ET_SPECIAL: explodeSpecial(x, y, size, c); break;
    case ET_ZIGZAG:  explodeZig(x, y, size, c); break;
    case ET_MINE:    explodeMine(x, y, size, c); break;
    case ET_GHOST:   explodeGhost(x, y, size, c); break;
    default:         explode(x, y, size, c); break;
    }
}

static void unselectTarget() {
    if (G.target >= 0 && G.target < MAX_ENEMIES) {
        Enemy& e = G.en[G.target];
        e.selected = false;
        if (!e.doomed) e.typed = 0;
    }
    G.target = -1;
}

static void selectEnemy(int i) {
    if (i == G.target) return;
    unselectTarget();
    G.target = i;
    G.en[i].selected = true;
}

// Weighted pick: types unlock by level, the same type is less likely to repeat
// and less likely when several of it are already on screen -> lots of variety.
static int pickEnemyType() {
    int onScreen[ET_COUNT] = {};
    for (const Enemy& o : G.en) if (o.active && o.dying < 0) onScreen[o.type]++;

    float w[ET_COUNT];
    float total = 0.0f;

    for (int t = 0; t < ET_COUNT; ++t) {
        w[t] = (G.level >= ENEMY_UNLOCK[t]) ? ENEMY_WEIGHT[t] : 0.0f;
        if ((t == ET_SPECIAL || t == ET_GUNSHIP) && onScreen[t] > 0) w[t] = 0.0f;
        if (t == G.lastType) w[t] *= 0.30f;
        w[t] *= std::pow(0.65f, static_cast<float>(onScreen[t]));
        total += w[t];
    }

    if (total <= 0.0f) return ET_NORMAL;

    float r = frand(0.0f, total);
    for (int t = 0; t < ET_COUNT; ++t) {
        if (r < w[t]) return t;
        r -= w[t];
    }
    return ET_NORMAL;
}

static void spawnEnemy() {
    int slot = -1;
    for (int i = 0; i < MAX_ENEMIES; ++i)
        if (!G.en[i].active) { slot = i; break; }
    if (slot < 0) return;

    int type = pickEnemyType();
    G.lastType = type;

    const char* word;

    switch (type) {
    case ET_FAST:    word = pickWord(0, 3, 4); break;
    case ET_TANK:    word = pickWord(2, 8, 12); break;
    case ET_SPECIAL: word = pickWord(1, 5, 8); break;
    case ET_ZIGZAG:  word = pickWord(irand(0, 1), 4, 6); break;
    case ET_MINE:    word = pickWord(1, 5, 7); break;
    case ET_GHOST:   word = pickWord(1, 5, 8); break;
    case ET_GUNSHIP: word = pickWord(2, 7, 10); break;
    case ET_SPLITTER: word = pickWord(1, 5, 7); break;
    case ET_DRONE:   word = pickWord(0, 3, 4); break;
    case ET_RAMMER:  word = pickWord(0, 3, 5); break;
    case ET_BLINKER: word = pickWord(1, 4, 6); break;
    default:         word = pickWord(tierForLevel(), 3, 10); break;
    }

    Enemy e;
    e.active = true;
    e.type = type;
    e.id = G.nextId++;
    e.size = ENEMY_SIZE[type];
    e.speed = ENEMY_SPEED[type] * frand(0.92f, 1.08f);
    setWord(e, word);
    e.health = e.maxHealth = (type == ET_TANK) ? 2 : 1;
    e.phase = frand(0.0f, 6.28f);
    if (type == ET_BLINKER) e.aux = frand(1.6f, 2.6f);
    if (type == ET_GUNSHIP) e.aux = 2.4f;

    switch (type) {
    case ET_SPECIAL: e.wobble = 60.0f;  e.freq = 2.2f; break;
    case ET_ZIGZAG:  e.wobble = 110.0f; e.freq = 3.0f; break;
    case ET_MINE:    e.wobble = 22.0f;  e.freq = 0.8f; break;
    case ET_GHOST:   e.wobble = 55.0f;  e.freq = 1.1f; break;
    default:         e.wobble = 0.0f;   break;
    }

    float pillHalf = (static_cast<float>(e.len) * 19.0f + 40.0f) / 2.0f;
    float margin = std::max(e.size / 2.0f + e.wobble, pillHalf) + 16.0f;

    float laneX0 = margin, laneX1 = V.ww - margin;
    ScreenNorm::laneBounds(V.ww, margin, laneX0, laneX1);
    float bestX = frand(laneX0, laneX1);

    for (int tries = 0; tries < 10; ++tries) {
        float x = frand(laneX0, laneX1);
        bool ok = true;

        for (const Enemy& o : G.en)
            if (o.active && o.y < HUD_H + 230.0f && std::fabs(o.x - x) < 200.0f) ok = false;

        bestX = x;
        if (ok) break;
    }

    e.baseX = bestX;
    e.x = bestX;
    e.y = HUD_H - e.size * 0.45f;

    G.en[slot] = e;

    // First time a type shows up in this run: announce it.
    if (type != ET_NORMAL && !(G.typeSeen & (1u << type))) {
        G.typeSeen |= (1u << type);
        spawnFloater(bestX, HUD_H + 40.0f, fmt("NEW: %s", ENEMY_NAMES[type]), enemyColor(type), false);
        sfxNewType();
    }
}

static void spawnDrone(float x, float y, float drift) {
    for (int i = 0; i < MAX_ENEMIES; ++i) {
        if (G.en[i].active) continue;

        Enemy e;
        e.active = true;
        e.type = ET_DRONE;
        e.id = G.nextId++;
        e.size = ENEMY_SIZE[ET_DRONE];
        e.speed = ENEMY_SPEED[ET_DRONE] * frand(0.95f, 1.1f);
        setWord(e, pickWord(0, 3, 4));
        e.health = e.maxHealth = 1;
        e.phase = frand(0.0f, 6.28f);
        e.aux = drift;
        float dX0 = 60.0f, dX1 = V.ww - 60.0f; ScreenNorm::laneBounds(V.ww, 60.0f, dX0, dX1);
        e.x = e.baseX = clampf(x, dX0, dX1);
        e.y = y;
        G.en[i] = e;
        return;
    }
}

static void killProjectilesFor(int enemyIdx) {
    for (Projectile& p : G.pr)
        if (p.active && p.target == enemyIdx && p.targetId == G.en[enemyIdx].id) p.active = false;
}

static void removeEnemy(int i) {
    if (G.target == i) G.target = -1;
    if (G.shipAim == i) G.shipAim = -1;
    G.en[i].active = false;
}

static void endGame(bool timeUp);

static int unlockAtLevel(int level) {
    for (int t = 0; t < ET_COUNT; ++t)
        if (ENEMY_UNLOCK[t] == level && level > 1) return t;
    return -1;
}

static void levelUp() {
    G.level++;
    G.levelBanner = 2.3f;
    G.levelFlash = 1.0f;
    G.xpShown = 0.0f;
    G.levelUnlock = unlockAtLevel(G.level);
    sfxLevel();

    // Rewards: bonus points, +1 HP every 3rd level.
    int bonus = G.level * 50;
    G.score += bonus;
    spawnFloater(shipX(), WORLD_H * 0.56f, fmt("+%d BONUS", bonus), GOLD, false);

    if (G.level % 3 == 0 && G.hp < G.maxHp) {
        G.hp++;
        spawnFloater(shipX() + 150.0f, WORLD_H * 0.56f, "+1 HP", rgb(255, 110, 140), false);
    }
}

static void gainXp(int amount) {
    if (!g_set.autoIncrease) return;   // fixed level: the level never goes up

    G.xp += amount;

    while (G.xp >= xpNeed(G.level)) {
        G.xp -= xpNeed(G.level);
        levelUp();
    }
}

static void hitEnemy(int i) {
    Enemy& e = G.en[i];
    if (!e.active || e.dying >= 0) return;

    e.health--;

    if (e.health > 0) {
        // Armor cracked: new word, knock back
        e.hitFlash = 1.0f;
        e.doomed = false;
        setWord(e, pickWord(2, 7, 11));
        e.y = std::max(HUD_H - 20.0f, e.y - 70.0f);
        explode(e.x, e.y, 50.0f, enemyColor(e.type));
        spawnFloater(e.x, e.y - 70.0f, "ARMOR HIT", rgb(255, 220, 120), false);
        sfxArmor();
        G.shake = std::max(G.shake, 0.25f);
        return;
    }

    e.dying = 0.0f;
    e.selected = false;
    if (G.target == i) G.target = -1;

    // Each type explodes (and sounds) differently.
    explodeType(e.type, e.x, e.y, e.size, enemyColor(e.type));
    sfxExplodeType(e.type);

    if (e.type == ET_SPLITTER) {
        spawnDrone(e.x - 34.0f, e.y, -110.0f);
        spawnDrone(e.x + 34.0f, e.y, 110.0f);
        spawnFloater(e.x, e.y - 60.0f, "SPLIT!", enemyColor(ET_SPLITTER), false);
        spawnRing(e.x, e.y, 150.0f, 0.4f, enemyColor(ET_SPLITTER));
        sfxSplit();
    }

    // Mine shockwave: pushes every other enemy back.
    if (e.type == ET_MINE) {
        for (int k = 0; k < MAX_ENEMIES; ++k) {
            Enemy& o = G.en[k];
            if (k == i || !o.active || o.dying >= 0.0f) continue;

            if (std::hypot(o.x - e.x, o.y - e.y) < 320.0f) {
                o.y = std::max(HUD_H - 20.0f, o.y - 95.0f);
                o.hitFlash = 0.7f;
            }
        }

        spawnFloater(e.x, e.y - 60.0f, "SHOCKWAVE", rgb(255, 200, 150), false);
    }

    G.combo++;
    G.maxCombo = std::max(G.maxCombo, G.combo);
    G.comboPop = 1.0f;

    float comboMult = 1.0f + std::min(G.combo, 40) * 0.05f;
    int pts = static_cast<int>(std::lround(e.len * 10 * ENEMY_SCORE[e.type] * comboMult * (e.maxHealth > 1 ? 1.5f : 1.0f)));
    if (G.combo >= FEVER_COMBO) pts *= 2;   // FEVER

    G.score += pts;
    G.killed++;

    spawnFloater(e.x, e.y - 34.0f, fmt("+%d", pts), THEMES[0].primary, false);

    if (G.combo == 5 || G.combo == 25 || G.combo == 50 || G.combo == 100) {
        spawnFloater(shipX(), WORLD_H * 0.36f, fmt("COMBO x%d!", G.combo), GOLD, true);
        sfxCombo();
    }

    if (e.type == ET_SPECIAL) {
        if (G.hp < G.maxHp) {
            G.hp++;
            spawnFloater(shipX(), WORLD_H * 0.48f, "+1 HP", rgb(255, 110, 140), true);
        } else {
            spawnFloater(shipX(), WORLD_H * 0.48f, "BONUS!", GOLD, true);
        }
    }

    // XP -> level (combo gives up to +40% XP)
    gainXp(static_cast<int>(std::lround(ENEMY_XP[e.type] * (1.0f + std::min(G.combo, 20) * 0.02f))));
}

static void damagePlayer(int i) {
    Enemy& e = G.en[i];

    explode(e.x, e.y, e.size * 0.8f, rgb(255, 120, 90));
    removeEnemy(i);

    G.combo = 0;
    G.dmgFlash = 1.0f;
    G.shake = 1.0f;
    G.shipHit = 1.0f;
    sfxDamage();
    g_heartHit = 1.0f;

    G.hp--;
    spawnFloater(shipX(), G.shipY - 110.0f, "-1 HP", RED, true);

    if (G.hp <= 0) endGame(false);
}

static void hurtPlayerByShot() {
    explode(shipX(), G.shipY - 20.0f, 60.0f, rgb(255, 120, 90));

    G.combo = 0;
    G.dmgFlash = 1.0f;
    G.shake = 1.0f;
    G.shipHit = 1.0f;
    sfxDamage();
    g_heartHit = 1.0f;

    G.hp--;
    spawnFloater(shipX(), G.shipY - 110.0f, "-1 HP", RED, true);

    if (G.hp <= 0) endGame(false);
}

static void fireAt(int i) {
    for (Projectile& p : G.pr) {
        if (!p.active) {
            p.active = true;
            p.x = shipX();
            p.y = G.shipY - 46.0f;
            p.target = i;
            p.targetId = G.en[i].id;
            p.trailN = 0;
            p.angle = 0;
            break;
        }
    }

    G.shipAim = i;
    G.muzzle = 1.0f;
    sfxLaser(G.en[i].type);
}

static void completeWord(int i) {
    Enemy& e = G.en[i];

    G.wordsDone++;
    e.doomed = true;
    e.selected = false;
    e.typed = e.len;
    G.target = -1;

    fireAt(i);
}

static void wrongChar() {
    G.wrong++;
    G.errFlash = 1.0f;
    if (G.combo > 0) G.combo = 0;
    sfxWrong();
}

static void onChar(char c) {
    if (g_screen != SC_PLAY || G.intro > 0.0f) return;

    G.started = true;

    if (G.target < 0) {
        int best = -1;
        float bestY = -1e9f;

        for (int i = 0; i < MAX_ENEMIES; ++i) {
            const Enemy& e = G.en[i];
            if (!e.active || e.doomed || e.dying >= 0 || e.len == 0) continue;
            if (e.word[0] == c && e.y > bestY) { best = i; bestY = e.y; }
        }

        if (best < 0) {
            wrongChar();
            return;
        }

        selectEnemy(best);
    }

    Enemy& e = G.en[G.target];

    if (e.typed < e.len && e.word[e.typed] == c) {
        e.typed++;
        G.correct++;
        sfxTick(e.typed);

        if (e.typed >= e.len) completeWord(G.target);
    } else {
        wrongChar();
    }
}

static void onBackspace() {
    if (g_screen != SC_PLAY || G.target < 0) return;

    Enemy& e = G.en[G.target];

    if (e.typed > 0) e.typed--;
    else unselectTarget();
}

// Tab: lock the next enemy (closest to the ship first, then by x).
static void cycleTarget() {
    if (g_screen != SC_PLAY || G.intro > 0.0f) return;

    int order[MAX_ENEMIES];
    int n = 0;

    for (int i = 0; i < MAX_ENEMIES; ++i) {
        const Enemy& e = G.en[i];
        if (e.active && !e.doomed && e.dying < 0) order[n++] = i;
    }

    if (n == 0) return;

    std::sort(order, order + n, [](int a, int b) { return G.en[a].y > G.en[b].y; });

    int pos = -1;
    for (int k = 0; k < n; ++k) if (order[k] == G.target) pos = k;

    selectEnemy(order[(pos + 1) % n]);
    sfxUi();
}

static void commitStats() {
    if (G.committed) return;
    G.committed = true;

    if (G.correct + G.wrong == 0 && G.killed == 0) return;

    g_stats.gamesPlayed++;
    g_stats.wordsTyped += G.wordsDone;
    g_stats.charsTyped += G.correct;
    g_stats.totalCorrect += G.correct;
    g_stats.totalWrong += G.wrong;
    g_stats.enemiesDestroyed += G.killed;
    g_stats.bestWpm = std::max(g_stats.bestWpm, G.wpmPeak);
    g_stats.highCombo = std::max(g_stats.highCombo, G.maxCombo);
    g_stats.highLevel = std::max(g_stats.highLevel, G.level);

    if (G.score > g_stats.highScore[G.mode]) {
        g_stats.highScore[G.mode] = G.score;
        G.newBest = G.score > 0;
    }

    writeSave();
}

static void endGame(bool timeUp) {
    G.timeUp = timeUp;
    G.finalWpm = currentWpm();
    G.avgWpm = G.wpmSamples > 0 ? static_cast<int>(std::lround(G.wpmSum / G.wpmSamples)) : G.finalWpm;
    G.wpmPeak = std::max(G.wpmPeak, G.finalWpm);

    commitStats();
    sfxOver();

    G.overAt = g_bgTime;
    if (G.newBest) {
        for (int i = 0; i < 70; ++i)
            spawnParticleEx(frand(0.0f, V.ww), -10.0f, frand(-90.0f, 90.0f), frand(60.0f, 240.0f), 3.0f, frand(9.0f, 15.0f),
                            hueColor(frand(0.0f, 1.0f)), 260.0f, 0.0f, 0.5f);
    }

    g_screen = SC_OVER;
}

static void resetGame() {
    Game fresh;
    fresh.level = g_set.startLevel;
    G = fresh;
}

// Effects that keep animating even during the READY countdown.
static void updateEffects(float dt) {
    for (Particle& p : G.pa) {
        if (!p.active) continue;
        p.life -= dt;
        if (p.life <= 0.0f) { p.active = false; continue; }
        if (p.jit > 0.0f) {   // electric crackle
            p.vx += frand(-1.0f, 1.0f) * p.jit * dt;
            p.vy += frand(-1.0f, 1.0f) * p.jit * dt;
        }
        p.vy += p.ay * dt;
        p.x += p.vx * dt;
        p.y += p.vy * dt;
        float drag = std::max(0.0f, 1.0f - p.drag * dt);
        p.vx *= drag;
        p.vy *= drag;
    }

    for (Delayed& d : G.dl) {
        if (!d.active) continue;
        d.t -= dt;

        if (d.t <= 0.0f) {
            d.active = false;
            miniBoom(d.x, d.y, d.size, d.col);
            tone(2, 420, 420, 0.28f, 0.20f);
        }
    }

    G.xpShown = approach(G.xpShown, levelProgress(), 8.0f, dt);

    for (Ring& r : G.rg) {
        if (!r.active) continue;
        r.t += dt;
        if (r.t >= r.dur) r.active = false;
    }

    for (Floater& f : G.fl) {
        if (!f.active) continue;
        f.t += dt;
        f.y -= (f.big ? 24.0f : 55.0f) * dt;
        if (f.t >= f.dur) f.active = false;
    }

    G.shipBob += dt;
    G.shake = std::max(0.0f, G.shake - dt * 2.4f);
    G.dmgFlash = std::max(0.0f, G.dmgFlash - dt * 2.2f);
    G.errFlash = std::max(0.0f, G.errFlash - dt * 4.0f);
    G.comboPop = std::max(0.0f, G.comboPop - dt * 2.6f);
    G.levelBanner = std::max(0.0f, G.levelBanner - dt);
    G.levelFlash = std::max(0.0f, G.levelFlash - dt * 2.2f);
    G.shipHit = std::max(0.0f, G.shipHit - dt * 2.0f);
    G.muzzle = std::max(0.0f, G.muzzle - dt * 6.0f);

    // FEVER: combo 10+ = double points and a rainbow aura
    {
        bool nowFever = G.combo >= FEVER_COMBO;
        if (nowFever && !G.fever) {
            spawnFloater(shipX(), WORLD_H * 0.36f, "FEVER!  x2", hueColor(g_bgTime), true);
            spawnRing(shipX(), G.shipY, 520.0f, 0.9f, hueColor(g_bgTime));
            spawnRing(shipX(), G.shipY, 380.0f, 0.7f, hueColor(g_bgTime + 0.3f));
            G.levelFlash = 1.0f;
            sfxFever();
        } else if (!nowFever && G.fever) {
            spawnFloater(shipX(), WORLD_H * 0.42f, "FEVER OVER", rgb(190, 200, 225), false);
            sfxFeverEnd();
        }
        G.fever = nowFever;

        if (G.fever) {
            G.sparkT -= dt;
            if (G.sparkT <= 0.0f) {
                G.sparkT = 0.045f;
                spawnParticle(frand(0.0f, V.ww), WORLD_H + 10.0f, frand(-30.0f, 30.0f), -frand(140.0f, 300.0f),
                              1.3f, frand(10.0f, 20.0f), hueColor(frand(0.0f, 1.0f)));
            }
        }
    }

    // Engine exhaust particles
    if (!fxLow()) {
        G.trailT -= dt;
        if (G.trailT <= 0.0f) {
            G.trailT = 0.035f;
            const Theme& T = THEMES[0];
            spawnParticle(shipX() + frand(-8.0f, 8.0f), G.shipY + 46.0f, frand(-14.0f, 14.0f), frand(120.0f, 220.0f),
                          0.35f, frand(9.0f, 15.0f), mix(T.secondary, WHITE, frand(0.0f, 0.5f)));
        }
    }

    // Ship aims toward the current target (or the last shot)
    float aim = 0.0f;
    int aimIdx = G.target >= 0 ? G.target : G.shipAim;

    if (aimIdx >= 0 && G.en[aimIdx].active) {
        float dx = G.en[aimIdx].x - shipX();
        float dy = G.shipY - G.en[aimIdx].y;
        aim = clampf(std::atan2(dx, std::max(dy, 60.0f)) * 57.29578f, -38.0f, 38.0f);
    }

    G.shipAngle = approach(G.shipAngle, aim, 12.0f, dt);
}


// Every enemy type moves in its own way.
static void updateEnemyMotion(Enemy& e, float sp, float dt) {
    float margin = e.size * 0.5f + 16.0f;
    float laneX0 = margin, laneX1 = V.ww - margin;
    ScreenNorm::laneBounds(V.ww, margin, laneX0, laneX1);
    e.baseX = clampf(e.baseX, laneX0, laneX1);

    switch (e.type) {
    case ET_GUNSHIP: {
        float hoverY = HUD_H + 150.0f;
        if (e.y < hoverY && e.state == 0) {
            e.y += e.speed * sp * dt * 1.6f;
            break;
        }

        // hovering: strafes slowly and keeps firing until it is destroyed
        e.state = 1;
        e.x = clampf(e.baseX + std::sin(e.age * 0.7f + e.phase) * 110.0f, laneX0, laneX1);
        e.y = hoverY + std::sin(e.age * 1.6f) * 7.0f;
        float prevAux = e.aux;
        e.aux -= dt;
        if (prevAux >= 0.75f && e.aux < 0.75f) sfxCharge();

        if (e.aux < 0.75f && e.aux > 0.0f) {                 // charging glow warns before the shot
            float k = 1.0f - e.aux / 0.75f;
            spawnParticle(e.x - e.size * 0.28f, e.y + e.size * 0.44f, 0, 0, 0.1f, 14.0f + 22.0f * k, rgb(255, 80, 80));
            spawnParticle(e.x + e.size * 0.28f, e.y + e.size * 0.44f, 0, 0, 0.1f, 14.0f + 22.0f * k, rgb(255, 80, 80));
            e.hitFlash = std::max(e.hitFlash, 0.15f * k);
        }

        if (e.aux <= 0.0f) {
            e.aux = 3.4f;
            for (int side = 0; side < 2; ++side) {
                if (side == 1 && G.hp > 2) continue;         // two cannons only when you are already hurt
                for (EnemyShot& sh : G.es) {
                    if (sh.active) continue;
                    sh.active = true;
                    sh.ownerId = e.id;
                    sh.x = e.x + (side ? e.size * 0.28f : -e.size * 0.28f);
                    sh.y = e.y + e.size * 0.45f;
                    float dx = shipX() - sh.x, dy = (G.shipY - 30.0f) - sh.y;
                    float d = std::max(1.0f, std::hypot(dx, dy));
                    sh.vx = dx / d * 300.0f;
                    sh.vy = dy / d * 300.0f;
                    break;
                }
            }
            sfxEnemyShot();
            spawnRing(e.x, e.y + e.size * 0.45f, 90.0f, 0.3f, rgb(255, 90, 90));
        }
        break;
    }

    case ET_RAMMER: {
        float spd = std::min(150.0f, e.speed * (1.0f + e.age * 0.55f));     // dives faster and faster
        e.y += spd * sp * dt;
        float lat = std::min(250.0f, 30.0f + e.age * 70.0f);                // and steers at the ship
        float step = lat * dt;
        e.x += clampf(shipX() - e.x, -step, step);
        if (frand(0.0f, 1.0f) < 0.6f)
            spawnParticle(e.x, e.y - e.size * 0.4f, frand(-20.0f, 20.0f), -frand(30.0f, 90.0f), 0.3f, 22.0f, rgb(255, 150, 60));
        break;
    }

    case ET_BLINKER: {
        e.y += e.speed * sp * dt;
        e.aux -= dt;
        if (e.aux <= 0.0f) {                                                // jumps to a new column
            e.aux = frand(2.2f, 3.4f);
            explode(e.x, e.y, 40.0f, enemyColor(ET_BLINKER));
            spawnRing(e.x, e.y, 90.0f, 0.3f, enemyColor(ET_BLINKER));
            float nx = clampf(e.x, laneX0, laneX1);
            for (int tries = 0; tries < 8 && std::fabs(nx - e.x) < 170.0f; ++tries) nx = frand(laneX0, laneX1);
            e.x = e.baseX = nx;
            e.hitFlash = 0.8f;
            explode(e.x, e.y, 40.0f, enemyColor(ET_BLINKER));
            spawnRing(e.x, e.y, 90.0f, 0.3f, enemyColor(ET_BLINKER));
            sfxBlink();
        }
        break;
    }

    case ET_DRONE: {
        e.y += e.speed * sp * dt;
        e.baseX = clampf(e.baseX + e.aux * dt, laneX0, laneX1);       // drifts apart from its twin
        e.aux *= std::max(0.0f, 1.0f - 1.8f * dt);
        e.x = e.baseX + std::sin(e.age * 4.0f + e.phase) * 12.0f;
        break;
    }

    default:
        e.y += e.speed * sp * dt;
        if (e.wobble > 0.0f) e.x = e.baseX + std::sin(e.age * e.freq + e.phase) * e.wobble;
        break;
    }
}

static void updateWorld(float dt) {
    updateEffects(dt);

    if (G.intro > 0.0f) {
        float before = G.intro;
        G.intro -= dt;
        if (before > 0.8f && G.intro <= 0.8f) sfxGo();
        return;
    }

    if (G.started) G.typeTime += dt;

    // Spawning
    int active = 0;
    for (const Enemy& e : G.en) if (e.active && e.dying < 0) active++;

    G.spawnTimer -= dt;
    if (active == 0) G.spawnTimer = std::min(G.spawnTimer, 0.35f);

    if (G.spawnTimer <= 0.0f && active < maxOnScreen()) {
        spawnEnemy();
        G.spawnTimer = spawnInterval() * frand(0.8f, 1.2f);
    }

    // Enemies
    float sp = speedScale();
    float nearest = 1e9f;

    for (int i = 0; i < MAX_ENEMIES; ++i) {
        Enemy& e = G.en[i];
        if (!e.active) continue;

        e.age += dt;
        e.hitFlash = std::max(0.0f, e.hitFlash - dt * 4.0f);

        if (e.dying >= 0.0f) {
            e.dying += dt;
            if (e.dying > 0.18f) removeEnemy(i);
            continue;
        }

        updateEnemyMotion(e, sp, dt);

        float gap = (G.shipY - 34.0f) - (e.y + e.size * 0.45f);
        nearest = std::min(nearest, gap);

        if (gap <= 0.0f) {
            if (e.doomed) {
                killProjectilesFor(i);
                hitEnemy(i);
            } else {
                damagePlayer(i);
            }
            if (g_screen != SC_PLAY) return;
        }
    }

    // Plasma shots from gunships: they fly at the ship unless the gunship is destroyed first.
    for (EnemyShot& sh : G.es) {
        if (!sh.active) continue;

        bool ownerAlive = false;
        for (const Enemy& o : G.en)
            if (o.active && o.id == sh.ownerId && o.dying < 0.0f) { ownerAlive = true; break; }

        if (!ownerAlive) {
            sh.active = false;
            explode(sh.x, sh.y, 36.0f, rgb(255, 120, 90));
            continue;
        }

        sh.x += sh.vx * dt;
        sh.y += sh.vy * dt;
        spawnParticle(sh.x, sh.y, frand(-15.0f, 15.0f), frand(-15.0f, 15.0f), 0.25f, 22.0f, rgb(255, 80, 70));
        nearest = std::min(nearest, (G.shipY - 34.0f) - sh.y);

        if (std::hypot(sh.x - shipX(), sh.y - (G.shipY - 24.0f)) < 38.0f || sh.y > G.shipY) {
            sh.active = false;
            hurtPlayerByShot();
            if (g_screen != SC_PLAY) return;
        }
    }

    G.danger = approach(G.danger, clamp01(1.0f - nearest / 170.0f), 8.0f, dt);

    // Projectiles (homing)
    for (Projectile& p : G.pr) {
        if (!p.active) continue;

        if (p.target < 0 || !G.en[p.target].active || G.en[p.target].id != p.targetId || G.en[p.target].dying >= 0) {
            p.active = false;
            continue;
        }

        Enemy& t = G.en[p.target];

        for (int k = 6; k > 0; --k) { p.trailX[k] = p.trailX[k - 1]; p.trailY[k] = p.trailY[k - 1]; }
        p.trailX[0] = p.x; p.trailY[0] = p.y;
        p.trailN = std::min(p.trailN + 1, 7);

        float dx = t.x - p.x, dy = t.y - p.y;
        float dist = std::hypot(dx, dy);
        float step = 2800.0f * dt;

        p.angle = std::atan2(dx, -dy) * 57.29578f;

        if (dist <= step + t.size * 0.3f) {
            p.active = false;
            hitEnemy(p.target);
            if (g_screen != SC_PLAY) return;
        } else {
            p.x += dx / dist * step;
            p.y += dy / dist * step;
        }
    }

    // WPM sampling (for average / highest)
    G.wpmT += dt;
    if (G.wpmT >= 1.0f) {
        G.wpmT -= 1.0f;

        if (G.typeTime >= 5.0f) {
            int w = currentWpm();
            G.wpmSum += w;
            G.wpmSamples++;
            G.wpmPeak = std::max(G.wpmPeak, w);
        }
    }
}

// =====================================================================
//  BACKGROUND (dynamic layer: stars + shooting stars)
// =====================================================================

static void initStars() {
    for (int i = 0; i < 110; ++i) {
        g_stars[i].x = frand(0.0f, 1.0f);
        g_stars[i].y = frand(0.0f, 1.0f);
        g_stars[i].z = static_cast<float>(i % 3);
        g_stars[i].tw = frand(0.0f, 6.28f);
    }
}

static void updateBackground(float dt) {
    g_bgTime += dt;

    float boost = 1.0f;
    if (g_screen == SC_PLAY) boost = 1.0f + (G.level - 1) * 0.04f;
    if (g_screen == SC_PAUSE) boost = 0.0f;

    for (Star& s : g_stars) {
        float sp = (0.012f + 0.040f * s.z * s.z) * boost;   // fraction of screen height / sec
        s.y += sp * dt;
        if (s.y > 1.0f) { s.y -= 1.0f; s.x = frand(0.0f, 1.0f); }
    }

    if (!fxLow() && g_screen != SC_PAUSE) {
        if (!g_shoot.active) {
            if (frand(0.0f, 1.0f) < dt * 0.12f) {
                g_shoot.active = true;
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
            if (g_shoot.life <= 0.0f) g_shoot.active = false;
        }
    }
}

static void drawBackground() {
    const Theme& T = THEMES[0];

    if (g_bg) { SDL_FRect full{0.0f, 0.0f, (float)V.W, (float)V.H}; SDL_RenderTexture(g_rd, g_bg, nullptr, &full); }
    else {
        SDL_SetRenderDrawColor(g_rd, T.bgTop.r, T.bgTop.g, T.bgTop.b, 255);
        { SDL_FRect full{0.0f, 0.0f, (float)V.W, (float)V.H}; SDL_RenderFillRect(g_rd, &full); }
    }

    int count = fxLow() ? 55 : 110;
    static SDL_Vertex starVerts[110 * 4];
    static int starIdx[110 * 6];
    static bool starIdxReady = false;
    if (!starIdxReady) {
        for (int i = 0; i < 110; ++i) {
            int b = i * 4, o = i * 6;
            starIdx[o + 0] = b + 0; starIdx[o + 1] = b + 1; starIdx[o + 2] = b + 2;
            starIdx[o + 3] = b + 2; starIdx[o + 4] = b + 1; starIdx[o + 5] = b + 3;
        }
        starIdxReady = true;
    }

    const float cr = 210.0f / 255.0f, cg = 226.0f / 255.0f, cb = 255.0f / 255.0f;
    for (int i = 0; i < count; ++i) {
        const Star& s = g_stars[i];
        float sz = static_cast<float>(std::max(1, static_cast<int>((1 + s.z) * V.S * 1.2f)));
        float tw = 0.6f + 0.4f * std::sin(g_bgTime * (1.5f + s.z) + s.tw);
        float a = ((110.0f + 60.0f * s.z) * tw * g_uiAlpha) / 255.0f;
        float sx = static_cast<float>(static_cast<int>(s.x * V.W));
        float sy = static_cast<float>(static_cast<int>(s.y * V.H));
        SDL_FColor col{cr, cg, cb, a};
        int b = i * 4;
        starVerts[b + 0] = SDL_Vertex{{sx, sy}, col, {0.0f, 0.0f}};
        starVerts[b + 1] = SDL_Vertex{{sx + sz, sy}, col, {0.0f, 0.0f}};
        starVerts[b + 2] = SDL_Vertex{{sx, sy + sz}, col, {0.0f, 0.0f}};
        starVerts[b + 3] = SDL_Vertex{{sx + sz, sy + sz}, col, {0.0f, 0.0f}};
    }
    if (count > 0) SDL_RenderGeometry(g_rd, nullptr, starVerts, count * 4, starIdx, count * 6);

    if (g_shoot.active) {
        float a = clamp01(g_shoot.life / 0.7f);
        float ang = std::atan2(g_shoot.vx, -g_shoot.vy) * 57.29578f;
        drawSprite(SP_BOLT, g_shoot.x, g_shoot.y, 7.0f, 120.0f, rgb(220, 235, 255), 0.6f * a, ang, false);
    }
}

// =====================================================================
//  UI: BUTTONS + HIT TESTING
// =====================================================================

enum BtnId {
    B_NONE = -1,
    B_START = 0, B_LVL_DN, B_LVL_UP, B_AUTO,
    B_SOUND, B_CLOSE,
    B_RESUME, B_RESTART, B_EXIT,
    B_RETRY, B_GAMESEC,
    B_COUNT
};

struct Btn {
    int id;
    SDL_Rect r;
};

static std::vector<Btn> g_btns;
static float g_press[B_COUNT] = {};
static float g_hov[B_COUNT] = {};     // hover amount 0..1 per button (eased in the main loop)
static float g_tog[B_COUNT] = {};     // switch position 0..1 per toggle
static int g_ptrX = -1, g_ptrY = -1;  // last pointer position (pixels)
static int g_pressed = B_NONE;

static SDL_Rect ensureMinTouch(const SDL_Rect& r, int minPx = 44) {
    SDL_Rect out = r;
    if (out.w < minPx) {
        int dw = minPx - out.w;
        out.x -= dw / 2;
        out.w = minPx;
    }
    if (out.h < minPx) {
        int dh = minPx - out.h;
        out.y -= dh / 2;
        out.h = minPx;
    }
    return out;
}

static void addBtn(int id, SDL_Rect r) { g_btns.push_back(Btn{id, r}); }

static int hitBtn(int x, int y) {
    for (int i = static_cast<int>(g_btns.size()) - 1; i >= 0; --i)
        if (inside(x, y, g_btns[i].r)) return g_btns[i].id;
    return B_NONE;
}

static void drawButton(int id, float x, float y, float w, float h, const char* label, Color fillC, Color textC,
                       FontSlot font = F_BTN) {
    SDL_Rect r = URect(x, y, w, h);
    addBtn(id, ensureMinTouch(r, 44));

    float p = g_press[id];
    float hv = g_hov[id];
    int inset = static_cast<int>(std::lround(PS(3.0f) * p));
    int lift = static_cast<int>(std::lround(PS(1.5f) * hv));
    SDL_Rect d{r.x + inset - static_cast<int>(PS(1.2f) * hv), r.y + inset - lift,
               r.w - inset * 2 + static_cast<int>(PS(2.4f) * hv), r.h - inset * 2};

    const Theme& T = THEMES[0];

    if (hv > 0.01f) drawGlow(x + w * 0.5f, y + h * 0.5f, w * 0.62f, mix(fillC, WHITE, 0.45f), 0.22f * hv, false);

    panel(d, PS(18), mix(mix(fillC, rgb(0, 0, 0), p * 0.25f), WHITE, 0.07f * hv),
          withAlpha(T.primary, 0.55f + 0.3f * hv), std::max(1, PS(2)));
    fillRound(SDL_Rect{d.x + PS(3), d.y + PS(3), d.w - PS(6), d.h / 2 - PS(2)}, PS(14), withAlpha(WHITE, 0.06f + 0.03f * hv));

    int tw = g_text.width(font, label);
    g_text.draw(font, label, d.x + (d.w - tw) / 2, d.y + (d.h - g_text.height(font)) / 2, textC);
}

// Compact on/off row with an animated switch.
static void drawToggle(int id, float x, float y, float w, const char* label, bool on, Color accent) {
    const float h = 42.0f;
    float& a = g_tog[id];
    a = a + ((on ? 1.0f : 0.0f) - a) * (1.0f - std::exp(-14.0f * g_dt));

    float hv = g_hov[id];
    fillRound(URect(x, y, w, h), PS(12), mix(rgb(16, 22, 44, 225), rgb(30, 42, 74, 240), hv));
    drawText(F_SMALL, label, x + 16.0f, y + h * 0.5f, mix(rgb(150, 160, 185), WHITE, 0.4f + 0.4f * a), 0);

    const float sw = 46.0f, sh = 24.0f;
    float sx = x + w - 16.0f - sw, sy = y + (h - sh) * 0.5f;

    fillRound(URect(sx, sy, sw, sh), PS(sh * 0.5f), mix(rgb(52, 60, 86), accent, a));
    float kx = sx + 12.0f + (sw - 24.0f) * a;
    drawGlow(kx, y + h * 0.5f, 18.0f, accent, 0.35f * a, false);
    fillRound(URect(kx - 9.5f, y + h * 0.5f - 9.5f, 19.0f, 19.0f), PS(9.5f), WHITE);

    addBtn(id, ensureMinTouch(URect(x, y, w, h), 44));
}


// ---- small geometry helpers (lines / polygons) ----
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

// ---- top buttons shared by every screen: close (left) and speaker (right) ----
static const float TOPBTN_W = 42.0f;
static const float TOPBTN_H = 36.0f;
static const float TOPBTN_Y = 9.0f;

static void drawCloseButton() {
    float x = PAD * 0.7f, y = TOPBTN_Y, w = TOPBTN_W, h = TOPBTN_H;
    SDL_Rect r = URect(x, y, w, h);
    int hitPad = std::max(8, PS(8));
    addBtn(B_CLOSE, ensureMinTouch(SDL_Rect{r.x - hitPad, r.y - hitPad, r.w + hitPad * 2, r.h + hitPad * 2}, 44));

    float pr = g_press[B_CLOSE], hv = g_hov[B_CLOSE];
    float S = V.S;
    float cx = x + w * 0.5f, cy = y + h * 0.5f;

    if (hv > 0.01f) drawGlow(cx, cy, 40.0f, rgb(255, 70, 80), 0.45f * hv, false);

    panel(r, PS(12), rgb(110, 18, 34, static_cast<Uint8>(150 + 50 * hv + 40 * pr)),
          mix(rgb(190, 58, 72), rgb(255, 112, 118), hv), std::max(1, PS(1.6f)));
    fillRound(SDL_Rect{r.x + PS(2.5f), r.y + PS(2.5f), r.w - PS(5.0f), r.h / 2 - PS(2.0f)}, PS(9), rgb(255, 255, 255, static_cast<Uint8>(16 + 14 * hv)));

    // the cross spins a quarter turn while hovered and ends in the same pose
    float s = 6.6f;
    float base = 0.7853982f + hv * 1.5707963f;
    Color c = mix(rgb(255, 150, 152), WHITE, clamp01(hv * 0.6f + pr * 0.5f));

    float oy = V.yOff + g_uiOffY;
    for (int k = 0; k < 2; ++k) {
        float a = base + k * 1.5707963f;
        float dx = std::cos(a) * s, dy = std::sin(a) * s;
        lineP((cx - dx) * S, (cy - dy) * S + oy, (cx + dx) * S, (cy + dy) * S + oy, 2.7f * S, c);
    }
}

static void drawMuteButton() {
    float x = V.ww - PAD * 0.7f - TOPBTN_W, y = TOPBTN_Y, w = TOPBTN_W, h = TOPBTN_H;
    SDL_Rect r = URect(x, y, w, h);
    int hitPad = std::max(8, PS(8));
    addBtn(B_SOUND, ensureMinTouch(SDL_Rect{r.x - hitPad, r.y - hitPad, r.w + hitPad * 2, r.h + hitPad * 2}, 44));

    float pr = g_press[B_SOUND], hv = g_hov[B_SOUND];
    float S = V.S;

    if (hv > 0.01f) drawGlow(x + w * 0.5f, y + h * 0.5f, 38.0f, rgb(110, 160, 255), 0.32f * hv, false);

    panel(r, PS(12), mix(rgb(18, 24, 38), rgb(40, 54, 86), clamp01(hv * 0.7f + pr * 0.5f)),
          mix(rgb(40, 54, 82), rgb(100, 130, 190), hv), std::max(1, PS(1.6f)));
    fillRound(SDL_Rect{r.x + PS(2.5f), r.y + PS(2.5f), r.w - PS(5.0f), r.h / 2 - PS(2.0f)}, PS(9), rgb(255, 255, 255, 10));

    float cx = x + w * 0.5f - 4.0f, cy = y + h * 0.5f;
    Color ic = g_set.sound ? mix(rgb(170, 192, 222), WHITE, hv) : rgb(112, 126, 150);
    const float u = 0.8f;
    float oy = V.yOff + g_uiOffY;

    fill(SDL_Rect{static_cast<int>((cx - 9.0f * u) * S), static_cast<int>((cy - 4.5f * u) * S) + static_cast<int>(oy), PS(5.0f * u), PS(9.0f * u)}, ic);
    float cone[8] = {(cx - 5.0f * u) * S, (cy - 4.5f * u) * S + oy, (cx + 2.5f * u) * S, (cy - 10.0f * u) * S + oy,
                     (cx + 2.5f * u) * S, (cy + 10.0f * u) * S + oy, (cx - 5.0f * u) * S, (cy + 4.5f * u) * S + oy};
    fanPoly((cx - 1.0f) * S, cy * S + oy, cone, 4, ic);

    if (g_set.sound) {
        for (int wv = 0; wv < 2; ++wv) {
            float rad = (7.0f + wv * 5.5f) * u;
            float px = 0, py = 0;
            for (int k = 0; k <= 5; ++k) {
                float a = -0.75f + k * 0.3f;
                float qx = cx + 3.0f * u + std::cos(a) * rad, qy = cy + std::sin(a) * rad;
                if (k > 0) lineP(px * S, py * S + oy, qx * S, qy * S + oy, 1.9f * S, ic);
                px = qx;
                py = qy;
            }
        }
    } else {
        lineP((cx + 5.5f) * S, (cy - 6.0f) * S + oy, (cx + 14.0f) * S, (cy + 6.0f) * S + oy, 2.2f * S, rgb(255, 96, 96));
        lineP((cx + 5.5f) * S, (cy + 6.0f) * S + oy, (cx + 14.0f) * S, (cy - 6.0f) * S + oy, 2.2f * S, rgb(255, 96, 96));
    }
}

static void drawTopButtons() {
    drawCloseButton();
    drawMuteButton();
}

static void hudText(FontSlot f, const char* s, float cx, float cy, Color c, float spacing = 0.0f) {
    drawText(f, s, cx + 1.5f, cy + 2.0f, rgb(0, 0, 0, 170), 1, false, spacing);   // text-shadow
    drawText(f, s, cx, cy, c, 1, false, spacing);
}


// =====================================================================
//  UI ANIMATION + FEVER
// =====================================================================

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

static void drawFeverAura(float clock) {
    if (g_feverK < 0.02f) return;

    float k = g_feverK;
    float pulse = 0.75f + 0.25f * std::sin(clock * 6.0f);

    for (int i = 0; i < 6; ++i) {
        Color c = hueColor(clock * 0.4f + i * 0.06f);
        int t = PS(8.0f + i * 7.0f);
        int prev = i == 0 ? 0 : PS(8.0f + (i - 1) * 7.0f);
        c.a = static_cast<Uint8>(std::lround((80.0f - i * 11.0f) * k * pulse));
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

    drawGlow(cx, y, 110.0f, c, 0.45f * k, false);
    SDL_Rect r = URect(cx - 62.0f * s, y - 15.0f * s, 124.0f * s, 30.0f * s);
    panel(r, PS(15), rgb(10, 12, 28, static_cast<Uint8>(235 * k)), withAlpha(c, 0.95f * k), std::max(1, PS(1.8f)));
    drawText(F_LABEL, "FEVER  x2", cx, y, withAlpha(WHITE, k), 1, false, 2.5f);
}

// =====================================================================
//  WORLD RENDERING
// =====================================================================

static void drawWordChars(FontSlot f, const char* word, int typed, int x, int y, Color done, Color rest) {
    for (int i = 0; word[i]; ++i) x += g_text.drawChar(f, word[i], x, y, i < typed ? done : rest);
}

static void drawEnemy(const Enemy& e) {
    const Theme& T = THEMES[0];
    Color tint = enemyColor(e.type);

    float spawn = smoothstep01(e.age / 0.35f);
    float sc = 0.55f + 0.45f * spawn;
    float alpha = spawn;

    if (e.dying >= 0.0f) {
        float k = clamp01(e.dying / 0.18f);
        sc *= 1.0f + 0.35f * k;
        alpha *= 1.0f - k;
    }

    sc *= 1.0f + 0.12f * e.hitFlash;

    float bob = std::sin(e.age * 2.4f + e.phase) * 4.0f;
    float angle = 0.0f;

    switch (e.type) {
    case ET_NORMAL:  angle = std::sin(e.age * 1.6f + e.phase) * 7.0f; break;
    case ET_SPECIAL: angle = e.age * 55.0f; break;
    case ET_ZIGZAG:  angle = std::cos(e.age * e.freq + e.phase) * 22.0f; break;   // leans into the turn
    case ET_MINE:    angle = e.age * 40.0f; break;
    case ET_GHOST:   bob *= 2.5f; break;
    default: break;
    }

    float size = e.size * sc;
    float cx = e.x, cy = e.y + bob;

    float pulse = 0.5f + 0.5f * std::sin(e.age * 5.0f + e.phase);

    // aura
    drawGlow(cx, cy, size * (e.type == ET_SPECIAL ? 1.3f : (e.type == ET_GHOST ? 1.15f : 0.95f)), tint,
             (0.26f + 0.10f * pulse) * alpha);

    // fast enemies get a burning tail
    if (e.type == ET_FAST) drawGlow(cx, cy - size * 0.55f, size * 0.55f, rgb(255, 210, 90), 0.5f * alpha);

    Color body = mix(tint, WHITE, e.hitFlash * 0.85f);

    // ghosts fade in and out (their word stays fully visible)
    float spriteAlpha = alpha;
    if (e.type == ET_GHOST) spriteAlpha *= 0.50f + 0.40f * std::sin(e.age * 2.0f + e.phase);

    // wasp wings flap
    float wU = size, hU = size;
    if (e.type == ET_ZIGZAG) wU = size * (0.90f + 0.10f * std::sin(e.age * 22.0f));

    drawSprite(SPRITE_BODY[e.type], cx, cy, wU, hU, body, spriteAlpha, angle);
    drawSprite(SPRITE_DETAIL[e.type], cx, cy, wU, hU, WHITE, spriteAlpha, angle);

    if (e.type == ET_NORMAL) drawGlow(cx, cy - size * 0.14f, size * 0.20f, rgb(255, 70, 90), (0.5f + 0.4f * pulse) * alpha);
    if (e.type == ET_TANK)   drawGlow(cx, cy, size * 0.30f, rgb(255, 150, 40), (0.4f + 0.4f * pulse) * alpha);
    if (e.type == ET_ZIGZAG) drawGlow(cx, cy - size * 0.16f, size * 0.22f, rgb(210, 255, 90), (0.4f + 0.4f * pulse) * alpha);
    if (e.type == ET_MINE) {
        float blink = std::max(0.0f, std::sin(e.age * 6.0f));
        drawGlow(cx, cy, size * 0.34f, rgb(255, 60, 60), (0.25f + 0.75f * blink) * alpha);
    }

    if (e.selected && e.dying < 0.0f) {
        float pl = 0.85f + 0.15f * std::sin(g_bgTime * 8.0f);
        drawSprite(SP_RETICLE, cx, cy, size * 1.45f * pl, size * 1.45f * pl, T.primary, 1.0f, g_bgTime * 60.0f);
    }

    // armor pips (tank)
    if (e.maxHealth > 1 && e.dying < 0.0f) {
        for (int k = 0; k < e.maxHealth; ++k) {
            float px = cx + (k - (e.maxHealth - 1) * 0.5f) * 22.0f;
            SDL_Rect r{WX(px) - PS(7), WY(cy - size * 0.60f) - PS(7), PS(14), PS(14)};
            fillRound(r, PS(7), k < e.health ? rgb(255, 210, 90) : rgb(70, 70, 90));
        }
    }
}

static SDL_Rect enemyWordPill(const Enemy& e, int& outTextW, bool includeShake) {
    outTextW = g_text.width(F_WORD, e.word);
    int pillW = outTextW + PS(32);
    int pillH = PS(46);

    int cx = includeShake ? WX(e.x) : PS(e.x);
    int minX = PS(8) + pillW / 2;
    int maxX = V.W - PS(8) - pillW / 2;
    if (minX <= maxX) cx = std::max(minX, std::min(maxX, cx));
    else cx = V.W / 2;

    int top = includeShake ? WY(e.y + e.size * 0.5f + 8.0f) : PS(e.y + e.size * 0.5f + 8.0f);
    return SDL_Rect{cx - pillW / 2, top, pillW, pillH};
}

static void drawEnemyWord(const Enemy& e) {
    if (e.dying >= 0.0f) return;

    const Theme& T = THEMES[0];

    float spawn = smoothstep01(e.age / 0.35f);

    int ww = 0;
    SDL_Rect pill = enemyWordPill(e, ww, true);

    Color bgc = e.selected ? rgb(4, 10, 24, 238) : rgb(4, 8, 22, 196);
    Color edge = e.selected ? T.primary : withAlpha(WHITE, 0.18f);

    if (e.doomed) { bgc = rgb(4, 10, 24, 130); edge = withAlpha(T.primary, 0.35f); }

    if (e.selected) {
        SDL_Rect halo{pill.x - PS(4), pill.y - PS(4), pill.w + PS(8), pill.h + PS(8)};
        strokeRound(halo, PS(20), scaleAlpha(withAlpha(T.primary, 0.34f), spawn), std::max(2, PS(4)));
    }

    panel(pill, PS(16), scaleAlpha(bgc, spawn), scaleAlpha(edge, spawn), std::max(1, PS(2)));

    int tx = pill.x + (pill.w - ww) / 2;
    int ty = pill.y + (pill.h - g_text.height(F_WORD)) / 2;

    Color rest = e.doomed ? withAlpha(T.primary, 0.6f) : WHITE;

    drawWordChars(F_WORD, e.word, e.typed, tx, ty, scaleAlpha(T.primary, spawn), scaleAlpha(rest, spawn));
}

static void drawShip() {
    const Theme& T = THEMES[0];

    float bob = std::sin(G.shipBob * 3.0f) * 4.0f;
    float x = shipX();
    float y = G.shipY + bob;

    // twin engine flames
    float flick = 0.75f + 0.25f * std::sin(G.shipBob * 40.0f);
    drawGlow(x - 17, y + 46, 34.0f * flick, T.secondary, 0.75f);
    drawGlow(x + 17, y + 46, 34.0f * flick, T.secondary, 0.75f);
    drawGlow(x, y + 52, 46.0f * flick, T.secondary, 0.45f);
    drawGlow(x, y + 40, 22.0f * flick, WHITE, 0.5f);

    Color body = mix(T.primary, RED, G.shipHit);
    float alpha = (G.shipHit > 0.0f && static_cast<int>(G.shipHit * 14.0f) % 2 == 0) ? 0.45f : 1.0f;

    drawGlow(x, y, 80.0f, T.primary, 0.16f);
    drawSprite(SP_SHIP_BODY, x, y, 100, 100, body, alpha, G.shipAngle);
    drawSprite(SP_SHIP_DETAIL, x, y, 100, 100, WHITE, alpha, G.shipAngle);

    if (G.shipHit > 0.0f) drawSprite(SP_RING, x, y, 150.0f * (1.4f - 0.4f * G.shipHit), 150.0f * (1.4f - 0.4f * G.shipHit), RED, G.shipHit, 0.0f);

    if (G.muzzle > 0.0f) drawGlow(x, y - 50, 50.0f * G.muzzle, T.secondary, 0.9f * G.muzzle);
}

static void drawWorld() {
    const Theme& T = THEMES[0];

    V.shakeX = V.shakeY = 0.0f;
    if (G.shake > 0.0f && !fxLow()) {
        V.shakeX = frand(-1.0f, 1.0f) * G.shake * PS(9);
        V.shakeY = frand(-1.0f, 1.0f) * G.shake * PS(9);
    }

    // danger glow along the bottom edge
    if (G.danger > 0.02f) {
        int h = PS(90);
        fillRound(SDL_Rect{0, V.H - h, V.W, h + PS(20)}, 0, withAlpha(RED, 0.10f * G.danger));
    }

    // targeting beam
    if (G.target >= 0 && G.en[G.target].active && !fxLow()) {
        const Enemy& t = G.en[G.target];
        float sx = shipX(), sy = G.shipY - 50.0f;
        float dx = t.x - sx, dy = t.y - sy;
        float len = std::hypot(dx, dy);

        if (len > 10.0f) {
            float a = 0.28f + 0.14f * std::sin(g_bgTime * 9.0f);
            drawSprite(SP_BOLT, (sx + t.x) * 0.5f, (sy + t.y) * 0.5f, 9.0f, len, T.primary, a, std::atan2(dx, -dy) * 57.29578f);
        }
    }

    // enemies (bodies first, words afterwards so text is never covered)
    for (const Enemy& e : G.en) if (e.active) drawEnemy(e);

    // projectiles
    for (const Projectile& p : G.pr) {
        if (!p.active) continue;

        if (!fxLow()) {
            for (int k = 0; k < p.trailN; ++k) {
                float f = 1.0f - static_cast<float>(k) / 7.0f;
                drawGlow(p.trailX[k], p.trailY[k], 22.0f * f, T.secondary, 0.55f * f);
            }
        }

        drawGlow(p.x, p.y, 46.0f, T.secondary, 0.7f);
        drawSprite(SP_BOLT, p.x, p.y, 30.0f, 112.0f, mix(T.secondary, WHITE, 0.45f), 1.0f, p.angle);
    }

    drawShip();

    // rings
    for (const Ring& r : G.rg) {
        if (!r.active) continue;

        float k = r.t / r.dur;
        float radius = r.maxR * (0.25f + 0.75f * (1.0f - (1.0f - k) * (1.0f - k)));

        drawSprite(SP_RING, r.x, r.y, radius * 2.0f, radius * 2.0f, r.col, 0.8f * (1.0f - k), 0.0f);
    }

    // plasma shots
    for (const EnemyShot& sh : G.es) {
        if (!sh.active) continue;
        drawGlow(sh.x, sh.y, 34.0f, rgb(255, 70, 70), 0.9f);
        drawGlow(sh.x, sh.y, 14.0f, WHITE, 1.0f);
    }

    // particles (additive glow)
    for (const Particle& p : G.pa) {
        if (!p.active) continue;

        float k = p.life / p.maxLife;
        drawGlow(p.x, p.y, p.size * (0.4f + 0.6f * k), p.col, k);
    }

    for (const Enemy& e : G.en) if (e.active) drawEnemyWord(e);

    // floating texts
    for (const Floater& f : G.fl) {
        if (!f.active) continue;

        float k = f.t / f.dur;
        float a = k < 0.15f ? k / 0.15f : (k > 0.65f ? (1.0f - k) / 0.35f : 1.0f);

        FontSlot font = f.big ? F_POP : F_BTN;
        int w = g_text.width(font, f.text);
        int h = g_text.height(font);

        int x = WX(f.x) - w / 2;
        x = std::max(PS(8), std::min(V.W - PS(8) - w, x));

        int fy = std::max(WY(f.y), UY(HUD_H + 30.0f));   // keep popups readable below the HUD bar

        g_text.draw(font, f.text, x + 2, fy - h / 2 + 2, rgb(0, 0, 0, static_cast<Uint8>(140 * clamp01(a))));
        g_text.draw(font, f.text, x, fy - h / 2, scaleAlpha(f.col, a));
    }

    V.shakeX = V.shakeY = 0.0f;

    // damage vignette + low-HP heartbeat
    float vig = G.dmgFlash;
    if (G.hp == 1) vig = std::max(vig, 0.25f + 0.2f * std::sin(g_bgTime * 5.0f));

    if (vig > 0.0f) {
        Color c = rgb(255, 30, 50, static_cast<Uint8>(std::lround(90.0f * clamp01(vig))));
        int e = PS(40);
        fill(SDL_Rect{0, 0, V.W, e}, c);
        fill(SDL_Rect{0, V.H - e, V.W, e}, c);
        fill(SDL_Rect{0, 0, e, V.H}, c);
        fill(SDL_Rect{V.W - e, 0, e, V.H}, c);
    }

    if (G.levelFlash > 0.0f) fill(SDL_Rect{0, 0, V.W, V.H}, rgb(255, 255, 255, static_cast<Uint8>(40.0f * G.levelFlash)));
}

// =====================================================================
//  HUD
// =====================================================================

static void drawHeart(float x, float y, float size, bool full) {
    Color c = full ? rgb(255, 80, 120) : rgb(80, 60, 80);
    drawSprite(SP_HEART, x, y, size, size, c, 1.0f, 0.0f, false);
}

static void drawHud() {
    const Theme& T = THEMES[0];
    float cx = V.ww * 0.5f;

    // LEVEL / SCORE / BEST / COMBO / LIVES in one slim row between the close and speaker buttons
    {
        float rawLeft = PAD * 0.7f + TOPBTN_W + 22.0f;
        float rawRight = V.ww - PAD * 0.7f - TOPBTN_W - 22.0f;
        float hudW = std::min(rawRight - rawLeft, 1100.0f);
        float left = (V.ww - hudW) * 0.5f;
        float step = hudW / 5.0f;
        Color lbl = rgb(138, 160, 192);

        auto cell = [&](int i, const char* label, const char* value, Color vc, bool pop = false) {
            float x = left + step * (i + 0.5f);
            hudText(F_LABEL, label, x, 14.0f, lbl, 1.3f);
            hudText(pop ? F_HUD : F_HUDS, value, x, pop ? 34.0f : 35.0f, vc);
        };

        cell(0, "LEVEL", fmt("%d", G.level), WHITE);
        cell(1, "SCORE", fmt("%d", static_cast<int>(std::lround(G.scoreShown))), mix(WHITE, GOLD, clamp01(G.scorePulse)), G.scorePulse > 0.3f);
        cell(2, "BEST",  fmt("%d", std::max(g_stats.highScore[0], static_cast<int>(std::lround(G.scoreShown)))), WHITE);
        cell(3, "COMBO", fmt("%dx", G.combo), G.combo > 4 ? GOLD : WHITE, G.comboPop > 0.45f);

        float lx = left + step * 4.5f;
        hudText(F_LABEL, "LIVES", lx, 14.0f, lbl, 1.3f);
        for (int i = 0; i < G.maxHp; ++i)
            drawHeart(lx + (i - (G.maxHp - 1) * 0.5f) * 22.0f, 35.0f, 19.0f, i < G.hp);

        // the heart that was just lost swells, turns red and fades away
        if (g_heartHit > 0.02f && G.hp >= 0 && G.hp < G.maxHp) {
            float k = g_heartHit;
            float x = lx + (G.hp - (G.maxHp - 1) * 0.5f) * 22.0f;
            float old = g_uiAlpha;
            g_uiAlpha = old * k;
            drawGlow(x, 35.0f, 34.0f, rgb(255, 40, 70), 0.8f, false);
            drawHeart(x, 35.0f, 19.0f + (1.0f - k) * 26.0f, true);
            g_uiAlpha = old;
        }

        // slim level-progress line under LEVEL
        if (g_set.autoIncrease) {
            float bx = left + step * 0.5f - 34.0f;
            SDL_Rect track = URect(bx, 49.0f, 68.0f, 3.0f);
            fillRound(track, PS(1.5f), rgb(255, 255, 255, 28));
            fillRound(SDL_Rect{track.x, track.y, std::max(PS(3), static_cast<int>(track.w * clamp01(G.xpShown))), track.h},
                      PS(1.5f), withAlpha(T.secondary, 0.95f));
        }
    }

    drawFeverBadge(g_bgTime, PAD + 66.0f, HUD_H + 24.0f);

    // Target readout (bottom-left): the word you are typing, big and clear
    {
        float bx = PAD, bh = 78, by = WORLD_H - bh - 26;
        float bw = 180;

        if (G.target >= 0 && G.en[G.target].active) {
            const Enemy& e = G.en[G.target];
            int ww = g_text.width(F_INPUT, e.word);
            bw = std::max(bw, ww / V.S + 48.0f);

            SDL_Rect box = URect(bx, by, bw, bh);
            Color edge = mix(withAlpha(T.primary, 0.75f), RED, G.errFlash);
            panel(box, PS(20), rgb(4, 9, 22, 232), edge, std::max(1, PS(2)));

            drawText(F_LABEL, "TARGET", bx + 24, by + 16, GREY, 0, false, 1.5f);

            int x = box.x + PS(24);
            int y = box.y + PS(30);
            drawWordChars(F_INPUT, e.word, e.typed, x, y, T.primary, WHITE);

            int done = g_text.widthN(F_INPUT, e.word, e.typed);
            float blink = 0.5f + 0.5f * std::sin(g_bgTime * 9.0f);
            fill(SDL_Rect{x + done, y + PS(4), std::max(2, PS(3)), g_text.height(F_INPUT) - PS(8)}, withAlpha(T.secondary, blink));
        } else if (G.intro <= 0.0f) {
            float pulse = 0.5f + 0.5f * std::sin(g_bgTime * 3.0f);
            drawText(F_SMALL, "TYPE A WORD TO FIRE", bx, WORLD_H - 40, withAlpha(WHITE, 0.55f + 0.25f * pulse));
        }
    }

    // Key hints (bottom-right)
    drawText(F_SMALL, "TAB target   ESC pause", V.ww - PAD, WORLD_H - 34, withAlpha(WHITE, 0.58f), 2);

    // Level banner (+ which enemy type just unlocked)
    if (G.levelBanner > 0.0f) {
        float t = G.levelBanner / 2.3f;
        float a = t > 0.85f ? (1.0f - t) / 0.15f : (t < 0.25f ? t / 0.25f : 1.0f);

        drawText(F_H1, fmt("LEVEL %d", G.level), cx, WORLD_H * 0.30f, withAlpha(T.secondary, a), 1, false, 6.0f);
        fill(URect(cx - 90, WORLD_H * 0.30f + 34, 180, 3), withAlpha(T.secondary, a * 0.8f));

        if (G.levelUnlock >= 0)
            drawText(F_BTN, fmt("NEW ENEMY: %s", ENEMY_NAMES[G.levelUnlock]), cx, WORLD_H * 0.30f + 68,
                     withAlpha(enemyColor(G.levelUnlock), a), 1, false, 3.0f);
    }

    // READY / GO countdown
    if (G.intro > 0.0f) {
        bool go = G.intro < 0.8f;
        float t = go ? G.intro / 0.8f : (G.intro - 0.8f) / 0.9f;
        float a = go ? clamp01(t * 1.5f) : 1.0f;

        float e = 1.0f - t;
        drawGlow(cx, WORLD_H * 0.42f, 250.0f + 70.0f * e, go ? GOLD : THEMES[0].primary, 0.30f * (go ? clamp01(t * 1.5f) : clamp01(e * 7.0f)), false);
        drawText(F_BIG, go ? "GO!" : "READY", cx, WORLD_H * 0.42f - (go ? 10.0f * e : 0.0f), withAlpha(go ? GOLD : WHITE, a), 1, false, 8.0f);
    }
}

// =====================================================================
//  OVERLAYS + MENU
// =====================================================================

static void drawDim(float alpha) {
    fill(SDL_Rect{0, 0, V.W, V.H}, rgb(2, 4, 12, static_cast<Uint8>(std::lround(alpha * 255.0f))));
}

static void drawPause() {
    const Theme& T = THEMES[0];

    drawDim(0.72f);

    float cx = V.ww * 0.5f;
    float top = 92.0f;

    SDL_Rect p = URect(cx - 270, top, 540, 536);
    panel(p, PS(34), rgb(10, 14, 34, 250), withAlpha(T.primary, 0.7f), std::max(1, PS(2)));

    drawText(F_H1, "PAUSED", cx, top + 62, WHITE, 1, false, 5.0f);
    fill(URect(cx - 44, top + 98, 88, 4), T.primary);

    drawButton(B_RESUME,  cx - 220, top + 140, 440, 90, "RESUME",  mix(T.primary, rgb(0, 0, 0), 0.55f), WHITE);
    drawButton(B_RESTART, cx - 220, top + 250, 440, 90, "RESTART", rgb(20, 26, 52), WHITE);
    drawButton(B_EXIT,    cx - 220, top + 360, 440, 90, "MAIN MENU", rgb(28, 34, 62), WHITE);

    drawText(F_SMALL, "SPACE to resume    ESC again to close", cx, top + 490, GREY, 1);
}

static void statRow(float x1, float x2, float y, const char* label, const char* value, Color vc) {
    drawText(F_BODY, label, x1, y, GREY);
    drawText(F_BTN, value, x2, y, vc, 2);
    fill(URect(x1, y + 24, x2 - x1, 1), rgb(255, 255, 255, 22));
}

static void drawGameOver() {
    const Theme& T = THEMES[0];

    drawDim(0.80f);

    float pw = std::min(980.0f, V.ww - 60.0f), ph = 540;
    float px = (V.ww - pw) * 0.5f, py = (WORLD_H - ph) * 0.5f;

    SDL_Rect p = URect(px, py, pw, ph);
    panel(p, PS(34), rgb(10, 14, 34, 252), withAlpha(T.primary, 0.7f), std::max(1, PS(2)));

    // Left: result headline
    float lx = px + pw * 0.255f;
    drawText(F_H1, "GAME OVER", lx, py + 76, RED, 1, false, 4.0f);
    drawText(F_SMALL, "TYPING SPACE", lx, py + 116, GREY, 1, false, 3.0f);

    drawText(F_LABEL, "FINAL SCORE", lx, py + 190, GREY, 1, false, 2.0f);
    drawText(F_TITLE, fmt("%d", cu(G.score)), lx, py + 256, WHITE, 1);

    if (G.newBest) drawText(F_BTN, "NEW BEST!", lx, py + 322, GOLD, 1, false, 2.0f);

    // Right: detailed stats
    float x1 = px + pw * 0.53f, x2 = px + pw - 50.0f, y = py + 84.0f, gap = 50.0f;

    statRow(x1, x2, y, "WPM",               fmt("%d", cu(G.finalWpm)), WHITE);                  y += gap;
    statRow(x1, x2, y, "Average WPM",       fmt("%d", cu(G.avgWpm)), WHITE);                    y += gap;
    statRow(x1, x2, y, "Highest WPM",       fmt("%d", cu(G.wpmPeak)), T.primary);               y += gap;
    statRow(x1, x2, y, "Accuracy",          fmt("%d%%", cu(currentAcc())), WHITE);              y += gap;
    statRow(x1, x2, y, "Enemies Destroyed", fmt("%d", cu(G.killed)), WHITE);                    y += gap;
    statRow(x1, x2, y, "Highest Combo",     fmt("x%d", cu(G.maxCombo)), GOLD);                  y += gap;
    statRow(x1, x2, y, "Level Reached",     fmt("%d", cu(G.level)), T.secondary);

    float bw = std::min(340.0f, pw * 0.36f);
    drawButton(B_RETRY,   px + pw * 0.5f - bw - 20.0f, py + 440, bw, 72, "RETRY", mix(T.primary, rgb(0, 0, 0), 0.55f), WHITE);
    drawButton(B_GAMESEC, px + pw * 0.5f + 20.0f,      py + 440, bw, 72, "GAME SECTION", rgb(20, 26, 52), WHITE, F_BODY);
}

static void drawMenuLeft() {
    const Theme& T = THEMES[0];
    float t = g_bgTime;

    float leftW = V.ww * 0.52f;
    float lcx = leftW * 0.5f;

    uiBegin(0.0f);   // the left side fades in (the ship and enemies are sprites)

    drawText(F_TITLE, "TYPING", lcx, 112, WHITE, 1, false, 8.0f);
    drawText(F_TITLE, "SPACE", lcx, 196, T.primary, 1, false, 14.0f);
    drawText(F_SMALL, "ARCADE TYPING SHOOTER", lcx, 254, GREY, 1, false, 5.0f);

    // Decorative ship + orbiting enemies
    float sy = 450.0f + std::sin(t * 2.0f) * 6.0f;
    drawGlow(lcx, sy + 30, 110.0f, T.secondary, 0.45f, false);
    drawGlow(lcx - 15, sy + 62, 28.0f + 5.0f * std::sin(t * 30.0f), T.secondary, 0.7f, false);
    drawGlow(lcx + 15, sy + 62, 28.0f + 5.0f * std::sin(t * 30.0f + 1.0f), T.secondary, 0.7f, false);
    drawSprite(SP_SHIP_BODY, lcx, sy, 130, 130, T.primary, 1.0f, std::sin(t * 0.8f) * 8.0f, false);
    drawSprite(SP_SHIP_DETAIL, lcx, sy, 130, 130, WHITE, 1.0f, std::sin(t * 0.8f) * 8.0f, false);

    for (int i = 0; i < 3; ++i) {
        float ang = t * 0.7f + i * 2.094f;
        float ex = lcx + std::cos(ang) * 200.0f;
        float ey = 430.0f + std::sin(ang) * 58.0f;
        int type = (i == 0) ? ET_NORMAL : (i == 1 ? ET_FAST : ET_TANK);
        float sz = ENEMY_SIZE[type] * 0.7f;

        drawGlow(ex, ey, sz * 0.9f, enemyColor(type), 0.25f, false);
        drawSprite(SPRITE_BODY[type], ex, ey, sz, sz, enemyColor(type), 1.0f, 0.0f, false);
        drawSprite(SPRITE_DETAIL[type], ex, ey, sz, sz, WHITE, 1.0f, 0.0f, false);
    }

    uiEnd();

}

static void drawMenu() {
    const Theme& T = THEMES[0];
    float t = g_bgTime;

    float leftW = V.ww * 0.52f;
    float lcx = leftW * 0.5f;

    (void)lcx;
    (void)t;
    drawMenuLeft();

    // Right: menu panel (constrained on ultrawide 20:9 displays so controls stay compact)
    float rightZoneX = V.ww * 0.52f;
    float rightZoneW = V.ww - rightZoneX - PAD;
    float rw = std::min(rightZoneW, 560.0f);
    float rx = rightZoneX + (rightZoneW - rw) * 0.5f;
    float cx = rx + rw * 0.5f;
    const float TP = 104.0f;     // top of the panel (the panel is centred on the screen)

    uiBegin(24.0f);

    panel(URect(rx, TP, rw, 484.0f), PS(28), rgb(10, 14, 34, 238), withAlpha(T.primary, 0.55f), std::max(1, PS(2)));

    drawText(F_LABEL, "STARTING LEVEL", cx, TP + 28.0f, T.primary, 1, false, 3.0f);
    drawButton(B_LVL_DN, cx - 130.0f, TP + 46.0f, 56.0f, 48.0f, "-", rgb(25, 32, 58), WHITE, F_H1);
    drawText(F_H1, fmt("%d", g_set.startLevel), cx, TP + 70.0f, WHITE, 1);
    drawButton(B_LVL_UP, cx + 74.0f, TP + 46.0f, 56.0f, 48.0f, "+", rgb(25, 32, 58), WHITE, F_H1);

    drawToggle(B_AUTO, cx - 150.0f, TP + 114.0f, 300.0f, "Gradually increase level", g_set.autoIncrease, T.primary);

    drawGlow(cx, TP + 211.0f, 180.0f + 10.0f * std::sin(t * 3.0f), T.primary, 0.14f + 0.06f * std::sin(t * 3.0f), false);
    drawButton(B_START, cx - 150.0f, TP + 178.0f, 300.0f, 66.0f, "LAUNCH GAME", mix(T.primary, rgb(0, 0, 0), 0.55f), WHITE);

    drawText(F_SMALL, "SPACE  start        ESC  close", cx, TP + 268.0f, GREY, 1);

    fill(URect(rx + 28.0f, TP + 294.0f, rw - 56.0f, 1.0f), rgb(255, 255, 255, 30));
    drawText(F_LABEL, "YOUR STATS", cx, TP + 318.0f, GOLD, 1, false, 3.0f);

    int totalChars = g_stats.totalCorrect + g_stats.totalWrong;
    int acc = totalChars > 0 ? static_cast<int>(std::lround(g_stats.totalCorrect * 100.0 / totalChars)) : 0;

    const char* labels[6] = {"GAMES", "BEST WPM", "ACCURACY", "DESTROYED", "BEST COMBO", "TOP LEVEL"};
    const char* values[6] = {fmt("%d", g_stats.gamesPlayed), fmt("%d", g_stats.bestWpm), fmt("%d%%", acc),
                             fmt("%d", g_stats.enemiesDestroyed), fmt("x%d", g_stats.highCombo), fmt("%d", g_stats.highLevel)};

    float cellW = (rw - 28.0f * 2.0f - 16.0f) / 3.0f;
    for (int i = 0; i < 6; ++i) {
        float cxl = rx + 28.0f + (i % 3) * (cellW + 8.0f);
        float cyt = TP + 338.0f + (i / 3) * 64.0f;
        fillRound(URect(cxl, cyt, cellW, 54.0f), PS(11), rgb(255, 255, 255, 12));
        drawText(F_BODY, values[i], cxl + cellW * 0.5f, cyt + 19.0f, WHITE, 1);
        drawText(F_LABEL, labels[i], cxl + cellW * 0.5f, cyt + 40.0f, rgb(146, 170, 204), 1, false, 1.0f);
    }

    uiEnd();
}

// =====================================================================
//  ACTIONS
// =====================================================================

static void startGame() {
    resetGame();
    g_fade = 1.0f;
    g_feverK = 0.0f;
    g_screen = SC_PLAY;
}

static void pauseGame() {
    if (g_screen == SC_PLAY) g_screen = SC_PAUSE;
}

static void resumeGame() {
    if (g_screen == SC_PAUSE) g_screen = SC_PLAY;
}

static void toMenu() {
    if (g_screen == SC_PAUSE || g_screen == SC_PLAY) {
        G.wpmPeak = std::max(G.wpmPeak, currentWpm());
        commitStats();
    }

    g_screen = SC_MENU;
}

// Tap (or click) on an enemy / its word locks it.
static bool tapSelect(int px, int py) {
    float wx = px / V.S;
    float wy = py / V.S;

    int best = -1;
    float bestD = 1e9f;

    for (int i = 0; i < MAX_ENEMIES; ++i) {
        const Enemy& e = G.en[i];
        if (!e.active || e.doomed || e.dying >= 0.0f) continue;

        float d = std::hypot(wx - e.x, wy - e.y);
        bool onBody = d < e.size * 0.62f + 18.0f;

        int ww = 0;
        SDL_Rect pill = enemyWordPill(e, ww, false);
        int pad = std::max(10, PS(10));
        SDL_Rect hitPill = ensureMinTouch(SDL_Rect{pill.x - pad, pill.y - pad, pill.w + pad * 2, pill.h + pad * 2}, 44);
        bool onPill = inside(px, py, hitPill);

        if ((onBody || onPill) && d < bestD) { best = i; bestD = d; }
    }

    if (best >= 0) {
        selectEnemy(best);
        sfxUi();
        return true;
    }

    return false;
}

// =====================================================================
//  MAIN
// =====================================================================


// ---- hub banner: this game's own menu preview (left half of its menu) ----
// Everything heavy (text atlas, sprites, background) is baked ONCE here at the game's real
// screen scale and then reused by run(), so starting the game from the hub is instant.
static bool g_hubReady = false;
static bool g_assetsBaked = false;
static SDL_Renderer* g_boundRd = nullptr;
static int g_hubW = 0, g_hubH = 0;
static float g_hubSn = 1.0f;

static void resetGpuAssetState(bool destroyTex) {
    if (destroyTex) {
        clearRoundCache();
        g_text.clear();
        freeAssets();
        if (g_bg) SDL_DestroyTexture(g_bg);
    } else {
        dropRoundCache();
        g_text.drop();
        for (SDL_Texture*& t : g_sprite) t = nullptr;
        g_glow = nullptr;
    }
    g_bg = nullptr;
    g_hubReady = false;
    g_assetsBaked = false;
    g_bgW = g_bgH = 0;
    g_text.builtScale = -1.0f;
    g_text.builtBig = false;
    g_boundRd = nullptr;
}
void hubInvalidate() {
    resetGpuAssetState(g_boundRd != nullptr);
}
void hubPrepare(SDL_Renderer* rdr, int nW, int nH) {
    if (g_boundRd && g_boundRd != rdr) resetGpuAssetState(false);
    g_rd = rdr;
    g_boundRd = rdr;
    SDL_SetRenderDrawBlendMode(g_rd, SDL_BLENDMODE_BLEND);
    g_ptrX = g_ptrY = -1;
    float Sn = nH / WORLD_H;
    bool rebuild = !g_hubReady || nW != g_hubW || nH != g_hubH || std::fabs(Sn - g_text.builtScale) > 0.002f;
    V.W = nW; V.H = nH; V.S = Sn; V.ww = nW / Sn; V.yOff = 0.0f; V.shakeX = V.shakeY = 0.0f;
    g_hubSn = Sn;
    if (rebuild) {
        if (!g_hubReady) { g_screen = SC_MENU; initStars(); uiAnimReset(); }
        clearRoundCache();
        g_text.build(Sn, false);
        if (!g_assetsBaked) { bakeAssets(); g_assetsBaked = true; }
        bakeBackground();
        prewarmRound();
        g_hubW = nW; g_hubH = nH; g_hubReady = true;
    }
}
// Draw the menu preview scaled down into the current render target (iw x ih pixels).
void hubRender(int iw, int ih, float Sp, int steps) {
    float k = Sp / g_hubSn;
    SDL_SetRenderScale(g_rd, k, k);
    V.W = std::max(1, (int)(iw / k)); V.H = std::max(1, (int)(ih / k)); V.S = g_hubSn;
    V.ww = (V.W / V.S) / 0.52f;
    g_dt = 0.1f;
    for (int i = 0; i < steps; ++i) {
        updateBackground(0.1f);
        uiAnimUpdate(0.1f);
    }
    g_btns.clear();
    drawBackground();
    drawMenuLeft();
    SDL_SetRenderScale(g_rd, 1.0f, 1.0f);
    V.W = g_hubW; V.H = g_hubH; V.ww = V.W / V.S;
}

static bool e_quit = false;
static bool e_assetsDirty = false;
static bool e_hasFinger = false;
static SDL_FingerID e_fingerId = 0;
static int e_lastKeyCh = 0;
static Uint64 e_lastKeyTs = 0;
static float e_dtSmooth = 1.0f / 60.0f;
static int e_lastTheme = -1;
static int e_lastScr = -1;
static int e_lastHid = B_NONE;

static void eChangeLevel(int d) {
    g_set.startLevel = std::max(1, std::min(MAX_START_LEVEL, g_set.startLevel + d));
    writeSave();
    sfxUi();
}
static void eActivate(int id) {
    switch (id) {
    case B_START:
    case B_RETRY:   sfxUi(); startGame(); break;
    case B_LVL_DN:  eChangeLevel(-1); break;
    case B_LVL_UP:  eChangeLevel(+1); break;
    case B_AUTO:    g_set.autoIncrease = !g_set.autoIncrease; writeSave(); sfxUi(); break;
    case B_SOUND:   g_set.sound = !g_set.sound; g_soundOn.store(g_set.sound, std::memory_order_relaxed); writeSave(); sfxUi(); break;
    case B_CLOSE:   e_quit = true; break;
    case B_RESUME:  sfxUi(); resumeGame(); break;
    case B_RESTART: sfxUi(); commitStats(); startGame(); break;
    case B_EXIT:
    case B_GAMESEC: sfxUi(); toMenu(); break;
    default: break;
    }
}
void enterEmbed(SDL_Renderer* rd, int pw, int ph) {
    if (g_boundRd && g_boundRd != rd) resetGpuAssetState(false);
    g_rd = rd;
    g_boundRd = rd;
    SDL_SetRenderDrawBlendMode(g_rd, SDL_BLENDMODE_BLEND);
    loadSave();
    resetAudioState();
    initAudio();
    initStars();
    resetGame();
    if (!g_assetsBaked) { bakeAssets(); g_assetsBaked = true; }
    e_quit = false;
    e_assetsDirty = false;
    e_hasFinger = false;
    e_lastKeyCh = 0;
    e_lastKeyTs = 0;
    e_dtSmooth = 1.0f / 60.0f;
    e_lastTheme = (g_bg && g_hubReady && g_bgW == V.W && g_bgH == V.H) ? 0 : -1;
    e_lastScr = -1;
    e_lastHid = B_NONE;
    g_btns.clear();
    g_pressed = B_NONE;
    g_ptrX = g_ptrY = -1;
    auto sm = ScreenNorm::compute(pw, ph);
    V.W = std::max(1, pw); V.H = std::max(1, ph);
    V.S = sm.scale; V.ww = sm.worldW; V.yOff = sm.yOffset;
    if (g_text.builtScale > 0.0f && std::fabs(V.S - g_text.builtScale) <= 0.002f && !g_text.builtBig) {
        g_text.ensureBig();
    }
}
void leaveEmbed() {
    toMenu();
    writeSave();
    if (g_audio) { SDL_DestroyAudioStream(g_audio); g_audio = nullptr; }
    resetAudioState();
    g_btns.clear();
    g_pressed = B_NONE;
    e_hasFinger = false;
    e_lastKeyCh = 0;
    g_rd = nullptr;
}
void onEventEmbed(const SDL_Event& e, int lx, int ly, bool inside) {
    int ay = ly - static_cast<int>(V.yOff);
    switch (e.type) {
    case SDL_EVENT_WINDOW_MINIMIZED:
    case SDL_EVENT_WINDOW_HIDDEN:
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        pauseGame();
        break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
    case SDL_EVENT_RENDER_TARGETS_RESET:
        e_assetsDirty = true;
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (g_screen == SC_PLAY && G.intro <= 0.0f && e.text.text) {
            for (const unsigned char* p = reinterpret_cast<const unsigned char*>(e.text.text); *p; ++p) {
                char c = static_cast<char>(std::tolower(*p));
                if (c >= 'a' && c <= 'z') {
                    if (c == e_lastKeyCh && e.text.timestamp >= e_lastKeyTs &&
                        (e.text.timestamp - e_lastKeyTs) < 50000000ULL) {
                        e_lastKeyCh = 0;
                        continue;
                    }
                    onChar(c);
                }
            }
        }
        break;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e.key.key;
        bool mod = (e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) != 0;
        if (k == SDLK_ESCAPE || k == SDLK_AC_BACK) {
            if (e.key.repeat) break;
            if (g_screen == SC_PLAY) pauseGame();
            else if (g_screen == SC_OVER) toMenu();
            else e_quit = true;
        } else if (k == SDLK_SPACE || k == SDLK_RETURN || k == SDLK_KP_ENTER) {
            if (e.key.repeat) break;
            if (g_screen == SC_MENU || g_screen == SC_OVER) { sfxUi(); startGame(); }
            else if (g_screen == SC_PAUSE) resumeGame();
        } else if (g_screen == SC_MENU && (k == SDLK_LEFT || k == SDLK_MINUS)) {
            eChangeLevel(-1);
        } else if (g_screen == SC_MENU && (k == SDLK_RIGHT || k == SDLK_EQUALS || k == SDLK_PLUS)) {
            eChangeLevel(+1);
        } else if (g_screen == SC_PLAY && !mod) {
            if (k == SDLK_BACKSPACE) onBackspace();
            else if (k == SDLK_TAB) cycleTarget();
            else if (k >= SDLK_A && k <= SDLK_Z && !e.key.repeat) {
                char ch = static_cast<char>('a' + (k - SDLK_A));
                e_lastKeyCh = ch;
                e_lastKeyTs = e.key.timestamp;
                onChar(ch);
            }
        }
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (inside) { g_ptrX = lx; g_ptrY = ly; }
        else { g_ptrX = g_ptrY = -1; }
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (!e_hasFinger || e.tfinger.fingerID != e_fingerId) break;
        if (inside) { g_ptrX = lx; g_ptrY = ly; }
        else { g_ptrX = g_ptrY = -1; }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && inside) {
            g_pressed = hitBtn(lx, ly);
            if (g_screen == SC_PLAY && g_pressed == B_NONE) tapSelect(lx, ay);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT) {
            int id = inside ? hitBtn(lx, ly) : B_NONE;
            if (id != B_NONE && id == g_pressed) eActivate(id);
            g_pressed = B_NONE;
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        if (!inside || e_hasFinger) break;
        e_hasFinger = true;
        e_fingerId = e.tfinger.fingerID;
        g_ptrX = lx; g_ptrY = ly;
        g_pressed = hitBtn(lx, ly);
        if (g_screen == SC_PLAY && g_pressed == B_NONE) tapSelect(lx, ay);
        break;
    case SDL_EVENT_FINGER_UP:
        if (!e_hasFinger || e.tfinger.fingerID != e_fingerId) break;
        e_hasFinger = false;
        if (inside) {
            int id = hitBtn(lx, ly);
            if (id != B_NONE && id == g_pressed) eActivate(id);
        }
        g_pressed = B_NONE;
        g_ptrX = g_ptrY = -1;
        break;
    case SDL_EVENT_FINGER_CANCELED:
        if (e_hasFinger && e.tfinger.fingerID == e_fingerId) {
            e_hasFinger = false;
            g_pressed = B_NONE;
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
        bakeAssets();
        g_assetsBaked = true;
        g_text.build(V.S, true);
        e_lastTheme = -1;
    } else if (needTextRebuild) {
        clearRoundCache();
        g_text.build(V.S, true);
        e_lastTheme = -1;
    } else if (!g_text.builtBig) {
        g_text.ensureBig();
    }
    if (e_lastTheme != 0 || !g_bg || g_bgW != V.W || g_bgH != V.H) {
        bakeBackground();
        prewarmRound();
        e_lastTheme = 0;
    }
    updateBackground(dt);
    if (g_screen == SC_PLAY) updateWorld(dt);
    else if (g_screen == SC_OVER) updateEffects(dt);
    g_dt = dt;
    if (e_lastScr != static_cast<int>(g_screen)) { uiAnimReset(); e_lastScr = static_cast<int>(g_screen); }
    uiAnimUpdate(dt);
    int hid = g_ptrX >= 0 ? hitBtn(g_ptrX, g_ptrY) : B_NONE;
    if (hid != B_NONE && hid != e_lastHid) sfxHover();
    e_lastHid = hid;
    g_heartHit = std::max(0.0f, g_heartHit - dt * 1.8f);
    for (int i = 0; i < B_COUNT; ++i) {
        float target = (i == hid) ? 1.0f : 0.0f;
        g_hov[i] += (target - g_hov[i]) * (1.0f - std::exp(-16.0f * dt));
        if (g_hov[i] < 0.002f) g_hov[i] = 0.0f;
    }
    musicSet(g_screen == SC_MENU || g_screen == SC_PLAY, 2,
             g_screen == SC_PLAY ? (G.fever ? 1.0f : 0.15f + std::min(G.level, 10) * 0.04f) : 0.0f);
    G.scoreShown = approach(G.scoreShown, static_cast<float>(G.score), 9.0f, dt);
    if (std::fabs(G.scoreShown - G.score) < 0.5f) G.scoreShown = static_cast<float>(G.score);
    G.scorePulse = clamp01((G.score - G.scoreShown) / 40.0f);
    g_feverK = approach(g_feverK, (g_screen == SC_PLAY && G.fever) ? 1.0f : 0.0f, 4.0f, dt);
    for (int i = 0; i < B_COUNT; ++i) {
        float target = (g_pressed == i) ? 1.0f : 0.0f;
        g_press[i] = approach(g_press[i], target, 24.0f, dt);
        if (g_press[i] < 0.003f) g_press[i] = 0.0f;
    }
    g_btns.clear();
    drawBackground();
    if (g_screen == SC_MENU) {
        drawMenu();
    } else {
        drawWorld();
        drawFeverAura(g_bgTime);
        drawHud();
        if (g_screen == SC_PAUSE) {
            g_btns.clear();
            uiBegin(30.0f);
            drawPause();
            uiEnd();
        }
        if (g_screen == SC_OVER) {
            g_btns.clear();
            {
                float tt = clamp01((g_bgTime - G.overAt - 0.25f) / 0.9f);
                g_overE = 1.0f - (1.0f - tt) * (1.0f - tt);
            }
            uiBegin(28.0f);
            drawGameOver();
            uiEnd();
            for (const Particle& p : G.pa) {
                if (!p.active) continue;
                float k = p.life / p.maxLife;
                drawGlow(p.x, p.y, p.size * (0.4f + 0.6f * k), p.col, k);
            }
        }
        if (g_fade > 0.0f) fill(SDL_Rect{0, 0, V.W, V.H}, rgb(2, 4, 10, static_cast<Uint8>(255.0f * g_fade)));
    }
    drawTopButtons();
    if (e_quit) { leaveEmbed(); return false; }
    return true;
}

}  // namespace TypingSpace
