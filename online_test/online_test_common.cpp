#include "online_test_common.hpp"
#include "review_page.hpp"
#include "exam_typing.hpp"
#include "firebase_client.hpp"
#include "hindi_keymap.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"
#include "paragraph_bank.hpp"
#include "ar_typing_bank.hpp"
#include "tts_utils.hpp"

#include <SDL3_ttf/SDL_ttf.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <random>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <initializer_list>
#include <utility>

namespace OnlineTest {

// ============================================================================
//  Gfx: anti-aliased vector icons (SDF rasterised at exact device size, cached)
//       + vertical gradient rounded rects. Shared by the Hub, Config and Room UI.
// ============================================================================
namespace Gfx {

namespace detail {

struct Shape { float x0, y0, x1, y1, r; };   // r < 0 => segment (half-width taken from stroke), else filled dot of radius r
struct Builder {
    std::vector<Shape> s;
    void L(float x0, float y0, float x1, float y1) { s.push_back({x0, y0, x1, y1, -1.f}); }
    void dot(float x, float y, float r) { s.push_back({x, y, x, y, r}); }
    void poly(std::initializer_list<std::pair<float, float>> p, bool closed = false) {
        std::vector<std::pair<float, float>> v(p);
        for (size_t i = 0; i + 1 < v.size(); ++i) L(v[i].first, v[i].second, v[i + 1].first, v[i + 1].second);
        if (closed && v.size() > 2) L(v.back().first, v.back().second, v[0].first, v[0].second);
    }
    // angles in degrees, y-down screen space (0 = right, 90 = down); a1 < a0 draws counter-clockwise
    void arc(float cx, float cy, float rx, float ry, float a0, float a1) {
        int n = std::max(6, (int)std::ceil(std::fabs(a1 - a0) / 6.f));
        float px = cx + rx * std::cos(a0 * 0.0174532925f), py = cy + ry * std::sin(a0 * 0.0174532925f);
        for (int i = 1; i <= n; ++i) {
            float a = (a0 + (a1 - a0) * (float)i / (float)n) * 0.0174532925f;
            float x = cx + rx * std::cos(a), y = cy + ry * std::sin(a);
            L(px, py, x, y); px = x; py = y;
        }
    }
    void circle(float cx, float cy, float r) { arc(cx, cy, r, r, 0.f, 360.f); }
    void ellipse(float cx, float cy, float rx, float ry) { arc(cx, cy, rx, ry, 0.f, 360.f); }
    void rrect(float x, float y, float w, float h, float r) {
        L(x + r, y, x + w - r, y);         arc(x + w - r, y + r, r, r, -90.f, 0.f);
        L(x + w, y + r, x + w, y + h - r); arc(x + w - r, y + h - r, r, r, 0.f, 90.f);
        L(x + w - r, y + h, x + r, y + h); arc(x + r, y + h - r, r, r, 90.f, 180.f);
        L(x, y + h - r, x, y + r);         arc(x + r, y + r, r, r, 180.f, 270.f);
    }
    // polyline with quadratic-rounded corners
    void roundPoly(const std::vector<std::pair<float, float>>& p, float rad, bool closed) {
        size_t n = p.size();
        if (n < 3) return;
        std::vector<std::pair<float, float>> out;
        auto unit = [](std::pair<float, float> a, std::pair<float, float> b, float& L2) {
            float dx = b.first - a.first, dy = b.second - a.second; L2 = std::hypot(dx, dy);
            return std::make_pair(L2 > 1e-5f ? dx / L2 : 0.f, L2 > 1e-5f ? dy / L2 : 0.f);
        };
        for (size_t i = 0; i < n; ++i) {
            bool endpoint = !closed && (i == 0 || i == n - 1);
            if (endpoint) { out.push_back(p[i]); continue; }
            auto prev = p[(i + n - 1) % n], cur = p[i], next = p[(i + 1) % n];
            float l0, l1; auto u0 = unit(cur, prev, l0); auto u1 = unit(cur, next, l1);
            float t = std::min(rad, std::min(l0, l1) * 0.5f);
            std::pair<float, float> A{cur.first + u0.first * t, cur.second + u0.second * t};
            std::pair<float, float> B{cur.first + u1.first * t, cur.second + u1.second * t};
            for (int k = 0; k <= 8; ++k) {
                float q = (float)k / 8.f, iq = 1.f - q;
                out.push_back({iq * iq * A.first + 2 * iq * q * cur.first + q * q * B.first,
                               iq * iq * A.second + 2 * iq * q * cur.second + q * q * B.second});
            }
        }
        for (size_t i = 0; i + 1 < out.size(); ++i) L(out[i].first, out[i].second, out[i + 1].first, out[i + 1].second);
        if (closed) L(out.back().first, out.back().second, out[0].first, out[0].second);
    }
};

inline void build(int id, Builder& b) {
    switch (id) {
    case IC_GRID:
        b.rrect(3, 3, 7, 7, 1.5f); b.rrect(14, 3, 7, 7, 1.5f);
        b.rrect(3, 14, 7, 7, 1.5f); b.rrect(14, 14, 7, 7, 1.5f);
        break;
    case IC_RADIO:
        b.circle(12, 12, 2.2f);
        b.arc(12, 12, 6, 6, -45, 45);   b.arc(12, 12, 6, 6, 135, 225);
        b.arc(12, 12, 10, 10, -45, 45); b.arc(12, 12, 10, 10, 135, 225);
        break;
    case IC_USERS:
        b.circle(9, 7, 4);
        b.L(2, 21, 2, 19); b.arc(6, 19, 4, 4, 180, 270); b.L(6, 15, 12, 15); b.arc(12, 19, 4, 4, 270, 360); b.L(16, 19, 16, 21);
        b.arc(15, 7, 4, 4, -75.5f, 75.5f);
        b.L(22, 21, 22, 19); b.arc(18, 19, 4, 4, 0, -75.5f);
        break;
    case IC_USER:
        b.circle(12, 7.5f, 4.2f);
        b.L(5, 21, 5, 19); b.arc(9, 19, 4, 4, 180, 270); b.L(9, 15, 15, 15); b.arc(15, 19, 4, 4, 270, 360); b.L(19, 19, 19, 21);
        break;
    case IC_POWER:
        b.L(12, 2.5f, 12, 11.5f);
        b.arc(12, 13, 9, 9, -45, 225);
        break;
    case IC_PLUS:
        b.L(5, 12, 19, 12); b.L(12, 5, 12, 19);
        break;
    case IC_ARROW_RIGHT:
        b.L(4.5f, 12, 19.5f, 12); b.poly({{12.5f, 5}, {19.5f, 12}, {12.5f, 19}});
        break;
    case IC_CHEVRON_RIGHT:
        b.poly({{9, 5.5f}, {15.5f, 12}, {9, 18.5f}});
        break;
    case IC_REFRESH:
        b.arc(12, 12, 9, 9, 180, 315); b.L(18.36f, 5.64f, 21, 8); b.poly({{21, 3}, {21, 8}, {16, 8}});
        b.arc(12, 12, 9, 9, 0, 135);   b.L(5.64f, 18.36f, 3, 16); b.poly({{8, 16}, {3, 16}, {3, 21}});
        break;
    case IC_LOCK:
        b.rrect(3.5f, 11, 17, 10.5f, 2.2f);
        b.L(7.5f, 11, 7.5f, 7.5f); b.arc(12, 7.5f, 4.5f, 4.5f, 180, 360); b.L(16.5f, 7.5f, 16.5f, 11);
        b.dot(12, 16.2f, 1.2f);
        break;
    case IC_KEYBOARD:
        b.rrect(2, 4.5f, 20, 15, 2.5f);
        for (int i = 0; i < 4; ++i) { b.dot(6.f + i * 4.f, 9.f, 1.f); }
        for (int i = 0; i < 4; ++i) { b.dot(6.f + i * 4.f, 12.5f, 1.f); }
        b.L(7.5f, 16, 16.5f, 16);
        break;
    case IC_CLIPBOARD:
        b.rrect(8, 2.5f, 8, 4, 1.2f);
        b.L(16, 4.5f, 18, 4.5f); b.arc(18, 6.5f, 2, 2, -90, 0); b.L(20, 6.5f, 20, 20);
        b.arc(18, 20, 2, 2, 0, 90); b.L(18, 22, 6, 22); b.arc(6, 20, 2, 2, 90, 180);
        b.L(4, 20, 4, 6.5f); b.arc(6, 6.5f, 2, 2, 180, 270); b.L(6, 4.5f, 8, 4.5f);
        break;
    case IC_X:
        b.L(6, 6, 18, 18); b.L(18, 6, 6, 18);
        break;
    case IC_CHECK:
        b.poly({{4.5f, 12.5f}, {9.5f, 17.5f}, {19.5f, 6.5f}});
        break;
    case IC_GLOBE:
        b.circle(12, 12, 10); b.L(2, 12, 22, 12); b.ellipse(12, 12, 4.2f, 10);
        break;
    case IC_TIMER:
        b.L(9.5f, 2.5f, 14.5f, 2.5f); b.L(12, 14, 15.2f, 10.8f); b.circle(12, 14, 8);
        break;
    case IC_CLOCK:
        b.circle(12, 12, 10); b.poly({{12, 6.5f}, {12, 12}, {16, 14.2f}});
        break;
    case IC_DELETE:
        b.roundPoly({{10, 5}, {20.5f, 5}, {20.5f, 19}, {10, 19}, {2.6f, 12}}, 2.2f, true);
        b.L(12.5f, 9.5f, 17, 14.5f); b.L(17, 9.5f, 12.5f, 14.5f);
        break;
    case IC_TYPE:
        b.poly({{4.5f, 7.5f}, {4.5f, 4.5f}, {19.5f, 4.5f}, {19.5f, 7.5f}});
        b.L(9, 20, 15, 20); b.L(12, 4.5f, 12, 20);
        break;
    case IC_TARGET:
        b.circle(12, 12, 10); b.circle(12, 12, 6); b.dot(12, 12, 1.4f);
        break;
    case IC_GAUGE:
        b.arc(12, 14, 10, 10, 150, 390); b.L(12, 14, 16.5f, 9.5f); b.dot(12, 14, 1.2f);
        break;
    case IC_PENCIL:
        b.roundPoly({{17.6f, 3.4f}, {20.6f, 6.4f}, {7.6f, 19.4f}, {2.6f, 21.4f}, {4.4f, 16.6f}}, 1.1f, true);
        b.L(14.6f, 6.4f, 17.6f, 9.4f);
        break;
    case IC_TEXT:
        b.L(21, 6, 3, 6); b.L(15, 12, 3, 12); b.L(18, 18, 3, 18);
        break;
    case IC_KEY:
        b.circle(7.5f, 15.5f, 5.2f); b.L(21, 2.5f, 11.4f, 11.6f); b.L(16.2f, 7.4f, 19, 10.2f); b.L(19, 4.6f, 21.4f, 7.f);
        break;
    default: break;
    }
}

}  // namespace detail

// Rasterise icon `id` into an N x N 8-bit coverage map. `sw` is the stroke width in 24-grid units.
inline std::vector<unsigned char> rasterize(int id, int N, float sw) {
    detail::Builder b;
    detail::build(id, b);
    std::vector<unsigned char> out((size_t)N * N, 0);
    const float k = (float)N / 24.f, hw = std::max(0.5f, sw * k * 0.5f);
    std::vector<detail::Shape> sh = b.s;
    for (auto& s : sh) { s.x0 *= k; s.y0 *= k; s.x1 *= k; s.y1 *= k; if (s.r >= 0.f) s.r *= k; }
    for (int py = 0; py < N; ++py) {
        for (int px = 0; px < N; ++px) {
            float fx = px + 0.5f, fy = py + 0.5f, d = 1e9f;
            for (const auto& s : sh) {
                float dx = s.x1 - s.x0, dy = s.y1 - s.y0, l2 = dx * dx + dy * dy;
                float t = l2 > 1e-9f ? std::clamp(((fx - s.x0) * dx + (fy - s.y0) * dy) / l2, 0.f, 1.f) : 0.f;
                float ex = fx - (s.x0 + dx * t), ey = fy - (s.y0 + dy * t);
                float dist = std::sqrt(ex * ex + ey * ey) - (s.r >= 0.f ? s.r * 1.0f : hw);
                if (dist < d) d = dist;
            }
            float cov = std::clamp(0.5f - d, 0.f, 1.f);
            out[(size_t)py * N + px] = (unsigned char)std::lround(cov * 255.f);
        }
    }
    return out;
}



namespace {
struct IconEntry { SDL_Texture* tex = nullptr; uint64_t last = 0; };
SDL_Renderer* gIconRen = nullptr;
std::unordered_map<uint64_t, IconEntry> gIconTex;
uint64_t gIconTick = 0;
constexpr size_t kMaxIconCache = 256;
}

float uiScale(SDL_Window* win, int areaPxW, int areaPxH, float minW, float minH) {
    float ds = 1.f;
    int winW = areaPxW, winH = areaPxH;
    if (win) {
        const float v = SDL_GetWindowDisplayScale(win);
        if (v > 0.5f && v < 8.f) ds = v;
        SDL_GetWindowSizeInPixels(win, &winW, &winH);
    }
    const float shortDp = (float)std::max(1, std::min(winW, winH)) / ds;
    float comfort = 1.f;
    if (shortDp < 600.f) comfort = 0.92f;                       // phones
    else comfort = 0.85f + 0.35f * std::clamp((shortDp - 700.f) / 740.f, 0.f, 1.f);   // tablet/desktop: denser than phone
    float s = ds * comfort;
    s = std::min({s, (float)areaPxW / std::max(1.f, minW), (float)areaPxH / std::max(1.f, minH)});
    return std::clamp(std::floor(s * 20.f + 0.001f) / 20.f, 0.6f, 3.6f);
}

static void releaseRampCache();
void releaseIcons() {
    for (auto& kv : gIconTex) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    gIconTex.clear();
    gIconTick = 0;
    gIconRen = nullptr;  // guard against raw pointer reuse across recreated renderers
    releaseRampCache();
}

void drawIcon(SDL_Renderer* ren, int icon, float cxPx, float cyPx, float sizePx,
              Uint8 r, Uint8 g, Uint8 b, Uint8 a, float strokeUnits, float angleDeg) {
    if (!ren || icon < 0 || icon >= IC_COUNT || sizePx < 4.f || a == 0) return;
    if (gIconRen != ren) { releaseIcons(); gIconRen = ren; }
    const int N = std::max(8, (int)std::lround(sizePx));
    const int sq = (int)std::lround(strokeUnits * 10.f);
    const uint64_t key = ((uint64_t)icon << 40) | ((uint64_t)N << 16) | (uint64_t)sq;
    SDL_Texture* tex = nullptr;
    auto it = gIconTex.find(key);
    if (it != gIconTex.end()) {
        it->second.last = ++gIconTick;
        tex = it->second.tex;
    } else {
        if (gIconTex.size() >= kMaxIconCache) {
            auto old = gIconTex.begin();
            for (auto i = gIconTex.begin(); i != gIconTex.end(); ++i) {
                if (i->second.last < old->second.last) old = i;
            }
            if (old->second.tex) SDL_DestroyTexture(old->second.tex);
            gIconTex.erase(old);
        }
        std::vector<unsigned char> cov = rasterize(icon, N, strokeUnits);
        if (SDL_Surface* sf = SDL_CreateSurface(N, N, SDL_PIXELFORMAT_RGBA32)) {
            for (int y = 0; y < N; ++y) {
                unsigned char* row = (unsigned char*)sf->pixels + (size_t)y * sf->pitch;
                for (int x = 0; x < N; ++x) {
                    row[x * 4 + 0] = 255; row[x * 4 + 1] = 255; row[x * 4 + 2] = 255;
                    row[x * 4 + 3] = cov[(size_t)y * N + x];
                }
            }
            tex = SDL_CreateTextureFromSurface(ren, sf);
            SDL_DestroySurface(sf);
            if (tex) {
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
            }
        }
        if (tex) gIconTex[key] = IconEntry{tex, ++gIconTick};
    }
    if (!tex) return;
    SDL_SetTextureColorMod(tex, r, g, b);
    SDL_SetTextureAlphaMod(tex, a);
    if (std::fabs(angleDeg) < 0.01f) {
        SDL_FRect dst{std::round(cxPx - (float)N * 0.5f), std::round(cyPx - (float)N * 0.5f), (float)N, (float)N};
        SDL_RenderTexture(ren, tex, nullptr, &dst);
    } else {
        SDL_FRect dst{cxPx - (float)N * 0.5f, cyPx - (float)N * 0.5f, (float)N, (float)N};
        SDL_RenderTextureRotated(ren, tex, nullptr, &dst, (double)angleDeg, nullptr, SDL_FLIP_NONE);
    }
}

namespace {
struct RampTex { SDL_Texture* tex = nullptr; uint64_t last = 0; long long texels = 0; };
std::unordered_map<uint64_t, RampTex> gRamp;
long long gRampTexels = 0;
uint64_t gRampTick = 0;

// White rounded-rect mask whose alpha fades 1 -> 0 from top to bottom. Tinted at draw time, it turns a flat
// base fill into an exact vertical gradient with only two draw calls (no clip-rect changes, no per-colour textures).
SDL_Texture* rampTexture(SDL_Renderer* ren, int W, int H, int R) {
    const uint64_t key = ((uint64_t)W << 40) | ((uint64_t)H << 20) | (uint64_t)R;
    auto it = gRamp.find(key);
    if (it != gRamp.end()) { it->second.last = ++gRampTick; return it->second.tex; }
    while (gRampTexels + (long long)W * H > 6000000 && !gRamp.empty()) {   // ~24 MB budget, evict least recently used
        auto old = gRamp.begin();
        for (auto i = gRamp.begin(); i != gRamp.end(); ++i) if (i->second.last < old->second.last) old = i;
        if (old->second.tex) SDL_DestroyTexture(old->second.tex);
        gRampTexels -= old->second.texels;
        gRamp.erase(old);
    }
    SDL_Texture* tex = nullptr;
    if (SDL_Surface* sf = SDL_CreateSurface(W, H, SDL_PIXELFORMAT_RGBA32)) {
        const float hx = (float)W * 0.5f, hy = (float)H * 0.5f, r = (float)R;
        for (int y = 0; y < H; ++y) {
            unsigned char* row = (unsigned char*)sf->pixels + (size_t)y * sf->pitch;
            const float ramp = 1.f - ((float)y + 0.5f) / (float)H;
            const float qy = std::fabs((float)y + 0.5f - hy) - (hy - r);
            for (int x = 0; x < W; ++x) {
                const float qx = std::fabs((float)x + 0.5f - hx) - (hx - r);
                const float ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
                const float d = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - r;
                const float cov = std::clamp(0.5f - d, 0.f, 1.f);
                row[x * 4 + 0] = 255; row[x * 4 + 1] = 255; row[x * 4 + 2] = 255;
                row[x * 4 + 3] = (unsigned char)std::lround(cov * ramp * 255.f);
            }
        }
        tex = SDL_CreateTextureFromSurface(ren, sf);
        SDL_DestroySurface(sf);
        if (tex) {
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
        }
    }
    RampTex rt; rt.tex = tex; rt.last = ++gRampTick; rt.texels = (long long)W * H;
    gRamp[key] = rt;
    gRampTexels += rt.texels;
    return tex;
}
}  // namespace

void gradRoundedPx(SDL_Renderer* ren, float x, float y, float w, float h, float rad,
                   Uint8 r0, Uint8 g0, Uint8 b0, Uint8 a0,
                   Uint8 r1, Uint8 g1, Uint8 b1, Uint8 a1) {
    if (!ren || w <= 0.f || h <= 0.f) return;
    if (gIconRen != ren) { releaseIcons(); gIconRen = ren; }
    if (rad <= 0.5f) {
        SDL_FColor c0{r0 / 255.f, g0 / 255.f, b0 / 255.f, a0 / 255.f};
        SDL_FColor c1{r1 / 255.f, g1 / 255.f, b1 / 255.f, a1 / 255.f};
        SDL_Vertex v[4] = {{{x, y}, c0, {0, 0}}, {{x + w, y}, c0, {0, 0}},
                           {{x + w, y + h}, c1, {0, 0}}, {{x, y + h}, c1, {0, 0}}};
        const int idx[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(ren, nullptr, v, 4, idx, 6);
        return;
    }
    TTS::Utils::fillRoundedPx(ren, x, y, w, h, rad, r1, g1, b1, a1);             // bottom colour (base)
    if (r0 == r1 && g0 == g1 && b0 == b1 && a0 == a1) return;                   // flat: nothing more to do
    int W = (int)std::lround(w), H = (int)std::lround(h);
    int R = (int)std::lround(std::min(rad, std::min(w, h) * 0.5f));
    if (W < 4 || H < 4) return;
    if (W > 1024 || H > 1024) {
        float k = 1024.f / (float)std::max(W, H);
        W = std::max(4, (int)std::lround((float)W * k));
        H = std::max(4, (int)std::lround((float)H * k));
        R = std::max(0, (int)std::lround((float)R * k));
    }
    SDL_Texture* tex = rampTexture(ren, W, H, R);
    if (!tex) return;
    SDL_SetTextureColorMod(tex, r0, g0, b0);
    SDL_SetTextureAlphaMod(tex, a0);
    SDL_FRect dst{x, y, w, h};
    SDL_RenderTexture(ren, tex, nullptr, &dst);                                   // top colour fading out downwards
}

static void releaseRampCache() {
    for (auto& kv : gRamp) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    gRamp.clear();
    gRampTexels = 0;
}

}  // namespace Gfx

// ============================================================================
//  Enums, Hashing, Leaderboard Ranking & JSON Codecs
// ============================================================================
const char* roomStatusLabel(RoomStatus s) {
    switch (s) {
        case RoomStatus::Waiting:   return "waiting";
        case RoomStatus::Running:   return "running";
        case RoomStatus::Completed: return "completed";
        case RoomStatus::Cancelled: return "cancelled";
        case RoomStatus::Expired:   return "expired";
        default:                    return "waiting";
    }
}

RoomStatus parseRoomStatus(const std::string& s) {
    if (s == "running")   return RoomStatus::Running;
    if (s == "completed") return RoomStatus::Completed;
    if (s == "cancelled") return RoomStatus::Cancelled;
    if (s == "expired")   return RoomStatus::Expired;
    return RoomStatus::Waiting;
}

const char* candidateStatusLabel(CandidateStatus s) {
    switch (s) {
        case CandidateStatus::Waiting:      return "Waiting";
        case CandidateStatus::Ready:        return "Ready";
        case CandidateStatus::Typing:       return "Typing";
        case CandidateStatus::Completed:    return "Completed";
        case CandidateStatus::Disconnected: return "Disconnected";
        case CandidateStatus::Break:        return "Break";
        default:                            return "Waiting";
    }
}

CandidateStatus parseCandidateStatus(const std::string& s) {
    if (s == "Ready" || s == "ready")               return CandidateStatus::Ready;
    if (s == "Typing" || s == "typing")             return CandidateStatus::Typing;
    if (s == "Completed" || s == "completed")       return CandidateStatus::Completed;
    if (s == "Disconnected" || s == "disconnected") return CandidateStatus::Disconnected;
    if (s == "Break" || s == "break")               return CandidateStatus::Break;
    return CandidateStatus::Waiting;
}

float computeCompositeScore(float netWpm, float acc) {
    return std::max(0.f, netWpm * (std::clamp(acc, 0.f, 100.f) / 100.f));
}

bool hasQualifyTargets(const TestSettings& ts) {
    return ts.targetWpm > 0 || ts.targetAccuracy > 0;
}

bool qualifiesTest(const TestSettings& ts, float netWpm, float acc) {
    if (!hasQualifyTargets(ts)) return true;
    if (ts.targetWpm > 0 && netWpm + 0.01f < (float)ts.targetWpm) return false;
    if (ts.targetAccuracy > 0 && acc + 0.01f < (float)ts.targetAccuracy) return false;
    return true;
}

int sessionCount(const TestSettings& ts) { return ts.secondSessionEnabled ? 2 : 1; }
int sessionDurationMin(const TestSettings& ts, int idx) {
    return std::clamp(idx >= 1 ? ts.durationMin2 : ts.durationMin, 1, 20);
}
const std::string& sessionPassageText(const TestSettings& ts, int idx) {
    return idx >= 1 ? ts.passageText2 : ts.passageText;
}
const std::string& sessionPassageTopic(const TestSettings& ts, int idx) {
    return idx >= 1 ? ts.passageTopic2 : ts.passageTopic;
}
SessionRules sessionRules(const TestSettings& ts, int idx) {
    SessionRules r;
    if (idx >= 1) {
        r.useBackspace = ts.useBackspace2; r.backspaceWordLock = ts.backspaceWordLock2;
        r.highlightRunning = ts.highlightRunning2; r.highlightWrong = ts.highlightWrong2;
        r.colorCorrect = ts.colorCorrect2; r.colorWrong = ts.colorWrong2;
    } else {
        r.useBackspace = ts.useBackspace; r.backspaceWordLock = ts.backspaceWordLock;
        r.highlightRunning = ts.highlightRunning; r.highlightWrong = ts.highlightWrong;
        r.colorCorrect = ts.colorCorrect; r.colorWrong = ts.colorWrong;
    }
    return r;
}
const std::string& sessionLanguage(const TestSettings& ts, int idx) { return idx >= 1 ? ts.language2 : ts.language; }

int totalTestSeconds(const TestSettings& ts) {
    int tot = 0;
    const int n = sessionCount(ts);
    for (int i = 0; i < n; ++i) tot += sessionDurationMin(ts, i) * 60;
    if (n > 1) tot += std::max(0, ts.breakSec);
    return tot;
}
std::string displayTestName(const TestSettings& ts, const std::string& hostName) {
    if (!ts.testName.empty()) return ts.testName;
    return hostName.empty() ? std::string("Typing Test") : hostName;
}

void sortLeaderboard(std::vector<CandidateEntry>& list) {
    std::stable_sort(list.begin(), list.end(), [](const CandidateEntry& a, const CandidateEntry& b) {
        const bool aDone = (a.status == CandidateStatus::Completed);
        const bool bDone = (b.status == CandidateStatus::Completed);
        if (aDone != bDone) return aDone;

        const float aWpm = aDone ? a.netWpm : a.liveWpm;
        const float bWpm = bDone ? b.netWpm : b.liveWpm;
        if (std::fabs(aWpm - bWpm) > 0.05f) return aWpm > bWpm;

        const float aAcc = aDone ? a.accuracy : a.liveAcc;
        const float bAcc = bDone ? b.accuracy : b.liveAcc;
        if (std::fabs(aAcc - bAcc) > 0.05f) return aAcc > bAcc;

        const int aErr = aDone ? a.keysError : a.liveErrors;
        const int bErr = bDone ? b.keysError : b.liveErrors;
        if (aErr != bErr) return aErr < bErr;

        if (a.keysCorrect != b.keysCorrect) return a.keysCorrect > b.keysCorrect;
        return a.name < b.name;
    });
}

static std::string qStr(const std::string& s) {
    return "\"" + FirebaseClient::jsonEscape(s) + "\"";
}

std::string settingsToJson(const TestSettings& ts) {
    std::ostringstream o;
    o << "{"
      << "\"language\":" << qStr(ts.language) << ","
      << "\"difficulty\":" << qStr(ts.difficulty) << ","
      << "\"durationMin\":" << ts.durationMin << ","
      << "\"targetWpm\":" << std::clamp(ts.targetWpm, 0, 200) << ","
      << "\"targetAccuracy\":" << std::clamp(ts.targetAccuracy, 0, 100) << ","
      << "\"useBackspace\":" << (ts.useBackspace ? "true" : "false") << ","
      << "\"backspaceWordLock\":" << (ts.backspaceWordLock ? "true" : "false") << ","
      << "\"highlightRunning\":" << (ts.highlightRunning ? "true" : "false") << ","
      << "\"highlightWrong\":" << (ts.highlightWrong ? "true" : "false") << ","
      << "\"colorCorrect\":" << (ts.colorCorrect ? "true" : "false") << ","
      << "\"colorWrong\":" << (ts.colorWrong ? "true" : "false") << ","
      << "\"maxParticipants\":" << ts.maxParticipants << ","
      << "\"errorLimit\":" << ts.errorLimit << ","
      << "\"roomMode\":" << qStr(ts.roomMode) << ","
      << "\"passageIsCustom\":" << (ts.passageIsCustom ? "true" : "false") << ","
      << "\"passageTopic\":" << qStr(ts.passageTopic) << ","
      << "\"passageText\":" << qStr(ts.passageText) << ","
      << "\"testName\":" << qStr(ts.testName) << ","
      << "\"secondSessionEnabled\":" << (ts.secondSessionEnabled ? "true" : "false") << ","
      << "\"breakSec\":" << std::clamp(ts.breakSec, 5, 600) << ","
      << "\"durationMin2\":" << std::clamp(ts.durationMin2, 1, 20) << ","
      << "\"passageIsCustom2\":" << (ts.passageIsCustom2 ? "true" : "false") << ","
      << "\"passageTopic2\":" << qStr(ts.passageTopic2) << ","
      << "\"passageText2\":" << qStr(ts.passageText2) << ","
      << "\"language2\":" << qStr(ts.language2) << ","
      << "\"useBackspace2\":" << (ts.useBackspace2 ? "true" : "false") << ","
      << "\"backspaceWordLock2\":" << (ts.backspaceWordLock2 ? "true" : "false") << ","
      << "\"highlightRunning2\":" << (ts.highlightRunning2 ? "true" : "false") << ","
      << "\"highlightWrong2\":" << (ts.highlightWrong2 ? "true" : "false") << ","
      << "\"colorCorrect2\":" << (ts.colorCorrect2 ? "true" : "false") << ","
      << "\"colorWrong2\":" << (ts.colorWrong2 ? "true" : "false")
      << "}";
    return o.str();
}

TestSettings parseSettingsJson(const std::string& raw) {
    TestSettings ts;
    ts.language          = FirebaseClient::jsonGetString(raw, "language", "en");
    ts.difficulty        = FirebaseClient::jsonGetString(raw, "difficulty", "standard");
    ts.durationMin       = (int)std::clamp(FirebaseClient::jsonGetInt(raw, "durationMin", 2), 1LL, 20LL);
    ts.targetWpm         = (int)std::clamp(FirebaseClient::jsonGetInt(raw, "targetWpm", 0), 0LL, 200LL);
    ts.targetAccuracy    = (int)std::clamp(FirebaseClient::jsonGetInt(raw, "targetAccuracy", 0), 0LL, 100LL);
    ts.useBackspace      = FirebaseClient::jsonGetBool(raw, "useBackspace", true);
    ts.backspaceWordLock = FirebaseClient::jsonGetBool(raw, "backspaceWordLock", false);
    ts.highlightRunning  = FirebaseClient::jsonGetBool(raw, "highlightRunning", true);
    ts.highlightWrong    = FirebaseClient::jsonGetBool(raw, "highlightWrong", true);
    ts.colorCorrect      = FirebaseClient::jsonGetBool(raw, "colorCorrect", true);
    ts.colorWrong        = FirebaseClient::jsonGetBool(raw, "colorWrong", ts.colorCorrect);
    ts.maxParticipants   = (int)std::clamp(FirebaseClient::jsonGetInt(raw, "maxParticipants", 200), 1LL, 500LL);
    ts.errorLimit        = (int)std::max(0LL, FirebaseClient::jsonGetInt(raw, "errorLimit", 0));
    std::string rm = FirebaseClient::jsonGetString(raw, "roomMode", "room");
    ts.roomMode          = (rm == "live") ? "live" : "room";
    ts.passageIsCustom   = FirebaseClient::jsonGetBool(raw, "passageIsCustom", true);
    ts.passageTopic      = FirebaseClient::jsonGetString(raw, "passageTopic", "Custom Text");
    ts.passageText       = FirebaseClient::jsonGetString(raw, "passageText", "");
    ts.testName          = FirebaseClient::jsonGetString(raw, "testName", "");
    ts.secondSessionEnabled = FirebaseClient::jsonGetBool(raw, "secondSessionEnabled", false);
    ts.breakSec          = (int)std::clamp(FirebaseClient::jsonGetInt(raw, "breakSec", 30), 5LL, 600LL);
    ts.durationMin2      = (int)std::clamp(FirebaseClient::jsonGetInt(raw, "durationMin2", 2), 1LL, 20LL);
    ts.passageIsCustom2  = FirebaseClient::jsonGetBool(raw, "passageIsCustom2", true);
    ts.passageTopic2     = FirebaseClient::jsonGetString(raw, "passageTopic2", "Custom Text");
    ts.passageText2      = FirebaseClient::jsonGetString(raw, "passageText2", "");
    ts.language2         = FirebaseClient::jsonGetString(raw, "language2", ts.language);
    ts.useBackspace2     = FirebaseClient::jsonGetBool(raw, "useBackspace2", ts.useBackspace);
    ts.backspaceWordLock2= FirebaseClient::jsonGetBool(raw, "backspaceWordLock2", ts.backspaceWordLock);
    ts.highlightRunning2 = FirebaseClient::jsonGetBool(raw, "highlightRunning2", ts.highlightRunning);
    ts.highlightWrong2   = FirebaseClient::jsonGetBool(raw, "highlightWrong2", ts.highlightWrong);
    ts.colorCorrect2     = FirebaseClient::jsonGetBool(raw, "colorCorrect2", ts.colorCorrect);
    ts.colorWrong2       = FirebaseClient::jsonGetBool(raw, "colorWrong2", ts.colorWrong);
    return ts;
}

std::string roomToJson(const RoomInfo& r) {
    std::ostringstream o;
    o << "{"
      << "\"roomId\":" << qStr(r.roomId) << ","
      << "\"ownerId\":" << qStr(r.ownerId) << ","
      << "\"hostName\":" << qStr(r.hostName) << ","
      << "\"status\":" << qStr(roomStatusLabel(r.status)) << ","
      << "\"hostConnected\":" << (r.hostConnected ? "true" : "false") << ","
      << "\"hostLastSeen\":{\".sv\":\"timestamp\"},"
      << "\"hostOfflineSince\":" << (long long)r.hostOfflineSinceMs << ","
      << "\"startedAt\":" << (long long)r.startedAtMs << ","
      << "\"createdAt\":{\".sv\":\"timestamp\"},"
      << "\"testSettings\":" << settingsToJson(r.settings)
      << "}";
    return o.str();
}

RoomInfo parseRoomJson(const std::string& roomId, const std::string& raw) {
    RoomInfo r;
    r.roomId = roomId;

    r.ownerId            = FirebaseClient::jsonGetString(raw, "ownerId");
    r.hostName           = FirebaseClient::jsonGetString(raw, "hostName");
    if (r.hostName.empty()) r.hostName = FirebaseClient::jsonGetString(raw, "teacherName", "Host");
    r.status             = parseRoomStatus(FirebaseClient::jsonGetString(raw, "status", "waiting"));
    r.hostConnected      = FirebaseClient::jsonGetBool(raw, "hostConnected", true);
    r.hostLastSeenMs     = (int64_t)FirebaseClient::jsonGetInt(raw, "hostLastSeen", 0);
    r.hostOfflineSinceMs = (int64_t)FirebaseClient::jsonGetInt(raw, "hostOfflineSince", 0);
    r.startedAtMs        = (int64_t)FirebaseClient::jsonGetInt(raw, "startedAt", 0);
    r.createdAtMs        = (int64_t)FirebaseClient::jsonGetInt(raw, "createdAt", 0);

    std::string tsRaw = FirebaseClient::jsonGetRaw(raw, "testSettings");
    if (!tsRaw.empty() && tsRaw[0] == '{') r.settings = parseSettingsJson(tsRaw);

    std::string pRaw = FirebaseClient::jsonGetRaw(raw, "participants");
    if (!pRaw.empty() && pRaw[0] == '{') {
        r.joinedCount = (int)FirebaseClient::parseJsonObjectEntries(pRaw).size();
    }
    return r;
}

void analyzeRoomMembership(const std::string& rawRoomJson, const std::string& myUid, int64_t nowMs, RoomInfo& rm) {
    rm.isCreator = (!myUid.empty() && !rm.ownerId.empty() && rm.ownerId == myUid);
    rm.iJoined = false;
    rm.iCompleted = false;
    rm.effectiveCompleted = (rm.status == RoomStatus::Completed);
    rm.myParticipantId.clear();

    if (rm.isCreator && rm.settings.roomMode != "live") {
        rm.iJoined = true;
    }

    struct PInfo { std::string pid; bool completed; bool connected; int64_t lastSeenMs; };
    std::vector<PInfo> parts;
    std::unordered_set<std::string> donePids;

    std::string pRaw = FirebaseClient::jsonGetRaw(rawRoomJson, "participants");
    if (!pRaw.empty() && pRaw[0] == '{') {
        for (const auto& pe : FirebaseClient::parseJsonObjectEntries(pRaw)) {
            CandidateEntry c = parseCandidateJson(pe.key, pe.rawJson);
            bool comp = (c.status == CandidateStatus::Completed);
            if (comp) donePids.insert(c.participantId);
            parts.push_back(PInfo{c.participantId, comp, c.connected, c.lastSeenMs});
            if (!myUid.empty() && c.authUid == myUid) {
                rm.iJoined = true;
                if (rm.myParticipantId.empty() || comp) rm.myParticipantId = c.participantId;
                if (comp) rm.iCompleted = true;
            }
        }
    }

    std::string rRaw = FirebaseClient::jsonGetRaw(rawRoomJson, "results");
    if (!rRaw.empty() && rRaw[0] == '{') {
        for (const auto& re : FirebaseClient::parseJsonObjectEntries(rRaw)) {
            std::string rPid = FirebaseClient::jsonGetString(re.rawJson, "participantId");
            std::string rAuth = FirebaseClient::jsonGetString(re.rawJson, "authUid");
            if (!rPid.empty()) donePids.insert(rPid);
            if (!myUid.empty() && rAuth == myUid) {
                rm.iJoined = true;
                rm.iCompleted = true;
                if (rm.myParticipantId.empty() && !rPid.empty()) rm.myParticipantId = rPid;
            }
        }
    }

    if (!rm.effectiveCompleted && rm.settings.roomMode != "live" && rm.status == RoomStatus::Running) {
        int doneAll = 0, stillActive = 0;
        for (const auto& p : parts) {
            if (p.completed || donePids.count(p.pid)) {
                ++doneAll;
            } else if (p.connected && !(p.lastSeenMs > 0 && nowMs > 1000000000000LL && nowMs - p.lastSeenMs > 45000LL)) {
                ++stillActive;
            }
        }
        if ((int)donePids.size() > doneAll) doneAll = (int)donePids.size();
        bool allDone = (doneAll > 0 && stillActive == 0);
        bool timeElapsed = (rm.startedAtMs > 0 && nowMs > 1000000000000LL &&
                            nowMs >= rm.startedAtMs + (int64_t)totalTestSeconds(rm.settings) * 1000LL + 15000LL);
        if (allDone || timeElapsed) rm.effectiveCompleted = true;
    }
}

std::string candidateToJson(const CandidateEntry& c) {
    std::ostringstream o;
    o << "{"
      << "\"participantId\":" << qStr(c.participantId) << ","
      << "\"attemptId\":" << qStr(c.attemptId) << ","
      << "\"authUid\":" << qStr(c.authUid) << ","
      << "\"name\":" << qStr(c.name) << ","
      << "\"status\":" << qStr(candidateStatusLabel(c.status)) << ","
      << "\"ready\":" << (c.ready ? "true" : "false") << ","
      << "\"connected\":" << (c.connected ? "true" : "false") << ","
      << "\"lastSeen\":{\".sv\":\"timestamp\"},"
      << "\"joinedAt\":{\".sv\":\"timestamp\"},"
      << "\"liveWpm\":" << (int)std::lround(c.liveWpm) << ","
      << "\"liveAcc\":" << (int)std::lround(c.liveAcc) << ","
      << "\"liveProgressPct\":" << (int)std::lround(c.liveProgressPct) << ","
      << "\"liveErrors\":" << c.liveErrors << ","
      << "\"liveSession\":" << std::clamp(c.liveSession, 1, 2) << ","
      << "\"liveTyped\":" << qStr(c.liveTyped)
      << "}";
    return o.str();
}

CandidateEntry parseCandidateJson(const std::string& pid, const std::string& raw) {
    CandidateEntry c;
    c.participantId   = pid;
    c.attemptId       = FirebaseClient::jsonGetString(raw, "attemptId", pid);
    c.authUid         = FirebaseClient::jsonGetString(raw, "authUid");
    c.name            = FirebaseClient::jsonGetString(raw, "name", "Candidate");
    c.status          = parseCandidateStatus(FirebaseClient::jsonGetString(raw, "status", "Waiting"));
    c.ready           = FirebaseClient::jsonGetBool(raw, "ready", false);
    c.connected       = FirebaseClient::jsonGetBool(raw, "connected", true);
    c.lastSeenMs      = (int64_t)FirebaseClient::jsonGetInt(raw, "lastSeen", 0);
    c.joinedAtMs      = (int64_t)FirebaseClient::jsonGetInt(raw, "joinedAt", 0);
    c.liveWpm         = (float)FirebaseClient::jsonGetDouble(raw, "liveWpm", 0.0);
    c.liveAcc         = (float)FirebaseClient::jsonGetDouble(raw, "liveAcc", 100.0);
    c.liveProgressPct = (float)FirebaseClient::jsonGetDouble(raw, "liveProgressPct", 0.0);
    c.liveErrors      = (int)FirebaseClient::jsonGetInt(raw, "liveErrors", 0);
    c.liveTyped       = FirebaseClient::jsonGetString(raw, "liveTyped", "");
    c.liveSession     = (int)std::clamp(FirebaseClient::jsonGetInt(raw, "liveSession", 1), 1LL, 2LL);
    return c;
}

std::string resultRecordToJson(const CandidateEntry& c, const TypingBackend::SessionResult& sr, int sessionIdx) {
    std::string blob = TypingBackend::serializeSessionResultBlob(sr);
    auto cleanF = [](float v) { return std::isfinite(v) ? v : 0.f; };
    const float netWpm = cleanF(sr.netWpm);
    const float rawWpm = cleanF(sr.rawWpm);
    const float acc = cleanF(sr.accuracy);
    const float sc = cleanF(computeCompositeScore(netWpm, acc));
    char numBuf[128];
    std::snprintf(numBuf, sizeof(numBuf),
                  "\"netWpm\":%.2f,\"rawWpm\":%.2f,\"accuracy\":%.2f,\"score\":%.2f,",
                  netWpm, rawWpm, acc, sc);
    std::ostringstream o;
    o << "{"
      << "\"participantId\":" << qStr(c.participantId) << ","
      << "\"attemptId\":" << qStr(c.attemptId) << ","
      << "\"session\":" << (std::clamp(sessionIdx, 0, 1) + 1) << ","
      << "\"authUid\":" << qStr(c.authUid) << ","
      << "\"name\":" << qStr(c.name) << ","
      << numBuf
      << "\"keysTotal\":" << sr.keysTotal << ","
      << "\"keysCorrect\":" << sr.keysCorrect << ","
      << "\"keysError\":" << sr.keysError << ","
      << "\"wordsCorrect\":" << sr.wordsCorrect << ","
      << "\"wordsWrong\":" << sr.wordsWrong << ","
      << "\"elapsedSec\":" << sr.elapsedSec << ","
      << "\"finishReason\":" << qStr(c.finishReason) << ","
      << "\"submittedAt\":{\".sv\":\"timestamp\"},"
      << "\"finalized\":true,"
      << "\"reviewBlob\":" << qStr(blob)
      << "}";
    return o.str();
}

int sessionsFinished(const CandidateEntry& c) {
    int n = 0;
    for (const auto& x : c.sess) if (x.done) ++n;
    return n;
}

void mergeResultRecordIntoCandidate(const std::string& attemptId, const std::string& raw, CandidateEntry& c) {
    const int sIdx = (int)std::clamp(FirebaseClient::jsonGetInt(raw, "session", 1), 1LL, 2LL) - 1;
    c.attemptId   = FirebaseClient::jsonGetString(raw, "attemptId", attemptId);
    if (c.name.empty()) c.name = FirebaseClient::jsonGetString(raw, "name", "Candidate");
    c.participantId = FirebaseClient::jsonGetString(raw, "participantId", c.participantId.empty() ? attemptId : c.participantId);
    c.authUid     = FirebaseClient::jsonGetString(raw, "authUid", c.authUid);

    SessionScore& ss = c.sess[sIdx];
    ss.done        = true;
    ss.netWpm      = (float)FirebaseClient::jsonGetDouble(raw, "netWpm", 0.0);
    ss.rawWpm      = (float)FirebaseClient::jsonGetDouble(raw, "rawWpm", 0.0);
    ss.accuracy    = (float)FirebaseClient::jsonGetDouble(raw, "accuracy", 100.0);
    ss.keysTotal   = (int)FirebaseClient::jsonGetInt(raw, "keysTotal", 0);
    ss.keysCorrect = (int)FirebaseClient::jsonGetInt(raw, "keysCorrect", 0);
    ss.keysError   = (int)FirebaseClient::jsonGetInt(raw, "keysError", 0);
    ss.wordsCorrect= (int)FirebaseClient::jsonGetInt(raw, "wordsCorrect", 0);
    ss.wordsWrong  = (int)FirebaseClient::jsonGetInt(raw, "wordsWrong", 0);
    ss.elapsedSec  = (int)FirebaseClient::jsonGetInt(raw, "elapsedSec", 0);
    ss.finishReason= FirebaseClient::jsonGetString(raw, "finishReason", "Submitted");
    ss.reviewBlob  = FirebaseClient::jsonGetString(raw, "reviewBlob");

    // Aggregate over finished sessions: averages for speed/accuracy, sums for counters.
    int n = 0;
    float sNet = 0.f, sRaw = 0.f, sAcc = 0.f;
    c.keysTotal = c.keysCorrect = c.keysError = c.wordsCorrect = c.wordsWrong = c.elapsedSec = 0;
    c.reviewBlob.clear();
    bool anyBlob = false;
    for (const auto& x : c.sess) {
        if (!x.done) continue;
        ++n;
        sNet += x.netWpm; sRaw += x.rawWpm; sAcc += x.accuracy;
        c.keysTotal += x.keysTotal; c.keysCorrect += x.keysCorrect; c.keysError += x.keysError;
        c.wordsCorrect += x.wordsCorrect; c.wordsWrong += x.wordsWrong; c.elapsedSec += x.elapsedSec;
        if (!x.reviewBlob.empty()) anyBlob = true;  // avoid duplicating multi-KB blob into c.reviewBlob
        c.finishReason = x.finishReason;
    }
    if (n > 0) { c.netWpm = sNet / n; c.rawWpm = sRaw / n; c.accuracy = sAcc / n; }
    c.score     = computeCompositeScore(c.netWpm, c.accuracy);
    c.hasReview = anyBlob;
    if (n >= std::max(1, c.sessionTotal)) c.status = CandidateStatus::Completed;
}

// ============================================================================
//  Shared Typing-Race Cyber-Navy Glass Renderer & SDF Helpers
// ============================================================================
namespace ui {

struct Color { Uint8 r, g, b, a; };
constexpr Color rgb(Uint32 hex, Uint8 a = 255) {
    return Color{(Uint8)((hex >> 16) & 0xFF), (Uint8)((hex >> 8) & 0xFF), (Uint8)(hex & 0xFF), a};
}
constexpr Color WHITE  = rgb(0xECF4FF);
constexpr Color PUREW  = rgb(0xFFFFFF);
constexpr Color BLACK  = rgb(0x000000);
constexpr Color BG0    = rgb(0x060A14);
constexpr Color BG1    = rgb(0x0E162B);
constexpr Color CYAN   = rgb(0x22D3EE);
constexpr Color BLUE   = rgb(0x3B82F6);
constexpr Color GOLD   = rgb(0xFBBF24);
constexpr Color GREEN  = rgb(0x34D399);
constexpr Color RED    = rgb(0xFB5162);
constexpr Color GREY   = rgb(0xC0CEE3);

enum Wt { REG = 0, MED = 1, SEMI = 2, BOLD = 3 };
struct Hit { SDL_FRect r; std::function<void()> fn; };
struct TextTex { SDL_Texture* tex = nullptr; float w = 0.f, h = 0.f; uint64_t used = 0; };

struct Ctx {
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    float sc = 1.f;
    float W = 480.f, H = 680.f;
    int pxW = 480, pxH = 680;
    uint64_t frame = 0;
    float tAnim = 0.f;
    float mx = -1e5f, my = -1e5f, downX = -1e5f, downY = -1e5f;
    bool down = false, dragging = false, seenFinger = false;
    bool hasActiveFinger = false;
    SDL_FingerID activeFinger = 0;
    bool hasClip = false;
    SDL_FRect hitClip{0, 0, 0, 0};
    std::vector<Hit> hits;
    std::unordered_map<int, TTF_Font*> fonts;
    std::unordered_map<int, TTF_Font*> devaFonts;
    std::unordered_map<uint64_t, TextTex> textCache;   // keyed by 64-bit hash (no per-call string building)
    std::unordered_map<const bool*, float> toggleAnim;
    float dt = 0.016f;                        // last frame delta (for UI animations)
    float amul = 1.f;                         // global alpha multiplier (entrance fades)
    std::unordered_map<std::string, std::pair<float, uint64_t>> anim;  // named smooth-animation values
    std::unordered_map<uint64_t, float> wCache;   // measured text widths (avoids re-shaping every frame)
};

static size_t utf8SeqLen(const std::string& s, size_t i) {
    if (i >= s.size()) return 0;
    unsigned char u = (unsigned char)s[i];
    size_t n = 1;
    if (u < 0x80) n = 1;
    else if (u >= 0xC2 && u <= 0xDF) n = 2;
    else if (u >= 0xE0 && u <= 0xEF) n = 3;
    else if (u >= 0xF0 && u <= 0xF7) n = 4;
    else return 1;
    if (i + n > s.size()) return 1;
    for (size_t k = 1; k < n; ++k) {
        unsigned char c = (unsigned char)s[i + k];
        if (c < 0x80 || c > 0xBF) return 1;
    }
    return n;
}

static std::string firstUtf8Initial(const std::string& s) {
    if (s.empty()) return "?";
    size_t n = utf8SeqLen(s, 0);
    if (n == 1 && (unsigned char)s[0] < 0x80) {
        return std::string(1, (char)std::toupper((unsigned char)s[0]));
    }
    return s.substr(0, n);
}

static uint64_t hashStr(const std::string& s, uint64_t seed) {
    uint64_t h = 1469598103934665603ULL ^ (seed * 0x9E3779B97F4A7C15ULL);
    for (unsigned char ch : s) { h ^= ch; h *= 1099511628211ULL; }
    return h;
}

static const std::vector<unsigned char>& decodeFB64(Ctx&, int idx) {
    return TTF_ScriptText::fb64Bytes(idx);
}

static TTF_Font* openMem(Ctx& c, int idx, float px) {
    const auto& bytes = decodeFB64(c, idx);
    if (bytes.empty()) return nullptr;
    if (SDL_IOStream* io = SDL_IOFromConstMem(bytes.data(), bytes.size())) {
        if (TTF_Font* f = TTF_OpenFontIO(io, true, px)) {
            TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
            return f;
        }
    }
    return nullptr;
}

static TTF_Font* font(Ctx& c, Wt wt, float sz) {
    int px = std::max(8, (int)std::lround(sz * c.sc));
    int key = (int)wt * 100000 + px;
    auto it = c.fonts.find(key);
    if (it != c.fonts.end()) return it->second;
    TTF_Font* f = openMem(c, (int)wt, (float)px);
    if (!f) {
        f = TTF_OpenFont(wt >= SEMI ? "/system/fonts/Roboto-Bold.ttf" : "/system/fonts/Roboto-Regular.ttf", (float)px);
        if (f) TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
    }
    if (f) { TTF_SetFontHinting(f, TTF_HINTING_NORMAL); c.fonts[key] = f; }
    return f;
}

static TTF_Font* devaFont(Ctx& c, Wt wt, float sz) {
    int px = std::max(8, (int)std::lround(sz * c.sc));
    bool bold = (wt >= SEMI);
    int key = (bold ? 1 : 0) * 100000 + px;
    auto it = c.devaFonts.find(key);
    if (it != c.devaFonts.end()) return it->second;
    TTF_Font* df = TTF_ScriptText::openDevaFont(bold, (float)px, TTF_HINTING_NORMAL);
    if (df) c.devaFonts[key] = df;
    return df;
}

static void releaseAssets(Ctx& c) {
    for (auto& kv : c.textCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    c.textCache.clear();
    for (auto& kv : c.fonts) if (kv.second) TTF_CloseFont(kv.second);
    c.fonts.clear();
    for (auto& kv : c.devaFonts) if (kv.second) TTF_CloseFont(kv.second);
    c.devaFonts.clear();
}

static float fh(Ctx& c, Wt wt, float sz) {
    TTF_Font* f = font(c, wt, sz);
    return f ? (float)TTF_GetFontHeight(f) / c.sc : sz * 1.2f;
}

static float textW(Ctx& c, const std::string& s, Wt wt, float sz) {
    if (s.empty()) return 0.f;
    const int px = std::max(8, (int)std::lround(sz * c.sc));
    const uint64_t key = hashStr(s, ((uint64_t)wt * 100003ULL + (uint64_t)px) * 4099ULL + (uint64_t)std::lround(c.sc * 1000.f));
    auto it = c.wCache.find(key);
    if (it != c.wCache.end()) return it->second;
    TTF_Font* f = font(c, wt, sz);
    TTF_Font* df = devaFont(c, wt, sz);
    if (!f && !df) return 0.f;
    int w = 0, h = 0;
    TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &w, &h);
    if (c.wCache.size() > 6000) c.wCache.clear();
    return c.wCache[key] = (float)w / c.sc;
}

static void evictTextCache(Ctx& c) {
    // Drop textures unused for ~2 s first; then LRU-evict down to 1200 entries instead of wiping everything.
    if (c.textCache.size() <= 1200) return;
    const uint64_t cutoff = c.frame > 120 ? c.frame - 120 : 0;
    for (auto it = c.textCache.begin(); it != c.textCache.end();) {
        if (it->second.used < cutoff) {
            if (it->second.tex) SDL_DestroyTexture(it->second.tex);
            it = c.textCache.erase(it);
        } else ++it;
    }
    if (c.textCache.size() > 1600) {
        std::vector<std::pair<uint64_t, uint64_t>> order;
        order.reserve(c.textCache.size());
        for (const auto& kv : c.textCache) order.emplace_back(kv.second.used, kv.first);
        const size_t dropN = c.textCache.size() - 1200;
        std::nth_element(order.begin(), order.begin() + (ptrdiff_t)dropN, order.end());
        for (size_t i = 0; i < dropN; ++i) {
            auto it = c.textCache.find(order[i].second);
            if (it != c.textCache.end()) {
                if (it->second.tex) SDL_DestroyTexture(it->second.tex);
                c.textCache.erase(it);
            }
        }
    }
}

static TextTex* textTex(Ctx& c, const std::string& s, Wt wt, float sz) {
    if (!c.ren || s.empty()) return nullptr;
    evictTextCache(c);
    const uint64_t seed = ((uint64_t)(int)wt << 40) ^ (uint64_t)(uint32_t)std::lround(sz * 10.f * c.sc);
    const uint64_t k = hashStr(s, seed);
    auto it = c.textCache.find(k);
    if (it != c.textCache.end()) { it->second.used = c.frame; return it->second.tex ? &it->second : nullptr; }
    TextTex tt;
    tt.used = c.frame;
    TTF_Font* f = font(c, wt, sz);
    TTF_Font* df = devaFont(c, wt, sz);
    if (f || df) {
        if (SDL_Surface* sf = TTF_ScriptText::renderStringBlended(f, df, s.c_str(), s.size(), SDL_Color{255, 255, 255, 255})) {
            tt.tex = SDL_CreateTextureFromSurface(c.ren, sf);
            if (tt.tex) {
                SDL_SetTextureBlendMode(tt.tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(tt.tex, SDL_SCALEMODE_NEAREST);
            }
            tt.w = (float)sf->w / c.sc;
            tt.h = (float)sf->h / c.sc;
            SDL_DestroySurface(sf);
        }
    }
    if (!tt.tex) return nullptr;
    auto ins = c.textCache.emplace(k, tt);
    return &ins.first->second;
}

static float drawText(Ctx& c, const std::string& s, float x, float y, Wt wt, float sz, Color col, float am = 1.f) {
    if (s.empty()) return 0.f;
    TextTex* t = textTex(c, s, wt, sz);
    if (!t || !t->tex) return 0.f;
    SDL_SetTextureColorMod(t->tex, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(t->tex, (Uint8)std::clamp(col.a * am * c.amul, 0.f, 255.f));
    SDL_FRect dst{std::round(x * c.sc), std::round(y * c.sc), t->w * c.sc, t->h * c.sc};
    SDL_RenderTexture(c.ren, t->tex, nullptr, &dst);
    return t->w;
}

static void drawCentered(Ctx& c, const std::string& s, SDL_FRect r, Wt wt, float sz, Color col, float am = 1.f) {
    float w = textW(c, s, wt, sz), h = fh(c, wt, sz);
    drawText(c, s, r.x + (r.w - w) * 0.5f, r.y + (r.h - h) * 0.5f, wt, sz, col, am);
}

static std::string clipToW(Ctx& c, const std::string& s, Wt wt, float sz, float maxW) {
    if (textW(c, s, wt, sz) <= maxW) return s;
    std::string out;
    for (size_t i = 0; i < s.size();) {
        size_t n = utf8SeqLen(s, i);
        std::string cand = out + s.substr(i, n);
        if (textW(c, cand + "...", wt, sz) > maxW) break;
        out = std::move(cand);
        i += n;
    }
    return out + "...";
}

static void fillRRect(Ctx& c, float x, float y, float w, float h, float r, Color col, float am = 1.f) {
    if (w <= 0.f || h <= 0.f) return;
    Uint8 a = (Uint8)std::clamp(col.a * am * c.amul, 0.f, 255.f);
    TTS::Utils::fillRoundedPx(c.ren, x * c.sc, y * c.sc, w * c.sc, h * c.sc, r * c.sc, col.r, col.g, col.b, a);
}

static void strokeRRect(Ctx& c, float x, float y, float w, float h, float r, float bw, Color col, float am = 1.f) {
    if (w <= 0.f || h <= 0.f || bw <= 0.f) return;
    Uint8 a = (Uint8)std::clamp(col.a * am * c.amul, 0.f, 255.f);
    TTS::Utils::strokeRoundedPx(c.ren, x * c.sc, y * c.sc, w * c.sc, h * c.sc, r * c.sc, bw * c.sc, col.r, col.g, col.b, a);
}

static void box(Ctx& c, float x, float y, float w, float h, float r, float bw, Color brd, Color fill, float am = 1.f) {
    fillRRect(c, x, y, w, h, r, fill, am);
    if (bw > 0.f) strokeRRect(c, x, y, w, h, r, bw, brd, am);
}

static void shadow(Ctx& c, float x, float y, float w, float h, float r, float offY, float spread, Color col, float op) {
    op *= c.amul;
    if (w <= 0.f || h <= 0.f || op <= 0.002f) return;
    TTS::Utils::outerHaloRoundedPx(c.ren, x * c.sc, y * c.sc, w * c.sc, h * c.sc, r * c.sc,
                                   offY * c.sc, spread * c.sc, col.r, col.g, col.b, op, true);
}

// ---- Animation / icon / gradient helpers (shared by every screen) ----
static float easeOut(float t) { t = std::clamp(t, 0.f, 1.f); return 1.f - (1.f - t) * (1.f - t) * (1.f - t); }
static Color lerpC(Color a, Color b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    return Color{(Uint8)std::lround(a.r + (b.r - a.r) * t), (Uint8)std::lround(a.g + (b.g - a.g) * t),
                 (Uint8)std::lround(a.b + (b.b - a.b) * t), (Uint8)std::lround(a.a + (b.a - a.a) * t)};
}
static Color withAlpha(Color c, int a) { c.a = (Uint8)std::clamp(a, 0, 255); return c; }

// Smoothly chases `target` (exponential). Newly created keys start at `init`.
static float animTo(Ctx& c, const std::string& key, float target, float speed = 12.f, float init = 0.f) {
    auto it = c.anim.find(key);
    if (it == c.anim.end()) {
        if (c.anim.size() >= 512) {
            const uint64_t cutoff = c.frame > 180 ? c.frame - 180 : 0;
            for (auto aIt = c.anim.begin(); aIt != c.anim.end();) {
                if (aIt->second.second < cutoff) aIt = c.anim.erase(aIt);
                else ++aIt;
            }
            if (c.anim.size() >= 512) c.anim.clear();
        }
        it = c.anim.emplace(key, std::make_pair(init, c.frame)).first;
    }
    it->second.second = c.frame;
    it->second.first += (target - it->second.first) * std::min(1.f, c.dt * speed);
    if (std::fabs(target - it->second.first) < 0.001f) it->second.first = target;
    return it->second.first;
}

static void icon(Ctx& c, int id, float cx, float cy, float size, Color col, float am = 1.f,
                 float sw = 2.f, float angleDeg = 0.f) {
    Gfx::drawIcon(c.ren, id, cx * c.sc, cy * c.sc, size * c.sc, col.r, col.g, col.b,
                  (Uint8)std::clamp(col.a * am * c.amul, 0.f, 255.f), sw, angleDeg);
}

static void gradRR(Ctx& c, float x, float y, float w, float h, float r, Color top, Color bot, float am = 1.f) {
    if (w <= 0.f || h <= 0.f) return;
    float k = am * c.amul;
    Gfx::gradRoundedPx(c.ren, x * c.sc, y * c.sc, w * c.sc, h * c.sc, r * c.sc,
                       top.r, top.g, top.b, (Uint8)std::clamp(top.a * k, 0.f, 255.f),
                       bot.r, bot.g, bot.b, (Uint8)std::clamp(bot.a * k, 0.f, 255.f));
}


// Text + icon centred as a group inside r (icon on the right unless left=true).
static void labelIcon(Ctx& c, SDL_FRect r, const std::string& s, Wt wt, float sz, Color col, int iconId,
                      float isz, bool iconRight = true, float nudge = 0.f, float am = 1.f) {
    float tw = textW(c, s, wt, sz), gap = 7.f, total = tw + gap + isz;
    float sx = r.x + (r.w - total) * 0.5f, ty = r.y + (r.h - fh(c, wt, sz)) * 0.5f;
    if (iconRight) {
        drawText(c, s, sx, ty, wt, sz, col, am);
        icon(c, iconId, sx + tw + gap + isz * 0.5f + nudge, r.y + r.h * 0.5f, isz, col, am, 2.2f);
    } else {
        icon(c, iconId, sx + isz * 0.5f, r.y + r.h * 0.5f, isz, col, am, 2.2f);
        drawText(c, s, sx + isz + gap, ty, wt, sz, col, am);
    }
}

static void fillGrad(Ctx& c, float x, float y, float w, float h, Color top, Color bot) {
    auto fc = [&c](Color cl) { return SDL_FColor{cl.r / 255.f, cl.g / 255.f, cl.b / 255.f, cl.a / 255.f * c.amul}; };
    float x0 = x * c.sc, y0 = y * c.sc, x1 = (x + w) * c.sc, y1 = (y + h) * c.sc;
    SDL_Vertex v[4] = {{{x0, y0}, fc(top), {0, 0}}, {{x1, y0}, fc(top), {0, 0}},
                       {{x1, y1}, fc(bot), {0, 0}}, {{x0, y1}, fc(bot), {0, 0}}};
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(c.ren, nullptr, v, 4, idx, 6);
}

static void hGrad(Ctx& c, float x, float y, float w, float h, Color left, Color right) {
    auto fc = [&c](Color cl) { return SDL_FColor{cl.r / 255.f, cl.g / 255.f, cl.b / 255.f, cl.a / 255.f * c.amul}; };
    float x0 = x * c.sc, y0 = y * c.sc, x1 = (x + w) * c.sc, y1 = (y + h) * c.sc;
    SDL_Vertex v[4] = {{{x0, y0}, fc(left), {0, 0}}, {{x1, y0}, fc(right), {0, 0}},
                       {{x1, y1}, fc(right), {0, 0}}, {{x0, y1}, fc(left), {0, 0}}};
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(c.ren, nullptr, v, 4, idx, 6);
}

static void thickLine(Ctx& c, float x0, float y0, float x1, float y1, float t, Color col, float am = 1.f) {
    float p = c.sc;
    x0 *= p; y0 *= p; x1 *= p; y1 *= p; t *= p;
    float dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
    if (len < 0.001f || t <= 0.f) return;
    dx /= len; dy /= len;
    float nx = -dy * t * 0.5f, ny = dx * t * 0.5f;
    SDL_FColor fc{col.r / 255.f, col.g / 255.f, col.b / 255.f, std::clamp(col.a * am * c.amul, 0.f, 255.f) / 255.f};
    SDL_Vertex v[4] = {{{x0 + nx, y0 + ny}, fc, {0, 0}}, {{x1 + nx, y1 + ny}, fc, {0, 0}},
                       {{x1 - nx, y1 - ny}, fc, {0, 0}}, {{x0 - nx, y0 - ny}, fc, {0, 0}}};
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(c.ren, nullptr, v, 4, idx, 6);
}

static void radialGlow(Ctx& c, float cx, float cy, float rad, Color col) {
    if (rad <= 1.f || col.a == 0) return;
    const int seg = 32;
    SDL_Vertex v[seg + 2];
    int idx[seg * 3];
    SDL_FColor c0{col.r / 255.f, col.g / 255.f, col.b / 255.f, col.a / 255.f * c.amul};
    SDL_FColor c1{col.r / 255.f, col.g / 255.f, col.b / 255.f, 0.f};
    v[0] = {{cx * c.sc, cy * c.sc}, c0, {0, 0}};
    for (int i = 0; i <= seg; ++i) {
        float a = (float)i / seg * 6.2831853f;
        v[i + 1] = {{(cx + std::cos(a) * rad) * c.sc, (cy + std::sin(a) * rad) * c.sc}, c1, {0, 0}};
    }
    for (int i = 0; i < seg; ++i) { idx[i * 3] = 0; idx[i * 3 + 1] = i + 1; idx[i * 3 + 2] = i + 2; }
    SDL_RenderGeometry(c.ren, nullptr, v, seg + 2, idx, seg * 3);
}

static void glassPanel(Ctx& c, float x, float y, float w, float h, float r = 15.f,
                       Color tint = Color{44, 82, 142, 175}, Color rim = Color{140, 219, 255, 95}) {
    shadow(c, x, y, w, h, r, 6.f, 14.f, BLACK, 0.35f);
    gradRR(c, x, y, w, h, r, Color{35, 48, 80, 232}, Color{18, 26, 44, 234});
    (void)tint;
    strokeRRect(c, x, y, w, h, r, 1.15f, rim);
    hGrad(c, x + r, y + 1.f, std::max(0.f, w - r * 2.f), 1.2f, Color{170, 203, 255, 70}, Color{170, 203, 255, 8});
}

static bool ptIn(SDL_FRect r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }
static SDL_FRect sect(SDL_FRect a, SDL_FRect b) {
    float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
    float x1 = std::min(a.x + a.w, b.x + b.w), y1 = std::min(a.y + a.h, b.y + b.h);
    return SDL_FRect{x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
}
static void addHit(Ctx& c, SDL_FRect r, std::function<void()> fn) {
    if (c.hasClip) r = sect(r, c.hitClip);
    if (r.w > 0 && r.h > 0) c.hits.push_back({r, std::move(fn)});
}
static void clipRect(Ctx& c, SDL_FRect r) {
    SDL_Rect ir{(int)std::floor(r.x * c.sc), (int)std::floor(r.y * c.sc),
                (int)std::ceil(r.w * c.sc), (int)std::ceil(r.h * c.sc)};
    SDL_SetRenderClipRect(c.ren, &ir);
}

static void drawSlider(Ctx& c, SDL_FRect bar, int val, int mn, int mx, Color accent, Color trackBg,
                       bool active = false, bool hover = false, const char* suffix = "", const char* animKey = nullptr) {
    if (bar.w <= 4.f || bar.h <= 0.f) return;
    const std::string key = (animKey && *animKey)
        ? std::string(animKey)
        : ("sl" + std::to_string(mn) + "_" + std::to_string(mx) + "_" + (suffix ? suffix : ""));
    float disp = animTo(c, key, (float)val, active ? 34.f : 20.f, (float)val);     // thumb glides to the value
    float hv = animTo(c, key + "h", (active || hover) ? 1.f : 0.f, 14.f);
    float t = (mx > mn) ? std::clamp((disp - (float)mn) / (float)(mx - mn), 0.f, 1.f) : 0.f;
    float cy = bar.y + bar.h * 0.5f, rad = bar.h * 0.5f;
    float fx = bar.x + bar.w * t;

    // track + filled part (flat, no outline)
    fillRRect(c, bar.x, bar.y, bar.w, bar.h, rad, trackBg);
    if (t > 0.001f) fillRRect(c, bar.x, bar.y, std::max(bar.h, fx - bar.x), bar.h, rad, accent);

    // tick dots: every step for short ranges, 10 divisions for long ones
    int steps = mx - mn;
    int n = (steps <= 24) ? steps : 10;
    for (int i = 1; i < n; ++i) {
        float tp = (float)i / (float)n;
        float tx = bar.x + bar.w * tp;
        if (std::fabs(tx - fx) < 9.f) continue;
        bool passed = tx < fx;
        float dr = 1.1f;
        fillRRect(c, tx - dr, cy - dr, dr * 2.f, dr * 2.f, dr, passed ? Color{0, 0, 0, 70} : Color{255, 255, 255, 55});
    }

    // thumb: white disc, soft drop shadow, accent core; grows on hover/drag
    float tr = 8.5f + 2.f * hv;
    if (hv > 0.01f) radialGlow(c, fx, cy, 24.f + 6.f * hv, Color{accent.r, accent.g, accent.b, (Uint8)(70.f * hv)});
    fillRRect(c, fx - tr, cy - tr + 1.8f, tr * 2.f, tr * 2.f, tr, Color{0, 0, 0, 80});
    fillRRect(c, fx - tr, cy - tr, tr * 2.f, tr * 2.f, tr, PUREW);
    float core = 3.2f + 0.8f * hv;
    fillRRect(c, fx - core, cy - core, core * 2.f, core * 2.f, core, accent);

    // value bubble while dragging
    if (active) {
        std::string s = std::to_string(val) + suffix;
        float bw = textW(c, s, BOLD, 10.f) + 18.f, bh = 22.f;
        float bx = std::clamp(fx - bw * 0.5f, bar.x - 10.f, bar.x + bar.w + 10.f - bw);
        float by = cy - tr - bh - 7.f;
        float lum = (0.299f * accent.r + 0.587f * accent.g + 0.114f * accent.b) / 255.f;
        Color ink = lum > 0.6f ? Color{26, 19, 4, 255} : PUREW;
        fillRRect(c, bx, by, bw, bh, 11.f, accent);
        fillRRect(c, fx - 3.5f, by + bh - 4.f, 7.f, 7.f, 2.f, accent);
        drawCentered(c, s, SDL_FRect{bx, by, bw, bh}, BOLD, 10.f, ink);
    }
}

static void drawToggle(Ctx& c, float dt, float x, float y, bool& val) {
    auto it = c.toggleAnim.find(&val);
    if (it == c.toggleAnim.end()) it = c.toggleAnim.emplace(&val, val ? 1.f : 0.f).first;
    float tgt = val ? 1.f : 0.f;
    it->second += (tgt - it->second) * std::min(1.f, dt * 14.f);
    float a = it->second;
    bool hov = ptIn(SDL_FRect{x - 4, y - 4, 50, 30}, c.mx, c.my);
    // track: navy -> vivid blue gradient
    gradRR(c, x, y, 42.f, 22.f, 11.f, lerpC(rgb(0x27324A), rgb(0x4D8EF7), a), lerpC(rgb(0x1D2538), rgb(0x2E76E8), a));
    strokeRRect(c, x, y, 42.f, 22.f, 11.f, 1.f, lerpC(rgb(0x4B6B9E, 150), rgb(0x8BDAFF, 210), a));
    if (a > 0.02f) radialGlow(c, x + 31.f, y + 11.f, 20.f, rgb(0x4DC1F7, (Uint8)(60.f * a)));
    // thumb with soft shadow
    float tx = x + 2.5f + 20.f * a;
    float tr = hov ? 8.9f : 8.5f;
    fillRRect(c, tx + 8.5f - tr, y + 12.4f - tr, tr * 2.f, tr * 2.f, tr, rgb(0x000000, 70));
    gradRR(c, tx + 8.5f - tr, y + 11.f - tr, tr * 2.f, tr * 2.f, tr, rgb(0xFFFFFF), rgb(0xD5E3F7));
    if (a > 0.5f) icon(c, Gfx::IC_CHECK, tx + 8.5f, y + 11.f, 9.f, rgb(0x2E76E8), (a - 0.5f) * 2.f, 3.f);
    bool* vp = &val;
    addHit(c, SDL_FRect{x - 8.f, y - 11.f, 58.f, 44.f}, [vp] { *vp = !*vp; });
}

static void drawToggleSm(Ctx& c, float dt, float x, float y, bool& val, std::function<void()> onChange = nullptr) {
    auto it = c.toggleAnim.find(&val);
    if (it == c.toggleAnim.end()) it = c.toggleAnim.emplace(&val, val ? 1.f : 0.f).first;
    float tgt = val ? 1.f : 0.f;
    it->second += (tgt - it->second) * std::min(1.f, dt * 14.f);
    float a = it->second;
    bool hov = ptIn(SDL_FRect{x - 4, y - 4, 42, 26}, c.mx, c.my);
    // track: navy -> vivid blue gradient
    gradRR(c, x, y, 34.f, 18.f, 9.f, lerpC(rgb(0x27324A), rgb(0x4D8EF7), a), lerpC(rgb(0x1D2538), rgb(0x2E76E8), a));
    strokeRRect(c, x, y, 34.f, 18.f, 9.f, 1.f, lerpC(rgb(0x4B6B9E, 150), rgb(0x8BDAFF, 210), a));
    if (a > 0.02f) radialGlow(c, x + 25.f, y + 9.f, 16.f, rgb(0x4DC1F7, (Uint8)(60.f * a)));
    // thumb with soft shadow
    float tx = x + 2.f + 16.f * a;
    float tr = hov ? 7.3f : 7.f;
    fillRRect(c, tx + 7.f - tr, y + 10.2f - tr, tr * 2.f, tr * 2.f, tr, rgb(0x000000, 70));
    gradRR(c, tx + 7.f - tr, y + 9.f - tr, tr * 2.f, tr * 2.f, tr, rgb(0xFFFFFF), rgb(0xD5E3F7));
    if (a > 0.5f) icon(c, Gfx::IC_CHECK, tx + 7.f, y + 9.f, 7.5f, rgb(0x2E76E8), (a - 0.5f) * 2.f, 3.f);
    bool* vp = &val;
    addHit(c, SDL_FRect{x - 9.f, y - 13.f, 52.f, 44.f}, [vp, onChange] {
        *vp = !*vp;
        if (onChange) onChange();
    });
}

static bool keyToChar(SDL_Keycode k, SDL_Keymod m, char& out) {
    if (k == SDLK_SPACE) { out = ' '; return true; }
    bool sh = (m & SDL_KMOD_SHIFT) != 0;
    if (k >= SDLK_A && k <= SDLK_Z) {
        bool caps = (m & SDL_KMOD_CAPS) != 0;
        out = (char)((sh ^ caps ? 'A' : 'a') + (k - SDLK_A));
        return true;
    }
    if (k >= SDLK_0 && k <= SDLK_9) {
        static const char* sym = ")!@#$%^&*(";
        out = sh ? sym[k - SDLK_0] : (char)('0' + (k - SDLK_0));
        return true;
    }
    switch (k) {
        case SDLK_GRAVE:        out = sh ? '~' : '`'; return true;
        case SDLK_MINUS:        out = sh ? '_' : '-'; return true;
        case SDLK_EQUALS:       out = sh ? '+' : '='; return true;
        case SDLK_LEFTBRACKET:  out = sh ? '{' : '['; return true;
        case SDLK_RIGHTBRACKET: out = sh ? '}' : ']'; return true;
        case SDLK_BACKSLASH:    out = sh ? '|' : '\\'; return true;
        case SDLK_SEMICOLON:    out = sh ? ':' : ';'; return true;
        case SDLK_APOSTROPHE:   out = sh ? '"' : '\''; return true;
        case SDLK_COMMA:        out = sh ? '<' : ','; return true;
        case SDLK_PERIOD:       out = sh ? '>' : '.'; return true;
        case SDLK_SLASH:        out = sh ? '?' : '/'; return true;
        default: return false;
    }
}

static std::vector<std::string> wrapLines(Ctx& c, const std::string& text, Wt wt, float sz, float maxW) {
    std::vector<std::string> out;
    size_t p = 0;
    while (true) {
        size_t nl = text.find('\n', p);
        std::string para = text.substr(p, nl == std::string::npos ? std::string::npos : nl - p);
        std::vector<std::string> words;
        std::string cur;
        for (char ch : para) {
            if (ch == ' ' || ch == '\t' || ch == '\r') {
                if (!cur.empty()) { words.push_back(cur); cur.clear(); }
            } else cur += ch;
        }
        if (!cur.empty()) words.push_back(cur);
        if (words.empty()) {
            out.push_back("");
        } else {
            std::string line;
            for (const auto& w : words) {
                std::string cand = line.empty() ? w : (line + " " + w);
                if (textW(c, cand, wt, sz) <= maxW) { line = cand; continue; }
                if (!line.empty()) { out.push_back(line); line.clear(); }
                if (textW(c, w, wt, sz) <= maxW) { line = w; continue; }
                std::string chk;
                for (size_t k = 0; k < w.size();) {
                    size_t n = utf8SeqLen(w, k);
                    std::string pc = w.substr(k, n);
                    if (!chk.empty() && textW(c, chk + pc, wt, sz) > maxW) { out.push_back(chk); chk.clear(); }
                    chk += pc; k += n;
                }
                line = chk;
            }
            out.push_back(line);
        }
        if (nl == std::string::npos) break;
        p = nl + 1;
    }
    return out;
}

static int countWords(const std::string& t) {
    int n = 0; bool inW = false;
    for (unsigned char ch : t) {
        bool sp = (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t');
        if (!sp && !inW) ++n;
        inW = !sp;
    }
    return n;
}


// ---- Extra shared widgets (redesigned config / intro / break screens) ----
static void drawCheckbox(Ctx& c, float x, float y, float sz, bool on, Color accent, const std::string& key) {
    float a = animTo(c, key, on ? 1.f : 0.f, 16.f, on ? 1.f : 0.f);
    float r = sz * 0.28f;
    if (a > 0.02f) radialGlow(c, x + sz * 0.5f, y + sz * 0.5f, sz * 1.1f, withAlpha(accent, (int)(40.f * a)));
    fillRRect(c, x, y, sz, sz, r, lerpC(rgb(0x0C111E), accent, a));
    strokeRRect(c, x, y, sz, sz, r, 1.6f, lerpC(rgb(0x5A6E96), accent, a));
    if (a > 0.05f) icon(c, Gfx::IC_CHECK, x + sz * 0.5f, y + sz * 0.5f, sz * 0.62f, rgb(0x08131F), a, 3.f);
}

// Chunky "rail" slider: dark groove, gradient level-meter fill, pill thumb with grip lines.
static void drawRailSlider(Ctx& c, SDL_FRect bar, int val, int mn, int mx, Color a0, Color a1,
                           bool active, bool hover, const std::string& key, const char* suffix = "") {
    if (bar.w <= 8.f || bar.h <= 0.f) return;
    float disp = animTo(c, key, (float)val, active ? 34.f : 20.f, (float)val);
    float hv = animTo(c, key + "h", (active || hover) ? 1.f : 0.f, 14.f);
    float t = (mx > mn) ? std::clamp((disp - (float)mn) / (float)(mx - mn), 0.f, 1.f) : 0.f;
    float cy = bar.y + bar.h * 0.5f, rad = bar.h * 0.5f;
    float fx = bar.x + bar.w * t;

    fillRRect(c, bar.x, bar.y, bar.w, bar.h, rad, rgb(0x0A0F1B));
    strokeRRect(c, bar.x, bar.y, bar.w, bar.h, rad, 1.f, rgb(0x41527A, 175));

    float fw = std::max(bar.h, fx - bar.x);
    float ix = bar.x + 2.f, iy = bar.y + 2.f, ih = bar.h - 4.f, ir = ih * 0.5f;
    fillRRect(c, ix, iy, fw - 4.f, ih, ir, a1);
    if (fw > bar.h * 2.f) hGrad(c, ix + ir, iy, fw - 4.f - ir * 2.f, ih, a0, a1);
    fillRRect(c, ix, iy, ih, ih, ir, a0);
    if (fw > bar.h) hGrad(c, ix + ir, iy + 1.f, std::max(0.f, fw - 4.f - ir * 2.f), 2.f, rgb(0xFFFFFF, 70), rgb(0xFFFFFF, 14));
    // level-meter notches over the filled part
    for (int i = 1; i < 10; ++i) {
        float nx = bar.x + bar.w * (float)i / 10.f;
        if (nx < fx - 4.f) fillRRect(c, nx - 0.7f, iy + 2.f, 1.4f, ih - 4.f, 0.7f, rgb(0x000000, 70));
        else if (nx > fx + 12.f) fillRRect(c, nx - 0.7f, cy - 2.5f, 1.4f, 5.f, 0.7f, rgb(0x6C80AA, 110));
    }
    // pill thumb
    float tw = 22.f + 2.f * hv, th = bar.h + 14.f + 2.f * hv;
    if (hv > 0.01f) radialGlow(c, fx, cy, 26.f + 8.f * hv, withAlpha(a0, (int)(80.f * hv)));
    fillRRect(c, fx - tw * 0.5f, cy - th * 0.5f + 2.f, tw, th, tw * 0.5f, rgb(0x000000, 90));
    gradRR(c, fx - tw * 0.5f, cy - th * 0.5f, tw, th, tw * 0.5f, rgb(0xFFFFFF), rgb(0xCBD8EE));
    for (int g = -1; g <= 1; ++g)
        fillRRect(c, fx + g * 3.6f - 0.8f, cy - 5.f, 1.6f, 10.f, 0.8f, withAlpha(a1, 230));
    if (active) {
        std::string s = std::to_string(val) + suffix;
        float bw = textW(c, s, BOLD, 10.5f) + 20.f, bh = 24.f;
        float bx = std::clamp(fx - bw * 0.5f, bar.x - 10.f, bar.x + bar.w + 10.f - bw);
        float by = cy - th * 0.5f - bh - 6.f;
        float lum = (0.299f * a0.r + 0.587f * a0.g + 0.114f * a0.b) / 255.f;
        Color ink = lum > 0.55f ? Color{26, 19, 4, 255} : PUREW;
        fillRRect(c, bx, by, bw, bh, 12.f, a0);
        fillRRect(c, fx - 4.f, by + bh - 4.f, 8.f, 8.f, 2.f, a0);
        drawCentered(c, s, SDL_FRect{bx, by, bw, bh}, BOLD, 10.5f, ink);
    }
}

// Round "-" / "+" stepper button. Returns true when hovered.
static bool drawStepBtn(Ctx& c, float cx, float cy, float d, bool plus, Color accent, const std::string& key,
                        std::function<void()> fn) {
    SDL_FRect r{cx - d * 0.5f, cy - d * 0.5f, d, d};
    bool hov = ptIn(r, c.mx, c.my) && (!c.hasClip || ptIn(c.hitClip, c.mx, c.my));
    float ha = animTo(c, key, hov ? 1.f : 0.f, 14.f);
    fillRRect(c, r.x, r.y, r.w, r.h, d * 0.5f, lerpC(rgb(0x18223A), rgb(0x24314F), ha));
    strokeRRect(c, r.x, r.y, r.w, r.h, d * 0.5f, 1.2f, lerpC(rgb(0x41527A, 170), accent, ha));
    Color ink = lerpC(rgb(0xB5C7E0), accent, ha);
    thickLine(c, cx - d * 0.22f, cy, cx + d * 0.22f, cy, 2.2f, ink);
    if (plus) thickLine(c, cx, cy - d * 0.22f, cx, cy + d * 0.22f, 2.2f, ink);
    addHit(c, SDL_FRect{r.x - 3.f, r.y - 3.f, r.w + 6.f, r.h + 6.f}, std::move(fn));
    return hov;
}

// Small rounded "chip" button used for presets. Returns its width.
static float drawChipBtn(Ctx& c, float x, float y, float h, const std::string& txt, bool active, Color accent,
                         const std::string& key, std::function<void()> fn, float minW = 0.f) {
    float w = std::max(minW, textW(c, txt, SEMI, 10.5f) + 22.f);
    SDL_FRect r{x, y, w, h};
    bool hov = ptIn(r, c.mx, c.my) && (!c.hasClip || ptIn(c.hitClip, c.mx, c.my));
    float ha = animTo(c, key, hov ? 1.f : 0.f, 14.f);
    float aa = animTo(c, key + "a", active ? 1.f : 0.f, 14.f, active ? 1.f : 0.f);
    fillRRect(c, x, y, w, h, h * 0.5f, lerpC(lerpC(rgb(0x131B2E), rgb(0x1E2944), ha), withAlpha(accent, 60), aa));
    strokeRRect(c, x, y, w, h, h * 0.5f, 1.1f, lerpC(rgb(0x41527A, 150), accent, std::max(aa, ha * 0.6f)));
    drawCentered(c, txt, r, aa > 0.5f ? BOLD : SEMI, 10.5f, lerpC(rgb(0xB5C7E0), PUREW, aa));
    addHit(c, r, std::move(fn));
    return w;
}

}  // namespace ui

// ============================================================================
//  HostConfigUI Implementation (Cyber-Navy Typing-Race Style Config in Mid Area)
// ============================================================================
namespace HostConfigUI {
namespace {

enum FocusTarget { FOC_NONE = 0, FOC_PASSAGE, FOC_NAME, FOC_TARGET };

constexpr int kTargetWpmMax = 300;
constexpr size_t kNameMaxCp = 40;
constexpr size_t kMaxPassageBytes = 65536;  // 64 KB custom passage safety cap

struct WrapCache {
    uint64_t h = 0;
    float w = 0.f;
    float sc = 0.f;
    std::string cachedText;
    std::string cachedLang;
    int cachedWords = 0;
    std::vector<std::string> lines;
};

struct HCState {
    bool open = false;
    bool publishBusy = false;
    bool qualifyEnabled = false;
    std::string hostName = "User";
    HostCreateDraft draft;
    FocusTarget focus = FOC_NONE;
    float scrollY = 0.f, contentH = 0.f, vpH = 0.f;
    float openT = 0.f;
    float paraPopT = 0.f;
    float dropT = 0.f;
    int phoneModeOverride = -1;   // -1 = auto heuristic, 0 = tablet/desktop, 1 = phone
    std::string toast;
    float toastT = 0.f;
    bool toastIsError = false;
    std::string createMode = "room";
    WrapCache wrap[3];           // 0/1 = config sessions, 2 = paste popup

    int cur = 0;                  // session being edited (0 = Session 1, 1 = Session 2)
    int drop = 0;                 // open dropdown: 0 none, 1 duration, 2 break time
    SDL_FRect dropAnchor{0, 0, 0, 0};
    std::string targetStr = "30";

    int paraPopup = 0;            // passage popup: 0 none, 1 paste, 2 library, 3 AR Typing
    std::string paraDiff = "standard";
    std::string draftLang, draftTopic, draftText;   // staged inside the popup until Select
    float paraScrollY = 0.f, paraContentH = 0.f, paraVpH = 0.f;
    int cfgPxW = 0, cfgPxH = 0;   // last config sub-viewport size (keeps its scale for the fullscreen popup)

    // Frozen, blurred snapshot of the config page taken when the passage popup opens.
    SDL_Texture* paraBlurTex = nullptr;
    int paraBlurW = 0, paraBlurH = 0;
    int paraBlurGeomW = 0, paraBlurGeomH = 0;

    ui::Ctx ui;
    std::function<void()> onBack;
    std::function<void(const HostCreateDraft&)> onPublish;
};

static HCState& HC() { static HCState s; return s; }
static void pushToast(const std::string& m) { HC().toast = m; HC().toastT = 2.6f; HC().toastIsError = false; }
static void pushErrorToast(const std::string& m) { HC().toast = m; HC().toastT = 3.8f; HC().toastIsError = true; }

// Heuristic: phones get the passage picker as a full-window overlay (so it reaches the very top
// and uses the whole screen height); tablets / desktops keep the card inside the config page.
static bool phoneFullscreenOverlay(const HCState& st, int fw, int fh) {
    if (st.phoneModeOverride == 1) return true;
    if (st.phoneModeOverride == 0) return false;
    if (fw <= 0 || fh <= 0) return false;
    float ds = 1.f;
    if (st.ui.win) {
        float v = SDL_GetWindowDisplayScale(st.ui.win);
        if (v > 0.5f && v < 8.f) ds = v;
        if (SDL_DisplayID did = SDL_GetDisplayForWindow(st.ui.win)) {
            float cs = SDL_GetDisplayContentScale(did);
            if (cs > 0.5f && cs < 8.f) ds = std::max(ds, cs);
        }
    }
    if (ds > 1.05f) {
        const float minDp = (float)std::min(fw, fh) / ds;
        return minDp < 600.f;
    }
    // Scale-1 fallback (desktop/offscreen): only clearly phone-sized windows.
    return std::min(fw, fh) <= 600;
}

static bool isTabletNoScrollLayout(const HCState& st, int pxW, int pxH) {
    if (st.phoneModeOverride == 0) return true;
    if (st.phoneModeOverride == 1) return false;
    int outW = pxW, outH = pxH;
    if (st.ui.win) SDL_GetWindowSizeInPixels(st.ui.win, &outW, &outH);
    return !phoneFullscreenOverlay(st, outW, outH) && pxW > pxH * 1.15f;
}

static void releaseParaBlur(HCState& st) {
    if (st.paraBlurTex) { SDL_DestroyTexture(st.paraBlurTex); st.paraBlurTex = nullptr; }
    st.paraBlurW = st.paraBlurH = 0;
    st.paraBlurGeomW = st.paraBlurGeomH = 0;
}

// Fast translucent scrim overlay instead of blocking GPU->CPU SDL_RenderReadPixels readback.
static void captureParaBlur(HCState&, int, int) {}

static float cfgScale(int pxW, int pxH, SDL_Window* win = nullptr, bool tabletNoScroll = false) {
    if (tabletNoScroll) return Gfx::uiScale(win, pxW, pxH, 860.f, 520.f);   // 2-column single page
    const bool wide = pxW > pxH * 1.15f;
    return Gfx::uiScale(win, pxW, pxH, wide ? 540.f : 380.f, 430.f);        // scrollable card
}
static void applyGeometry(HCState& st, int areaW, int areaH) {
    st.ui.pxW = std::max(64, areaW);
    st.ui.pxH = std::max(64, areaH);
    st.cfgPxW = st.ui.pxW;
    st.cfgPxH = st.ui.pxH;
    const bool tab = isTabletNoScrollLayout(st, st.ui.pxW, st.ui.pxH);
    st.ui.sc = cfgScale(st.ui.pxW, st.ui.pxH, st.ui.win, tab);
    st.ui.W = (float)st.ui.pxW / st.ui.sc;
    st.ui.H = (float)st.ui.pxH / st.ui.sc;
}

// Full-window geometry for the phone passage picker, reusing the config scale so fonts and
// cached assets stay warm while the popup is open.
static void applyFullscreenPopupGeometry(HCState& st, int fw, int fh) {
    const int cw = st.cfgPxW > 0 ? st.cfgPxW : fw;
    const int ch = st.cfgPxH > 0 ? st.cfgPxH : fh;
    const float sc = cfgScale(std::max(64, cw), std::max(64, ch), st.ui.win, false);
    if (std::fabs(sc - st.ui.sc) > 0.001f) {
        st.ui.sc = sc;
        ui::releaseAssets(st.ui);
    } else {
        st.ui.sc = sc;
    }
    st.ui.pxW = std::max(64, fw);
    st.ui.pxH = std::max(64, fh);
    st.ui.W = (float)st.ui.pxW / st.ui.sc;
    st.ui.H = (float)st.ui.pxH / st.ui.sc;
}

static size_t utf8Count(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
    return n;
}
static void appendCapped(std::string& dst, const std::string& src, size_t maxCp) {
    size_t cp = utf8Count(dst);
    for (size_t i = 0; i < src.size();) {
        unsigned char u = (unsigned char)src[i];
        size_t n = ui::utf8SeqLen(src, i);
        if (u < 32 || u == 127) { i += n; continue; }
        if (cp >= maxCp) break;
        dst.append(src, i, n);
        ++cp; i += n;
    }
}

static bool appendPassageCapped(std::string& dst, const std::string& src, size_t maxBytes = kMaxPassageBytes) {
    if (dst.size() >= maxBytes) return false;
    const size_t avail = maxBytes - dst.size();
    if (src.size() <= avail) {
        dst.append(src);
        return true;
    }
    size_t keep = avail;
    while (keep > 0 && ((unsigned char)src[keep] & 0xC0) == 0x80) --keep;
    dst.append(src.data(), keep);
    return false;
}

static int cachedWordCount(WrapCache& wc, const std::string& text) {
    if (wc.cachedText != text) {
        wc.cachedText = text;
        wc.cachedWords = ui::countWords(text);
        wc.h = 0;  // force wrap refresh too
    }
    return wc.cachedWords;
}

struct SessRef {
    std::string& lang; int& dur; bool& custom; std::string& topic; std::string& text;
    bool& bs; bool& hlRun; bool& hlWrong; bool& colC;
};
static SessRef sref(int idx) {
    TestSettings& s = HC().draft.settings;
    if (idx >= 1) return SessRef{s.language2, s.durationMin2, s.passageIsCustom2, s.passageTopic2, s.passageText2,
                                 s.useBackspace2, s.highlightRunning2, s.highlightWrong2, s.colorCorrect2};
    return SessRef{s.language, s.durationMin, s.passageIsCustom, s.passageTopic, s.passageText,
                   s.useBackspace, s.highlightRunning, s.highlightWrong, s.colorCorrect};
}

static void setFocus(HCState& st, FocusTarget f) {
    if (st.focus == f) return;
    st.focus = f;
    if (!st.ui.win) return;
    if (f != FOC_NONE) SDL_StartTextInput(st.ui.win);
    else SDL_StopTextInput(st.ui.win);
}

static std::string* focusedPassage() {
    HCState& st = HC();
    if (st.focus != FOC_PASSAGE) return nullptr;
    if (st.paraPopup == 1) return &st.draftText;    // Paste popup text box
    SessRef r = sref(st.cur);
    return r.custom ? &r.text : nullptr;
}

static void openParaPopup(int mode) {
    HCState& st = HC();
    SessRef r = sref(st.cur);
    st.drop = 0;
    st.dropT = 0.f;
    st.paraPopup = mode;
    st.paraPopT = 0.f;
    releaseParaBlur(st);
    st.paraScrollY = 0.f;
    st.draftLang = r.lang;
    const std::string curDiff = st.draft.settings.difficulty;
    st.paraDiff = (mode == 2 && curDiff == "advanced") ? "advanced" : "standard";
    if (mode == 1) {
        st.draftText = r.custom ? r.text : "";
        st.draftTopic = r.custom ? (r.topic.empty() ? "Custom Text" : r.topic) : "Custom Text";
        setFocus(st, FOC_PASSAGE);
    } else {
        setFocus(st, FOC_NONE);
        if (mode == 2) {
            // Keep the current selection only when it is a library passage of this difficulty.
            if (r.custom || curDiff == "ar") { st.draftText.clear(); st.draftTopic.clear(); }
            else { st.draftText = r.text; st.draftTopic = r.topic; }
        } else {
            ArTypingBank::refreshIfNeeded(false);
            // Keep the current selection only when it is an AR passage.
            if (r.custom || curDiff != "ar") { st.draftText.clear(); st.draftTopic.clear(); }
            else { st.draftText = r.text; st.draftTopic = r.topic; }
        }
    }
}

static void closeParaPopup() {
    HCState& st = HC();
    st.paraPopup = 0;
    st.paraPopT = 0.f;
    releaseParaBlur(st);
    st.draftText.clear();
    st.draftTopic.clear();
    st.paraScrollY = 0.f;
    setFocus(st, FOC_NONE);
}

static bool paraPopupHasSelection(const HCState& st) {
    if (!st.paraPopup) return false;
    if (ui::countWords(st.draftText) < 1) return false;
    return st.paraPopup == 1 || !st.draftTopic.empty();
}

static void commitParaPopup() {
    HCState& st = HC();
    if (!st.paraPopup) return;
    const bool hasSelection = paraPopupHasSelection(st);
    if (!hasSelection) {
        if (st.paraPopup == 3 && ArTypingBank::state().hasError && ArTypingBank::state().isNetworkError) {
            pushErrorToast("No internet connection. Please connect to load AR Typing passages.");
        } else {
            pushToast(st.paraPopup == 1 ? "Paste or type a paragraph first"
                                        : (st.paraPopup == 3 ? "Choose an AR passage first" : "Choose a passage first"));
        }
        return;
    }
    SessRef r = sref(st.cur);
    r.lang = st.draftLang;
    if (st.cur == 0) st.draft.settings.language = st.draftLang;
    r.text = st.draftText;
    r.topic = st.draftTopic.empty() ? "Custom Text" : st.draftTopic;
    r.custom = (st.paraPopup == 1);
    if (st.paraPopup == 2) {
        st.draft.settings.difficulty = st.paraDiff;
        setArMode(false);
    } else if (st.paraPopup == 3) {
        st.draft.settings.difficulty = "ar";
        setArMode(true);
    } else {
        setArMode(false);
    }
    closeParaPopup();
}

static void insertFocusedText(const std::string& s) {
    HCState& st = HC();
    if (s.empty()) return;
    if (st.focus == FOC_NAME) { appendCapped(st.draft.settings.testName, s, kNameMaxCp); return; }
    if (st.focus == FOC_TARGET) {
        for (char ch : s) if (ch >= '0' && ch <= '9' && st.targetStr.size() < 3) st.targetStr.push_back(ch);
        if (st.targetStr.size() > 1 && st.targetStr[0] == '0') st.targetStr.erase(0, 1);
        st.draft.settings.targetWpm = st.targetStr.empty() ? 0 : std::min(kTargetWpmMax, std::atoi(st.targetStr.c_str()));
        return;
    }
    std::string* p = focusedPassage();
    if (!p) return;
    const std::string lang = st.paraPopup ? st.draftLang : sref(st.cur).lang;
    if (lang == "hi" && s.size() == 1 && (unsigned char)s[0] >= 32 && (unsigned char)s[0] < 127) {
        if (s[0] == ' ') { appendPassageCapped(*p, " "); return; }
        if (s[0] == 'z' || s[0] == 'Z') return;
        appendPassageCapped(*p, HindiKeymap::mapChar(s, true));
        return;
    }
    if (!appendPassageCapped(*p, s)) pushToast("Passage limit reached (64 KB max)");
}

static void handleBackspace() {
    HCState& st = HC();
    if (st.focus == FOC_NAME) { TTS::Utils::popLastUtf8(st.draft.settings.testName); return; }
    if (st.focus == FOC_TARGET) {
        if (!st.targetStr.empty()) st.targetStr.pop_back();
        st.draft.settings.targetWpm = st.targetStr.empty() ? 0 : std::atoi(st.targetStr.c_str());
        return;
    }
    if (std::string* p = focusedPassage()) TTS::Utils::popLastUtf8(*p);
}

static void setLanguage(const std::string& lang) {
    HCState& st = HC();
    SessRef r = sref(st.cur);
    if (r.lang == lang) return;
    r.lang = lang;
    if (st.cur == 0) st.draft.settings.language = lang;
    if (!r.custom && !r.text.empty()) { r.text.clear(); r.topic.clear(); pushToast("Language changed - choose the passage again"); }
    if (st.paraPopup) { st.draftLang = lang; st.draftText.clear(); st.draftTopic.clear(); st.paraScrollY = 0.f; }
}

static void handleConfigEvent(HCState& st, const SDL_Event& e, float lx, float ly, bool inside) {
    float vx = lx / st.ui.sc, vy = ly / st.ui.sc;
    auto scrollBy = [&](float dy) {
        if (st.paraPopup) { st.paraScrollY += dy; return; }
        if (!st.drop) st.scrollY += dy;
    };
    auto fireHit = [&]() -> bool {
        for (size_t i = st.ui.hits.size(); i-- > 0;) {
            if (ui::ptIn(st.ui.hits[i].r, vx, vy)) { auto fn = st.ui.hits[i].fn; fn(); return true; }
        }
        return false;
    };

    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:
        if (st.ui.seenFinger && e.motion.which == SDL_TOUCH_MOUSEID) break;
        if (!inside && !st.ui.down) { st.ui.mx = -1e5f; st.ui.my = -1e5f; break; }
        if (st.ui.down) {
            if (!st.ui.dragging && std::hypot(vx - st.ui.downX, vy - st.ui.downY) > 8.f) st.ui.dragging = true;
            if (st.ui.dragging) scrollBy(-(vy - st.ui.my));
        }
        st.ui.mx = vx; st.ui.my = vy;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            if (!inside) { setFocus(st, FOC_NONE); break; }
            st.ui.mx = st.ui.downX = vx; st.ui.my = st.ui.downY = vy;
            st.ui.down = true; st.ui.dragging = false;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT && (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            st.ui.mx = vx; st.ui.my = vy;
            bool tap = st.ui.down && !st.ui.dragging;
            st.ui.down = false; st.ui.dragging = false;
            if (tap && inside && fireHit()) return;
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        st.ui.seenFinger = true;
        if (st.ui.hasActiveFinger) break;
        if (!inside) { setFocus(st, FOC_NONE); break; }
        st.ui.hasActiveFinger = true;
        st.ui.activeFinger = e.tfinger.fingerID;
        st.ui.mx = st.ui.downX = vx; st.ui.my = st.ui.downY = vy;
        st.ui.down = true; st.ui.dragging = false;
        break;
    case SDL_EVENT_FINGER_MOTION:
        st.ui.seenFinger = true;
        if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) break;
        if (!inside && !st.ui.down) break;
        if (st.ui.down) {
            if (!st.ui.dragging && std::hypot(vx - st.ui.downX, vy - st.ui.downY) > 8.f) st.ui.dragging = true;
            if (st.ui.dragging) scrollBy(-(vy - st.ui.my));
        }
        st.ui.mx = vx; st.ui.my = vy;
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        st.ui.seenFinger = true;
        if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) break;
        st.ui.hasActiveFinger = false;
        st.ui.mx = vx; st.ui.my = vy;
        {
            bool tap = (e.type == SDL_EVENT_FINGER_UP) && st.ui.down && !st.ui.dragging;
            st.ui.down = false; st.ui.dragging = false;
            if (tap && inside && fireHit()) return;
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (inside) scrollBy(-e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f) * 40.f);
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (e.text.text) insertFocusedText(e.text.text);
        break;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e.key.key;
        SDL_Keymod m = e.key.mod;
        bool ctrl = (m & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
        if (k == SDLK_BACKSPACE) handleBackspace();
        else if (k == SDLK_V && ctrl) {
            if (char* clip = SDL_GetClipboardText()) {
                if (st.focus == FOC_NAME) {
                    std::string one(clip);
                    for (char& ch : one) if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
                    appendCapped(st.draft.settings.testName, one, kNameMaxCp);
                } else if (st.focus == FOC_TARGET) {
                    insertFocusedText(clip);
                } else if (std::string* p = focusedPassage()) {
                    if (!appendPassageCapped(*p, clip)) pushToast("Passage truncated to 64 KB limit");
                }
                SDL_free(clip);
            }
        } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
            if (st.focus == FOC_NAME || st.focus == FOC_TARGET) setFocus(st, FOC_NONE);
            else if (std::string* p = focusedPassage()) appendPassageCapped(*p, "\n");
        } else if (!e.key.repeat && (!st.ui.win || !SDL_TextInputActive(st.ui.win))) {
            char ch = 0;
            if (!ctrl && ui::keyToChar(k, m, ch)) insertFocusedText(std::string(1, ch));
        }
        break;
    }
    default: break;
    }
}

static bool g_arMode = false;

static void resetHostDraftDefaults(HCState& st) {
    st.scrollY = 0.f;
    st.cur = 0;
    st.drop = 0;
    st.dropT = 0.f;
    st.paraPopup = 0;
    st.paraPopT = 0.f;
    releaseParaBlur(st);
    st.paraScrollY = 0.f;
    st.draftLang.clear();
    st.draftTopic.clear();
    st.draftText.clear();
    st.targetStr = "30";
    g_arMode = false;
    st.focus = FOC_NONE;
    for (auto& w : st.wrap) {
        w.h = 0;
        w.cachedText.clear();
        w.cachedLang.clear();
        w.cachedWords = 0;
        w.lines.clear();
    }

    st.draft = HostCreateDraft{};
    TestSettings& s = st.draft.settings;
    s.roomMode = st.createMode;
    s.testName = st.hostName;                 // default test name = the creator's own name (editable)
    s.durationMin = 2;
    s.targetWpm = 30;
    s.targetAccuracy = 0;
    s.passageIsCustom = true;
    s.useBackspace = true;
    s.highlightRunning = true;
    s.highlightWrong = true;
    s.colorCorrect = true;
    s.colorWrong = true;
    s.secondSessionEnabled = false;
    s.durationMin2 = 2;
    s.breakSec = 30;
    s.passageIsCustom2 = true;
    s.language2 = "en";
    st.qualifyEnabled = false;
}
}  // namespace

void open(SDL_Window* win, SDL_Renderer* ren, const std::string& hostName, int areaW, int areaH) {
    HCState& st = HC();
    st.ui.win = win;
    st.ui.ren = ren;
    st.hostName = hostName.empty() ? "Host" : hostName;
    st.publishBusy = false;
    st.toastT = 0.f;
    st.toastIsError = false;
    st.openT = 0.f;
    resetHostDraftDefaults(st);
    st.open = true;

    applyGeometry(st, areaW, areaH);
    if (win) SDL_StopTextInput(win);
}

void close() {
    HCState& st = HC();
    if (!st.open) return;
    st.open = false;
    resetHostDraftDefaults(st);
    if (st.ui.win) SDL_StopTextInput(st.ui.win);
}

bool isOpen() { return HC().open; }
void setCreateMode(const std::string& mode) {
    HC().createMode = (mode == "live") ? "live" : "room";
}
std::string createMode() { return HC().createMode; }
void setPhoneMode(bool isPhone) { HC().phoneModeOverride = isPhone ? 1 : 0; }
void resetAssets() { releaseParaBlur(HC()); ui::releaseAssets(HC().ui); Gfx::releaseIcons(); }
bool wantsRightParagraphPanel() { return false; }   // all passage modes now use the in-page popup
int currentSession() { return HC().cur; }
std::string currentPassageTopic() { return sref(HC().cur).topic; }

bool escapePressed() {
    HCState& st = HC();
    if (!st.open) return false;
    if (st.paraPopup) { closeParaPopup(); return true; }
    if (st.drop) { st.drop = 0; st.dropT = 0.f; return true; }
    if (st.focus != FOC_NONE) { setFocus(st, FOC_NONE); return true; }
    return false;
}

void setSelectedLibraryPassage(const std::string& lang, const std::string& diff,
                               const std::string& topic, const std::string& text) {
    HCState& st = HC();
    SessRef r = sref(st.cur);
    r.lang = lang;
    if (st.cur == 0) st.draft.settings.language = lang;
    st.draft.settings.difficulty = diff;
    r.topic = topic;
    r.text = text;
    r.custom = false;
}

std::string currentLanguage() { return sref(HC().cur).lang; }
std::string currentDifficulty() { return HC().draft.settings.difficulty; }
bool isArMode() { return g_arMode; }
void setArMode(bool ar) { g_arMode = ar; }
void setBackHandler(std::function<void()> fn) { HC().onBack = std::move(fn); }
void setPublishHandler(std::function<void(const HostCreateDraft&)> fn) { HC().onPublish = std::move(fn); }
void showExternalError(const std::string& msg) { HC().publishBusy = false; pushErrorToast(msg); }
void setPublishedBusy(bool busy) { HC().publishBusy = busy; }

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int areaW, int areaH) {
    HCState& st = HC();
    if (!st.open) return;
    applyGeometry(st, areaW, areaH);
    handleConfigEvent(st, e, lx, ly, inside);
}

namespace {

static std::string fmtMinSec(int sec) {
    sec = std::max(0, sec);
    char b[48];
    if (sec % 60 == 0) std::snprintf(b, sizeof(b), "%d min", sec / 60);
    else if (sec < 60) std::snprintf(b, sizeof(b), "%d sec", sec);
    else std::snprintf(b, sizeof(b), "%d min %d s", sec / 60, sec % 60);
    return b;
}

static const int kDurOpts[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 15, 20};
static const int kBrkOpts[] = {15, 30, 60, 120, 180, 300};

static void chevronDown(ui::Ctx& U, float cx, float cy, float sz, ui::Color c) {
    Gfx::drawIcon(U.ren, Gfx::IC_CHEVRON_RIGHT, cx * U.sc, cy * U.sc, sz * U.sc, c.r, c.g, c.b,
                  (Uint8)std::clamp(c.a * U.amul, 0.f, 255.f), 2.6f, 90.f);
}

// Dropdown overlay (duration / break). Rendered last; swallows all other taps while open.
static void drawDropdown(HCState& st, float W, float H, ui::Color accent) {
    ui::Ctx& U = st.ui;
    U.hits.clear();
    U.hasClip = false;
    SDL_SetRenderClipRect(U.ren, nullptr);
    st.dropT = std::min(1.f, st.dropT + U.dt / 0.16f);
    const float de = ui::easeOut(st.dropT);
    const bool isDur = (st.drop == 1);
    const int n = isDur ? (int)(sizeof(kDurOpts) / sizeof(int)) : (int)(sizeof(kBrkOpts) / sizeof(int));
    const int cols = isDur ? 4 : 3;
    const int rows = (n + cols - 1) / cols;
    const float cellW = 62.f, cellH = 34.f, gap = 6.f, pad = 10.f;
    const float pw = pad * 2.f + cols * cellW + (cols - 1) * gap;
    const float ph = pad * 2.f + 20.f + rows * cellH + (rows - 1) * gap;
    float px = std::clamp(st.dropAnchor.x + st.dropAnchor.w * 0.5f - pw * 0.5f, 8.f, W - pw - 8.f);
    float py = st.dropAnchor.y + st.dropAnchor.h + 6.f;
    if (py + ph > H - 8.f) py = std::max(8.f, st.dropAnchor.y - ph - 6.f);
    py -= (1.f - de) * 6.f;

    ui::addHit(U, SDL_FRect{0.f, 0.f, W, H}, [] { HC().drop = 0; HC().dropT = 0.f; });     // tap outside closes
    ui::fillRRect(U, 4.f, 2.f, W - 8.f, H - 4.f, 18.f, ui::BLACK, 0.35f * de);
    U.amul = de;
    ui::shadow(U, px, py, pw, ph, 14.f, 6.f, 16.f, ui::BLACK, 0.5f);
    ui::gradRR(U, px, py, pw, ph, 14.f, ui::rgb(0x1D2845), ui::rgb(0x131B30));
    ui::strokeRRect(U, px, py, pw, ph, 14.f, 1.2f, ui::withAlpha(accent, 170));
    ui::addHit(U, SDL_FRect{px, py, pw, ph}, [] {});
    ui::drawText(U, isDur ? "SELECT TIME" : "BREAK BEFORE SESSION 2", px + pad + 2.f, py + pad, ui::BOLD, 10.8f, ui::rgb(0xA2B5D0));
    const int curVal = isDur ? sref(st.cur).dur : st.draft.settings.breakSec;
    for (int i = 0; i < n; ++i) {
        int v = isDur ? kDurOpts[i] : kBrkOpts[i];
        float cx0 = px + pad + (float)(i % cols) * (cellW + gap);
        float cy0 = py + pad + 20.f + (float)(i / cols) * (cellH + gap);
        std::string lbl = isDur ? std::to_string(v) + (v == 1 ? " min" : " min")
                                : (v < 60 ? std::to_string(v) + " sec" : std::to_string(v / 60) + " min");
        ui::drawChipBtn(U, cx0, cy0, cellH, lbl, curVal == v, accent, "dd" + std::to_string(i),
                        [v, isDur] {
                            if (isDur) sref(HC().cur).dur = v; else HC().draft.settings.breakSec = v;
                            HC().drop = 0;
                            HC().dropT = 0.f;
                        }, cellW);
    }
    U.amul = 1.f;
}

constexpr float kPasteBoxH = 142.5f;   // 25% shorter than the original 190px paste card

static float paraPopupContentH(const HCState& st, float cw) {
    if (st.paraPopup == 1) return 4.f + kPasteBoxH + 10.f + 40.f;
    if (st.paraPopup == 2) {
        const auto& list = ParagraphBank::listFor(st.draftLang, st.paraDiff);
        const int cols = (cw >= 500.f) ? 2 : 1;
        const float ch = 80.f, gap = 8.f;
        float h = 4.f;
        if (list.empty()) h += 64.f;
        else {
            const int rows = ((int)list.size() + cols - 1) / cols;
            h += (float)rows * ch + (float)(rows - 1) * gap;
        }
        return h;
    }
    const auto& arList = ArTypingBank::listFor(st.draftLang);
    const float listH = std::max(160.f, (float)arList.size() * 40.f + 12.f);
    return 4.f + listH + 6.f;
}

// Passage picker popup for Paste / Library / AR Typing. Drawn last, swallows all other taps.
static void drawParaPopup(HCState& st, float W, float H, ui::Color accent, bool liveMode, bool fullscreen) {
    ui::Ctx& U = st.ui;
    U.hits.clear();
    U.hasClip = false;
    U.amul = 1.f;
    SDL_SetRenderClipRect(U.ren, nullptr);

    st.paraPopT = std::min(1.f, st.paraPopT + U.dt / 0.20f);
    const float pe = ui::easeOut(st.paraPopT);
    const float innerRise = (1.f - pe) * 10.f;

    ui::addHit(U, SDL_FRect{0.f, 0.f, W, H}, [] {});   // tap outside swallows background

    // Scrim matches exact container silhouette (rounded config card in tablet/desktop, full window on phone).
    if (fullscreen) {
        ui::fillRRect(U, 0.f, 0.f, W, H, 0.f, ui::rgb(0x060A14, (Uint8)std::lround(192.f * pe)));
    } else {
        ui::fillRRect(U, 4.f, 2.f, W - 8.f, H - 4.f, 18.f, ui::rgb(0x060A14, (Uint8)std::lround(170.f * pe)));
    }

    // Phone/fullscreen: reach the very top and fill the window height.
    // Tablet/desktop: match the exact config card area cleanly (zero bleed past rounded corners).
    const bool matchConfigCard = !fullscreen && isTabletNoScrollLayout(st, st.ui.pxW, st.ui.pxH);
    const bool phoneLike = fullscreen || (!matchConfigCard && W < 560.f);
    const float pad = 14.f;
    const float sideMargin = fullscreen ? 0.f : (phoneLike ? 12.f : 24.f);
    const float mw = matchConfigCard ? (W - 8.f) : std::min(W - sideMargin, 760.f);
    const float iw = mw - 2.f * pad;
    const float hdrH = 50.f;
    const float contentTopOff = hdrH + 8.f;
    const float bh = 36.f, bottomPad = 12.f, barGap = 8.f;
    const float chromeH = contentTopOff + bottomPad + bh + barGap;
    const float desiredH = chromeH + paraPopupContentH(st, iw);
    const float mh = matchConfigCard ? (H - 4.f)
                   : (phoneLike ? std::max(80.f, H - (fullscreen ? 0.f : 12.f)) : std::min(desiredH, H - 24.f));
    const float mx0 = matchConfigCard ? 4.f : (W - mw) * 0.5f;
    const float my0 = matchConfigCard ? 2.f : (phoneLike ? (fullscreen ? 0.f : 6.f) : (H - mh) * 0.5f);
    const float rr = fullscreen ? 0.f : 18.f;
    U.amul = pe;
    if (!matchConfigCard)
        ui::shadow(U, mx0, my0, mw, mh, rr, 8.f, 22.f, ui::BLACK, fullscreen ? 0.35f : 0.55f);
    ui::gradRR(U, mx0, my0, mw, mh, rr, ui::rgb(0x1B2642), ui::rgb(0x111829));
    ui::strokeRRect(U, mx0, my0, mw, mh, rr, fullscreen ? 0.f : 1.3f, ui::withAlpha(accent, 180));
    if (!fullscreen)
        ui::hGrad(U, mx0 + 18.f, my0 + 1.f, mw - 36.f, 1.2f, ui::withAlpha(accent, 150), ui::withAlpha(accent, 0));

    const float ix = mx0 + pad;
    const float hdrY = my0 + innerRise * 0.35f;
    const char* title = (st.paraPopup == 1) ? "PASTE PARAGRAPH"
                      : (st.paraPopup == 2) ? "SELECT PASSAGE" : "SELECT AR PASSAGE";
    if (st.paraPopup == 3) ArTypingBank::refreshIfNeeded(false);

    float titleMaxW = iw - 8.f;
    if (st.paraPopup == 2) {
        // Standard / Advanced selector lives in the header row (no separate chip / row).
        const float segW = std::clamp(iw * 0.38f, 136.f, 170.f);
        const float segH = 28.f;
        const float segX = mx0 + mw - pad - segW;
        const float segY = hdrY + (hdrH - segH) * 0.5f;
        ui::fillRRect(U, segX, segY, segW, segH, 9.f, ui::rgb(0x0F1525));
        ui::strokeRRect(U, segX, segY, segW, segH, 9.f, 1.1f, ui::rgb(0x41527A, 185));
        const float inPad = 2.5f;
        const float segEach = (segW - 2.f * inPad) * 0.5f;
        for (int i = 0; i < 2; ++i) {
            const bool adv = (i == 1);
            const std::string val = adv ? "advanced" : "standard";
            const bool active = (st.paraDiff == val);
            SDL_FRect sr{segX + inPad + (float)i * segEach, segY + inPad, segEach, segH - 2.f * inPad};
            const bool hov = ui::ptIn(sr, U.mx, U.my);
            if (active) {
                ui::fillRRect(U, sr.x, sr.y, sr.w, sr.h, 7.f, ui::rgb(0x1E4C96));
                ui::strokeRRect(U, sr.x, sr.y, sr.w, sr.h, 7.f, 1.f, ui::CYAN);
            } else if (hov) {
                ui::fillRRect(U, sr.x, sr.y, sr.w, sr.h, 7.f, ui::rgb(0x1B2645));
            }
            ui::drawCentered(U, adv ? "Advanced" : "Standard", sr, active ? ui::BOLD : ui::SEMI, 10.f,
                             active ? ui::PUREW : ui::rgb(0xB5C7E0));
            ui::addHit(U, sr, [val] {
                HCState& s2 = HC();
                if (s2.paraDiff != val) {
                    s2.paraDiff = val;
                    s2.draftTopic.clear();
                    s2.draftText.clear();
                    s2.paraScrollY = 0.f;
                }
            });
        }
        titleMaxW = std::max(40.f, segX - 8.f - ix);
    } else {
        std::string chip = (st.draftLang == "hi" ? "HI" : "EN") + std::string("  |  ");
        if (st.paraPopup == 1) chip += "CUSTOM";
        else chip += "AR (" + std::to_string(ArTypingBank::countFor(st.draftLang)) + ")";
        const float chipH = 22.f;
        const float chipW = std::max(56.f, ui::textW(U, chip, ui::SEMI, 10.f) + 18.f);
        const float chipX = mx0 + mw - pad - chipW;
        const float chipY = hdrY + (hdrH - chipH) * 0.5f;
        ui::box(U, chipX, chipY, chipW, chipH, 11.f, 1.f, ui::CYAN, ui::rgb(0x131B2E));
        ui::drawCentered(U, chip, SDL_FRect{chipX, chipY, chipW, chipH}, ui::SEMI, 10.f, ui::CYAN);
        titleMaxW = std::max(40.f, chipX - 8.f - ix);
    }
    ui::drawText(U, ui::clipToW(U, title, ui::BOLD, 13.5f, titleMaxW), ix,
                 hdrY + (hdrH - ui::fh(U, ui::BOLD, 13.5f)) * 0.5f, ui::BOLD, 13.5f, ui::GOLD);

    const float hdrBot = my0 + hdrH;
    ui::hGrad(U, ix, hdrBot, iw, 1.f, ui::rgb(0x6C98E0, 90), ui::rgb(0x6C98E0, 10));

    // ---- Bottom action bar: compact Cancel (left) and Select (right) ----
    const float by = my0 + mh - bottomPad - bh;
    const float bw2 = std::clamp(iw * 0.30f, 104.f, 136.f);
    SDL_FRect cb{ix, by, bw2, bh};
    bool ch = ui::ptIn(cb, U.mx, U.my);
    ui::box(U, cb.x, cb.y, cb.w, cb.h, 10.f, 1.2f,
            ch ? ui::CYAN : ui::rgb(0x6E9AE0), ch ? ui::rgb(0x202B44) : ui::rgb(0x151D30));
    {
        const float ctw = ui::textW(U, "Cancel", ui::SEMI, 11.5f);
        const float cisz = 12.f, cgap = 7.f, ctot = ctw + cgap + cisz;
        const float csx = cb.x + (cb.w - ctot) * 0.5f;
        const float cty = cb.y + (cb.h - ui::fh(U, ui::SEMI, 11.5f)) * 0.5f;
        ui::icon(U, Gfx::IC_X, csx + cisz * 0.5f, cb.y + cb.h * 0.5f, cisz, ui::rgb(0xF05252), 1.f, 2.2f);
        ui::drawText(U, "Cancel", csx + cisz + cgap, cty, ui::SEMI, 11.5f, ui::WHITE);
    }
    ui::addHit(U, cb, [] { closeParaPopup(); });

    SDL_FRect sb{ix + iw - bw2, by, bw2, bh};
    const bool canSelect = paraPopupHasSelection(st);
    bool sh = canSelect && ui::ptIn(sb, U.mx, U.my);
    float sa = ui::animTo(U, "para.selHov", sh ? 1.f : 0.f, 14.f);
    ui::Color selBg;
    if (!canSelect) selBg = ui::rgb(0x34405C);
    else if (liveMode) selBg = ui::lerpC(ui::rgb(0xE5AB2E), ui::rgb(0xF3BE4B), sa);
    else selBg = ui::lerpC(ui::rgb(0x2E76E8), ui::rgb(0x3E8AF5), sa);
    ui::fillRRect(U, sb.x, sb.y, sb.w, sb.h, 10.f, selBg);
    ui::Color selInk = !canSelect ? ui::rgb(0x9BADC7)
                                  : (liveMode ? ui::rgb(0x1A1304) : ui::PUREW);
    ui::labelIcon(U, sb, "Select", ui::BOLD, 12.f, selInk,
                  Gfx::IC_CHECK, 13.f, true, canSelect ? 2.f * sa : 0.f);
    ui::addHit(U, sb, [] { commitParaPopup(); });

    // ---- Scrollable content ----
    const float topY = my0 + contentTopOff, botY = by - barGap;
    SDL_FRect vp{ix, topY, iw, std::max(40.f, botY - topY)};
    st.paraVpH = vp.h;
    st.paraScrollY = std::clamp(st.paraScrollY, 0.f, std::max(0.f, st.paraContentH - vp.h));
    ui::clipRect(U, vp);
    U.hasClip = true;
    U.hitClip = vp;
    const float origin = vp.y - st.paraScrollY;
    float y = origin + 4.f + innerRise;
    const float cw = vp.w;

    if (st.paraPopup == 1) {
        // Paste / type custom paragraph (grows to fill the config-page-sized popup on tablet/desktop)
        const float boxH = matchConfigCard ? std::max(kPasteBoxH, vp.h - 52.f) : kPasteBoxH;
        bool foc = (st.focus == FOC_PASSAGE);
        float fa = ui::animTo(U, "para.popupFocus", foc ? 1.f : 0.f, 12.f);
        if (fa > 0.01f) ui::shadow(U, vp.x, y, cw, boxH, 12.f, 0.f, 10.f, accent, 0.30f * fa);
        ui::fillRRect(U, vp.x, y, cw, boxH, 12.f, ui::rgb(0x0C111E));
        ui::strokeRRect(U, vp.x, y, cw, boxH, 12.f, 1.2f, ui::lerpC(ui::rgb(0x41527A), accent, fa));
        ui::addHit(U, SDL_FRect{vp.x, y, cw, boxH}, [] { setFocus(HC(), FOC_PASSAGE); });
        SDL_FRect textClip = ui::sect(SDL_FRect{vp.x + 6.f, y + 6.f, cw - 12.f, boxH - 12.f}, vp);
        ui::clipRect(U, textClip);
        if (st.draftText.empty()) {
            const char* ph = st.draftLang == "hi" ? "Paste or type Hindi text (Mangal InScript)..."
                                                   : "Paste your text here...";
            ui::drawText(U, ui::clipToW(U, ph, ui::REG, 12.5f, cw - 28.f),
                         vp.x + 14.f, y + 12.f, ui::REG, 12.5f, ui::rgb(0x7C8B9F));
        } else {
            WrapCache& wc = st.wrap[2];
            const float wrapW = cw - 30.f;
            if (wc.cachedText != st.draftText) {
                wc.cachedText = st.draftText;
                wc.cachedWords = ui::countWords(st.draftText);
                wc.h = 0;
            }
            if (wc.h == 0 || wc.cachedLang != st.draftLang || std::fabs(wc.w - wrapW) > 0.5f || std::fabs(wc.sc - U.sc) > 0.001f) {
                wc.lines = ui::wrapLines(U, st.draftText, ui::REG, 12.5f, wrapW);
                wc.h = 1; wc.cachedLang = st.draftLang; wc.w = wrapW; wc.sc = U.sc;
            }
            const auto& lines = wc.lines;
            const float lineH = 18.f;
            float sOff = std::max(0.f, (float)lines.size() * lineH - (boxH - 18.f));
            size_t first = (size_t)std::max(0.f, std::floor((sOff - 12.f) / lineH));
            for (size_t i = first; i < lines.size(); ++i) {
                float ly = y + 10.f - sOff + (float)i * lineH;
                if (ly > y + boxH) break;
                if (ly + lineH >= y) ui::drawText(U, lines[i], vp.x + 14.f, ly, ui::REG, 12.5f, ui::WHITE);
            }
            if (foc && ((SDL_GetTicks() / 530) & 1) == 0 && !lines.empty()) {
                float cxCur = vp.x + 14.f + ui::textW(U, lines.back(), ui::REG, 12.5f) + 1.f;
                float cyCur = y + 10.f - sOff + (float)(lines.size() - 1) * lineH + 1.f;
                ui::fillRRect(U, cxCur, cyCur, 1.8f, 16.f, 0.9f, accent);
            }
        }
        ui::clipRect(U, vp);
        y += boxH + 10.f;
        int words = cachedWordCount(st.wrap[2], st.draftText);
        std::string wStr = "Words: " + std::to_string(words);
        float wbw = std::max(92.f, ui::textW(U, wStr, ui::SEMI, 11.5f) + 32.f);
        ui::fillRRect(U, vp.x, y, wbw, 30.f, 15.f, ui::rgb(0x151D30));
        ui::strokeRRect(U, vp.x, y, wbw, 30.f, 15.f, 1.f, words > 0 ? ui::rgb(0x4A7BC9) : ui::rgb(0x41527A));
        ui::icon(U, Gfx::IC_TEXT, vp.x + 15.f, y + 15.f, 14.5f, words > 0 ? ui::CYAN : ui::rgb(0x8B9BB2), 1.f, 2.2f);
        ui::drawText(U, wStr, vp.x + 28.f, y + (30.f - ui::fh(U, ui::SEMI, 11.5f)) * 0.5f,
                     ui::SEMI, 11.5f, words > 0 ? ui::rgb(0xCFE3FF) : ui::rgb(0xA1B4CF));
        SDL_FRect pb{vp.x + cw - 104.f, y - 1.f, 104.f, 32.f};
        bool ph = ui::ptIn(pb, U.mx, U.my) && ui::ptIn(vp, U.mx, U.my);
        float pa = ui::animTo(U, "para.popPaste", ph ? 1.f : 0.f, 14.f);
        if (words == 0) {
            ui::fillRRect(U, pb.x, pb.y, pb.w, pb.h, 10.f, ui::lerpC(ui::rgb(0x2763C4), ui::rgb(0x2F73E0), pa));
            ui::labelIcon(U, pb, "Paste", ui::BOLD, 11.5f, ui::PUREW, Gfx::IC_CLIPBOARD, 14.f, false);
            ui::addHit(U, pb, [] {
                if (char* cl = SDL_GetClipboardText()) {
                    std::string txt(cl);
                    SDL_free(cl);
                    if (!txt.empty()) {
                        HC().draftText.clear();
                        if (!appendPassageCapped(HC().draftText, txt)) pushToast("Passage truncated to 64 KB limit");
                        setFocus(HC(), FOC_PASSAGE);
                    }
                }
            });
        } else {
            ui::fillRRect(U, pb.x, pb.y, pb.w, pb.h, 10.f, ui::lerpC(ui::rgb(0x8F212A), ui::rgb(0xB12A35), pa));
            ui::labelIcon(U, pb, "Clear All", ui::BOLD, 11.5f, ui::PUREW, Gfx::IC_X, 13.f, false);
            ui::addHit(U, pb, [] { HC().draftText.clear(); setFocus(HC(), FOC_PASSAGE); });
        }
        y += 40.f;
    } else if (st.paraPopup == 2) {
        // Library passages (Standard / Advanced selector is in the header row)
        const auto& list = ParagraphBank::listFor(st.draftLang, st.paraDiff);
        if (list.empty()) {
            ui::drawCentered(U, "No passages available", SDL_FRect{vp.x, y, cw, 60.f},
                             ui::MED, 13.f, ui::GREY);
            y += 64.f;
        } else {
            const int cols = (cw >= 500.f) ? 2 : 1;
            const float cardGap = 8.f, ch = 80.f;
            const float cardW = (cols == 2) ? (cw - cardGap) * 0.5f : cw;
            for (int idx = 0; idx < (int)list.size(); ++idx) {
                const auto& item = list[(size_t)idx];
                const int col = idx % cols, row = idx / cols;
                const float cx0 = vp.x + (float)col * (cardW + cardGap);
                const float cy0 = y + (float)row * (ch + cardGap);
                if (cy0 + ch < vp.y - 4.f || cy0 > vp.y + vp.h + 4.f) continue;
                bool sel = (st.draftTopic == item.topic);
                ui::box(U, cx0, cy0, cardW, ch, 12.f, sel ? 1.5f : 1.f,
                        sel ? ui::CYAN : ui::rgb(0x4E7CC7, 110),
                        sel ? ui::rgb(0x314778, 225) : ui::rgb(0x172036, 220));
                const float textMaxW = cardW - (sel ? 48.f : 24.f);
                ui::drawText(U, ui::clipToW(U, item.topic, ui::BOLD, 13.5f, textMaxW),
                             cx0 + 12.f, cy0 + 10.f, ui::BOLD, 13.5f, sel ? ui::GOLD : ui::WHITE);
                ui::drawText(U, ui::clipToW(U, item.preview, ui::REG, 11.5f, textMaxW),
                             cx0 + 12.f, cy0 + 31.f, ui::REG, 11.5f, ui::GREY);
                const std::string meta = std::to_string(item.words) + " words  |  " +
                                         std::to_string(item.keystrokes) + " keys";
                ui::drawText(U, ui::clipToW(U, meta, ui::MED, 11.f, cardW - 24.f),
                             cx0 + 12.f, cy0 + 53.f, ui::MED, 11.f, ui::CYAN);
                if (sel) ui::icon(U, Gfx::IC_CHECK, cx0 + cardW - 20.f, cy0 + ch * 0.5f, 17.f,
                                  ui::CYAN, 1.f, 2.6f);
                std::string topic = item.topic, txt = item.text;
                ui::addHit(U, SDL_FRect{cx0, cy0, cardW, ch}, [topic, txt] {
                    HC().draftTopic = topic;
                    HC().draftText = txt;
                });
            }
            const int rows = ((int)list.size() + cols - 1) / cols;
            y += (float)rows * ch + (float)(rows - 1) * cardGap;
        }
    } else {
        // AR Typing white passage list (E / M / H badges)
        const auto& arSt = ArTypingBank::state();
        const auto& arList = ArTypingBank::listFor(st.draftLang);
        const float rowH = 38.f;
        const float listH = std::max(160.f, (float)arList.size() * (rowH + 2.f) + 12.f);
        SDL_FRect arBox{vp.x, y, cw, listH};
        ui::fillRRect(U, arBox.x, arBox.y, arBox.w, arBox.h, 10.f, ui::PUREW);
        const float rowX = arBox.x + 5.f, rowW = arBox.w - 18.f;
        const float visTop = std::max(arBox.y, vp.y);
        if (arSt.loading && arList.empty()) {
            ui::drawCentered(U, "Syncing AR Passages...", SDL_FRect{arBox.x, visTop + 24.f, arBox.w, 22.f},
                             ui::BOLD, 12.f, ui::rgb(0x1E3A8A));
            ui::drawCentered(U, "Loading from Firebase", SDL_FRect{arBox.x, visTop + 48.f, arBox.w, 18.f},
                             ui::REG, 10.5f, ui::rgb(0x64748B));
        } else if (arSt.hasError && (arSt.isNetworkError || arList.empty())) {
            ui::drawCentered(U, arSt.isNetworkError ? "No Internet Connection" : "Unable to Load AR Passages",
                             SDL_FRect{arBox.x, visTop + 24.f, arBox.w, 22.f}, ui::BOLD, 13.f, ui::rgb(0xB91C1C));
            std::string subMsg = arSt.isNetworkError
                ? "Connect to the internet to load AR Typing passages."
                : (arSt.errorMessage.empty() ? "Check internet connection and retry." : arSt.errorMessage);
            ui::drawCentered(U, ui::clipToW(U, subMsg, ui::REG, 10.5f, arBox.w - 28.f),
                             SDL_FRect{arBox.x + 12.f, visTop + 50.f, arBox.w - 24.f, 20.f},
                             ui::REG, 10.5f, ui::rgb(0x64748B));
            SDL_FRect rty{arBox.x + (arBox.w - 110.f) * 0.5f, visTop + 82.f, 110.f, 32.f};
            ui::box(U, rty.x, rty.y, rty.w, rty.h, 8.f, 1.f, ui::rgb(0x1A5276), ui::rgb(0x1A5276));
            ui::drawCentered(U, "Retry", rty, ui::BOLD, 11.5f, ui::PUREW);
            ui::addHit(U, rty, [] { ArTypingBank::refreshIfNeeded(true); });
        } else if (arList.empty()) {
            ui::drawCentered(U, "No AR passages available", SDL_FRect{arBox.x, visTop + 28.f, arBox.w, 22.f},
                             ui::BOLD, 11.5f, ui::rgb(0x475569));
        } else {
            const float titleSz = 12.f, titleH = ui::fh(U, ui::SEMI, titleSz);
            float ry = arBox.y + 6.f;
            for (const auto& item : arList) {
                if (ry + rowH < vp.y - 4.f || ry > vp.y + vp.h + 4.f) { ry += rowH + 2.f; continue; }
                bool sel = (st.draftTopic == item.title);
                SDL_FRect rRow{rowX, ry, rowW, rowH};
                bool hov = ui::ptIn(rRow, U.mx, U.my);
                if (sel) {
                    ui::fillRRect(U, rRow.x, rRow.y, rRow.w, rRow.h, 6.f, ui::rgb(0xE3F0FF));
                    ui::strokeRRect(U, rRow.x, rRow.y, rRow.w, rRow.h, 6.f, 1.2f, ui::rgb(0x2E76E8));
                } else if (hov) {
                    ui::fillRRect(U, rRow.x, rRow.y, rRow.w, rRow.h, 6.f, ui::rgb(0xF6F8FA));
                }
                std::string code = item.difficultyCode.empty() ? "M" : item.difficultyCode;
                ui::Color bFg = ui::rgb(0xC94A4A), bBg = ui::rgb(0xFFF5F5), bRim = ui::rgb(0xDC6B6B);
                if (code == "E")      { bFg = ui::rgb(0x2E8B57); bBg = ui::rgb(0xF4FBF7); bRim = ui::rgb(0x56B67F); }
                else if (code == "M") { bFg = ui::rgb(0xC98212); bBg = ui::rgb(0xFFFDF5); bRim = ui::rgb(0xE5A93C); }
                const float bw = 24.f, bh = 18.5f, bGap = 8.f;
                const float titleX = rRow.x + 10.f;
                const float titleMaxW = std::max(40.f, (rRow.x + rRow.w - 8.f) - titleX - bGap - bw);
                std::string titleTxt = ui::clipToW(U, item.title, ui::SEMI, titleSz, titleMaxW);
                float actualTW = ui::textW(U, titleTxt, ui::SEMI, titleSz);
                ui::drawText(U, titleTxt, titleX, ry + (rowH - titleH) * 0.5f, ui::SEMI, titleSz, ui::rgb(0x1E293B));
                SDL_FRect bRect{titleX + actualTW + bGap, ry + (rowH - bh) * 0.5f, bw, bh};
                ui::box(U, bRect.x, bRect.y, bRect.w, bRect.h, 5.5f, 1.1f, bRim, bBg);
                ui::drawCentered(U, code, bRect, ui::SEMI, 10.2f, bFg);
                if (sel) ui::icon(U, Gfx::IC_CHECK, rRow.x + rRow.w - 10.f, ry + rowH * 0.5f, 12.f,
                                  ui::rgb(0x1D4ED8), 1.f, 2.6f);
                std::string title = item.title, txt = item.text;
                ui::addHit(U, rRow, [title, txt] {
                    HC().draftTopic = title;
                    HC().draftText = txt;
                });
                ry += rowH + 2.f;
            }
        }
        ui::strokeRRect(U, arBox.x, arBox.y, arBox.w, arBox.h, 10.f, 1.1f, ui::rgb(0xD8E0E8));
        y += listH + 6.f;
    }
    st.paraContentH = std::max(0.f, y - origin);
    U.hasClip = false;
    U.amul = 1.f;
    SDL_SetRenderClipRect(U.ren, nullptr);

    if (st.paraContentH > vp.h + 1.f) {
        float sbX = vp.x + vp.w - 4.f;
        float trackH = vp.h - 8.f, th = std::max(28.f, trackH * vp.h / st.paraContentH);
        float prog = st.paraScrollY / std::max(1.f, st.paraContentH - vp.h);
        ui::fillRRect(U, sbX, vp.y + 4.f, 3.f, trackH, 1.5f, ui::rgb(0x94A3B8, 70));
        ui::fillRRect(U, sbX, vp.y + 4.f + (trackH - th) * prog, 3.f, th, 1.5f, ui::rgb(0x94A3B8, 180));
    }

    if (st.toastT > 0.f && !st.toast.empty()) {
        float ta = std::min(1.f, st.toastT * 2.5f);
        std::string msg = ui::clipToW(U, st.toast, ui::SEMI, 11.5f, iw - 40.f);
        float tw = ui::textW(U, msg, ui::SEMI, 11.5f) + 32.f;
        float tx = mx0 + (mw - tw) * 0.5f, ty = by - 40.f;
        ui::Color tc = st.toastIsError ? ui::RED : ui::GOLD;
        ui::box(U, tx, ty, tw, 30.f, 15.f, 1.f, tc, st.toastIsError ? ui::rgb(0x2A1016) : ui::rgb(0x131B2E), ta);
        ui::drawCentered(U, msg, SDL_FRect{tx, ty, tw, 30.f}, ui::SEMI, 11.5f, ui::PUREW, ta);
    }
}

}  // namespace

bool stepAndDraw(SDL_Renderer* ren, float dt, int areaW, int areaH, bool embeddedInHub) {
    HCState& st = HC();
    if (!st.open || !ren) return false;
    if (!std::isfinite(dt) || dt < 0.f) dt = 0.016f;
    st.ui.ren = ren;
    st.ui.pxW = std::max(64, areaW); st.ui.pxH = std::max(64, areaH);
    st.cfgPxW = st.ui.pxW; st.cfgPxH = st.ui.pxH;
    const bool tabletNoScroll = isTabletNoScrollLayout(st, st.ui.pxW, st.ui.pxH);
    float targetSc = cfgScale(st.ui.pxW, st.ui.pxH, st.ui.win, tabletNoScroll);
    if (std::fabs(targetSc - st.ui.sc) > 0.001f) { st.ui.sc = targetSc; ui::releaseAssets(st.ui); }
    else st.ui.sc = targetSc;
    st.ui.W = (float)st.ui.pxW / st.ui.sc; st.ui.H = (float)st.ui.pxH / st.ui.sc;
    ++st.ui.frame;
    if (st.toastT > 0.f) st.toastT = std::max(0.f, st.toastT - dt);
    st.ui.hits.clear();
    st.ui.hasClip = false;

    const float W = st.ui.W, H = st.ui.H;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    ui::Ctx& U = st.ui;
    U.dt = std::clamp(dt, 0.001f, 0.05f);
    U.tAnim += U.dt;
    U.amul = 1.f;
    st.openT += U.dt;
    TestSettings& S = st.draft.settings;

    if (!embeddedInHub) ui::fillGrad(U, 0, 0, W, H, ui::BG1, ui::BG0);

    const bool liveMode = (S.roomMode == "live");
    if (!liveMode) { S.secondSessionEnabled = false; st.cur = 0; }
    if (st.cur == 1 && !S.secondSessionEnabled) st.cur = 0;
    const int cur = st.cur;
    SessRef R = sref(cur);

    const ui::Color accent  = liveMode ? ui::GOLD : ui::CYAN;
    const ui::Color accentA = liveMode ? ui::rgb(0xF7C557) : ui::rgb(0x58C5F7);
    const ui::Color accentB = liveMode ? ui::rgb(0xE0A72D) : ui::rgb(0x2E76E8);
    const ui::Color mutedLbl = ui::rgb(0xA2B5D0);
    const ui::Color violet = ui::rgb(0x9977F7);

    // ---- Card shell ----
    const float cw = W - 8.f, cx = 4.f;
    ui::gradRR(U, cx, 2.f, cw, H - 4.f, 18.f, ui::rgb(0x1B2640), ui::rgb(0x111829));
    ui::strokeRRect(U, cx, 2.f, cw, H - 4.f, 18.f, 1.2f, ui::rgb(0x4B78C0, 135));

    // ---- Header: test name (+ session tabs for Live Test, stacked cleanly on narrow widths) ----
    const bool stackHeader = (!tabletNoScroll && liveMode && (W - 40.f) < 470.f);
    const float hdrH = tabletNoScroll ? 62.f : (stackHeader ? 128.f : 72.f);
    {
        ui::clipRect(U, SDL_FRect{cx, 2.f, cw, hdrH});
        ui::fillRRect(U, cx, 2.f, cw, H - 4.f, 18.f, ui::withAlpha(accent, 15));
        SDL_SetRenderClipRect(ren, nullptr);
        ui::hGrad(U, cx + 1.f, hdrH + 1.f, cw - 2.f, 1.f, ui::rgb(0x6C98E0, 95), ui::rgb(0x6C98E0, 25));
        ui::hGrad(U, cx + 18.f, hdrH, cw * 0.35f, 2.f, ui::withAlpha(accent, 200), ui::withAlpha(accent, 0));

        const float fx = cx + 16.f, fw = cw - 32.f;
        const float cardH = tabletNoScroll ? 44.f : 50.f;
        const float sessNeedW = liveMode ? (S.secondSessionEnabled ? 76.f + 36.f + 6.f + 82.f + 6.f + 36.f + 14.f : 76.f + 36.f + 6.f + 36.f + 14.f) : 0.f;
        const float sessW = stackHeader ? fw : sessNeedW;
        const float nameW = stackHeader ? fw : (fw - (liveMode ? sessW + 10.f : 0.f));
        const float lblY = tabletNoScroll ? 7.f : 13.f;
        const float inY = tabletNoScroll ? 23.f : 30.f;
        const float inH = tabletNoScroll ? 33.f : 36.f;

        ui::icon(U, Gfx::IC_PENCIL, fx + 8.f, lblY + 7.f, 15.f, accent, 1.f, 2.1f);
        ui::drawText(U, "TEST NAME", fx + 23.f, lblY, ui::BOLD, 11.2f, mutedLbl);
        {
            std::string cs = std::to_string((int)utf8Count(S.testName)) + "/" + std::to_string((int)kNameMaxCp);
            ui::drawText(U, cs, fx + nameW - ui::textW(U, cs, ui::MED, 10.8f), lblY, ui::MED, 10.8f, ui::rgb(0x7F93B4));
        }
        SDL_FRect in{fx, inY, nameW, inH};
        bool foc = (st.focus == FOC_NAME);
        float fa = ui::animTo(U, "name.focus", foc ? 1.f : 0.f, 12.f);
        if (fa > 0.01f) ui::shadow(U, in.x, in.y, in.w, in.h, 11.f, 0.f, 10.f, accent, 0.30f * fa);
        ui::fillRRect(U, in.x, in.y, in.w, in.h, 11.f, ui::rgb(0x0C111E));
        ui::strokeRRect(U, in.x, in.y, in.w, in.h, 11.f, 1.2f, ui::lerpC(ui::rgb(0x41527A), accent, fa));
        float tx = in.x + 14.f;
        const float ty = in.y + (in.h - ui::fh(U, ui::BOLD, 16.f)) * 0.5f;
        if (S.testName.empty()) ui::drawText(U, "Give your test a name", tx, ty, ui::REG, 13.f, ui::rgb(0x6F809D));
        else tx += ui::drawText(U, ui::clipToW(U, S.testName, ui::BOLD, 14.f, in.w - 32.f), tx, ty, ui::BOLD, 14.f, ui::PUREW);
        if (foc && ((SDL_GetTicks() / 530) & 1) == 0) ui::fillRRect(U, std::min(in.x + in.w - 8.f, tx + 2.f), in.y + 8.f, 1.8f, in.h - 16.f, 0.9f, accent);
        ui::addHit(U, in, [] { setFocus(HC(), FOC_NAME); });

        if (liveMode) {
            const float sx0 = stackHeader ? fx : (fx + fw - sessW);
            const float cardY = stackHeader ? 72.f : (tabletNoScroll ? (hdrH - cardH) * 0.5f : 12.f);
            ui::fillRRect(U, sx0, cardY, sessW, cardH, 13.f, ui::rgb(0x141C30));
            ui::strokeRRect(U, sx0, cardY, sessW, cardH, 13.f, 1.f, ui::withAlpha(accent, 110));
            ui::drawText(U, "SESSION", sx0 + 14.f, cardY + (cardH - ui::fh(U, ui::BOLD, 11.f)) * 0.5f, ui::BOLD, 11.f, mutedLbl);
            const float bh = tabletNoScroll ? 32.f : 36.f;
            const float by = cardY + (cardH - bh) * 0.5f;
            float x = sx0 + 76.f;
            const float brW = 82.f;
            const float tabW = bh;
            auto sq = [&](const std::string& label, bool active, ui::Color a, ui::Color b, std::function<void()> fn) {
                SDL_FRect r{x, by, tabW, bh};
                bool hov = ui::ptIn(r, U.mx, U.my);
                float aa = ui::animTo(U, "tab" + label, active ? 1.f : 0.f, 14.f, active ? 1.f : 0.f);
                float ha = ui::animTo(U, "tabh" + label, hov ? 1.f : 0.f, 14.f);
                ui::fillRRect(U, r.x, r.y, r.w, r.h, 10.f, ui::lerpC(ui::rgb(0x131B2E), ui::rgb(0x1E2944), ha));
                if (aa > 0.02f) ui::gradRR(U, r.x, r.y, r.w, r.h, 10.f, ui::withAlpha(a, (int)(255 * aa)), ui::withAlpha(b, (int)(255 * aa)));
                ui::strokeRRect(U, r.x, r.y, r.w, r.h, 10.f, 1.1f, ui::lerpC(ui::rgb(0x41527A, 170), a, std::max(aa, ha * 0.5f)));
                bool darkInk = active && (a.r + a.g > 380);
                ui::drawCentered(U, label, r, ui::BOLD, 12.f, darkInk ? ui::rgb(0x1A1304) : (active ? ui::PUREW : ui::rgb(0xB5C7E0)));
                ui::addHit(U, r, std::move(fn));
                return r;
            };
            sq("1", cur == 0, accentA, accentB, [] { HC().cur = 0; setFocus(HC(), FOC_NONE); });
            x += tabW + 6.f;
            if (!S.secondSessionEnabled) {
                SDL_FRect pr{x, by, tabW, bh};
                bool hov = ui::ptIn(pr, U.mx, U.my);
                float ha = ui::animTo(U, "tab.plus", hov ? 1.f : 0.f, 14.f);
                ui::fillRRect(U, pr.x, pr.y, pr.w, pr.h, 10.f, ui::lerpC(ui::rgb(0x131B2E), ui::rgb(0x2A2150), ha));
                ui::strokeRRect(U, pr.x, pr.y, pr.w, pr.h, 10.f, 1.2f, ui::lerpC(ui::rgb(0x41527A, 200), violet, ha));
                ui::icon(U, Gfx::IC_PLUS, pr.x + bh * 0.5f, pr.y + bh * 0.5f, 15.f, ui::lerpC(ui::rgb(0xB5C7E0), violet, ha), 1.f, 2.6f);
                ui::addHit(U, pr, [] {
                    HCState& s2 = HC();
                    s2.draft.settings.secondSessionEnabled = true;
                    s2.cur = 1;
                    setFocus(s2, FOC_NONE);
                });
            } else {
                // break-time dropdown between session 1 and session 2
                SDL_FRect br{x, by, brW, bh};
                bool hov = ui::ptIn(br, U.mx, U.my);
                float ha = ui::animTo(U, "tab.brk", hov ? 1.f : 0.f, 14.f);
                ui::fillRRect(U, br.x, br.y, br.w, br.h, 10.f, ui::lerpC(ui::rgb(0x1C1838), ui::rgb(0x2A2150), ha));
                ui::strokeRRect(U, br.x, br.y, br.w, br.h, 10.f, 1.1f, ui::withAlpha(violet, 150));
                ui::icon(U, Gfx::IC_CLOCK, br.x + 14.f, br.y + bh * 0.5f, 12.f, ui::rgb(0xC7B8FF), 1.f, 2.1f);
                std::string bt = S.breakSec < 60 ? std::to_string(S.breakSec) + "s" : std::to_string(S.breakSec / 60) + "m";
                ui::drawText(U, bt, br.x + 26.f, br.y + (bh - ui::fh(U, ui::BOLD, 11.f)) * 0.5f, ui::BOLD, 11.f, ui::rgb(0xE0D6FF));
                chevronDown(U, br.x + br.w - 12.f, br.y + bh * 0.5f, 9.f, ui::rgb(0xC7B8FF));
                ui::addHit(U, br, [br] { HC().drop = 2; HC().dropT = 0.f; HC().dropAnchor = br; });
                x += br.w + 6.f;
                SDL_FRect t2 = sq("2", cur == 1, ui::rgb(0xB59CFF), ui::rgb(0x6A4CE0), [] { HC().cur = 1; setFocus(HC(), FOC_NONE); });
                if (cur == 1) {   // "x" badge on the corner removes Session 2 (40x40 touch target)
                    float xcx = t2.x + t2.w - 2.f, xcy = t2.y + 2.f;
                    ui::fillRRect(U, xcx - 9.f, xcy - 9.f, 18.f, 18.f, 9.f, ui::rgb(0xB12A35));
                    ui::icon(U, Gfx::IC_X, xcx, xcy, 10.f, ui::PUREW, 1.f, 3.f);
                    ui::addHit(U, SDL_FRect{xcx - 20.f, xcy - 20.f, 40.f, 40.f}, [] { HC().draft.settings.secondSessionEnabled = false; HC().cur = 0; });
                }
            }
        }
    }

    const float footH = tabletNoScroll ? 60.f : 76.f;
    SDL_FRect vp{cx + 1.5f, hdrH + 3.f, cw - 3.f, std::max(80.f, H - hdrH - footH - 4.f)};
    st.vpH = vp.h;
    if (tabletNoScroll) st.scrollY = 0.f;
    else st.scrollY = std::clamp(st.scrollY, 0.f, std::max(0.f, st.contentH - vp.h));
    ui::clipRect(U, vp);
    U.hasClip = true;
    U.hitClip = vp;
    const float origin = vp.y - st.scrollY;

    // ---------------- helpers ----------------
    auto cardBg = [&](float x, float y, float w, float h, ui::Color tint) {
        ui::gradRR(U, x, y, w, h, 14.f, ui::rgb(0x1A2440), ui::rgb(0x121A2E));
        ui::strokeRRect(U, x, y, w, h, 14.f, 1.f, ui::rgb(0x3B4C74, 150));
        ui::hGrad(U, x + 14.f, y + 1.f, w - 28.f, 1.2f, ui::withAlpha(tint, 120), ui::withAlpha(tint, 0));
        ui::fillRRect(U, x + 1.f, y + 14.f, 3.f, 18.f, 1.5f, ui::withAlpha(tint, 210));
    };
    auto sectionLabel = [&](float x, float y, int icon, ui::Color tint, const std::string& txt) {
        ui::icon(U, icon, x + 8.f, y + 8.f, 17.f, tint, 1.f, 2.1f);
        ui::drawText(U, txt, x + 24.f, y + 1.f, ui::BOLD, 11.2f, mutedLbl);
    };
    const std::string sessTag = S.secondSessionEnabled ? "  -  SESSION " + std::to_string(cur + 1) : "";
    auto segmented3 = [&](const std::string& key, float x, float y, float w, const char* a, const char* b, const char* c, int active,
                          std::function<void()> fa, std::function<void()> fb, std::function<void()> fc) {
        SDL_FRect r{x, y, w, 36.f};
        ui::fillRRect(U, r.x, r.y, r.w, r.h, 11.f, ui::rgb(0x0F1525));
        ui::strokeRRect(U, r.x, r.y, r.w, r.h, 11.f, 1.f, ui::rgb(0x41527A, 175));
        float pos = ui::animTo(U, key, (float)active, 14.f, (float)active);
        float segW = (r.w - 6.f) / 3.f;
        float px = r.x + 3.f + pos * segW;
        ui::fillRRect(U, px, r.y + 3.f, segW, r.h - 6.f, 8.f, ui::lerpC(ui::rgb(0x25304B), accent, 0.34f));
        ui::strokeRRect(U, px, r.y + 3.f, segW, r.h - 6.f, 8.f, 1.f, ui::withAlpha(accent, 120));
        const char* names[3] = {a, b, c};
        for (int i = 0; i < 3; ++i) {
            float t = std::clamp(1.f - std::fabs(pos - (float)i), 0.f, 1.f);
            SDL_FRect cell{r.x + 3.f + i * segW, r.y + 3.f, segW, r.h - 6.f};
            ui::Wt wt = t > 0.5f ? ui::BOLD : ui::MED;
            ui::Color tc = ui::lerpC(ui::rgb(0xB5C7E0), ui::PUREW, t);
            const float fs = (cell.w < 105.f) ? 10.2f : 11.2f, isz = 14.f, ig = 5.f;
            const bool isAr = (i == 2);
            const float iw = isAr ? 16.f : isz;
            float maxLblW = std::max(16.f, cell.w - iw - ig - 10.f);
            std::string lbl = ui::clipToW(U, names[i], wt, fs, maxLblW);
            float tw = ui::textW(U, lbl, wt, fs);
            float sx = cell.x + std::max(4.f, (cell.w - (iw + ig + tw)) * 0.5f);
            float cy = cell.y + cell.h * 0.5f;
            if (!isAr) {
                ui::icon(U, i == 0 ? Gfx::IC_CLIPBOARD : Gfx::IC_TEXT, sx + isz * 0.5f, cy, isz, tc, 1.f, 2.2f);
            } else {
                SDL_FRect br{sx, cy - 9.5f, 19.f, 19.f};
                ui::fillRRect(U, br.x, br.y, br.w, br.h, 4.8f, ui::rgb(0x18181B, 235));
                ui::strokeRRect(U, br.x, br.y, br.w, br.h, 4.8f, 1.f, ui::withAlpha(tc, t > 0.5f ? 190 : 110));
                const float afs = 9.5f;
                float atw = ui::textW(U, "AR", ui::BOLD, afs);
                ui::drawText(U, "AR", br.x + (br.w - atw) * 0.5f,
                             br.y + (br.h - ui::fh(U, ui::BOLD, afs)) * 0.5f, ui::BOLD, afs, ui::PUREW);
            }
            ui::drawText(U, lbl, sx + iw + ig, cell.y + (cell.h - ui::fh(U, wt, fs)) * 0.5f, wt, fs, tc);
            ui::addHit(U, cell, i == 0 ? fa : (i == 1 ? fb : fc));
        }
    };
    auto segmented = [&](const std::string& key, float x, float y, float w, const char* a, const char* b, int active,
                         std::function<void()> fa, std::function<void()> fb) {
        SDL_FRect r{x, y, w, 36.f};
        ui::fillRRect(U, r.x, r.y, r.w, r.h, 11.f, ui::rgb(0x0F1525));
        ui::strokeRRect(U, r.x, r.y, r.w, r.h, 11.f, 1.f, ui::rgb(0x41527A, 175));
        float pos = ui::animTo(U, key, (float)active, 14.f, (float)active);
        float segW = (r.w - 6.f) * 0.5f;
        float px = r.x + 3.f + pos * segW;
        ui::fillRRect(U, px, r.y + 3.f, segW, r.h - 6.f, 8.f, ui::lerpC(ui::rgb(0x25304B), accent, 0.34f));
        ui::strokeRRect(U, px, r.y + 3.f, segW, r.h - 6.f, 8.f, 1.f, ui::withAlpha(accent, 120));
        const char* names[2] = {a, b};
        for (int i = 0; i < 2; ++i) {
            float t = std::clamp(1.f - std::fabs(pos - (float)i), 0.f, 1.f);
            SDL_FRect cell{r.x + 3.f + i * segW, r.y + 3.f, segW, r.h - 6.f};
            ui::drawCentered(U, names[i], cell, t > 0.5f ? ui::BOLD : ui::MED, 12.f, ui::lerpC(ui::rgb(0xB5C7E0), ui::PUREW, t));
            ui::addHit(U, cell, i == 0 ? fa : fb);
        }
    };
    auto toggleRow = [&](float x, float yy, float w, float h, int icon, ui::Color tint, const char* title,
                         const char* sub, bool& val) {
        SDL_FRect row{x, yy, w, h};
        bool hov = ui::ptIn(row, U.mx, U.my) && ui::ptIn(vp, U.mx, U.my);
        float ha = ui::animTo(U, std::string("trow") + title, hov ? 1.f : 0.f, 14.f);
        ui::fillRRect(U, x, yy, w, h, 11.f, ui::lerpC(ui::rgb(0x121A2E), ui::rgb(0x1C2743), ha));
        ui::strokeRRect(U, x, yy, w, h, 11.f, 1.f, val ? ui::withAlpha(tint, 110) : ui::rgb(0x41527A, 110));
        const float ts = 28.f, ty = yy + (h - ts) * 0.5f;
        ui::fillRRect(U, x + 8.f, ty, ts, ts, 8.f, ui::withAlpha(tint, 34));
        ui::icon(U, icon, x + 8.f + ts * 0.5f, ty + ts * 0.5f, 16.f, tint, 1.f, 2.2f);
        const float txx = x + 44.f, tmax = w - 44.f - 48.f;
        ui::drawText(U, ui::clipToW(U, title, ui::SEMI, 12.f, tmax), txx, yy + h * 0.5f - 14.5f, ui::SEMI, 12.f, ui::WHITE);
        ui::drawText(U, ui::clipToW(U, sub, ui::REG, 10.4f, tmax), txx, yy + h * 0.5f + 1.5f, ui::REG, 10.4f, ui::rgb(0x98AAC3));
        ui::drawToggleSm(U, dt, x + w - 42.f, yy + (h - 18.f) * 0.5f, val, [] {
            HC().draft.settings.colorWrong = HC().draft.settings.colorCorrect;
            HC().draft.settings.colorWrong2 = HC().draft.settings.colorCorrect2;
        });
    };
    auto stagger = [&](int idx, float y) {
        float e = ui::easeOut((st.openT - 0.05f * (float)idx) / 0.4f);
        U.amul = e;
        return y + (1.f - e) * 12.f;
    };

    const float x = cx + 16.f, w = cw - 32.f;
    int sec = 0;

    if (tabletNoScroll) {
        // ---- Tablet / Desktop single-page 2-column dashboard (zero scrolling needed) ----
        const float topPad = 12.f, botPad = 12.f, colGap = 12.f, rowGap = 12.f;
        const float availH = std::max(300.f, vp.h - topPad - botPad);
        const float leftW = std::floor((w - colGap) * 0.53f);
        const float rightW = (w - colGap) - leftW;
        const float lx0 = x, rx0 = x + leftW + colGap;
        const float topY0 = vp.y + topPad;

        const float ltH = std::clamp(availH * 0.225f, 80.f, 92.f);
        const float paraH = availH - ltH - rowGap;
        const float qualH = std::clamp(availH * 0.23f, 76.f, 92.f);
        const float rulesH = availH - qualH - rowGap;

        // ---- LEFT TOP: LANGUAGE + TIME ----
        {
            float yy = stagger(sec++, topY0);
            cardBg(lx0, yy, leftW, ltH, accent);
            const float padI = 14.f;
            const float lw = (leftW - padI * 2.f - 12.f) * 0.58f;
            const float trx = lx0 + padI + lw + 12.f;
            const float trw = leftW - padI * 2.f - lw - 12.f;
            const float ctrlY = yy + (ltH - 36.f) - 12.f;
            const float lblY0 = ctrlY - 24.f;
            sectionLabel(lx0 + padI, lblY0, Gfx::IC_GLOBE, ui::rgb(0x5B97F7), "LANGUAGE" + sessTag);
            segmented("seg.lang" + std::to_string(cur), lx0 + padI, ctrlY, lw, "English", "Hindi", R.lang == "en" ? 0 : 1,
                      [] { setLanguage("en"); }, [] { setLanguage("hi"); });
            sectionLabel(trx, lblY0, Gfx::IC_TIMER, ui::GOLD, "TIME");
            SDL_FRect db{trx, ctrlY, trw, 36.f};
            bool hov = ui::ptIn(db, U.mx, U.my) && ui::ptIn(vp, U.mx, U.my);
            float ha = ui::animTo(U, "dur.btn", hov ? 1.f : 0.f, 14.f);
            ui::fillRRect(U, db.x, db.y, db.w, db.h, 11.f, ui::lerpC(ui::rgb(0x0F1525), ui::rgb(0x1B2540), ha));
            ui::strokeRRect(U, db.x, db.y, db.w, db.h, 11.f, 1.2f, ui::lerpC(ui::withAlpha(ui::GOLD, 150), ui::GOLD, ha));
            const int durVal = std::clamp(R.dur, 1, 20);
            std::string dv = std::to_string(durVal) + ((db.w >= 115.f) ? (durVal == 1 ? " minute" : " minutes") : " min");
            ui::drawText(U, ui::clipToW(U, dv, ui::BOLD, 12.5f, db.w - 34.f), db.x + 12.f,
                         db.y + (db.h - ui::fh(U, ui::BOLD, 12.5f)) * 0.5f, ui::BOLD, 12.5f, ui::GOLD);
            chevronDown(U, db.x + db.w - 15.f, db.y + db.h * 0.5f, 10.f, ui::GOLD);
            ui::addHit(U, db, [db] { HC().drop = 1; HC().dropT = 0.f; HC().dropAnchor = db; });
            U.amul = 1.f;
        }

        // ---- LEFT BOTTOM: PARAGRAPH ----
        {
            const bool hasT = !R.text.empty();
            const bool own = R.custom;
            float yy = stagger(sec++, topY0 + ltH + rowGap);
            cardBg(lx0, yy, leftW, paraH, accent);
            sectionLabel(lx0 + 14.f, yy + 12.f, Gfx::IC_TEXT, accent, "PARAGRAPH" + sessTag);
            const float bx = lx0 + 14.f, bw = leftW - 28.f;
            float cy = yy + 36.f;
            int paraActive = st.paraPopup ? (st.paraPopup - 1) : (own ? 0 : (isArMode() ? 2 : 1));
            segmented3("seg.para" + std::to_string(cur), bx, cy, bw, "Paste", "Library", "AR Typing", paraActive,
                       [] { openParaPopup(1); },
                       [] { openParaPopup(2); },
                       [] { openParaPopup(3); });
            cy += 46.f;
            const float botPadP = 12.f;
            const float boxH = own
                ? std::max(72.f, (yy + paraH - botPadP - 38.f) - cy)
                : std::max(72.f, (yy + paraH - botPadP) - cy);
            if (own) {
                bool foc = (st.focus == FOC_PASSAGE);
                float fa = ui::animTo(U, "para.focus", foc ? 1.f : 0.f, 12.f);
                if (fa > 0.01f) ui::shadow(U, bx, cy, bw, boxH, 12.f, 0.f, 10.f, accent, 0.30f * fa);
                ui::fillRRect(U, bx, cy, bw, boxH, 12.f, ui::rgb(0x0C111E));
                ui::strokeRRect(U, bx, cy, bw, boxH, 12.f, 1.2f, ui::lerpC(hasT ? ui::rgb(0x3F67A8) : ui::rgb(0x41527A), accent, fa));
                ui::addHit(U, SDL_FRect{bx, cy, bw, boxH}, [] { setFocus(HC(), FOC_PASSAGE); });
                SDL_FRect textClip = ui::sect(SDL_FRect{bx + 6.f, cy + 6.f, bw - 12.f, boxH - 12.f}, vp);
                ui::clipRect(U, textClip);
                if (!hasT) {
                    const char* ph = R.lang == "hi" ? "Paste or type Hindi text (Mangal InScript)..." : "Paste your text here...";
                    ui::drawText(U, ui::clipToW(U, ph, ui::REG, 12.5f, bw - 28.f), bx + 14.f, cy + 12.f, ui::REG, 12.5f, ui::rgb(0x7C8B9F));
                } else {
                    WrapCache& wc = st.wrap[cur];
                    const float wrapW = bw - 28.f;
                    if (wc.cachedText != R.text) {
                        wc.cachedText = R.text;
                        wc.cachedWords = ui::countWords(R.text);
                        wc.h = 0;
                    }
                    if (wc.h == 0 || wc.cachedLang != R.lang || std::fabs(wc.w - wrapW) > 0.5f || std::fabs(wc.sc - U.sc) > 0.001f) {
                        wc.lines = ui::wrapLines(U, R.text, ui::REG, 12.5f, wrapW);
                        wc.h = 1; wc.cachedLang = R.lang; wc.w = wrapW; wc.sc = U.sc;
                    }
                    const auto& lines = wc.lines;
                    const float lineH = 18.f;
                    float sOff = std::max(0.f, (float)lines.size() * lineH - (boxH - 18.f));
                    size_t first = (size_t)std::max(0.f, std::floor((sOff - 12.f) / lineH));
                    for (size_t i = first; i < lines.size(); ++i) {
                        float ly = cy + 10.f - sOff + (float)i * lineH;
                        if (ly > cy + boxH) break;
                        if (ly + lineH >= cy) ui::drawText(U, lines[i], bx + 14.f, ly, ui::REG, 12.5f, ui::WHITE);
                    }
                    if (foc && ((SDL_GetTicks() / 530) & 1) == 0 && !lines.empty()) {
                        float cxCur = bx + 14.f + ui::textW(U, lines.back(), ui::REG, 12.5f) + 1.f;
                        float cyCur = cy + 10.f - sOff + (float)(lines.size() - 1) * lineH + 1.f;
                        ui::fillRRect(U, cxCur, cyCur, 1.8f, 16.f, 0.9f, accent);
                    }
                }
                ui::clipRect(U, vp);
                cy += boxH + 10.f;
                int wc = cachedWordCount(st.wrap[cur], R.text);
                std::string wStr = "Words: " + std::to_string(wc);
                float wbw = std::max(92.f, ui::textW(U, wStr, ui::SEMI, 11.5f) + 32.f);
                ui::fillRRect(U, bx, cy, wbw, 28.f, 14.f, ui::rgb(0x151D30));
                ui::strokeRRect(U, bx, cy, wbw, 28.f, 14.f, 1.f, wc > 0 ? ui::rgb(0x4A7BC9) : ui::rgb(0x41527A));
                ui::icon(U, Gfx::IC_TEXT, bx + 14.f, cy + 14.f, 14.f, wc > 0 ? ui::CYAN : ui::rgb(0x8B9BB2), 1.f, 2.2f);
                ui::drawText(U, wStr, bx + 27.f, cy + (28.f - ui::fh(U, ui::SEMI, 11.5f)) * 0.5f, ui::SEMI, 11.5f, wc > 0 ? ui::rgb(0xCFE3FF) : ui::rgb(0xA1B4CF));
                SDL_FRect sb{bx + bw - 102.f, cy - 1.f, 102.f, 30.f};
                bool bh = ui::ptIn(sb, U.mx, U.my) && ui::ptIn(vp, U.mx, U.my);
                float ba = ui::animTo(U, "para.btn", bh ? 1.f : 0.f, 14.f);
                if (wc == 0) {
                    ui::fillRRect(U, sb.x, sb.y, sb.w, sb.h, 10.f, ui::lerpC(ui::rgb(0x2763C4), ui::rgb(0x2F73E0), ba));
                    ui::labelIcon(U, sb, "Paste", ui::BOLD, 11.5f, ui::PUREW, Gfx::IC_CLIPBOARD, 14.f, false);
                    ui::addHit(U, sb, [] {
                        if (char* cl = SDL_GetClipboardText()) {
                            if (*cl) {
                                auto& dst = sref(HC().cur).text;
                                dst.clear();
                                if (appendPassageCapped(dst, cl)) pushToast("Paragraph pasted");
                                else pushToast("Paragraph pasted (truncated to 64 KB)");
                                HC().focus = FOC_PASSAGE;
                            }
                            SDL_free(cl);
                        }
                    });
                } else {
                    ui::fillRRect(U, sb.x, sb.y, sb.w, sb.h, 10.f, ui::lerpC(ui::rgb(0x8F212A), ui::rgb(0xB12A35), ba));
                    ui::labelIcon(U, sb, "Clear All", ui::BOLD, 11.5f, ui::PUREW, Gfx::IC_X, 13.f, false);
                    ui::addHit(U, sb, [] { sref(HC().cur).text.clear(); HC().focus = FOC_PASSAGE; });
                }
            } else {
                ui::fillRRect(U, bx, cy, bw, boxH, 12.f, ui::rgb(0x0C111E));
                ui::strokeRRect(U, bx, cy, bw, boxH, 12.f, 1.2f, hasT ? ui::rgb(0x3F6DB8) : ui::rgb(0x41527A));
                if (!hasT) {
                    ui::drawText(U, ui::clipToW(U, "Choose a passage in the popup", ui::SEMI, 12.f, bw - 28.f),
                                 bx + 14.f, cy + 16.f, ui::SEMI, 12.f, accent);
                    ui::drawText(U, ui::clipToW(U, "Tap Library or AR Typing above, pick one, then Select.",
                                                ui::REG, 11.2f, bw - 28.f), bx + 14.f, cy + 40.f, ui::REG, 11.2f, ui::rgb(0x98AAC3));
                } else {
                    std::string top = R.topic + "  (" + std::to_string(cachedWordCount(st.wrap[cur], R.text)) + " words)";
                    ui::icon(U, Gfx::IC_CHECK, bx + 20.f, cy + 20.f, 15.f, ui::GREEN, 1.f, 2.6f);
                    ui::drawText(U, ui::clipToW(U, top, ui::BOLD, 12.5f, bw - 50.f), bx + 36.f, cy + 11.f, ui::BOLD, 12.5f, ui::GOLD);
                    WrapCache& wc = st.wrap[cur];
                    const float wrapW = bw - 28.f;
                    if (wc.cachedText != R.text) { wc.cachedText = R.text; wc.cachedWords = ui::countWords(R.text); wc.h = 0; }
                    if (wc.h == 0 || wc.cachedLang != R.lang || std::fabs(wc.w - wrapW) > 0.5f || std::fabs(wc.sc - U.sc) > 0.001f) {
                        wc.lines = ui::wrapLines(U, R.text, ui::REG, 11.5f, wrapW);
                        wc.h = 1; wc.cachedLang = R.lang; wc.w = wrapW; wc.sc = U.sc;
                    }
                    SDL_FRect pClip = ui::sect(SDL_FRect{bx + 6.f, cy + 36.f, bw - 12.f, std::max(0.f, boxH - 44.f)}, vp);
                    ui::clipRect(U, pClip);
                    const float lineH = 17.5f;
                    for (size_t i = 0; i < wc.lines.size(); ++i) {
                        float ly = cy + 38.f + (float)i * lineH;
                        if (ly + lineH > cy + boxH - 8.f) break;
                        ui::drawText(U, wc.lines[i], bx + 14.f, ly, ui::REG, 11.5f, ui::rgb(0xB8C8DF));
                    }
                    ui::clipRect(U, vp);
                }
                // Tapping the library/AR preview card reopens that picker popup inside the config page.
                const int targetPop = isArMode() ? 3 : 2;
                ui::addHit(U, SDL_FRect{bx, cy, bw, boxH}, [targetPop] { openParaPopup(targetPop); });
            }
            U.amul = 1.f;
        }

        // ---- RIGHT TOP: TYPING RULES (4 stacked toggles) ----
        {
            float yy = stagger(sec++, topY0);
            cardBg(rx0, yy, rightW, rulesH, accent);
            sectionLabel(rx0 + 14.f, yy + 12.f, Gfx::IC_KEYBOARD, accent, "TYPING RULES" + sessTag);
            const float g = 8.f;
            const float r0 = yy + 38.f;
            const float rh = std::clamp((rulesH - 38.f - 12.f - 3.f * g) / 4.f, 42.f, 58.f);
            const float colW = rightW - 24.f;
            const float c0 = rx0 + 12.f;
            toggleRow(c0, r0, colW, rh, Gfx::IC_DELETE, accent, "Use Backspace", "Allow correcting mistakes", R.bs);
            toggleRow(c0, r0 + (rh + g), colW, rh, Gfx::IC_TYPE, ui::CYAN, "Highlight current word", "Marks the word being typed", R.hlRun);
            toggleRow(c0, r0 + (rh + g) * 2.f, colW, rh, Gfx::IC_X, ui::RED, "Highlight wrong word", "Red flag while typing", R.hlWrong);
            toggleRow(c0, r0 + (rh + g) * 3.f, colW, rh, Gfx::IC_CHECK, ui::GREEN, "Colour typed words", "Green correct, red wrong", R.colC);
            S.colorWrong = S.colorCorrect;
            S.colorWrong2 = S.colorCorrect2;
            U.amul = 1.f;
        }

        // ---- RIGHT BOTTOM: QUALIFICATION TARGET ----
        {
            const bool on = st.qualifyEnabled;
            float yy = stagger(sec++, topY0 + rulesH + rowGap);
            cardBg(rx0, yy, rightW, qualH, ui::GREEN);
            ui::drawCheckbox(U, rx0 + 14.f, yy + (qualH - 24.f) * 0.5f, 24.f, on, ui::GREEN, "q.chk");
            const float inW = 112.f;
            const float textMax = rightW - 48.f - (on ? inW + 22.f : 44.f);
            const float tTop = yy + qualH * 0.5f - 17.f;
            ui::drawText(U, ui::clipToW(U, "Qualification Target", ui::BOLD, 13.5f, textMax), rx0 + 48.f, tTop, ui::BOLD, 13.5f, ui::PUREW);
            ui::drawText(U, ui::clipToW(U, "Minimum net WPM to qualify", ui::REG, 10.8f, textMax), rx0 + 48.f, tTop + 21.f, ui::REG, 10.8f, ui::rgb(0x98AAC3));
            float toggleW = on ? rightW - inW - 22.f : rightW;
            ui::addHit(U, SDL_FRect{rx0, yy, toggleW, qualH}, [] {
                HCState& s2 = HC();
                s2.qualifyEnabled = !s2.qualifyEnabled;
                if (s2.qualifyEnabled) {
                    if (s2.draft.settings.targetWpm <= 0) { s2.targetStr = "30"; s2.draft.settings.targetWpm = 30; }
                    setFocus(s2, FOC_TARGET);
                } else if (s2.focus == FOC_TARGET) setFocus(s2, FOC_NONE);
            });
            if (on) {
                SDL_FRect in{rx0 + rightW - 14.f - inW, yy + (qualH - 38.f) * 0.5f, inW, 38.f};
                bool foc = (st.focus == FOC_TARGET);
                float fa = ui::animTo(U, "tgt.focus", foc ? 1.f : 0.f, 12.f);
                if (fa > 0.01f) ui::shadow(U, in.x, in.y, in.w, in.h, 11.f, 0.f, 10.f, ui::GOLD, 0.30f * fa);
                ui::fillRRect(U, in.x, in.y, in.w, in.h, 11.f, ui::rgb(0x0C111E));
                ui::strokeRRect(U, in.x, in.y, in.w, in.h, 11.f, 1.2f, ui::lerpC(ui::rgb(0x41527A), ui::GOLD, fa));
                float tx = in.x + 12.f;
                const float ty = in.y + (in.h - ui::fh(U, ui::BOLD, 15.f)) * 0.5f;
                if (st.targetStr.empty()) ui::drawText(U, "Target", tx, ty, ui::REG, 13.f, ui::rgb(0x6F809D));
                else tx += ui::drawText(U, st.targetStr, tx, ty, ui::BOLD, 15.f, ui::GOLD);
                if (foc && ((SDL_GetTicks() / 530) & 1) == 0) ui::fillRRect(U, tx + 2.f, in.y + 8.f, 1.8f, in.h - 16.f, 0.9f, ui::GOLD);
                ui::drawText(U, "WPM", in.x + in.w - 10.f - ui::textW(U, "WPM", ui::SEMI, 10.f),
                             in.y + (in.h - ui::fh(U, ui::SEMI, 10.f)) * 0.5f, ui::SEMI, 10.f, ui::rgb(0x98AAC3));
                ui::addHit(U, in, [] { setFocus(HC(), FOC_TARGET); });
            } else {
                ui::icon(U, Gfx::IC_GAUGE, rx0 + rightW - 26.f, yy + qualH * 0.5f, 19.f, ui::rgb(0x6F809D), 1.f, 2.2f);
            }
            U.amul = 1.f;
        }

        st.contentH = vp.h;
        U.hasClip = false;
        U.amul = 1.f;
        SDL_SetRenderClipRect(ren, nullptr);
    } else {
    float y = origin + 14.f;
    const float gap = 14.f;

    // ---------------- LANGUAGE (compact) + TIME dropdown (stacked on narrow widths) ----------------
    {
        const bool stackLT = (w < 440.f);
        const float h = stackLT ? 160.f : 88.f;
        float yy = stagger(sec++, y);
        cardBg(x, yy, w, h, accent);
        if (stackLT) {
            sectionLabel(x + 16.f, yy + 12.f, Gfx::IC_GLOBE, ui::rgb(0x5B97F7), "LANGUAGE" + sessTag);
            segmented("seg.lang" + std::to_string(cur), x + 16.f, yy + 38.f, w - 32.f, "English", "Hindi", R.lang == "en" ? 0 : 1,
                      [] { setLanguage("en"); }, [] { setLanguage("hi"); });
            sectionLabel(x + 16.f, yy + 84.f, Gfx::IC_TIMER, ui::GOLD, "TIME");
            SDL_FRect db{x + 16.f, yy + 110.f, w - 32.f, 38.f};
            bool hov = ui::ptIn(db, U.mx, U.my) && ui::ptIn(vp, U.mx, U.my);
            float ha = ui::animTo(U, "dur.btn", hov ? 1.f : 0.f, 14.f);
            ui::fillRRect(U, db.x, db.y, db.w, db.h, 11.f, ui::lerpC(ui::rgb(0x0F1525), ui::rgb(0x1B2540), ha));
            ui::strokeRRect(U, db.x, db.y, db.w, db.h, 11.f, 1.2f, ui::lerpC(ui::withAlpha(ui::GOLD, 150), ui::GOLD, ha));
            std::string dv = std::to_string(std::clamp(R.dur, 1, 20)) + (R.dur == 1 ? " minute" : " minutes");
            ui::drawText(U, ui::clipToW(U, dv, ui::BOLD, 12.5f, db.w - 40.f), db.x + 12.f, db.y + (db.h - ui::fh(U, ui::BOLD, 12.5f)) * 0.5f, ui::BOLD, 12.5f, ui::GOLD);
            chevronDown(U, db.x + db.w - 16.f, db.y + db.h * 0.5f, 11.f, ui::GOLD);
            ui::addHit(U, db, [db] { HC().drop = 1; HC().dropAnchor = db; });
        } else {
            const float lw = (w - 44.f) * 0.58f;
            const float rx = x + 16.f + lw + 12.f, rw = w - 32.f - lw - 12.f;
            sectionLabel(x + 16.f, yy + 12.f, Gfx::IC_GLOBE, ui::rgb(0x5B97F7), "LANGUAGE" + sessTag);
            segmented("seg.lang" + std::to_string(cur), x + 16.f, yy + 38.f, lw, "English", "Hindi", R.lang == "en" ? 0 : 1,
                      [] { setLanguage("en"); }, [] { setLanguage("hi"); });
            sectionLabel(rx, yy + 12.f, Gfx::IC_TIMER, ui::GOLD, "TIME");
            SDL_FRect db{rx, yy + 38.f, rw, 36.f};
            bool hov = ui::ptIn(db, U.mx, U.my) && ui::ptIn(vp, U.mx, U.my);
            float ha = ui::animTo(U, "dur.btn", hov ? 1.f : 0.f, 14.f);
            ui::fillRRect(U, db.x, db.y, db.w, db.h, 11.f, ui::lerpC(ui::rgb(0x0F1525), ui::rgb(0x1B2540), ha));
            ui::strokeRRect(U, db.x, db.y, db.w, db.h, 11.f, 1.2f, ui::lerpC(ui::withAlpha(ui::GOLD, 150), ui::GOLD, ha));
            std::string dv = std::to_string(std::clamp(R.dur, 1, 20)) + (R.dur == 1 ? " minute" : " minutes");
            ui::drawText(U, ui::clipToW(U, dv, ui::BOLD, 12.5f, db.w - 40.f), db.x + 12.f, db.y + (db.h - ui::fh(U, ui::BOLD, 12.5f)) * 0.5f, ui::BOLD, 12.5f, ui::GOLD);
            chevronDown(U, db.x + db.w - 16.f, db.y + db.h * 0.5f, 11.f, ui::GOLD);
            ui::addHit(U, db, [db] { HC().drop = 1; HC().dropAnchor = db; });
        }
        U.amul = 1.f;
        y += h + gap;
    }

    // ---------------- PARAGRAPH ----------------
    {
        bool hasT = !R.text.empty();
        const bool own = R.custom;
        const float boxH = own ? 110.f : 70.f;
        const float h = 18.f + 22.f + 36.f + 10.f + boxH + (own ? 10.f + 30.f : 0.f) + 16.f;
        float yy = stagger(sec++, y);
        cardBg(x, yy, w, h, accent);
        sectionLabel(x + 16.f, yy + 14.f, Gfx::IC_TEXT, accent, "PARAGRAPH" + sessTag);
        const float bx = x + 16.f, bw = w - 32.f;
        float cy = yy + 40.f;
        int paraActive = st.paraPopup ? (st.paraPopup - 1) : (own ? 0 : (isArMode() ? 2 : 1));
        segmented3("seg.para" + std::to_string(cur), bx, cy, bw, "Paste", "Library", "AR Typing", paraActive,
                   [] { openParaPopup(1); },
                   [] { openParaPopup(2); },
                   [] { openParaPopup(3); });
        cy += 46.f;
        if (own) {
            bool foc = (st.focus == FOC_PASSAGE);
            float fa = ui::animTo(U, "para.focus", foc ? 1.f : 0.f, 12.f);
            if (fa > 0.01f) ui::shadow(U, bx, cy, bw, boxH, 12.f, 0.f, 10.f, accent, 0.30f * fa);
            ui::fillRRect(U, bx, cy, bw, boxH, 12.f, ui::rgb(0x0C111E));
            ui::strokeRRect(U, bx, cy, bw, boxH, 12.f, 1.2f, ui::lerpC(hasT ? ui::rgb(0x3F67A8) : ui::rgb(0x41527A), accent, fa));
            ui::addHit(U, SDL_FRect{bx, cy, bw, boxH}, [] { setFocus(HC(), FOC_PASSAGE); });
            SDL_FRect textClip = ui::sect(SDL_FRect{bx + 6.f, cy + 6.f, bw - 12.f, boxH - 12.f}, vp);
            ui::clipRect(U, textClip);
            if (!hasT) {
                const char* ph = R.lang == "hi" ? "Paste or type Hindi text (Mangal InScript)..." : "Paste your text here...";
                ui::drawText(U, ui::clipToW(U, ph, ui::REG, 12.5f, bw - 28.f), bx + 14.f, cy + 12.f, ui::REG, 12.5f, ui::rgb(0x7C8B9F));
            } else {
                WrapCache& wc = st.wrap[cur];
                const float wrapW = bw - 30.f;
                if (wc.cachedText != R.text) {
                    wc.cachedText = R.text;
                    wc.cachedWords = ui::countWords(R.text);
                    wc.h = 0;
                }
                if (wc.h == 0 || wc.cachedLang != R.lang || std::fabs(wc.w - wrapW) > 0.5f || std::fabs(wc.sc - U.sc) > 0.001f) {
                    wc.lines = ui::wrapLines(U, R.text, ui::REG, 12.5f, wrapW);
                    wc.h = 1; wc.cachedLang = R.lang; wc.w = wrapW; wc.sc = U.sc;
                }
                const auto& lines = wc.lines;
                const float lineH = 18.f;
                float sOff = std::max(0.f, (float)lines.size() * lineH - (boxH - 18.f));
                size_t first = (size_t)std::max(0.f, std::floor((sOff - 12.f) / lineH));
                for (size_t i = first; i < lines.size(); ++i) {
                    float ly = cy + 10.f - sOff + (float)i * lineH;
                    if (ly > cy + boxH) break;
                    if (ly + lineH >= cy) ui::drawText(U, lines[i], bx + 14.f, ly, ui::REG, 12.5f, ui::WHITE);
                }
                if (foc && ((SDL_GetTicks() / 530) & 1) == 0 && !lines.empty()) {
                    float cxCur = bx + 14.f + ui::textW(U, lines.back(), ui::REG, 12.5f) + 1.f;
                    float cyCur = cy + 10.f - sOff + (float)(lines.size() - 1) * lineH + 1.f;
                    ui::fillRRect(U, cxCur, cyCur, 1.8f, 16.f, 0.9f, accent);
                }
            }
            ui::clipRect(U, vp);
            cy += boxH + 10.f;
            int wc = cachedWordCount(st.wrap[cur], R.text);
            std::string wStr = "Words: " + std::to_string(wc);
            float wbw = std::max(92.f, ui::textW(U, wStr, ui::SEMI, 11.5f) + 32.f);
            ui::fillRRect(U, bx, cy, wbw, 30.f, 15.f, ui::rgb(0x151D30));
            ui::strokeRRect(U, bx, cy, wbw, 30.f, 15.f, 1.f, wc > 0 ? ui::rgb(0x4A7BC9) : ui::rgb(0x41527A));
            ui::icon(U, Gfx::IC_TEXT, bx + 15.f, cy + 15.f, 14.5f, wc > 0 ? ui::CYAN : ui::rgb(0x8B9BB2), 1.f, 2.2f);
            ui::drawText(U, wStr, bx + 28.f, cy + (30.f - ui::fh(U, ui::SEMI, 11.5f)) * 0.5f, ui::SEMI, 11.5f, wc > 0 ? ui::rgb(0xCFE3FF) : ui::rgb(0xA1B4CF));
            SDL_FRect sb{bx + bw - 104.f, cy - 1.f, 104.f, 30.f};
            bool bh = ui::ptIn(sb, U.mx, U.my) && ui::ptIn(vp, U.mx, U.my);
            float ba = ui::animTo(U, "para.btn", bh ? 1.f : 0.f, 14.f);
            if (wc == 0) {
                ui::fillRRect(U, sb.x, sb.y, sb.w, sb.h, 10.f, ui::lerpC(ui::rgb(0x2763C4), ui::rgb(0x2F73E0), ba));
                ui::labelIcon(U, sb, "Paste", ui::BOLD, 11.5f, ui::PUREW, Gfx::IC_CLIPBOARD, 14.f, false);
                ui::addHit(U, sb, [] {
                    if (char* cl = SDL_GetClipboardText()) {
                        if (*cl) {
                            auto& dst = sref(HC().cur).text;
                            dst.clear();
                            if (appendPassageCapped(dst, cl)) pushToast("Paragraph pasted");
                            else pushToast("Paragraph pasted (truncated to 64 KB)");
                            HC().focus = FOC_PASSAGE;
                        }
                        SDL_free(cl);
                    }
                });
            } else {
                ui::fillRRect(U, sb.x, sb.y, sb.w, sb.h, 10.f, ui::lerpC(ui::rgb(0x8F212A), ui::rgb(0xB12A35), ba));
                ui::labelIcon(U, sb, "Clear All", ui::BOLD, 11.5f, ui::PUREW, Gfx::IC_X, 13.f, false);
                ui::addHit(U, sb, [] { sref(HC().cur).text.clear(); HC().focus = FOC_PASSAGE; });
            }
        } else {
            ui::fillRRect(U, bx, cy, bw, boxH, 12.f, ui::rgb(0x0C111E));
            ui::strokeRRect(U, bx, cy, bw, boxH, 12.f, 1.2f, hasT ? ui::rgb(0x3F6DB8) : ui::rgb(0x41527A));
            if (!hasT) {
                int winW = 0, winH = 0;
                if (st.ui.win) SDL_GetWindowSize(st.ui.win, &winW, &winH);
                const bool portraitHost = (winW > 0 && winH > 0 && winW < winH);
                ui::drawText(U, ui::clipToW(U, "Choose a passage in the popup", ui::SEMI, 12.f, bw - 32.f),
                             bx + 16.f, cy + 14.f, ui::SEMI, 12.f, accent);
                ui::drawText(U, ui::clipToW(U, "Tap Library or AR Typing above, pick one, then Select.",
                                            ui::REG, 11.5f, bw - 32.f), bx + 16.f, cy + 38.f, ui::REG, 11.5f, ui::rgb(0x98AAC3));
            } else {
                std::string top = R.topic + "  (" + std::to_string(cachedWordCount(st.wrap[cur], R.text)) + " words)";
                ui::icon(U, Gfx::IC_CHECK, bx + 22.f, cy + 20.f, 16.f, ui::GREEN, 1.f, 2.6f);
                ui::drawText(U, ui::clipToW(U, top, ui::BOLD, 12.5f, bw - 56.f), bx + 40.f, cy + 11.f, ui::BOLD, 12.5f, ui::GOLD);
                ui::drawText(U, ui::clipToW(U, R.text, ui::REG, 11.5f, bw - 32.f), bx + 16.f, cy + 39.f, ui::REG, 11.5f, ui::rgb(0xB8C8DF));
            }
        }
        U.amul = 1.f;
        y += h + gap;
    }

    // ---------------- TYPING RULES (per session) ----------------
    {
        const bool oneCol = (w < 540.f);
        const float rh = 48.f, g = 8.f;
        const int rowCount = oneCol ? 4 : 2;
        const float h = 40.f + rh * (float)rowCount + g * (float)(rowCount - 1) + 12.f;
        float yy = stagger(sec++, y);
        cardBg(x, yy, w, h, accent);
        sectionLabel(x + 16.f, yy + 14.f, Gfx::IC_KEYBOARD, accent, "TYPING RULES" + sessTag);
        const float colW = oneCol ? (w - 24.f) : ((w - 24.f - g) * 0.5f);
        const float c0 = x + 12.f, c1 = oneCol ? c0 : (c0 + colW + g);
        const float r0 = yy + 40.f;
        const float y1 = oneCol ? (r0 + rh + g) : r0;
        const float y2 = oneCol ? (r0 + (rh + g) * 2.f) : (r0 + rh + g);
        const float y3 = oneCol ? (r0 + (rh + g) * 3.f) : (r0 + rh + g);
        toggleRow(c0, r0, colW, rh, Gfx::IC_DELETE, accent, "Use Backspace", "Allow correcting mistakes", R.bs);
        toggleRow(c1, y1, colW, rh, Gfx::IC_TYPE, ui::CYAN, "Highlight current word", "Marks the word being typed", R.hlRun);
        toggleRow(c0, y2, colW, rh, Gfx::IC_X, ui::RED, "Highlight wrong word", "Red flag while typing", R.hlWrong);
        toggleRow(c1, y3, colW, rh, Gfx::IC_CHECK, ui::GREEN, "Colour typed words", "Green correct, red wrong", R.colC);
        S.colorWrong = S.colorCorrect;
        S.colorWrong2 = S.colorCorrect2;
        U.amul = 1.f;
        y += h + gap;
    }

    // ---------------- QUALIFICATION TARGET (WPM only) ----------------
    {
        const bool on = st.qualifyEnabled;
        const float h = 66.f;
        float yy = stagger(sec++, y);
        cardBg(x, yy, w, h, ui::GREEN);
        ui::drawCheckbox(U, x + 18.f, yy + (h - 24.f) * 0.5f, 24.f, on, ui::GREEN, "q.chk");
        const float inW = 128.f;
        const float textMax = w - 54.f - (on ? inW + 28.f : 56.f);
        ui::drawText(U, "Qualification Target", x + 54.f, yy + 13.f, ui::BOLD, 14.f, ui::PUREW);
        ui::drawText(U, ui::clipToW(U, "Minimum net WPM to qualify (whole test)", ui::REG, 11.2f, textMax), x + 54.f, yy + 35.f, ui::REG, 11.2f, ui::rgb(0x98AAC3));
        float toggleW = on ? w - inW - 28.f : w;
        ui::addHit(U, SDL_FRect{x, yy, toggleW, h}, [] {
            HCState& s2 = HC();
            s2.qualifyEnabled = !s2.qualifyEnabled;
            if (s2.qualifyEnabled) {
                if (s2.draft.settings.targetWpm <= 0) { s2.targetStr = "30"; s2.draft.settings.targetWpm = 30; }
                setFocus(s2, FOC_TARGET);
            } else if (s2.focus == FOC_TARGET) setFocus(s2, FOC_NONE);
        });
        if (on) {
            SDL_FRect in{x + w - 16.f - inW, yy + (h - 40.f) * 0.5f, inW, 40.f};
            bool foc = (st.focus == FOC_TARGET);
            float fa = ui::animTo(U, "tgt.focus", foc ? 1.f : 0.f, 12.f);
            if (fa > 0.01f) ui::shadow(U, in.x, in.y, in.w, in.h, 12.f, 0.f, 10.f, ui::GOLD, 0.30f * fa);
            ui::fillRRect(U, in.x, in.y, in.w, in.h, 12.f, ui::rgb(0x0C111E));
            ui::strokeRRect(U, in.x, in.y, in.w, in.h, 12.f, 1.2f, ui::lerpC(ui::rgb(0x41527A), ui::GOLD, fa));
            float tx = in.x + 14.f;
            const float ty = in.y + (in.h - ui::fh(U, ui::BOLD, 16.f)) * 0.5f;
            if (st.targetStr.empty()) ui::drawText(U, "Target", tx, ty, ui::REG, 14.f, ui::rgb(0x6F809D));
            else tx += ui::drawText(U, st.targetStr, tx, ty, ui::BOLD, 16.f, ui::GOLD);
            if (foc && ((SDL_GetTicks() / 530) & 1) == 0) ui::fillRRect(U, tx + 2.f, in.y + 9.f, 1.8f, in.h - 18.f, 0.9f, ui::GOLD);
            ui::drawText(U, "WPM", in.x + in.w - 12.f - ui::textW(U, "WPM", ui::SEMI, 10.5f), in.y + (in.h - ui::fh(U, ui::SEMI, 10.5f)) * 0.5f,
                         ui::SEMI, 10.5f, ui::rgb(0x98AAC3));
            ui::addHit(U, in, [] { setFocus(HC(), FOC_TARGET); });
        } else {
            ui::icon(U, Gfx::IC_GAUGE, x + w - 30.f, yy + h * 0.5f, 20.f, ui::rgb(0x6F809D), 1.f, 2.2f);
        }
        U.amul = 1.f;
        y += h + gap;
    }

    st.contentH = y - origin;
    U.hasClip = false;
    U.amul = 1.f;
    SDL_SetRenderClipRect(ren, nullptr);

    if (st.scrollY > 2.f) ui::fillGrad(U, cx + 2.f, hdrH + 3.f, cw - 4.f, 14.f, ui::rgb(0x151E33, 235), ui::rgb(0x151E33, 0));
    if (st.scrollY < st.contentH - vp.h - 2.f)
        ui::fillGrad(U, cx + 2.f, H - footH - 16.f, cw - 4.f, 14.f, ui::rgb(0x121A2C, 0), ui::rgb(0x121A2C, 235));
    if (st.contentH > vp.h + 2.f) {
        float trackH = vp.h - 12.f, thumbH = std::max(28.f, trackH * vp.h / st.contentH);
        float prog = st.scrollY / std::max(1.f, st.contentH - vp.h);
        ui::fillRRect(U, cx + cw - 8.f, vp.y + 6.f + (trackH - thumbH) * prog, 3.f, thumbH, 1.5f, ui::rgb(0x94A3B8, 95));
    }
    }  // end phone/scrollable single-column layout

    // ---------------- footer ----------------
    ui::hGrad(U, cx + 18.f, H - footH, cw - 36.f, 1.f, ui::rgb(0x6C98E0, 70), ui::rgb(0x6C98E0, 10));
    const float ctaW = std::clamp(w * (tabletNoScroll ? 0.34f : 0.5f), 170.f, 260.f);
    const float ctaH = tabletNoScroll ? 42.f : 46.f;
    {
        const int ns = sessionCount(S);
        std::string t1 = std::to_string(ns) + (ns == 1 ? " session" : " sessions");
        std::string t2 = fmtMinSec(totalTestSeconds(S));
        std::string t3 = st.qualifyEnabled && S.targetWpm > 0 ? std::to_string(S.targetWpm) + " WPM" : "No target";
        struct Ch { int ic; std::string t; ui::Color c; } chips[3] = {
            {Gfx::IC_CLIPBOARD, t1, ui::CYAN}, {Gfx::IC_TIMER, t2, ui::GOLD}, {Gfx::IC_GAUGE, t3, ui::GREEN}};
        float fx = x, fy = H - footH + (footH - 30.f) * 0.5f;
        const float maxX = x + w - ctaW - 10.f;
        for (const auto& c : chips) {
            float cwid = ui::textW(U, c.t, ui::SEMI, 11.2f) + 38.f;
            if (fx + cwid > maxX) break;
            ui::fillRRect(U, fx, fy, cwid, 30.f, 15.f, ui::rgb(0x151D30));
            ui::strokeRRect(U, fx, fy, cwid, 30.f, 15.f, 1.f, ui::withAlpha(c.c, 120));
            ui::icon(U, c.ic, fx + 16.f, fy + 15.f, 14.5f, c.c, 1.f, 2.2f);
            ui::drawText(U, c.t, fx + 29.f, fy + (30.f - ui::fh(U, ui::SEMI, 11.2f)) * 0.5f, ui::SEMI, 11.2f, ui::rgb(0xCFE3FF));
            fx += cwid + 6.f;
        }
    }
    SDL_FRect btn{x + w - ctaW, H - footH + (footH - ctaH) * 0.5f, ctaW, ctaH};
    {
        bool busy = st.publishBusy;
        bool bh = ui::ptIn(btn, U.mx, U.my) && !st.drop;
        const bool canGo = ui::countWords(S.passageText) >= 1 && (!S.secondSessionEnabled || ui::countWords(S.passageText2) >= 1);
        float ha = ui::animTo(U, "cta.hover", (bh && !busy && canGo) ? 1.f : 0.f, 14.f);
        ui::Color fillC = (busy || !canGo) ? ui::rgb(0x34405C)
                               : ui::lerpC(liveMode ? ui::rgb(0xE5AB2E) : ui::rgb(0x2E76E8), ui::PUREW, 0.10f * ha);
        ui::fillRRect(U, btn.x, btn.y, btn.w, btn.h, 13.f, fillC);
        ui::Color ink = (!busy && !canGo) ? ui::rgb(0x9BADC7) : ((liveMode && !busy) ? ui::rgb(0x1A1304) : ui::PUREW);
        if (!busy && !canGo) {
            const bool s2missing = S.secondSessionEnabled && ui::countWords(S.passageText) >= 1;
            ui::labelIcon(U, btn, s2missing ? "Add Session 2 paragraph" : "Add a paragraph", ui::SEMI, 12.f, ink, Gfx::IC_TEXT, 14.f, false);
        } else if (busy) {
            ui::labelIcon(U, btn, "Publishing...", ui::BOLD, 14.f, ink, Gfx::IC_REFRESH, 16.f, false);
        } else {
            ui::labelIcon(U, btn, liveMode ? "Publish Live Test" : "Create Room", ui::BOLD, 14.f, ink, Gfx::IC_ARROW_RIGHT, 18.f, true,
                          3.f * ha + 1.2f * std::sin(U.tAnim * 4.f));
        }
        ui::addHit(U, btn, [] {
            HCState& s = HC();
            if (s.publishBusy) return;
            const bool live = (s.draft.settings.roomMode == "live");
            if (ui::countWords(s.draft.settings.passageText) < 1) {
                s.cur = 0;
                pushToast(s.draft.settings.passageIsCustom ? "Type or paste your paragraph first" : "Choose a passage for Session 1");
                return;
            }
            if (live && s.draft.settings.secondSessionEnabled && ui::countWords(s.draft.settings.passageText2) < 1) {
                s.cur = 1;
                pushToast(s.draft.settings.passageIsCustom2 ? "Type or paste the Session 2 paragraph" : "Choose a passage for Session 2");
                return;
            }
            if (s.qualifyEnabled && s.draft.settings.targetWpm <= 0) { pushToast("Enter the target WPM"); s.focus = FOC_TARGET; return; }
            HostCreateDraft out = s.draft;
            std::string nm = out.settings.testName;
            while (!nm.empty() && nm.front() == ' ') nm.erase(nm.begin());
            while (!nm.empty() && nm.back() == ' ') nm.pop_back();
            out.settings.testName = nm.empty() ? s.hostName : nm;
            if (!live) out.settings.secondSessionEnabled = false;
            if (!out.settings.secondSessionEnabled) {
                out.settings.passageText2.clear();
                out.settings.passageTopic2 = "Custom Text";
            }
            out.settings.targetAccuracy = 0;
            if (!s.qualifyEnabled) out.settings.targetWpm = 0;
            s.publishBusy = true;
            if (s.onPublish) s.onPublish(out);
        });
    }

    if (st.toastT > 0.f && !st.toast.empty()) {
        float ta = std::min(1.f, st.toastT * 2.5f);
        float maxTw = std::max(100.f, W - 24.f);
        std::string msg = ui::clipToW(U, st.toast, ui::SEMI, 11.5f, maxTw - 48.f);
        float tws = std::min(maxTw, ui::textW(U, msg, ui::SEMI, 11.5f) + 48.f);
        float tx = (W - tws) * 0.5f, ty = H - footH - 44.f + (1.f - ta) * 8.f;
        U.amul = ta;
        ui::Color tc = st.toastIsError ? ui::RED : accent;
        ui::shadow(U, tx, ty, tws, 32.f, 16.f, 4.f, 12.f, ui::BLACK, 0.5f);
        ui::fillRRect(U, tx, ty, tws, 32.f, 16.f, st.toastIsError ? ui::rgb(0x2A1016) : ui::rgb(0x131B2E));
        ui::strokeRRect(U, tx, ty, tws, 32.f, 16.f, 1.2f, tc);
        ui::icon(U, st.toastIsError ? Gfx::IC_X : Gfx::IC_CHECK, tx + 18.f, ty + 16.f, 13.f, tc, 1.f, 2.6f);
        ui::drawText(U, msg, tx + 32.f, ty + (32.f - ui::fh(U, ui::SEMI, 11.5f)) * 0.5f, ui::SEMI, 11.5f, ui::PUREW);
        U.amul = 1.f;
    }

    if (st.drop) drawDropdown(st, W, H, st.drop == 2 ? violet : ui::GOLD);
    if (st.paraPopup) {
        int outW = st.ui.pxW, outH = st.ui.pxH;
        SDL_GetRenderOutputSize(ren, &outW, &outH);
        if (outW <= 0 || outH <= 0) { outW = st.ui.pxW; outH = st.ui.pxH; }
        // On phones the passage popup is drawn by the hub directly over the full window
        // (stepAndDrawParaPopupFullscreen), so skip the in-viewport card here.
        if (!phoneFullscreenOverlay(st, outW, outH)) {
            captureParaBlur(st, st.ui.pxW, st.ui.pxH);   // snapshot config page before modal overlay
            drawParaPopup(st, W, H, accent, liveMode, false);
        }
    }
    return st.open;
}

bool isParaPopupFullscreen(int fw, int fh) {
    HCState& st = HC();
    return st.open && st.paraPopup != 0 && phoneFullscreenOverlay(st, fw, fh);
}

void onEventFullscreenPopup(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    HCState& st = HC();
    if (!st.open || !st.paraPopup) return;
    applyFullscreenPopupGeometry(st, fw, fh);
    handleConfigEvent(st, e, lx, ly, true);
}

void stepAndDrawParaPopupFullscreen(SDL_Renderer* ren, float dt, int fw, int fh) {
    HCState& st = HC();
    if (!st.open || !st.paraPopup || !ren) return;
    if (!std::isfinite(dt) || dt < 0.f) dt = 0.016f;
    st.ui.ren = ren;
    applyFullscreenPopupGeometry(st, fw, fh);
    st.ui.hits.clear();
    st.ui.hasClip = false;
    st.ui.amul = 1.f;
    st.ui.dt = std::clamp(dt, 0.001f, 0.05f);
    st.ui.tAnim += st.ui.dt;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderClipRect(ren, nullptr);
    SDL_SetRenderViewport(ren, nullptr);
    const float W = st.ui.W, H = st.ui.H;
    captureParaBlur(st, st.ui.pxW, st.ui.pxH);   // snapshot the whole hub/config frame behind the popup
    const bool liveMode = (st.draft.settings.roomMode == "live");
    const ui::Color accent = liveMode ? ui::GOLD : ui::CYAN;
    drawParaPopup(st, W, H, accent, liveMode, true);
}

}  // namespace HostConfigUI

// ============================================================================
//  Shared full-screen background + small layout helpers for the new screens
// ============================================================================
namespace screens {

static void drawBackdrop(ui::Ctx& U, float W, float H, int streaks) {
    ui::fillGrad(U, 0, 0, W, H, ui::BG1, ui::BG0);
    ui::radialGlow(U, 260.f + std::sin(U.tAnim * 0.3f) * 90.f, 150.f, 300.f, ui::rgb(0x317DF7, 58));
    ui::radialGlow(U, W - 260.f + std::cos(U.tAnim * 0.25f) * 80.f, H - 120.f, 340.f, ui::rgb(0x8359F7, 40));
    for (int i = 0; i < streaks; ++i) {
        float sx = std::fmod(i * 197.f + U.tAnim * (220.f + i * 16.f), W + 220.f) - 120.f;
        float sy = 40.f + std::fmod(i * 91.f, std::max(40.f, H - 80.f));
        ui::hGrad(U, sx, sy, 85.f + i * 7.f, 1.8f, ui::rgb(0x74CEF7, 0), ui::rgb(0xA0E1FF, 46));
    }
}

static void brand(ui::Ctx& U, float x, float y) {
    ui::drawText(U, "TYPING", x, y, ui::BOLD, 20.f, ui::PUREW);
    float w = ui::textW(U, "TYPING ", ui::BOLD, 20.f);
    ui::drawText(U, "MAESTRO", x + w, y, ui::BOLD, 20.f, ui::CYAN);
}

static void liveChip(ui::Ctx& U, float x, float y, const char* label, ui::Color c, bool dot) {
    float tw = ui::textW(U, label, ui::BOLD, 10.f);
    float w = tw + 24.f + (dot ? 14.f : 0.f);
    ui::fillRRect(U, x, y, w, 24.f, 12.f, ui::rgb(0x1E1708));
    ui::strokeRRect(U, x, y, w, 24.f, 12.f, 1.2f, c);
    float lx = x + 12.f;
    if (dot) {
        float bl = 0.5f + 0.5f * std::sin(U.tAnim * 4.f);
        ui::radialGlow(U, x + 15.f, y + 12.f, 10.f, ui::rgb(0xF73E4E, (Uint8)(40 + 90 * bl)));
        ui::fillRRect(U, x + 11.5f, y + 8.5f, 7.f, 7.f, 3.5f, ui::rgb(0xF73E4E));
        lx += 14.f;
    }
    ui::drawText(U, label, lx, y + (24.f - ui::fh(U, ui::BOLD, 10.f)) * 0.5f, ui::BOLD, 10.f, c);
}

// One thick arc (triangle strip) in a single draw call. Angles in radians, 0 = 12 o'clock, clockwise.
static void ringArc(ui::Ctx& U, float cx, float cy, float r, float thick, float a0, float a1, ui::Color col) {
    if (a1 <= a0 + 0.001f) return;
    const int segs = std::max(2, (int)std::ceil((a1 - a0) / 0.09f));
    static thread_local std::vector<SDL_Vertex> v;
    static thread_local std::vector<int> idx;
    v.resize((size_t)(segs + 1) * 2);
    idx.resize((size_t)segs * 6);
    SDL_FColor fc{col.r / 255.f, col.g / 255.f, col.b / 255.f, col.a / 255.f * U.amul};
    const float ro = (r + thick * 0.5f) * U.sc, ri = (r - thick * 0.5f) * U.sc;
    for (int i = 0; i <= segs; ++i) {
        float a = a0 + (a1 - a0) * (float)i / (float)segs;
        float sx = std::sin(a), sy = -std::cos(a);
        v[(size_t)i * 2]     = SDL_Vertex{{cx * U.sc + sx * ro, cy * U.sc + sy * ro}, fc, {0, 0}};
        v[(size_t)i * 2 + 1] = SDL_Vertex{{cx * U.sc + sx * ri, cy * U.sc + sy * ri}, fc, {0, 0}};
    }
    for (int i = 0; i < segs; ++i) {
        int b = i * 2, o = i * 6;
        idx[(size_t)o] = b; idx[(size_t)o + 1] = b + 1; idx[(size_t)o + 2] = b + 2;
        idx[(size_t)o + 3] = b + 1; idx[(size_t)o + 4] = b + 3; idx[(size_t)o + 5] = b + 2;
    }
    SDL_RenderGeometry(U.ren, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

static std::string fmtDur(int sec) {
    sec = std::max(0, sec);
    char b[48];
    if (sec % 60 == 0) std::snprintf(b, sizeof(b), "%d min", sec / 60);
    else if (sec < 60) std::snprintf(b, sizeof(b), "%d sec", sec);
    else std::snprintf(b, sizeof(b), "%d min %d s", sec / 60, sec % 60);
    return b;
}

static float screenScale(SDL_Window* win, int fw, int fh) {
    const bool portrait = fw < fh;
    return Gfx::uiScale(win, fw, fh, portrait ? 380.f : 920.f, portrait ? 600.f : 540.f);
}
static void stdScale(ui::Ctx& U, int fw, int fh) {
    U.pxW = std::max(64, fw); U.pxH = std::max(64, fh);
    U.sc = screenScale(U.win, U.pxW, U.pxH);
    U.W = (float)U.pxW / U.sc; U.H = (float)U.pxH / U.sc;
}

static void card(ui::Ctx& U, float x, float y, float w, float h, ui::Color tint) {
    ui::gradRR(U, x, y, w, h, 16.f, ui::rgb(0x1C2745, 238), ui::rgb(0x121A2E, 240));
    ui::strokeRRect(U, x, y, w, h, 16.f, 1.1f, ui::rgb(0x4B78C0, 120));
    ui::hGrad(U, x + 16.f, y + 1.2f, w - 32.f, 1.3f, ui::withAlpha(tint, 150), ui::withAlpha(tint, 0));
}

static void tile(ui::Ctx& U, float x, float y, float sz, int icon, ui::Color tint) {
    ui::fillRRect(U, x, y, sz, sz, sz * 0.3f, ui::withAlpha(tint, 34));
    ui::strokeRRect(U, x, y, sz, sz, sz * 0.3f, 1.f, ui::withAlpha(tint, 130));
    ui::icon(U, icon, x + sz * 0.5f, y + sz * 0.5f, sz * 0.52f, tint, 1.f, 2.2f);
}

}  // namespace screens

// ============================================================================
//  ExamIntro: exam-style instructions + test details before a Live Test starts
// ============================================================================
namespace ExamIntro {
namespace {

struct EIState {
    bool open = false;
    bool busy = false;
    bool checked = false;
    bool nameFocus = false;
    RoomInfo room;
    std::string name;
    Ops ops;
    float scrollY = 0.f, contentH = 0.f, vpH = 0.f;
    std::string toast;
    float toastT = 0.f;
    bool toastIsError = false;
    float openT = 0.f;
    // wrapped instruction cache
    std::vector<std::vector<std::string>> instr;
    float instrW = 0.f, instrSc = 0.f;
    int words[2] = {0, 0};               // counted once on open (not every frame)
    float instrScroll = 0.f;
    SDL_FRect instrRect{0.f, 0.f, 0.f, 0.f};
    std::vector<std::string> topic[2];   // wrapped passage titles (cached per width)
    float topicW = 0.f, topicSc = 0.f;
    std::vector<std::string> declLines;  // cached declaration wrap
    float declW = 0.f, declSc = 0.f;
    ui::Ctx ui;
};
static EIState& EI() { static EIState s; return s; }

static std::string trimNameStr(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

static bool ready() {
    EIState& st = EI();
    return st.checked && !st.busy && !trimNameStr(st.name).empty();
}

static void tryStart() {
    EIState& st = EI();
    if (st.busy) return;
    std::string trimmed = trimNameStr(st.name);
    if (trimmed.empty()) { st.toast = "Please enter your name"; st.toastT = 2.4f; st.toastIsError = false; st.nameFocus = true; return; }
    if (!st.checked) { st.toast = "Tick the confirmation box to continue"; st.toastT = 2.4f; st.toastIsError = false; return; }
    st.name = trimmed;
    st.busy = true;
    if (st.ops.onStart) st.ops.onStart(trimmed);
}

static void appendName(std::string& dst, const std::string& txt) {
    size_t cp = 0;
    for (unsigned char c : dst) if ((c & 0xC0) != 0x80) ++cp;
    for (size_t i = 0; i < txt.size();) {
        unsigned char u = (unsigned char)txt[i];
        size_t n = ui::utf8SeqLen(txt, i);
        if (u >= 32 && u != 127) {
            if (cp >= 32) break;
            dst.append(txt, i, n);
            ++cp;
        }
        i += n;
    }
}

static std::vector<std::string> buildInstructions(const TestSettings& ts) {
    std::vector<std::string> v;
    const int ns = sessionCount(ts);
    v.push_back("Read every detail on this page before you begin. The timer starts the moment you press Start Exam and it cannot be paused.");
    v.push_back("Type the paragraph shown on screen exactly as written, including punctuation and capital letters.");
    auto bsText = [](const SessionRules& r) -> std::string {
        return r.useBackspace ? (r.backspaceWordLock ? "backspace works only inside the current word" : "backspace is allowed")
                              : "backspace is disabled - every key counts";
    };
    auto ruleText = [&](const SessionRules& r, int langIdx) -> std::string {
        std::string s = bsText(r);
        s += ", current word highlight " + std::string(r.highlightRunning ? "on" : "off");
        s += ", wrong word highlight " + std::string(r.highlightWrong ? "on" : "off");
        s += ", colours " + std::string(r.colorCorrect ? "on" : "off");
        s += ", " + std::string(sessionLanguage(ts, langIdx) == "hi" ? "Hindi" : "English");
        return s;
    };
    if (ns == 1) {
        std::string t = ruleText(sessionRules(ts, 0), 0);
        t[0] = (char)std::toupper((unsigned char)t[0]);
        v.push_back(t + ".");
    } else {
        v.push_back("Each session has its own rules. Session 1: " + ruleText(sessionRules(ts, 0), 0) + ".");
        v.push_back("Session 2: " + ruleText(sessionRules(ts, 1), 1) + ".");
    }
    if (ns > 1)
        v.push_back("This test has " + std::to_string(ns) + " sessions. Session 2 begins automatically after a " +
                    screens::fmtDur(ts.breakSec) + " break. Your final result is the average of both sessions.");
    v.push_back("Stay on the exam screen. Closing the app or leaving the test ends your attempt.");
    std::string rank = "Results are ranked by net WPM first, then accuracy.";
    if (hasQualifyTargets(ts)) {
        rank += " To qualify you need";
        if (ts.targetWpm > 0) rank += " " + std::to_string(ts.targetWpm) + " WPM";
        if (ts.targetWpm > 0 && ts.targetAccuracy > 0) rank += " and";
        if (ts.targetAccuracy > 0) rank += " " + std::to_string(ts.targetAccuracy) + "% accuracy";
        rank += ".";
    }
    v.push_back(rank);
    v.push_back("When you finish, you will see the live leaderboard and the test status for everyone who joined.");
    return v;
}

// Fills and outlines a shape given by its left/right edge at each height (one draw call for the fill).
template <class FL, class FR>
static void edgeShape(ui::Ctx& U, float y0, float y1, FL left, FR right, ui::Color top, ui::Color bot, ui::Color line) {
    const int n = std::max(8, (int)((y1 - y0) / 2.f));
    static thread_local std::vector<SDL_Vertex> v;
    static thread_local std::vector<int> idx;
    v.clear(); idx.clear();
    v.reserve((size_t)(n + 1) * 2 + (size_t)(n + 2) * 8);
    idx.reserve((size_t)n * 6 + (size_t)(n + 2) * 12);
    for (int i = 0; i <= n; ++i) {
        const float t = (float)i / (float)n, y = y0 + (y1 - y0) * t;
        const ui::Color c = ui::lerpC(top, bot, t);
        const SDL_FColor fc{c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f * U.amul};
        v.push_back(SDL_Vertex{SDL_FPoint{left(y) * U.sc, y * U.sc}, fc, SDL_FPoint{0.f, 0.f}});
        v.push_back(SDL_Vertex{SDL_FPoint{right(y) * U.sc, y * U.sc}, fc, SDL_FPoint{0.f, 0.f}});
        if (i < n) { const int b = i * 2; for (int k : {b, b + 1, b + 2, b + 1, b + 3, b + 2}) idx.push_back(k); }
    }
    // outline goes into the same buffers, so fill + border cost a single draw call
    const SDL_FColor lc{line.r / 255.f, line.g / 255.f, line.b / 255.f, line.a / 255.f * U.amul};
    auto seg = [&](float ax, float ay, float bx, float by) {
        const float dx = bx - ax, dy = by - ay, len = std::hypot(dx, dy);
        if (len < 0.001f) return;
        const float nx = -dy / len * 0.6f, ny = dx / len * 0.6f;
        const int base = (int)v.size();
        for (const SDL_FPoint& q : {SDL_FPoint{ax + nx, ay + ny}, SDL_FPoint{bx + nx, by + ny}, SDL_FPoint{bx - nx, by - ny}, SDL_FPoint{ax - nx, ay - ny}})
            v.push_back(SDL_Vertex{SDL_FPoint{q.x * U.sc, q.y * U.sc}, lc, SDL_FPoint{0.f, 0.f}});
        for (int k : {0, 1, 2, 0, 2, 3}) idx.push_back(base + k);
    };
    float py = y0, pl = left(y0), pr = right(y0);
    seg(pl, y0, pr, y0);
    for (int i = 1; i <= n; ++i) {
        const float y = y0 + (y1 - y0) * (float)i / (float)n, l = left(y), r = right(y);
        seg(pl, py, l, y);
        seg(pr, py, r, y);
        py = y; pl = l; pr = r;
    }
    seg(pl, y1, pr, y1);
    SDL_RenderGeometry(U.ren, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}
// How far a rounded corner of radius r pulls the edge inwards at height y.
static float cornerInset(float y, float y0, float y1, float r) {
    const float d = std::max({0.f, y0 + r - y, y - (y1 - r)});
    return r - std::sqrt(std::max(0.f, r * r - d * d));
}

}  // namespace

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const RoomInfo& room,
          const std::string& defaultName, const Ops& ops) {
    EIState& st = EI();
    st.ui.win = win;
    st.ui.ren = ren;
    st.room = room;
    st.name = defaultName;
    st.ops = ops;
    st.busy = false;
    st.checked = false;
    st.nameFocus = st.name.empty();
    st.scrollY = 0.f;
    st.toastT = 0.f;
    st.openT = 0.f;
    st.instr.clear();
    st.instrW = 0.f;
    for (int i = 0; i < 2; ++i) st.words[i] = ui::countWords(sessionPassageText(st.room.settings, i));
    st.instrScroll = 0.f;
    st.topicW = 0.f;
    st.declLines.clear();
    st.declW = 0.f;
    st.instrRect = SDL_FRect{0.f, 0.f, 0.f, 0.f};
    st.open = true;
    st.ui.tAnim = 0.f;
    screens::stdScale(st.ui, fw, fh);
    if (win) SDL_StartTextInput(win);
}

void close() {
    EIState& st = EI();
    if (!st.open) return;
    st.open = false;
    st.busy = false;
    if (st.ui.win) SDL_StopTextInput(st.ui.win);
}
bool isOpen() { return EI().open; }
void resetAssets() { ui::releaseAssets(EI().ui); Gfx::releaseIcons(); }
void setBusy(bool busy) { EI().busy = busy; }
void showError(const std::string& msg) {
    EI().busy = false;
    EI().toast = msg;
    EI().toastT = 3.8f;
    EI().toastIsError = true;
}

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    EIState& st = EI();
    if (!st.open) return;
    screens::stdScale(st.ui, fw, fh);
    const float vx = lx / st.ui.sc, vy = ly / st.ui.sc;
    switch (e.type) {
    case SDL_EVENT_TEXT_INPUT:
        if (st.nameFocus && e.text.text) appendName(st.name, e.text.text);
        break;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e.key.key;
        SDL_Keymod m = e.key.mod;
        bool ctrl = (m & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
        if (k == SDLK_ESCAPE || k == SDLK_AC_BACK) {
            if (st.nameFocus) st.nameFocus = false;
            else if (!st.busy && st.ops.onBack) st.ops.onBack();
            return;
        }
        if (st.nameFocus) {
            if (k == SDLK_BACKSPACE) TTS::Utils::popLastUtf8(st.name);
            else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) st.nameFocus = false;
            else if (k == SDLK_V && ctrl) {
                if (char* clip = SDL_GetClipboardText()) { appendName(st.name, clip); SDL_free(clip); }
            } else if (!e.key.repeat && (!st.ui.win || !SDL_TextInputActive(st.ui.win))) {
                char ch = 0;
                if (!ctrl && ui::keyToChar(k, m, ch)) appendName(st.name, std::string(1, ch));
            }
        } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && ready()) {
            tryStart();
        }
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        (ui::ptIn(st.instrRect, st.ui.mx, st.ui.my) ? st.instrScroll : st.scrollY) -= e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f) * 42.f;
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (st.ui.seenFinger && e.motion.which == SDL_TOUCH_MOUSEID) break;
        if (st.ui.down) {
            if (!st.ui.dragging && std::hypot(vx - st.ui.downX, vy - st.ui.downY) > 8.f) st.ui.dragging = true;
            if (st.ui.dragging) (ui::ptIn(st.instrRect, st.ui.downX, st.ui.downY) ? st.instrScroll : st.scrollY) -= (vy - st.ui.my);
        }
        st.ui.mx = vx; st.ui.my = vy;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            st.ui.mx = st.ui.downX = vx; st.ui.my = st.ui.downY = vy;
            st.ui.down = true; st.ui.dragging = false;
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        st.ui.seenFinger = true;
        if (st.ui.hasActiveFinger) break;
        st.ui.hasActiveFinger = true;
        st.ui.activeFinger = e.tfinger.fingerID;
        st.ui.mx = st.ui.downX = vx; st.ui.my = st.ui.downY = vy;
        st.ui.down = true; st.ui.dragging = false;
        break;
    case SDL_EVENT_FINGER_MOTION:
        st.ui.seenFinger = true;
        if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) break;
        if (st.ui.down) {
            if (!st.ui.dragging && std::hypot(vx - st.ui.downX, vy - st.ui.downY) > 8.f) st.ui.dragging = true;
            if (st.ui.dragging) (ui::ptIn(st.instrRect, st.ui.downX, st.ui.downY) ? st.instrScroll : st.scrollY) -= (vy - st.ui.my);
        }
        st.ui.mx = vx; st.ui.my = vy;
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED: {
        bool isMouse = (e.type == SDL_EVENT_MOUSE_BUTTON_UP);
        if (isMouse && (e.button.button != SDL_BUTTON_LEFT || (st.ui.seenFinger && e.button.which == SDL_TOUCH_MOUSEID))) break;
        if (!isMouse) {
            st.ui.seenFinger = true;
            if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) break;
            st.ui.hasActiveFinger = false;
        }
        st.ui.mx = vx; st.ui.my = vy;
        bool tap = (e.type != SDL_EVENT_FINGER_CANCELED) && st.ui.down && !st.ui.dragging;
        st.ui.down = false; st.ui.dragging = false;
        if (tap) {
            bool hitAny = false;
            for (size_t i = st.ui.hits.size(); i-- > 0;) {
                if (ui::ptIn(st.ui.hits[i].r, vx, vy)) { auto fn = st.ui.hits[i].fn; fn(); hitAny = true; return; }
            }
            if (!hitAny) st.nameFocus = false;
        }
        break;
    }
    default: break;
    }
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh) {
    EIState& st = EI();
    if (!st.open || !ren) return false;
    if (!std::isfinite(dt) || dt < 0.f) dt = 0.016f;
    ui::Ctx& U = st.ui;
    U.ren = ren;
    float oldSc = U.sc;
    screens::stdScale(U, fw, fh);
    if (std::fabs(oldSc - U.sc) > 0.01f) ui::releaseAssets(U);
    ++U.frame;
    U.dt = std::clamp(dt, 0.001f, 0.05f);
    U.tAnim += U.dt;
    U.amul = 1.f;
    st.openT += U.dt;
    if (st.toastT > 0.f) st.toastT = std::max(0.f, st.toastT - dt);
    U.hits.clear();
    U.hasClip = false;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    const float W = U.W, H = U.H;
    const TestSettings& ts = st.room.settings;
    const bool live = (ts.roomMode == "live");
    const ui::Color accent = live ? ui::GOLD : ui::CYAN;
    const int ns = sessionCount(ts);

    screens::drawBackdrop(U, W, H, 8);

    // ---- top bar ----
    const float topH = 64.f;
    ui::gradRR(U, 0, 0, W, topH, 0.f, ui::rgb(0x18223A, 236), ui::rgb(0x0F1626, 236));
    ui::hGrad(U, 0, topH - 1.2f, W, 1.2f, ui::withAlpha(ui::rgb(0x4F7FCC), 120), ui::withAlpha(ui::rgb(0x8359F7), 90));
    screens::brand(U, 24.f, (topH - ui::fh(U, ui::BOLD, 20.f)) * 0.5f);
    {
        float bx = 24.f + ui::textW(U, "TYPING MAESTRO", ui::BOLD, 20.f) + 14.f;
        screens::liveChip(U, bx, (topH - 24.f) * 0.5f, live ? "LIVE TEST" : "ROOM TEST", ui::rgb(0xF5B731), live);
    }
    {
        const float bw = 112.f, bh = 38.f;
        SDL_FRect b{W - 24.f - bw, (topH - bh) * 0.5f, bw, bh};
        bool hov = ui::ptIn(b, U.mx, U.my);
        float ha = ui::animTo(U, "ei.back", hov ? 1.f : 0.f, 14.f);
        ui::fillRRect(U, b.x, b.y, b.w, b.h, 12.f, ui::lerpC(ui::rgb(0x1F2B47), ui::rgb(0x5E181E), ha));
        ui::strokeRRect(U, b.x, b.y, b.w, b.h, 12.f, 1.1f, ui::lerpC(ui::rgb(0x4B78C0, 150), ui::RED, ha));
        ui::labelIcon(U, b, "Back", ui::SEMI, 12.5f, ui::PUREW, Gfx::IC_ARROW_RIGHT, 14.f, false, 0.f, 1.f);
        if (!st.busy) ui::addHit(U, b, [] { if (EI().ops.onBack) EI().ops.onBack(); });
    }

    const bool wide = (W >= 900.f);
    const float maxContentW = wide ? 1280.f : 760.f;
    const float pad = std::max(24.f, (W - maxContentW) * 0.5f), gapC = 18.f;
    const float panelW = wide ? (W - pad * 2.f - gapC) * 0.5f : 0.f;
    const float mainX = pad, mainW = wide ? (W - pad * 2.f - gapC - panelW) : (W - pad * 2.f);
    const float panelX = mainX + mainW + gapC;
    const float areaY = topH + 12.f, areaH = H - areaY - 12.f;
    auto langName = [](const std::string& l) { return l == "hi" ? std::string("Hindi") : std::string("English"); };

    // ---------- candidate panel (declaration + start) ----------
    auto getDeclLines = [&](float maxW) -> const std::vector<std::string>& {
        if (st.declLines.empty() || std::fabs(st.declW - maxW) > 0.5f || std::fabs(st.declSc - U.sc) > 0.001f) {
            static const std::string kDecl = "I have read and understood all the instructions and test details above. I am ready to begin the exam.";
            st.declLines = ui::wrapLines(U, kDecl, ui::MED, 11.5f, maxW);
            st.declW = maxW;
            st.declSc = U.sc;
        }
        return st.declLines;
    };
    auto drawPanel = [&](float x, float y, float w) -> float {
        const float inner = 18.f;
        const float lineH = 15.f;
        const auto& lines = getDeclLines(w - inner * 2.f - 36.f);
        const float h = 196.f + std::max(46.f, (float)lines.size() * lineH + 8.f);
        screens::card(U, x, y, w, h, accent);
        float cy = y + 14.f;
        ui::icon(U, Gfx::IC_USER, x + inner + 7.f, cy + 8.f, 14.f, accent, 1.f, 2.1f);
        ui::drawText(U, "CANDIDATE DETAILS", x + inner + 21.f, cy + 2.f, ui::BOLD, 10.f, ui::rgb(0xA2B5D0));
        cy += 24.f;
        ui::drawText(U, "Your name", x + inner, cy, ui::MED, 10.5f, ui::GREY);
        cy += 18.f;
        SDL_FRect in{x + inner, cy, w - inner * 2.f, 38.f};
        float fa = ui::animTo(U, "ei.name", st.nameFocus ? 1.f : 0.f, 12.f);
        ui::fillRRect(U, in.x, in.y, in.w, in.h, 12.f, ui::rgb(0x0C111E));
        ui::strokeRRect(U, in.x, in.y, in.w, in.h, 12.f, 1.3f, ui::lerpC(ui::rgb(0x41527A), accent, fa));
        float tx = in.x + 14.f, ty = in.y + (in.h - ui::fh(U, ui::SEMI, 14.f)) * 0.5f;
        if (st.name.empty()) ui::drawText(U, "Type your name...", tx, ty, ui::REG, 14.f, ui::rgb(0x6F809D));
        else tx += ui::drawText(U, ui::clipToW(U, st.name, ui::SEMI, 14.f, in.w - 30.f), tx, ty, ui::SEMI, 14.f, ui::PUREW);
        if (st.nameFocus && ((SDL_GetTicks() / 530) & 1) == 0) ui::fillRRect(U, tx + 2.f, in.y + 11.f, 1.8f, in.h - 22.f, 0.9f, accent);
        ui::icon(U, Gfx::IC_PENCIL, in.x + in.w - 18.f, in.y + in.h * 0.5f, 13.f, ui::rgb(0x7F93B4), 1.f, 2.1f);
        ui::addHit(U, in, [] { EI().nameFocus = true; if (EI().ui.win) SDL_StartTextInput(EI().ui.win); });
        cy += in.h + 12.f;

        // declaration checkbox
        float rowH = std::max(46.f, (float)lines.size() * lineH + 8.f);
        SDL_FRect row{x + inner - 6.f, cy - 4.f, w - inner * 2.f + 12.f, rowH + 8.f};
        bool hov = ui::ptIn(row, U.mx, U.my);
        float ha = ui::animTo(U, "ei.declHov", hov ? 1.f : 0.f, 12.f);
        ui::fillRRect(U, row.x, row.y, row.w, row.h, 12.f, ui::lerpC(ui::rgb(0x151D30), ui::rgb(0x1D2842), ha));
        ui::strokeRRect(U, row.x, row.y, row.w, row.h, 12.f, 1.f,
                        st.checked ? ui::withAlpha(ui::GREEN, 170) : ui::rgb(0x41527A, 150));
        ui::drawCheckbox(U, x + inner + 2.f, cy + 6.f, 22.f, st.checked, ui::GREEN, "ei.chk");
        for (size_t i = 0; i < lines.size(); ++i)
            ui::drawText(U, lines[i], x + inner + 36.f, cy + 4.f + (float)i * lineH, ui::MED, 11.5f,
                         st.checked ? ui::WHITE : ui::rgb(0xB5C7E0));
        ui::addHit(U, row, [] { EI().checked = !EI().checked; });
        cy += rowH + 12.f;

        // start button
        SDL_FRect sb{x + inner, cy, w - inner * 2.f, 42.f};
        bool can = ready();
        bool sh = can && ui::ptIn(sb, U.mx, U.my);
        float sha = ui::animTo(U, "ei.start", sh ? 1.f : 0.f, 14.f);
        float ca = ui::animTo(U, "ei.can", can ? 1.f : 0.f, 10.f, 0.f);
        if (ca > 0.02f) ui::shadow(U, sb.x, sb.y + 2.f, sb.w, sb.h, 13.f, 4.f, 12.f, ui::rgb(0x6A8CFF), 0.30f * ca);
        ui::gradRR(U, sb.x, sb.y, sb.w, sb.h, 13.f, ui::lerpC(ui::rgb(0x2B3652), ui::lerpC(ui::rgb(0x7A45E0), ui::rgb(0x9560F5), sha), ca),
                   ui::lerpC(ui::rgb(0x252F49), ui::lerpC(ui::rgb(0x2390C4), ui::rgb(0x2FB4E0), sha), ca));
        if (st.busy) ui::labelIcon(U, sb, "Joining...", ui::BOLD, 14.f, ui::PUREW, Gfx::IC_REFRESH, 16.f, false);
        else ui::labelIcon(U, sb, "Start Exam", ui::BOLD, 14.5f, can ? ui::PUREW : ui::rgb(0x7C8CA8), Gfx::IC_ARROW_RIGHT, 18.f, true,
                           can ? 3.f * sha + 1.2f * std::sin(U.tAnim * 4.f) : 0.f);
        ui::addHit(U, sb, [] { tryStart(); });
        cy += sb.h + 6.f;
        ui::drawCentered(U, st.checked ? "Your timer starts immediately." : "Tick the box above to unlock the exam.",
                         SDL_FRect{x, cy, w, 16.f}, ui::REG, 10.f, ui::rgb(0x8B9BB2));
        return h;
    };

    // ---------- instructions card (wrapped lines cached per width) ----------
    auto drawInstr = [&](float x, float y, float w, float fixedH) -> float {
        const float tw = w - 56.f, lh = 14.f;
        if (st.instr.empty() || std::fabs(st.instrW - tw) > 0.5f || std::fabs(st.instrSc - U.sc) > 0.001f) {
            st.instr.clear();
            for (const auto& s : buildInstructions(ts)) st.instr.push_back(ui::wrapLines(U, s, ui::REG, 10.8f, tw));
            st.instrW = tw; st.instrSc = U.sc;
        }
        float body = 0.f;
        for (const auto& l : st.instr) body += std::max(18.f, (float)l.size() * lh) + 8.f;
        const float h = fixedH > 0.f ? fixedH : body + 48.f;
        screens::card(U, x, y, w, h, ui::GOLD);
        ui::icon(U, Gfx::IC_CLIPBOARD, x + 25.f, y + 21.f, 14.f, ui::GOLD, 1.f, 2.1f);
        ui::drawText(U, "READ CAREFULLY", x + 39.f, y + 15.f, ui::BOLD, 10.5f, ui::GOLD);
        const SDL_FRect view{x + 4.f, y + 38.f, w - 8.f, std::max(20.f, h - 44.f)};
        const float maxS = std::max(0.f, body - view.h);
        st.instrScroll = std::clamp(st.instrScroll, 0.f, maxS);
        st.instrRect = maxS > 0.f ? view : SDL_FRect{0.f, 0.f, 0.f, 0.f};
        if (fixedH > 0.f) ui::clipRect(U, view);
        float ly = view.y + 2.f - st.instrScroll;
        for (size_t i = 0; i < st.instr.size(); ++i) {
            const SDL_FRect n{x + 16.f, ly - 1.f, 18.f, 18.f};
            ui::fillRRect(U, n.x, n.y, n.w, n.h, 9.f, ui::withAlpha(ui::GOLD, 34));
            ui::drawCentered(U, std::to_string(i + 1), n, ui::BOLD, 9.f, ui::GOLD);
            for (size_t k = 0; k < st.instr[i].size(); ++k)
                ui::drawText(U, st.instr[i][k], x + 42.f, ly + (float)k * lh, ui::REG, 10.8f, ui::rgb(0xD3E0F2));
            ly += std::max(18.f, (float)st.instr[i].size() * lh) + 8.f;
        }
        if (fixedH > 0.f) {
            SDL_SetRenderClipRect(ren, nullptr);
            if (maxS > 0.f) {
                const float th = std::max(24.f, view.h * view.h / body);
                ui::fillRRect(U, x + w - 7.f, view.y + (view.h - th) * st.instrScroll / maxS, 3.f, th, 1.5f, ui::rgb(0x94A3B8, 110));
            }
        }
        return h;
    };

    // ---------- left: title, overview, session schedule ----------
    SDL_FRect vp{mainX - 4.f, areaY, mainW + 8.f, areaH};
    st.vpH = vp.h;
    st.scrollY = std::clamp(st.scrollY, 0.f, std::max(0.f, st.contentH - vp.h));
    ui::clipRect(U, vp);
    U.hasClip = true;
    U.hitClip = vp;
    const float origin = vp.y - st.scrollY;
    float y = origin;
    auto enter = [&](int idx) {
        float e = ui::easeOut((st.openT - 0.05f * (float)idx) / 0.4f);
        U.amul = e;
        return (1.f - e) * 12.f;
    };
    const bool diffLang = ns > 1 && sessionLanguage(ts, 0) != sessionLanguage(ts, 1);
    const std::string langVal = diffLang ? langName(sessionLanguage(ts, 0)) + " + " + langName(sessionLanguage(ts, 1))
                                         : langName(sessionLanguage(ts, 0));
    {
        float yy = y + enter(0);
        ui::drawText(U, "EXAM INSTRUCTIONS", mainX, yy, ui::BOLD, 10.f, accent);
        ui::drawText(U, ui::clipToW(U, displayTestName(ts, st.room.hostName), ui::BOLD, 24.f, mainW), mainX, yy + 14.f, ui::BOLD, 24.f, ui::PUREW);
        std::string by = "Conducted by " + (st.room.hostName.empty() ? std::string("Host") : st.room.hostName) + "  -  " + langVal + " typing test";
        ui::drawText(U, ui::clipToW(U, by, ui::MED, 11.f, mainW), mainX, yy + 46.f, ui::MED, 11.f, ui::GREY);
        y += 70.f;
    }
    {
        float off = enter(1);
        struct T { int ic; const char* lbl; std::string val; ui::Color c; } t[4] = {
            {Gfx::IC_CLIPBOARD, "SESSIONS", std::to_string(ns), ui::CYAN},
            {Gfx::IC_TIMER, "TOTAL TIME", screens::fmtDur(totalTestSeconds(ts)), ui::GOLD},
            {Gfx::IC_GAUGE, "TARGET SPEED", ts.targetWpm > 0 ? std::to_string(ts.targetWpm) + " WPM" : std::string("None"), ui::rgb(0xF79A3E)},
            {Gfx::IC_GLOBE, diffLang ? "LANGUAGES" : "LANGUAGE", langVal, ui::GREEN}};
        const int cols = (mainW >= 600.f) ? 4 : 2;
        const float g = 10.f, tw = (mainW - g * (cols - 1)) / cols, th = 60.f;
        for (int i = 0; i < 4; ++i) {
            float tx = mainX + (float)(i % cols) * (tw + g), ty = y + off + (float)(i / cols) * (th + g);
            screens::card(U, tx, ty, tw, th, t[i].c);
            screens::tile(U, tx + 10.f, ty + 14.f, 32.f, t[i].ic, t[i].c);
            ui::drawText(U, t[i].lbl, tx + 50.f, ty + 12.f, ui::BOLD, 8.5f, ui::rgb(0x98AAC3));
            ui::drawText(U, ui::clipToW(U, t[i].val, ui::BOLD, 14.f, tw - 56.f), tx + 50.f, ty + 30.f, ui::BOLD, 14.f, t[i].c);
        }
        y += (float)(4 / cols) * (th + g);
    }
    {
        const float off = enter(2), yy = y + off;
        const bool two = ns > 1;
        const int rulesN = two ? 5 : 6, ruleCols = two ? 1 : 2, ruleRows = (rulesN + ruleCols - 1) / ruleCols;
        const float headH = two ? 188.f : 112.f;
        const float natural = 40.f + headH + (float)ruleRows * 38.f + 16.f;
        const float used = y - origin;
        const float h = std::max(natural, wide ? std::min(areaH - used, natural + 120.f) : natural);   // fill, without over-stretching
        screens::card(U, mainX, yy, mainW, h, ui::CYAN);
        ui::icon(U, Gfx::IC_CLIPBOARD, mainX + 25.f, yy + 21.f, 14.f, ui::CYAN, 1.f, 2.1f);
        ui::drawText(U, "SESSION SCHEDULE", mainX + 39.f, yy + 15.f, ui::BOLD, 10.5f, ui::CYAN);

        const float py = yy + 40.f, ph = h - 50.f, py1 = py + ph;
        const float cx = mainX + mainW * 0.5f;
        const float midW = std::clamp(mainW * 0.17f, 108.f, 140.f);
        const float x0 = mainX + 10.f, x1 = mainX + mainW - 10.f;
        const float xN = two ? cx - midW * 0.5f - 8.f : x1;   // narrow top edge (beside the break shield)
        const float xF = two ? cx - 4.f : x1;                 // full-width lower edge (stem of the Y)
        const float topW = xN - x0, fullW = xF - x0;
        const float bendA = py + 98.f, bendB = bendA + (xF - xN), k = 14.f;
        if (two && (std::fabs(st.topicW - topW) > 0.5f || std::fabs(st.topicSc - U.sc) > 0.001f)) st.topicW = 0.f;
        if (st.topicW == 0.f || std::fabs(st.topicSc - U.sc) > 0.001f) {
            for (int i = 0; i < ns; ++i) {
                std::string t = sessionPassageTopic(ts, i);
                st.topic[i] = ui::wrapLines(U, t.empty() ? std::string("Custom Text") : t, ui::BOLD, 15.f, topW - 24.f);
            }
            st.topicW = topW; st.topicSc = U.sc;
        }
        // inner edge of the left card: straight, then a soft diagonal into the stem
        auto inner = [&](float yv) {
            float x = xN;
            if (two) {
                if (yv >= bendB + k) x = xF;
                else if (yv > bendB - k) x = xF - (bendB + k - yv) * (bendB + k - yv) / (4.f * k);
                else if (yv >= bendA + k) x = xN + (yv - bendA);
                else if (yv > bendA - k) x = xN + (yv - bendA + k) * (yv - bendA + k) / (4.f * k);
            }
            return x - cornerInset(yv, py, py1, 14.f);
        };
        auto outer = [&](float yv) { return x0 + cornerInset(yv, py, py1, 14.f); };

        for (int i = 0; i < ns; ++i) {
            const ui::Color bc = i ? ui::rgb(0xB59CFF) : ui::GOLD;
            const ui::Color cTop = i ? ui::rgb(0x23254F) : ui::rgb(0x302822), cBot = ui::rgb(0x131A2E);
            const ui::Color edge = ui::withAlpha(bc, 135);
            if (i == 0) edgeShape(U, py, py1, outer, inner, cTop, cBot, edge);
            else edgeShape(U, py, py1, [&](float v) { return 2.f * cx - inner(v); }, [&](float v) { return 2.f * cx - outer(v); }, cTop, cBot, edge);

            const float x = i ? 2.f * cx - xN : x0;          // header block
            const std::string tag = "SESSION " + std::to_string(i + 1);
            const float tagW = ui::textW(U, tag, ui::BOLD, 10.f) + 22.f;
            const SDL_FRect tr{x + 12.f, py + 12.f, tagW, 22.f};
            ui::fillRRect(U, tr.x, tr.y, tr.w, tr.h, 11.f, i ? ui::rgb(0x6A4CE0) : ui::rgb(0xE0A72D));
            ui::drawCentered(U, tag, tr, ui::BOLD, 10.f, i ? ui::PUREW : ui::rgb(0x1A1304));
            const std::string d = screens::fmtDur(sessionDurationMin(ts, i) * 60);
            const SDL_FRect dr{tr.x + tr.w + 6.f, tr.y, ui::textW(U, d, ui::BOLD, 10.f) + 34.f, 22.f};
            ui::box(U, dr.x, dr.y, dr.w, dr.h, 11.f, 1.f, ui::withAlpha(bc, 150), ui::withAlpha(bc, 20));
            ui::icon(U, Gfx::IC_CLOCK, dr.x + 13.f, dr.y + 11.f, 11.f, bc, 1.f, 2.1f);
            ui::drawText(U, d, dr.x + 23.f, dr.y + (22.f - ui::fh(U, ui::BOLD, 10.f)) * 0.5f, ui::BOLD, 10.f, bc);
            float ty = py + 44.f;
            for (size_t n = 0; n < st.topic[i].size() && n < 2; ++n, ty += 19.f)
                ui::drawText(U, ui::clipToW(U, st.topic[i][n], ui::BOLD, 15.f, topW - 24.f), x + 12.f, ty, ui::BOLD, 15.f, ui::PUREW);
            ui::drawText(U, std::to_string(st.words[i]) + " words  -  " + langName(sessionLanguage(ts, i)), x + 12.f, ty + 3.f, ui::MED, 10.f, ui::rgb(0x9FB2CC));

            // rules use the full width of the lower part
            const float lx = i ? 2.f * cx - xF : x0;
            const float ruleY = py + headH;
            ui::icon(U, Gfx::IC_KEY, lx + 19.f, ruleY - 14.f, 12.f, bc, 1.f, 2.1f);
            ui::drawText(U, "TEST RULES", lx + 31.f, ruleY - 20.f, ui::BOLD, 9.5f, ui::PUREW);
            const SessionRules sr = sessionRules(ts, i);
            const ui::Color offC = ui::rgb(0xF87171);
            struct R { int ic; const char* k; std::string v; ui::Color c; } rules[6] = {
                {Gfx::IC_DELETE, "Backspace", sr.useBackspace ? (sr.backspaceWordLock ? "Current word only" : "Allowed") : "Disabled",
                 sr.useBackspace ? (sr.backspaceWordLock ? ui::GOLD : ui::GREEN) : ui::RED},
                {Gfx::IC_TYPE, "Highlight current word", sr.highlightRunning ? "On" : "Off", sr.highlightRunning ? ui::GREEN : offC},
                {Gfx::IC_X, "Highlight wrong word", sr.highlightWrong ? "On" : "Off", sr.highlightWrong ? ui::GREEN : offC},
                {Gfx::IC_CHECK, "Correct / wrong colours", sr.colorCorrect ? (sr.colorWrong ? "On" : "Correct only") : "Off", sr.colorCorrect ? ui::GREEN : offC},
                {Gfx::IC_GLOBE, "Language", langName(sessionLanguage(ts, i)), ui::CYAN},
                {Gfx::IC_KEYBOARD, "Ranking", "Net WPM, then accuracy", ui::GOLD}};
            const float cw = (fullW - 20.f) / ruleCols;
            const float rowH = (py1 - ruleY - 8.f) / (float)ruleRows;   // spread to the bottom
            for (int n = 0; n < rulesN; ++n) {
                const float rx = lx + 10.f + (float)(n % ruleCols) * cw;
                const float ry = ruleY + (float)(n / ruleCols) * rowH + std::max(0.f, (rowH - 32.f) * 0.5f);
                screens::tile(U, rx + 2.f, ry + 2.f, 28.f, rules[n].ic, rules[n].c);
                ui::drawText(U, ui::clipToW(U, rules[n].k, ui::MED, 10.f, cw - 42.f), rx + 40.f, ry + 1.f, ui::MED, 10.f, ui::GREY);
                ui::drawText(U, ui::clipToW(U, rules[n].v, ui::SEMI, 12.f, cw - 42.f), rx + 40.f, ry + 16.f, ui::SEMI, 12.f, rules[n].c);
            }
        }
        if (two) {   // pointed break shield sitting in the fork of the Y
            const float by = py, bend = py + 94.f, tip = bendA + midW * 0.5f - 2.f, hw = midW * 0.5f;
            auto half = [&](float v) {
                const float w = v <= bend ? hw : hw * std::max(0.04f, (tip - v) / (tip - bend));
                return w - cornerInset(v, by, tip + 40.f, 16.f);
            };
            edgeShape(U, by, tip, [&](float v) { return cx - half(v); }, [&](float v) { return cx + half(v); },
                      ui::rgb(0x333D5C), ui::rgb(0x1A213A), ui::rgb(0x9977F7, 150));
            ui::icon(U, Gfx::IC_TIMER, cx, by + 19.f, 22.f, ui::rgb(0xD6C8FF), 1.f, 2.1f);
            ui::drawCentered(U, "BREAK", SDL_FRect{cx - hw, by + 34.f, midW, 13.f}, ui::BOLD, 9.5f, ui::rgb(0xB59CFF));
            ui::drawCentered(U, screens::fmtDur(ts.breakSec), SDL_FRect{cx - hw, by + 50.f, midW, 20.f}, ui::BOLD, 17.f, ui::PUREW);
            ui::drawCentered(U, "Session 2 starts", SDL_FRect{cx - hw, by + 76.f, midW, 12.f}, ui::MED, 9.f, ui::rgb(0xA9B8D4));
            ui::drawCentered(U, "automatically", SDL_FRect{cx - hw, by + 89.f, midW, 12.f}, ui::MED, 9.f, ui::rgb(0xA9B8D4));
        }
        y += h;
    }

    if (!wide) {   // narrow screens: stack instructions and candidate details below
        y += 12.f + enter(3);
        y += drawInstr(mainX, y, mainW, 0.f) + 12.f;
        y += drawPanel(mainX, y, mainW) + 8.f;
    }
    U.amul = 1.f;
    st.contentH = y - origin;
    U.hasClip = false;
    SDL_SetRenderClipRect(ren, nullptr);

    if (st.contentH > vp.h + 2.f) {
        float trackH = vp.h - 8.f, thumbH = std::max(28.f, trackH * vp.h / st.contentH);
        float prog = st.scrollY / std::max(1.f, st.contentH - vp.h);
        ui::fillRRect(U, vp.x + vp.w - 3.f, vp.y + 4.f + (trackH - thumbH) * prog, 3.f, thumbH, 1.5f, ui::rgb(0x94A3B8, 95));
    }

    if (wide) {   // right column: instructions on top, candidate details underneath
        U.amul = ui::easeOut((st.openT - 0.2f) / 0.4f);
        const float ph = 196.f + std::max(46.f, (float)getDeclLines(panelW - 72.f).size() * 15.f + 8.f);
        const float ih = std::max(120.f, areaH - ph - 12.f);
        drawInstr(panelX, areaY, panelW, ih);
        drawPanel(panelX, areaY + ih + 12.f, panelW);
        U.amul = 1.f;
    }

    if (st.toastT > 0.f && !st.toast.empty()) {
        float ta = std::min(1.f, st.toastT * 2.5f);
        float maxTw = std::max(80.f, W - 24.f);
        std::string msg = ui::clipToW(U, st.toast, ui::SEMI, 12.f, maxTw - 32.f);
        float tws = std::min(maxTw, ui::textW(U, msg, ui::SEMI, 12.f) + 32.f);
        float tx = (W - tws) * 0.5f, ty = H - 56.f;
        ui::Color tc = st.toastIsError ? ui::RED : ui::GOLD;
        ui::box(U, tx, ty, tws, 34.f, 17.f, 1.2f, tc, st.toastIsError ? ui::rgb(0x2A1016) : ui::rgb(0x131B2E), ta);
        ui::drawCentered(U, msg, SDL_FRect{tx, ty, tws, 34.f}, ui::SEMI, 12.f, ui::PUREW, ta);
    }
    return st.open;
}

}  // namespace ExamIntro

// ============================================================================
//  BreakScreen: countdown between Session 1 and Session 2
// ============================================================================
namespace BreakScreen {
namespace {

struct BSState {
    bool open = false;
    bool fired = false;
    Info info;
    std::function<int64_t()> nowFn;
    std::function<void(bool)> onGo;
    std::function<void()> onLeave;
    float totalSec = 1.f;
    float openT = 0.f;
    ui::Ctx ui;
};
static BSState& BS() { static BSState s; return s; }

static float remainingSec() {
    BSState& st = BS();
    if (st.info.nextStartEpochMs <= 0) {
        return std::max(0.f, st.totalSec - st.openT);
    }
    int64_t now = st.nowFn ? st.nowFn() : 0;
    if (now <= 0) return std::max(0.f, st.totalSec - st.openT);
    return (float)(st.info.nextStartEpochMs - now) / 1000.f;
}

}  // namespace

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Info& info,
          std::function<int64_t()> serverNowFn, std::function<void(bool)> onGo, std::function<void()> onLeave) {
    BSState& st = BS();
    st.ui.win = win;
    st.ui.ren = ren;
    st.info = info;
    st.nowFn = std::move(serverNowFn);
    st.onGo = std::move(onGo);
    st.onLeave = std::move(onLeave);
    st.fired = false;
    st.open = true;
    st.openT = 0.f;
    st.ui.tAnim = 0.f;
    st.ui.down = false;
    st.ui.dragging = false;
    st.ui.hasActiveFinger = false;
    if (info.nextStartEpochMs <= 0) {
        st.totalSec = 30.f;
    } else {
        int64_t now = st.nowFn ? st.nowFn() : 0;
        st.totalSec = (now > 0) ? std::max(1.f, (float)(info.nextStartEpochMs - now) / 1000.f) : 30.f;
    }
    screens::stdScale(st.ui, fw, fh);
    if (win) SDL_StopTextInput(win);
}
void close() { BS().open = false; BS().ui.down = false; BS().ui.dragging = false; BS().ui.hasActiveFinger = false; }
bool isOpen() { return BS().open; }
void resetAssets() { ui::releaseAssets(BS().ui); Gfx::releaseIcons(); }

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    BSState& st = BS();
    if (!st.open) return;
    screens::stdScale(st.ui, fw, fh);
    const float vx = lx / st.ui.sc, vy = ly / st.ui.sc;
    auto tapAt = [&]() {
        for (size_t i = st.ui.hits.size(); i-- > 0;) {
            if (ui::ptIn(st.ui.hits[i].r, vx, vy)) { auto fn = st.ui.hits[i].fn; fn(); return; }
        }
    };
    switch (e.type) {
    case SDL_EVENT_KEY_DOWN:
        if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) {
            auto cb = st.onLeave;
            if (cb) cb();
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (st.ui.seenFinger && e.motion.which == SDL_TOUCH_MOUSEID) break;
        if (st.ui.down && !st.ui.dragging && std::hypot(vx - st.ui.downX, vy - st.ui.downY) > 8.f) st.ui.dragging = true;
        st.ui.mx = vx; st.ui.my = vy;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            st.ui.mx = st.ui.downX = vx; st.ui.my = st.ui.downY = vy;
            st.ui.down = true; st.ui.dragging = false;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT && (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            bool tap = st.ui.down && !st.ui.dragging;
            st.ui.down = false; st.ui.dragging = false;
            st.ui.mx = vx; st.ui.my = vy;
            if (tap) tapAt();
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        st.ui.seenFinger = true;
        if (st.ui.hasActiveFinger) break;
        st.ui.hasActiveFinger = true;
        st.ui.activeFinger = e.tfinger.fingerID;
        st.ui.mx = st.ui.downX = vx; st.ui.my = st.ui.downY = vy;
        st.ui.down = true; st.ui.dragging = false;
        break;
    case SDL_EVENT_FINGER_MOTION:
        st.ui.seenFinger = true;
        if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) break;
        if (st.ui.down && !st.ui.dragging && std::hypot(vx - st.ui.downX, vy - st.ui.downY) > 8.f) st.ui.dragging = true;
        st.ui.mx = vx; st.ui.my = vy;
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        st.ui.seenFinger = true;
        if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) break;
        st.ui.hasActiveFinger = false;
        {
            bool tap = (e.type == SDL_EVENT_FINGER_UP) && st.ui.down && !st.ui.dragging;
            st.ui.down = false; st.ui.dragging = false;
            st.ui.mx = vx; st.ui.my = vy;
            if (tap) tapAt();
        }
        break;
    default: break;
    }
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh) {
    BSState& st = BS();
    if (!st.open || !ren) return false;
    if (!std::isfinite(dt) || dt < 0.f) dt = 0.016f;
    ui::Ctx& U = st.ui;
    U.ren = ren;
    float oldSc = U.sc;
    screens::stdScale(U, fw, fh);
    if (std::fabs(oldSc - U.sc) > 0.01f) ui::releaseAssets(U);
    ++U.frame;
    U.dt = std::clamp(dt, 0.001f, 0.05f);
    U.tAnim += U.dt;
    U.amul = 1.f;
    st.openT += U.dt;
    U.hits.clear();
    U.hasClip = false;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    const float W = U.W, H = U.H;
    const Info& in = st.info;

    float rem = remainingSec();
    if (rem <= 0.f && !st.fired) {
        st.fired = true;
        auto cb = st.onGo;
        if (cb) cb(false);
        return st.open;
    }
    rem = std::max(0.f, rem);

    screens::drawBackdrop(U, W, H, 10);
    screens::brand(U, 24.f, 20.f);
    ui::hGrad(U, 24.f, 52.f, 250.f, 2.5f, ui::rgb(0x31B9F7, 200), ui::rgb(0x31B9F7, 0));

    const bool wide = (W >= 820.f);
    const float cw = std::min(W - 40.f, 980.f);
    const float ch = wide ? 420.f : 640.f;
    const float cx = (W - cw) * 0.5f, cy = std::max(70.f, (H - ch) * 0.5f + 20.f);
    const float e = ui::easeOut(st.openT / 0.45f);
    U.amul = e;
    const float oy = (1.f - e) * 16.f;

    // header strip
    {
        std::string t = "SESSION " + std::to_string(in.finishedSession) + " COMPLETE";
        float tw = ui::textW(U, t, ui::BOLD, 10.5f) + 30.f;
        ui::box(U, cx, cy - 46.f + oy, tw, 26.f, 13.f, 1.2f, ui::GREEN, ui::rgb(0x0E3A2A));
        ui::icon(U, Gfx::IC_CHECK, cx + 15.f, cy - 33.f + oy, 12.f, ui::GREEN, 1.f, 2.8f);
        ui::drawText(U, t, cx + 26.f, cy - 46.f + oy + (26.f - ui::fh(U, ui::BOLD, 10.5f)) * 0.5f, ui::BOLD, 10.5f, ui::GREEN);
        ui::drawText(U, ui::clipToW(U, in.testName, ui::MED, 12.f, cw - tw - 20.f), cx + tw + 14.f,
                     cy - 46.f + oy + (26.f - ui::fh(U, ui::MED, 12.f)) * 0.5f, ui::MED, 12.f, ui::GREY);
    }
    screens::card(U, cx, cy + oy, cw, ch, ui::rgb(0x9977F7));

    // ---- countdown ring ----
    const float ringR = 88.f;
    float rcx = wide ? cx + 36.f + ringR + 24.f : cx + cw * 0.5f;
    float rcy = wide ? cy + oy + ch * 0.5f : cy + oy + 36.f + ringR + 20.f;
    {
        const float TWO_PI = 6.2831853f;
        float frac = std::clamp(rem / st.totalSec, 0.f, 1.f);
        ui::radialGlow(U, rcx, rcy, ringR + 40.f, ui::rgb(0x9977F7, 40));
        screens::ringArc(U, rcx, rcy, ringR, 12.f, 0.f, TWO_PI - 0.001f, ui::rgb(0x2B3652));
        screens::ringArc(U, rcx, rcy, ringR, 12.f, 0.f, TWO_PI * frac, rem < 6.f ? ui::rgb(0xF7BF44) : ui::rgb(0xB59CFF));
        int secs = (int)std::ceil(rem);
        char tb[16];
        std::snprintf(tb, sizeof(tb), "%02d:%02d", secs / 60, secs % 60);
        ui::drawCentered(U, tb, SDL_FRect{rcx - ringR, rcy - 36.f, ringR * 2.f, 56.f}, ui::BOLD, 44.f, ui::PUREW);
        ui::drawCentered(U, "until Session " + std::to_string(in.finishedSession + 1),
                         SDL_FRect{rcx - ringR, rcy + 16.f, ringR * 2.f, 20.f}, ui::MED, 11.5f, ui::GREY);
    }

    // ---- right / lower column ----
    float px = wide ? cx + 36.f + ringR * 2.f + 60.f : cx + 28.f;
    float pw = wide ? cx + cw - 32.f - px : cw - 56.f;
    float py = wide ? cy + oy + 30.f : rcy + ringR + 34.f;
    ui::drawText(U, "Take a breath", px, py, ui::BOLD, 20.f, ui::PUREW);
    ui::drawText(U, "Relax your hands. Session " + std::to_string(in.finishedSession + 1) + " begins automatically when the timer ends.",
                 px, py + 28.f, ui::REG, 11.5f, ui::GREY);
    py += 62.f;

    // Session result KPIs
    {
        char a[24], b[24], c2[24];
        std::snprintf(a, sizeof(a), "%.1f", in.netWpm);
        std::snprintf(b, sizeof(b), "%.1f%%", in.accuracy);
        std::snprintf(c2, sizeof(c2), "%d", in.errors);
        struct K { const char* l; std::string v; ui::Color c; } k[3] = {
            {"NET WPM", a, ui::GOLD}, {"ACCURACY", b, ui::GREEN}, {"ERRORS", c2, ui::RED}};
        const float g = 10.f, kw = (pw - g * 2.f) / 3.f, kh = 70.f;
        ui::drawText(U, "SESSION " + std::to_string(in.finishedSession) + " RESULT", px, py, ui::BOLD, 9.5f, ui::rgb(0xA2B5D0));
        py += 20.f;
        for (int i = 0; i < 3; ++i) {
            float kx = px + (float)i * (kw + g);
            ui::box(U, kx, py, kw, kh, 12.f, 1.f, ui::rgb(0x4E7CC7, 110), ui::rgb(0x172036, 225));
            ui::drawText(U, k[i].l, kx + 14.f, py + 11.f, ui::SEMI, 9.f, ui::rgb(0x98AAC3));
            ui::drawText(U, k[i].v, kx + 14.f, py + 29.f, ui::BOLD, 24.f, k[i].c);
        }
        py += kh + 10.f;
        if (in.targetWpm > 0 || in.targetAccuracy > 0) {
            bool okW = in.targetWpm <= 0 || in.netWpm + 0.01f >= (float)in.targetWpm;
            bool okA = in.targetAccuracy <= 0 || in.accuracy + 0.01f >= (float)in.targetAccuracy;
            bool ok = okW && okA;
            std::string tt = std::string(ok ? "On track to qualify" : "Below target so far") + "  -  target " +
                             (in.targetWpm > 0 ? std::to_string(in.targetWpm) + " WPM" : std::string()) +
                             (in.targetWpm > 0 && in.targetAccuracy > 0 ? " / " : "") +
                             (in.targetAccuracy > 0 ? std::to_string(in.targetAccuracy) + "%" : std::string());
            float tw = std::min(pw, ui::textW(U, tt, ui::SEMI, 10.8f) + 40.f);
            ui::box(U, px, py, tw, 28.f, 14.f, 1.f, ok ? ui::GREEN : ui::GOLD, ok ? ui::rgb(0x0E3A2A) : ui::rgb(0x3E3012));
            ui::icon(U, ok ? Gfx::IC_CHECK : Gfx::IC_TARGET, px + 16.f, py + 14.f, 12.f, ok ? ui::GREEN : ui::GOLD, 1.f, 2.6f);
            ui::drawText(U, ui::clipToW(U, tt, ui::SEMI, 10.8f, tw - 40.f), px + 28.f, py + (28.f - ui::fh(U, ui::SEMI, 10.8f)) * 0.5f,
                         ui::SEMI, 10.8f, ok ? ui::GREEN : ui::GOLD);
            py += 38.f;
        }
    }

    // Next session info
    {
        float nh = 62.f;
        ui::box(U, px, py, pw, nh, 12.f, 1.f, ui::rgb(0x9977F7, 150), ui::rgb(0x1C1838, 235));
        screens::tile(U, px + 12.f, py + (nh - 36.f) * 0.5f, 36.f, Gfx::IC_CLIPBOARD, ui::rgb(0xB59CFF));
        ui::drawText(U, "UP NEXT  -  SESSION " + std::to_string(in.finishedSession + 1), px + 60.f, py + 11.f, ui::BOLD, 9.f, ui::rgb(0xC7B8FF));
        std::string d = (in.nextTopic.empty() ? std::string("Custom Text") : in.nextTopic) + "  -  " +
                        std::to_string(in.nextWords) + " words  -  " + std::to_string(in.nextDurationMin) + (in.nextDurationMin == 1 ? " min" : " mins");
        ui::drawText(U, ui::clipToW(U, d, ui::SEMI, 12.f, pw - 76.f), px + 60.f, py + 30.f, ui::SEMI, 12.f, ui::WHITE);
        py += nh + 14.f;
    }

    // Actions
    {
        float bx = px;
        if (in.canSkip) {
            SDL_FRect sb{bx, py, 190.f, 44.f};
            bool hov = ui::ptIn(sb, U.mx, U.my);
            float ha = ui::animTo(U, "bs.skip", hov ? 1.f : 0.f, 14.f);
            ui::fillRRect(U, sb.x, sb.y, sb.w, sb.h, 12.f, ui::lerpC(ui::rgb(0x24B47F), ui::rgb(0x2FD99B), ha));
            ui::labelIcon(U, sb, "Start Now", ui::BOLD, 13.5f, ui::PUREW, Gfx::IC_ARROW_RIGHT, 16.f, true, 3.f * ha);
            ui::addHit(U, sb, [] {
                BSState& s = BS();
                if (s.fired) return;
                s.fired = true;
                auto cb = s.onGo;
                if (cb) cb(true);
            });
            bx += sb.w + 12.f;
        }
        SDL_FRect lb{bx, py, 150.f, 44.f};
        bool hov = ui::ptIn(lb, U.mx, U.my);
        float ha = ui::animTo(U, "bs.leave", hov ? 1.f : 0.f, 14.f);
        ui::fillRRect(U, lb.x, lb.y, lb.w, lb.h, 12.f, ui::lerpC(ui::rgb(0x2A1A20), ui::rgb(0x5E181E), ha));
        ui::strokeRRect(U, lb.x, lb.y, lb.w, lb.h, 12.f, 1.1f, ui::lerpC(ui::rgb(0x7F1D25, 200), ui::RED, ha));
        ui::labelIcon(U, lb, "Leave Test", ui::SEMI, 12.5f, ui::PUREW, Gfx::IC_POWER, 14.f, false);
        ui::addHit(U, lb, [] { auto cb = BS().onLeave; if (cb) cb(); });
    }
    U.amul = 1.f;
    return st.open;
}

}  // namespace BreakScreen

// ============================================================================
//  RoomScreen (Typing-Race Style 3-Part Console: Left Details + Stage Monitor/Leaderboard)
// ============================================================================
namespace RoomScreen {
namespace {

struct RSState {
    bool open = false;
    bool isHost = false;
    bool editRulesOpen = false;
    std::string myParticipantId;
    std::string myAuthUid;
    std::string statusBanner;
    int64_t serverNowMs = 0;

    RoomInfo room;
    TestSettings draftRules;
    std::vector<CandidateEntry> candidates;
    RoomBackendOps ops;

    float scrollY = 0.f, contentH = 0.f;
    SDL_FRect rulesSliderRect{0, 0, 0, 0};
    bool rulesSliderDrag = false;

    // Participant review / live-typing mode (stays inside RoomScreen)
    bool reviewMode = false;
    std::string reviewPid;
    std::string rvLoadedPid;
    std::string rvLoadedBlob;
    int rvPx = 0, rvPy = 0, rvPw = 0, rvPh = 0;
    bool rvPtrCaptured = false;
    bool specLaunched = false;   // live ExamTyping spectator started for the selected candidate
    bool specPtrCaptured = false;
    float reviewListContentH = 0.f, reviewListVpH = 1.f;

    std::string toast;
    float toastT = 0.f;
    float endConfirmT = 0.f;
    uint64_t lastRev = 0;
    int reviewSess = 0;          // which session's review is shown (multi-session tests)
    int sessionWords[2] = {0, 0};
    ui::Ctx ui;
};

static RSState& RS() { static RSState s; return s; }

static void reviewLayout(const RSState& st, float& leftX, float& leftY, float& leftW, float& leftH,
                         float& stageX, float& stageY, float& stageW, float& stageH, bool& portrait) {
    const float W = st.ui.W, H = st.ui.H;
    portrait = (W < 700.f);
    if (portrait) {
        const float pad = 12.f;
        leftX = pad;
        leftW = std::max(200.f, W - 2.f * pad);
        leftY = (sessionCount(st.room.settings) > 1) ? 94.f : 56.f;
        leftH = std::clamp(H * 0.27f, 128.f, 210.f);
        stageX = pad;
        stageW = leftW;
        stageY = leftY + leftH + 10.f;
        stageH = std::max(160.f, H - stageY - 12.f);
    } else {
        leftX = (W < 1080.f) ? 16.f : 24.f;
        leftW = (W < 1080.f) ? 248.f : 296.f;
        leftY = (sessionCount(st.room.settings) > 1) ? 94.f : 84.f;
        leftH = H - leftY - 10.f;
        stageX = leftX + leftW + 16.f;
        stageW = std::max(300.f, W - stageX - (W < 1080.f ? 16.f : 24.f));
        stageY = 10.f;
        stageH = H - 20.f;
    }
}

static bool inRulesSlider(float vx, float vy) {
    RSState& st = RS();
    if (st.rulesSliderRect.w <= 0.f) return false;
    SDL_FRect hit{st.rulesSliderRect.x - 12.f, st.rulesSliderRect.y - 16.f,
                  st.rulesSliderRect.w + 24.f, st.rulesSliderRect.h + 32.f};
    return ui::ptIn(hit, vx, vy);
}

static void setRulesDurationFromX(float vx) {
    RSState& st = RS();
    if (st.rulesSliderRect.w <= 0.f) return;
    float t = std::clamp((vx - st.rulesSliderRect.x) / st.rulesSliderRect.w, 0.f, 1.f);
    st.draftRules.durationMin = 1 + (int)std::lround(t * 19.f);
}

static std::string fmtMMSS(int sec) {
    sec = std::max(0, sec);
    char b[24];
    std::snprintf(b, sizeof(b), "%02d:%02d", sec / 60, sec % 60);
    return b;
}

// Detail-row icons (anti-aliased vector set)
static void drawDetailIcon(ui::Ctx& c, int kind, float cx, float cy, ui::Color col) {
    static const int kMap[8] = {Gfx::IC_USER, Gfx::IC_KEY, Gfx::IC_GLOBE, Gfx::IC_CLOCK,
                                Gfx::IC_DELETE, Gfx::IC_TYPE, Gfx::IC_GAUGE, Gfx::IC_TARGET};
    if (kind < 0 || kind > 7) return;
    ui::icon(c, kMap[kind], cx, cy, 15.f, col, 1.f, 2.1f);
}

static void drawPencilGlyph(ui::Ctx& c, float cx, float cy, ui::Color col) {
    ui::icon(c, Gfx::IC_PENCIL, cx, cy, 14.f, col, 1.f, 2.2f);
}

// ---- Participant review / live typing helpers --------------------------------
static CandidateEntry* findCandidate(const std::string& pid) {
    if (pid.empty()) return nullptr;
    for (auto& c : RS().candidates) if (c.participantId == pid) return &c;
    return nullptr;
}

static void closeReviewMode() {
    RSState& st = RS();
    if (ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
    ExamTyping::Embed::closeSpectator();
    st.specLaunched = false;
    st.reviewMode = false;
    st.reviewPid.clear();
    st.rvLoadedPid.clear();
    st.rvLoadedBlob.clear();
    st.rvPx = st.rvPy = st.rvPw = st.rvPh = 0;
    st.rvPtrCaptured = false;
    st.specPtrCaptured = false;
    st.scrollY = 0.f;
    st.ui.down = false;
    st.ui.dragging = false;
    st.ui.mx = -1e5f; st.ui.my = -1e5f;
}

static void openReviewFor(const std::string& pid) {
    RSState& st = RS();
    if (!st.open || pid.empty()) return;
    if (st.reviewMode && st.reviewPid == pid) return;
    ExamTyping::Embed::closeSpectator();
    st.specLaunched = false;
    if (!st.reviewMode) {
        st.reviewMode = true;
        st.editRulesOpen = false;
        st.scrollY = 0.f;
    }
    st.reviewPid = pid;
    st.reviewSess = 0;
    st.rvLoadedPid.clear();
    st.rvLoadedBlob.clear();
    st.rvPx = st.rvPy = st.rvPw = st.rvPh = 0;
    st.rvPtrCaptured = false;
    st.specLaunched = false;
    st.specPtrCaptured = false;
    if (ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
    st.ui.down = false;
    st.ui.dragging = false;
}

static void panelPxRect(const RSState& st, float sx, float sy, float sw, float sh,
                        int& px, int& py, int& pw, int& ph) {
    px = std::max(0, (int)std::floor(sx * st.ui.sc));
    py = std::max(0, (int)std::floor(sy * st.ui.sc));
    int x2 = std::min(st.ui.pxW, (int)std::lround((sx + sw) * st.ui.sc));
    int y2 = std::min(st.ui.pxH, (int)std::lround((sy + sh) * st.ui.sc));
    pw = std::max(64, x2 - px);
    ph = std::max(64, y2 - py);
}

// Pixel viewport used by the embedded live spectator preview (inset inside the glass card).
static SDL_Rect embeddedVpRect(const RSState& st, float sx, float sy, float sw, float sh) {
    int px, py, pw, ph;
    panelPxRect(st, sx, sy, sw, sh, px, py, pw, ph);
    int ip = std::max(2, (int)std::lround(8.f * st.ui.sc));
    return SDL_Rect{px + ip, py + ip, std::max(64, pw - 2 * ip), std::max(64, ph - 2 * ip)};
}

// Forward a window event to the embedded ExamTyping spectator with viewport-local coords.
static void forwardEmbeddedSpecEvent(const SDL_Event& e, const SDL_Rect& vp) {
    SDL_Event ev = e;
    float lx = 0.f, ly = 0.f;
    switch (ev.type) {
        case SDL_EVENT_MOUSE_MOTION:
            ev.motion.x -= (float)vp.x; ev.motion.y -= (float)vp.y;
            lx = ev.motion.x; ly = ev.motion.y;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            ev.button.x -= (float)vp.x; ev.button.y -= (float)vp.y;
            lx = ev.button.x; ly = ev.button.y;
            break;
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            ev.tfinger.x -= (float)vp.x; ev.tfinger.y -= (float)vp.y;
            lx = ev.tfinger.x; ly = ev.tfinger.y;
            break;
        default:
            break;
    }
    ExamTyping::Embed::onEvent(ev, lx, ly, vp.w, vp.h);
}

static void candidateStatusStyle(const RSState& st, const CandidateEntry& c,
                                 std::string& label, ui::Color& fg, ui::Color& bg) {
    label = candidateStatusLabel(c.status);
    bg = ui::rgb(0x2D3954); fg = ui::GREY;
    bool isHostRow = (st.isHost && c.participantId == st.myParticipantId) ||
                     (!st.room.ownerId.empty() && c.authUid == st.room.ownerId);
    if (isHostRow && c.status == CandidateStatus::Waiting) { label = "Host"; bg = ui::rgb(0x3E3012); fg = ui::GOLD; }
    else if (c.status == CandidateStatus::Ready)          { bg = ui::rgb(0x0E4A34); fg = ui::GREEN; }
    else if (c.status == CandidateStatus::Typing)         { bg = ui::rgb(0x1E4C96); fg = ui::GOLD; }
    else if (c.status == CandidateStatus::Break)          { bg = ui::rgb(0x2A2150); fg = ui::rgb(0xB59CFF); }
    else if (c.status == CandidateStatus::Completed) {
        if (hasQualifyTargets(st.room.settings)) {
            bool okQ = qualifiesTest(st.room.settings, c.netWpm, c.accuracy);
            label = okQ ? "Qualified" : "Not Qualified";
            bg = okQ ? ui::rgb(0x0E4A34) : ui::rgb(0x7F1D25);
            fg = okQ ? ui::GREEN : ui::RED;
        } else { bg = ui::rgb(0x263860); fg = ui::CYAN; }
    } else if (c.status == CandidateStatus::Disconnected) { bg = ui::rgb(0x7F1D25); fg = ui::RED; }
}

static void drawReviewHeader(RSState& st, float x, float y, float w) {
    ui::Ctx& U = st.ui;
    ui::drawText(U, ui::clipToW(U, "Candidate Review", ui::BOLD, 15.f, w - 92.f), x + 2.f, y + 15.f, ui::BOLD, 15.f, ui::PUREW);
    SDL_FRect cb{x + w - 82.f, y + 9.f, 82.f, 30.f};
    bool ch = ui::ptIn(cb, U.mx, U.my);
    float cha = ui::animTo(U, "review.closeHov", ch ? 1.f : 0.f, 14.f);
    ui::fillRRect(U, cb.x, cb.y, cb.w, cb.h, 17.f, ui::lerpC(ui::rgb(0x5E181E), ui::rgb(0x7F1D25), cha));
    ui::labelIcon(U, cb, "Close", ui::BOLD, 12.5f, ui::PUREW, Gfx::IC_X, 13.f, false);
    ui::addHit(U, cb, [] { closeReviewMode(); });
    if (sessionCount(st.room.settings) > 1) {
        // Full-width two-tab switch with its own breathing room above the participant list.
        SDL_FRect track{x, y + 46.f, w, 34.f};
        ui::fillRRect(U, track.x, track.y, track.w, track.h, 12.f, ui::rgb(0x0F1525, 240));
        ui::strokeRRect(U, track.x, track.y, track.w, track.h, 12.f, 1.f, ui::rgb(0x41527A, 175));
        const float pad = 3.f, gap = 4.f;
        const float segW = (track.w - 2.f * pad - gap) * 0.5f;
        for (int i = 0; i < 2; ++i) {
            SDL_FRect seg{track.x + pad + (float)i * (segW + gap), track.y + pad, segW, track.h - 2.f * pad};
            bool active = (st.reviewSess == i);
            bool hov = ui::ptIn(seg, U.mx, U.my);
            float aa = ui::animTo(U, "rv.sessA" + std::to_string(i), active ? 1.f : 0.f, 14.f, active ? 1.f : 0.f);
            float ha = ui::animTo(U, "rv.sessH" + std::to_string(i), hov ? 1.f : 0.f, 14.f);
            ui::Color fill = ui::lerpC(ui::lerpC(ui::rgb(0x172036), ui::rgb(0x223050), ha),
                                       ui::rgb(0x3E3012), aa);
            ui::fillRRect(U, seg.x, seg.y, seg.w, seg.h, 9.f, fill);
            if (aa > 0.01f) ui::strokeRRect(U, seg.x, seg.y, seg.w, seg.h, 9.f, 1.2f, ui::withAlpha(ui::GOLD, (Uint8)(200 * aa)));
            ui::Color ink = ui::lerpC(ui::lerpC(ui::rgb(0xB5C7E0), ui::PUREW, ha * 0.55f), ui::PUREW, aa);
            ui::drawCentered(U, "Session " + std::to_string(i + 1), seg, aa > 0.5f ? ui::BOLD : ui::SEMI, 11.5f, ink);
            ui::addHit(U, seg, [i] { RS().reviewSess = i; });
        }
    }
}

static float reviewListTop(const RSState& st) {
    return sessionCount(st.room.settings) > 1 ? 94.f : 84.f;
}

static void drawKpiCard(ui::Ctx& U, float x, float y, float w, float h, const char* label,
                        const std::string& value, ui::Color col, float barFrac = -1.f) {
    ui::box(U, x, y, w, h, 14.f, 1.f, ui::rgb(0x4E7CC7, 110), ui::rgb(0x172036, 225));
    ui::drawText(U, label, x + 16.f, y + 14.f, ui::SEMI, 9.5f, ui::rgb(0x98AAC3));
    ui::drawText(U, value, x + 16.f, y + 34.f, ui::BOLD, 26.f, col);
    if (barFrac >= 0.f) {
        float bw = w - 32.f;
        ui::fillRRect(U, x + 16.f, y + h - 15.f, bw, 5.f, 2.5f, ui::rgb(0x394766));
        if (barFrac > 0.001f)
            ui::fillRRect(U, x + 16.f, y + h - 15.f, std::max(5.f, bw * std::min(1.f, barFrac)), 5.f, 2.5f, col);
    }
}

static void drawReviewList(RSState& st, float x, float y, float w, float h) {
    ui::Ctx& U = st.ui;
    if (!findCandidate(st.reviewPid)) {
        if (st.candidates.empty()) { closeReviewMode(); return; }
        st.reviewPid = st.candidates[0].participantId;
        st.rvLoadedPid.clear(); st.rvLoadedBlob.clear();
        if (ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
    }
    ui::glassPanel(U, x, y, w, h, 16.f, ui::rgb(0x2C528E, 175), ui::rgb(0x8CDBFF, 95));
    float ix = x + 16.f, iw = w - 32.f;
    ui::drawText(U, "PARTICIPANTS", ix, y + 16.f, ui::BOLD, 14.f, ui::GOLD);

    const std::vector<CandidateEntry>& rows = st.candidates;
    {
        char cb[32];
        std::snprintf(cb, sizeof(cb), "%d", (int)rows.size());
        float cw2 = std::max(28.f, ui::textW(U, cb, ui::BOLD, 10.5f) + 18.f);
        SDL_FRect pill{ix + iw - cw2, y + 14.f, cw2, 22.f};
        ui::box(U, pill.x, pill.y, pill.w, pill.h, 11.f, 1.1f, ui::rgb(0x8CDBFF, 140), ui::rgb(0x23304F, 230));
        ui::drawCentered(U, cb, pill, ui::BOLD, 10.5f, ui::CYAN);
    }
    float hy = y + 46.f;
    ui::hGrad(U, ix, hy, iw, 1.f, ui::rgb(0x74CEF7, 110), ui::rgb(0x74CEF7, 0));
    float rowTop = hy + 10.f;
    SDL_FRect vp{x + 8.f, rowTop, w - 16.f, std::max(40.f, h - (rowTop - y) - 12.f)};
    const float rh = 56.f, gap = 6.f;
    float contentH = rows.empty() ? 0.f : (float)rows.size() * (rh + gap) - gap;
    st.reviewListContentH = contentH;
    st.reviewListVpH = vp.h;
    st.scrollY = std::clamp(st.scrollY, 0.f, std::max(0.f, contentH - vp.h));

    if (rows.empty()) {
        ui::drawCentered(U, "No participants yet", vp, ui::MED, 13.f, ui::GREY);
        return;
    }
    ui::clipRect(U, vp);
    U.hasClip = true;
    U.hitClip = vp;
    float ry = vp.y - st.scrollY;
    bool insideList = ui::ptIn(vp, U.mx, U.my);
    for (size_t i = 0; i < rows.size(); ++i) {
        if (ry + rh < vp.y - 2.f || ry > vp.y + vp.h + 2.f) {
            ry += rh + gap;
            continue;
        }
        const CandidateEntry& c = rows[i];
        bool sel = (c.participantId == st.reviewPid);
        bool hov = insideList && ui::ptIn(SDL_FRect{ix, ry, iw, rh}, U.mx, U.my);
        ui::Color brd = sel ? ui::CYAN : (hov ? ui::rgb(0x8CDBFF, 160) : ui::rgb(0x4E7CC7, 100));
        ui::box(U, ix, ry, iw, rh, 12.f, sel ? 1.6f : 1.f, brd,
                sel ? ui::rgb(0x314778, 235) : (hov ? ui::rgb(0x223050, 230) : ui::rgb(0x172036, 220)));

        bool done = (c.status == CandidateStatus::Completed);
        ui::Color rkCol = ui::GREY;
        if (done) {
            if (i == 0) rkCol = ui::GOLD;
            else if (i == 1) rkCol = ui::WHITE;
            else if (i == 2) rkCol = ui::rgb(0xF7BC3B);
            else rkCol = ui::CYAN;
        }
        float rcx = ix + 27.f, rcy = ry + rh * 0.5f;
        if (done && i < 3) {
            ui::fillRRect(U, rcx - 16.f, rcy - 16.f, 32.f, 32.f, 16.f, ui::withAlpha(rkCol, 36));
            ui::strokeRRect(U, rcx - 16.f, rcy - 16.f, 32.f, 32.f, 16.f, 1.6f, rkCol);
        } else {
            ui::fillRRect(U, rcx - 15.f, rcy - 15.f, 30.f, 30.f, 15.f, ui::rgb(0x161F34, 230));
            ui::strokeRRect(U, rcx - 15.f, rcy - 15.f, 30.f, 30.f, 15.f, 1.f, ui::withAlpha(rkCol, done ? 170 : 100));
        }
        ui::drawCentered(U, std::to_string(i + 1), SDL_FRect{rcx - 16.f, rcy - 16.f, 32.f, 32.f},
                         ui::BOLD, 11.5f, rkCol);

        std::string nm = c.name.empty() ? "Candidate" : c.name;
        if (c.participantId == st.myParticipantId) nm += " (You)";
        ui::drawText(U, ui::clipToW(U, nm, ui::SEMI, 13.f, iw - 52.f - 74.f),
                     ix + 50.f, ry + 8.f, ui::SEMI, 13.f, ui::WHITE);

        std::string stLabel; ui::Color stFg, stBg;
        candidateStatusStyle(st, c, stLabel, stFg, stBg);
        float spw = std::max(48.f, ui::textW(U, stLabel, ui::BOLD, 10.5f) + 18.f);
        ui::box(U, ix + 50.f, ry + 29.f, spw, 20.f, 10.f, 1.f, stFg, stBg);
        ui::drawCentered(U, stLabel, SDL_FRect{ix + 50.f, ry + 29.f, spw, 20.f}, ui::BOLD, 10.5f, stFg);

        char wb[32];
        if (done) std::snprintf(wb, sizeof(wb), "%.1f", c.netWpm);
        else if (c.status == CandidateStatus::Typing) std::snprintf(wb, sizeof(wb), "%.0f", c.liveWpm);
        else std::snprintf(wb, sizeof(wb), "--");
        float ww = ui::textW(U, wb, ui::BOLD, 14.5f);
        ui::drawText(U, wb, ix + iw - 10.f - ww, ry + 9.f, ui::BOLD, 14.5f,
                     done ? ui::GOLD : (c.status == CandidateStatus::Typing ? ui::CYAN : ui::GREY));
        float wlw = ui::textW(U, "WPM", ui::SEMI, 10.f);
        ui::drawText(U, "WPM", ix + iw - 10.f - wlw, ry + 32.f, ui::SEMI, 10.f, ui::rgb(0x98AAC3));

        std::string pid = c.participantId;
        ui::addHit(U, SDL_FRect{ix, ry, iw, rh}, [pid] { openReviewFor(pid); });
        ry += rh + gap;
    }
    U.hasClip = false;
    SDL_SetRenderClipRect(st.ui.ren, nullptr);

    if (contentH > vp.h + 1.f) {
        float trackX = x + w - 7.f;
        ui::fillRRect(U, trackX, vp.y, 3.f, vp.h, 1.5f, ui::rgb(0x394766, 200));
        float thumbH = std::max(26.f, vp.h * vp.h / contentH);
        float thumbY = vp.y + (vp.h - thumbH) * (st.scrollY / std::max(1.f, contentH - vp.h));
        ui::fillRRect(U, trackX, thumbY, 3.f, thumbH, 1.5f, ui::CYAN);
    }
}

static void drawStageHeader(RSState& st, float sx, float sy, float sw, const CandidateEntry& c,
                            const char* label, bool pulseDot) {
    ui::Ctx& U = st.ui;
    float px = sx + 24.f, ly = sy + 22.f, lx = px;
    if (pulseDot) {
        float pl = 0.5f + 0.5f * std::sin(U.tAnim * 5.f);
        ui::radialGlow(U, lx + 5.f, ly + 8.f, 9.f, ui::rgb(0xF7515F, (Uint8)(55 + 75 * pl)));
        ui::fillRRect(U, lx, ly + 3.f, 10.f, 10.f, 5.f, ui::rgb(0xF7515F));
        lx += 18.f;
    }
    ui::drawText(U, label, lx, ly, ui::BOLD, 11.5f, ui::CYAN);
    float lw = ui::textW(U, label, ui::BOLD, 11.5f);
    std::string stLabel; ui::Color stFg, stBg;
    candidateStatusStyle(st, c, stLabel, stFg, stBg);
    float spw = std::max(48.f, ui::textW(U, stLabel, ui::BOLD, 10.5f) + 18.f);
    float sxp = lx + lw + 12.f;
    ui::box(U, sxp, ly - 2.f, spw, 21.f, 10.5f, 1.f, stFg, stBg);
    ui::drawCentered(U, stLabel, SDL_FRect{sxp, ly - 2.f, spw, 21.f}, ui::BOLD, 10.5f, stFg);
    float maxNameW = std::max(90.f, sw - 180.f);
    ui::drawText(U, ui::clipToW(U, c.name.empty() ? "Participant" : c.name, ui::BOLD, 24.f, maxNameW),
                 px, sy + 44.f, ui::BOLD, 24.f, ui::WHITE);
}

static void drawCompletedFallback(RSState& st, const CandidateEntry& c, float sx, float sy, float sw, float sh) {
    ui::Ctx& U = st.ui;
    ui::glassPanel(U, sx, sy, sw, sh, 16.f, ui::rgb(0x2C528E, 175), ui::rgb(0x8CDBFF, 95));
    drawStageHeader(st, sx, sy, sw, c, "TEST REVIEW", false);

    float px = sx + 24.f, innerW = sw - 48.f;
    float kpiY = sy + 92.f, kGap = 14.f, kpiH = 88.f;
    float kw = (innerW - 3.f * kGap) / 4.f;
    char v1[32], v2[32], v3[32], v4[32];
    std::snprintf(v1, sizeof(v1), "%.1f", c.netWpm);
    std::snprintf(v2, sizeof(v2), "%.1f", c.rawWpm);
    std::snprintf(v3, sizeof(v3), "%.1f%%", c.accuracy);
    std::snprintf(v4, sizeof(v4), "%d", c.keysError);
    drawKpiCard(U, px, kpiY, kw, kpiH, "NET WPM", v1, ui::GOLD);
    drawKpiCard(U, px + (kw + kGap), kpiY, kw, kpiH, "RAW WPM", v2, ui::rgb(0x9FE1FF));
    drawKpiCard(U, px + 2.f * (kw + kGap), kpiY, kw, kpiH, "ACCURACY", v3, ui::GREEN);
    drawKpiCard(U, px + 3.f * (kw + kGap), kpiY, kw, kpiH, "ERRORS", v4, ui::RED);

    float boxY = kpiY + kpiH + 18.f;
    float boxH = std::max(120.f, std::min(240.f, sy + sh - 24.f - boxY));
    ui::box(U, px, boxY, innerW, boxH, 14.f, 1.f, ui::rgb(0x4E7CC7, 100), ui::rgb(0x141C30, 230));
    const char* msg = (c.status == CandidateStatus::Completed)
                          ? "Detailed telemetry is not available for this attempt."
                          : "No test submission was recorded for this participant.";
    ui::drawCentered(U, msg,
                     SDL_FRect{px + 16.f, boxY, innerW - 32.f, boxH}, ui::MED, 14.f, ui::rgb(0xB8C8DF));
}

// Opens the real exam typing screen in read-only spectator mode for a candidate who is
// still typing. The caller renders it inside the right-hand stage viewport so the
// candidate list stays visible in the split view.
static void launchSpectator(RSState& st, const CandidateEntry& c, int pw, int ph) {
    ExamTyping::Config ecfg;
    const TestSettings& ts = st.room.settings;
    ecfg.difficulty        = ts.difficulty;
    const int specIdx = std::clamp(c.liveSession - 1, 0, sessionCount(ts) - 1);
    ecfg.durationMin       = sessionDurationMin(ts, specIdx);
    const SessionRules specRules = sessionRules(ts, specIdx);
    ecfg.language          = sessionLanguage(ts, specIdx);
    ecfg.useBackspace      = specRules.useBackspace;
    ecfg.backspaceWordLock = specRules.backspaceWordLock;
    ecfg.highlightRunning  = specRules.highlightRunning;
    ecfg.highlightWrong    = specRules.highlightWrong;
    ecfg.colorCorrect      = specRules.colorCorrect;
    ecfg.colorWrong        = specRules.colorWrong;
    ecfg.playerName        = c.name.empty() ? "Participant" : c.name;
    ecfg.examName          = ecfg.playerName;
    ecfg.subExamName       = "Live View";
    ecfg.topic.clear();
    ecfg.paragraphText     = sessionPassageText(ts, specIdx);
    const int64_t sessOff  = (specIdx > 0) ? (int64_t)(sessionDurationMin(ts, 0) * 60 + ts.breakSec) * 1000LL : 0LL;
    if (ts.roomMode == "live") {
        if (c.joinedAtMs > 0) {
            ecfg.onlineStartEpochMs = c.joinedAtMs + sessOff;
        } else {
            ecfg.onlineMode = false;
            ecfg.onlineStartEpochMs = 0;
        }
    } else {
        ecfg.onlineStartEpochMs = st.room.startedAtMs + sessOff;
    }
    ecfg.serverNowMsFn     = [] { return RS().serverNowMs; };
    std::string pid = c.participantId;
    ecfg.spectatorFeed = [pid](ExamTyping::SpectatorFeed& f) {
        if (!RS().open) return false;
        CandidateEntry* x = findCandidate(pid);
        if (!x || x->status == CandidateStatus::Completed) return false;
        f.typed = x->liveTyped;
        f.wpm = (int)std::lround(x->liveWpm);
        f.acc = (int)std::lround(x->liveAcc);
        f.progressPct = x->liveProgressPct;
        return true;
    };
    ExamTyping::Embed::openSpectatorEmbedded(st.ui.win, st.ui.ren, pw, ph, ecfg);
}

// Draws the embedded live spectator screen inside the right stage. The outer rounded
// card stays visible as a thin frame; the exam preview itself is inset so its square
// edges remain strictly inside the shaped card boundary.
static void drawEmbeddedSpectator(RSState& st, SDL_Renderer* ren, float dt,
                                  float sx, float sy, float sw, float sh) {
    ui::Ctx& U = st.ui;
    ui::glassPanel(U, sx, sy, sw, sh, 16.f, ui::rgb(0x2C528E, 175), ui::rgb(0x8CDBFF, 95));

    SDL_Rect vp = embeddedVpRect(st, sx, sy, sw, sh);
    SDL_SetRenderViewport(ren, &vp);
    SDL_SetRenderClipRect(ren, nullptr);
    ExamTyping::Embed::stepAndDraw(ren, dt, vp.w, vp.h);
    SDL_SetRenderViewport(ren, nullptr);
    SDL_SetRenderClipRect(ren, nullptr);

    ui::strokeRRect(U, sx, sy, sw, sh, 16.f, 1.4f, ui::rgb(0x8CDBFF, 120));
}

static void drawReviewStage(RSState& st, SDL_Renderer* ren, float dt, float sx, float sy, float sw, float sh) {
    CandidateEntry* sel = findCandidate(st.reviewPid);
    if (!sel) {
        if (st.candidates.empty()) { closeReviewMode(); return; }
        st.reviewPid = st.candidates[0].participantId;
        st.rvLoadedPid.clear(); st.rvLoadedBlob.clear();
        sel = &st.candidates[0];
    }
    bool done = (sel->status == CandidateStatus::Completed);
    const bool multi = sessionCount(st.room.settings) > 1;
    const int sIdx = std::clamp(st.reviewSess, 0, 1);
    const std::string& blobRef = multi ? sel->sess[sIdx].reviewBlob
                                       : (!sel->sess[0].reviewBlob.empty() ? sel->sess[0].reviewBlob : sel->reviewBlob);
    bool hasBlob = (multi ? sel->sess[sIdx].done : done) && !blobRef.empty();
    int px, py, pw, ph;
    panelPxRect(st, sx, sy, sw, sh, px, py, pw, ph);

    if (hasBlob) {
        // The live spectator must not stay alive behind the review page: it would keep
        // receiving taps inside the stage and swallow the embedded review buttons.
        if (ExamTyping::Embed::isOpen()) ExamTyping::Embed::closeSpectator();
        st.specLaunched = false;
        st.specPtrCaptured = false;
        bool needOpen = (st.rvLoadedPid != sel->participantId || st.rvLoadedBlob != blobRef ||
                         !ReviewPage::Embed::isOpen());
        bool geomChanged = (px != st.rvPx || py != st.rvPy || pw != st.rvPw || ph != st.rvPh);
        if (needOpen || (geomChanged && ReviewPage::Embed::isOpen())) {
            TypingBackend::SessionResult sr;
            if (TypingBackend::deserializeSessionResultBlob(blobRef, sr)) {
                ReviewPage::Embed::open(st.ui.win, ren, pw, ph, sr, false, true, px, py);
                st.rvLoadedPid = sel->participantId;
                st.rvLoadedBlob = blobRef;
                st.rvPx = px; st.rvPy = py; st.rvPw = pw; st.rvPh = ph;
            } else {
                if (ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
                st.rvLoadedPid = sel->participantId;
                st.rvLoadedBlob = blobRef;
                st.rvPx = px; st.rvPy = py; st.rvPw = pw; st.rvPh = ph;
            }
        }
        if (ReviewPage::Embed::isOpen() && st.rvLoadedPid == sel->participantId) {
            bool alive = ReviewPage::Embed::stepAndDraw(ren, dt, pw, ph);
            auto act = ReviewPage::Embed::consumeCloseAction();
            if (!alive || act != ReviewPage::CloseAction::None) closeReviewMode();
            return;
        }
        drawCompletedFallback(st, *sel, sx, sy, sw, sh);
        return;
    }

    if (ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
    if (st.rvLoadedPid != sel->participantId) {
        st.rvLoadedPid.clear(); st.rvLoadedBlob.clear();
    }
    const bool canSpectate = (sel->status == CandidateStatus::Typing &&
                              st.room.status == RoomStatus::Running &&
                              !st.room.effectiveCompleted);
    if (!done && canSpectate) {
        // Still typing: embed the real exam spectator screen in the right stage so the
        // candidate list remains visible next to the live preview.
        if (ExamTyping::Embed::isOpen() && !ExamTyping::Embed::isEmbedded()) {
            ExamTyping::Embed::closeSpectator();
            st.specLaunched = false;
        }
        if (st.specLaunched && !ExamTyping::Embed::isOpen()) {
            st.specLaunched = false;
            if (ExamTyping::Embed::spectatorQuitByUser()) { closeReviewMode(); return; }
        }
        if (!st.specLaunched && !ExamTyping::Embed::isOpen()) {
            launchSpectator(st, *sel, pw, ph);
            st.specLaunched = true;
        }
        if (ExamTyping::Embed::isOpen() && ExamTyping::Embed::isEmbedded()) {
            drawEmbeddedSpectator(st, ren, dt, sx, sy, sw, sh);
        } else {
            ui::glassPanel(st.ui, sx, sy, sw, sh, 16.f, ui::rgb(0x2C528E, 175), ui::rgb(0x8CDBFF, 95));
            ui::drawCentered(st.ui, "Waiting for live typing feed...",
                             SDL_FRect{sx, sy, sw, sh}, ui::MED, 14.f, ui::GREY);
        }
        return;
    }
    if (ExamTyping::Embed::isOpen()) ExamTyping::Embed::closeSpectator();
    st.specLaunched = false;
    st.specPtrCaptured = false;
    drawCompletedFallback(st, *sel, sx, sy, sw, sh);
}

// ---- Waiting room (status == Waiting): lobby-style layout ------------------------------
static void drawWaitingRoom(RSState& st, float dt) {
    ui::Ctx& U = st.ui;
    const RoomInfo& rm = st.room;
    const TestSettings& ts = rm.settings;
    const float W = U.W, H = U.H;
    const bool live = (ts.roomMode == "live");
    const ui::Color accent = live ? ui::GOLD : ui::CYAN;
    const int ns = sessionCount(ts);

    int nReady = 0, nTotal = 0;
    const CandidateEntry* me = nullptr;
    for (const auto& c : st.candidates) {
        if (c.status == CandidateStatus::Disconnected) continue;
        ++nTotal;
        if (c.ready || c.status == CandidateStatus::Ready) ++nReady;
        if (c.participantId == st.myParticipantId) me = &c;
    }
    const bool myReady = me && (me->ready || me->status == CandidateStatus::Ready);

    // ---------------- portrait stacked waiting room ----------------
    const bool portrait = (W < 700.f);
    if (portrait) {
        const float pad = 12.f, cw = std::max(200.f, W - 2.f * pad);
        float y = 74.f;
        {   // compact banner
            const float bh = 50.f;
            std::string hostStr = rm.hostName.empty() ? "Host" : rm.hostName;
            ui::glassPanel(U, pad, y, cw, bh, 12.f, ui::rgb(0x2C528E, 165), ui::rgb(0x8CDBFF, 95));
            ui::gradRR(U, pad + 8.f, y + 9.f, 32.f, 32.f, 16.f, ui::rgb(0x5895F7), ui::rgb(0x2B6CD6));
            ui::drawCentered(U, ui::firstUtf8Initial(hostStr), SDL_FRect{pad + 8.f, y + 9.f, 32.f, 32.f}, ui::BOLD, 14.f, ui::PUREW);
            ui::Color dotC = !rm.hostConnected ? ui::RED : ui::GREEN;
            const char* lbl = !rm.hostConnected ? "Offline" : "Online";
            float lw2 = ui::textW(U, lbl, ui::BOLD, 10.f) + 28.f;
            float px = pad + cw - lw2 - 8.f;
            ui::box(U, px, y + 13.f, lw2, 24.f, 12.f, 1.f, ui::withAlpha(dotC, 170), ui::withAlpha(dotC, 28));
            ui::fillRRect(U, px + 8.f, y + 21.f, 8.f, 8.f, 4.f, dotC);
            ui::drawText(U, lbl, px + 20.f, y + 13.f + (24.f - ui::fh(U, ui::BOLD, 10.f)) * 0.5f, ui::BOLD, 10.f, dotC);
            float maxTitleW = std::max(60.f, px - (pad + 48.f) - 8.f);
            ui::drawText(U, ui::clipToW(U, displayTestName(ts, rm.hostName), ui::BOLD, 13.5f, maxTitleW),
                         pad + 48.f, y + 9.f, ui::BOLD, 13.5f, ui::PUREW);
            ui::drawText(U, ui::clipToW(U, "Host: " + hostStr, ui::MED, 10.f, maxTitleW),
                         pad + 48.f, y + 28.f, ui::MED, 10.f, ui::GREY);
            y += bh + 8.f;
        }
        if (!rm.hostConnected) {
            int offSec = rm.hostOfflineSinceMs > 0 ? (int)std::max(0LL, (st.serverNowMs - rm.hostOfflineSinceMs) / 1000LL) : 0;
            std::string msg = "HOST OFFLINE | " + fmtMMSS(std::max(0, 300 - offSec));
            ui::box(U, pad, y, cw, 30.f, 9.f, 1.2f, ui::RED, ui::rgb(0x450A0F, 225));
            ui::drawText(U, ui::clipToW(U, msg, ui::BOLD, 10.5f, cw - 20.f), pad + 10.f, y + 8.f, ui::BOLD, 10.5f, ui::rgb(0xCAE0FE));
            y += 38.f;
        } else if (!st.statusBanner.empty()) {
            const bool netErr = (st.statusBanner.find("No internet") != std::string::npos || st.statusBanner.find("no internet") != std::string::npos);
            ui::box(U, pad, y, cw, 30.f, 9.f, netErr ? 1.2f : 1.f, netErr ? ui::RED : ui::CYAN, netErr ? ui::rgb(0x450A0F, 225) : ui::rgb(0x2C406E, 210));
            ui::drawText(U, ui::clipToW(U, st.statusBanner, netErr ? ui::BOLD : ui::SEMI, 10.5f, cw - 20.f), pad + 10.f, y + 8.f, netErr ? ui::BOLD : ui::SEMI, 10.5f, ui::PUREW);
            y += 38.f;
        }
        {   // compact details card
            const float dh = 54.f + (float)ns * 32.f + 22.f;
            screens::card(U, pad, y, cw, dh, accent);
            float ix = pad + 12.f, iw = cw - 24.f, cy = y + 10.f;
            ui::drawText(U, "TEST DETAILS", ix, cy, ui::BOLD, 11.f, ui::GOLD);
            if (st.isHost) {
                SDL_FRect eb{ix + iw - 68.f, cy - 4.f, 68.f, 24.f};
                bool eh = ui::ptIn(eb, U.mx, U.my);
                ui::box(U, eb.x, eb.y, eb.w, eb.h, 7.f, 1.1f, eh ? ui::CYAN : ui::rgb(0x3D85F7), eh ? ui::rgb(0x1D4A92) : ui::rgb(0x26375F));
                ui::icon(U, Gfx::IC_PENCIL, eb.x + 15.f, eb.y + 12.f, 12.f, ui::CYAN, 1.f, 2.2f);
                ui::drawText(U, "Edit", eb.x + 26.f, eb.y + 4.f, ui::BOLD, 10.5f, ui::PUREW);
                ui::addHit(U, eb, [] {
                    RS().draftRules = RS().room.settings;
                    RS().draftRules.durationMin = std::clamp(RS().draftRules.durationMin, 1, 20);
                    RS().editRulesOpen = true;
                });
            }
            cy += 24.f;
            for (int i = 0; i < ns; ++i) {
                ui::Color bc = (i == 1) ? ui::rgb(0xB59CFF) : ui::GOLD;
                ui::fillRRect(U, ix, cy, iw, 28.f, 8.f, ui::rgb(0x141C30));
                ui::strokeRRect(U, ix, cy, iw, 28.f, 8.f, 1.f, ui::withAlpha(bc, 90));
                std::string tp = sessionPassageTopic(ts, i);
                std::string dStr = std::to_string(sessionDurationMin(ts, i)) + " min · " + std::to_string(st.sessionWords[i]) + "w";
                float dw = ui::textW(U, dStr, ui::BOLD, 9.5f);
                ui::drawText(U, ui::clipToW(U, "S" + std::to_string(i + 1) + (tp.empty() ? "" : ": " + tp), ui::SEMI, 10.5f, std::max(40.f, iw - dw - 24.f)),
                             ix + 8.f, cy + 7.f, ui::SEMI, 10.5f, ui::WHITE);
                ui::drawText(U, dStr, ix + iw - 8.f - dw, cy + 7.5f, ui::BOLD, 9.5f, bc);
                cy += 32.f;
            }
            std::string meta = std::string(ts.language == "hi" ? "Hindi" : "English") + "  ·  " +
                               (ts.useBackspace ? "Backspace On" : "No Backspace") + "  ·  " +
                               (ts.highlightRunning ? "Highlight On" : "Highlight Off");
            if (ts.targetWpm > 0) meta += "  ·  " + std::to_string(ts.targetWpm) + " WPM";
            if (ts.targetAccuracy > 0) meta += "  ·  " + std::to_string(ts.targetAccuracy) + "%";
            ui::drawText(U, ui::clipToW(U, meta, ui::MED, 10.f, iw), ix, cy + 4.f, ui::MED, 10.f, ui::GREY);
            y += dh + 8.f;
        }
        {   // compact readiness bar
            const float rh = 58.f;
            screens::card(U, pad, y, cw, rh, ui::GREEN);
            char big[32];
            std::snprintf(big, sizeof(big), "%d / %d", nReady, std::max(nTotal, 0));
            ui::drawText(U, big, pad + 14.f, y + 8.f, ui::BOLD, 20.f, ui::GREEN);
            ui::drawText(U, "READY", pad + 20.f + ui::textW(U, big, ui::BOLD, 20.f), y + 16.f, ui::BOLD, 10.f, ui::rgb(0x98AAC3));
            float frac = nTotal > 0 ? (float)nReady / (float)nTotal : 0.f;
            float fa = ui::animTo(U, "wr.ready", frac, 8.f, frac);
            const float bx = pad + 14.f, bw = cw - 28.f;
            ui::fillRRect(U, bx, y + 40.f, bw, 8.f, 4.f, ui::rgb(0x2B3652));
            if (fa > 0.005f) ui::fillRRect(U, bx, y + 40.f, std::max(8.f, bw * fa), 8.f, 4.f, ui::rgb(0x2FD99B));
            y += rh + 8.f;
        }
        const float abH = 48.f, abY = H - 14.f - abH;
        {   // participants list
            const float ph = std::max(100.f, abY - 10.f - y);
            screens::card(U, pad, y, cw, ph, ui::CYAN);
            ui::icon(U, Gfx::IC_USERS, pad + 20.f, y + 20.f, 14.f, ui::CYAN, 1.f, 2.1f);
            ui::drawText(U, "PARTICIPANTS", pad + 34.f, y + 13.f, ui::BOLD, 11.f, ui::CYAN);
            std::string cnt = std::to_string((int)st.candidates.size());
            float cwid = std::max(26.f, ui::textW(U, cnt, ui::BOLD, 10.f) + 16.f);
            ui::box(U, pad + cw - 12.f - cwid, y + 10.f, cwid, 20.f, 10.f, 1.1f, ui::rgb(0x8CDBFF, 140), ui::rgb(0x23304F, 230));
            ui::drawCentered(U, cnt, SDL_FRect{pad + cw - 12.f - cwid, y + 10.f, cwid, 20.f}, ui::BOLD, 10.f, ui::CYAN);
            SDL_FRect vp{pad + 6.f, y + 38.f, cw - 12.f, std::max(40.f, ph - 44.f)};
            const float gap = 8.f, cardW = vp.w - 4.f, cardH = 54.f;
            const int n = (int)st.candidates.size();
            st.contentH = n > 0 ? (float)n * (cardH + gap) - gap + 4.f : 0.f;
            st.scrollY = std::clamp(st.scrollY, 0.f, std::max(0.f, st.contentH - vp.h));
            if (n == 0) {
                ui::drawCentered(U, "Waiting for participants...", vp, ui::MED, 12.f, ui::GREY);
            } else {
                ui::clipRect(U, vp);
                U.hasClip = true;
                U.hitClip = vp;
                for (int i = 0; i < n; ++i) {
                    float rx = vp.x + 2.f, ry = vp.y + (float)i * (cardH + gap) - st.scrollY;
                    if (ry + cardH < vp.y - 2.f || ry > vp.y + vp.h + 2.f) continue;
                    const CandidateEntry& c = st.candidates[(size_t)i];
                    U.amul = ui::easeOut((U.tAnim - 0.15f - std::min((float)i * 0.04f, 0.4f)) / 0.3f);
                    bool isMe = (c.participantId == st.myParticipantId);
                    bool isHostRow = (!rm.ownerId.empty() && c.authUid == rm.ownerId);
                    bool rd = c.ready || c.status == CandidateStatus::Ready;
                    bool off = (c.status == CandidateStatus::Disconnected);
                    ui::Color sc = off ? ui::RED : (isHostRow ? ui::GOLD : (rd ? ui::GREEN : ui::GREY));
                    ui::box(U, rx, ry, cardW, cardH, 10.f, isMe ? 1.4f : 1.f, isMe ? ui::CYAN : ui::rgb(0x4E7CC7, 100),
                            isMe ? ui::rgb(0x314778, 220) : ui::rgb(0x172036, 215));
                    ui::gradRR(U, rx + 8.f, ry + 10.f, 34.f, 34.f, 17.f, rd ? ui::rgb(0x2FD99B) : ui::rgb(0x5895F7), rd ? ui::rgb(0x168A62) : ui::rgb(0x2B6CD6));
                    std::string nm = c.name.empty() ? "Candidate" : c.name;
                    ui::drawCentered(U, ui::firstUtf8Initial(nm), SDL_FRect{rx + 8.f, ry + 10.f, 34.f, 34.f}, ui::BOLD, 14.f, ui::PUREW);
                    float removeW = (st.isHost && !isMe && !isHostRow) ? 34.f : 0.f;
                    ui::drawText(U, ui::clipToW(U, nm + (isMe ? " (You)" : ""), ui::SEMI, 12.f, std::max(40.f, cardW - 60.f - removeW)),
                                 rx + 50.f, ry + 8.f, ui::SEMI, 12.f, ui::WHITE);
                    std::string lab = off ? "Offline" : (isHostRow ? "Host" : (rd ? "Ready" : "Not ready"));
                    float lwid = ui::textW(U, lab, ui::BOLD, 9.5f) + 16.f;
                    ui::box(U, rx + 50.f, ry + 28.f, lwid, 19.f, 9.5f, 1.f, sc, ui::withAlpha(sc, 28));
                    ui::drawCentered(U, lab, SDL_FRect{rx + 50.f, ry + 28.f, lwid, 19.f}, ui::BOLD, 9.5f, sc);
                    if (removeW > 0.f) {
                        SDL_FRect xb{rx + cardW - 36.f, ry + 12.f, 30.f, 30.f};
                        ui::fillRRect(U, xb.x, xb.y, xb.w, xb.h, 9.f, ui::rgb(0x5E181E));
                        ui::icon(U, Gfx::IC_X, xb.x + 15.f, xb.y + 15.f, 12.f, ui::PUREW, 1.f, 2.5f);
                        std::string pid = c.participantId;
                        ui::addHit(U, xb, [pid] { if (RS().ops.onRemoveCandidate) RS().ops.onRemoveCandidate(pid); });
                    }
                    U.amul = 1.f;
                }
                U.hasClip = false;
                SDL_SetRenderClipRect(U.ren, nullptr);
            }
        }
        {   // portrait bottom action bar
            const float gap = 8.f, leftBtnW = std::min(126.f, cw * 0.36f);
            if (st.isHost) {
                SDL_FRect cb{pad, abY, leftBtnW, abH};
                ui::fillRRect(U, cb.x, cb.y, cb.w, cb.h, 12.f, ui::rgb(0xA32630));
                ui::labelIcon(U, cb, "Close", ui::BOLD, 12.f, ui::PUREW, Gfx::IC_X, 13.f, false);
                ui::addHit(U, cb, [] {
                    if (RS().ops.onCancelRoom) RS().ops.onCancelRoom();
                    if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit();
                });
                SDL_FRect sb{pad + leftBtnW + gap, abY, cw - leftBtnW - gap, abH};
                ui::fillRRect(U, sb.x, sb.y, sb.w, sb.h, 12.f, ui::rgb(0x24B47F));
                std::string lbl = nTotal > 0 ? "Start (" + std::to_string(nReady) + "/" + std::to_string(nTotal) + ")" : "Start Test";
                ui::labelIcon(U, sb, lbl, ui::BOLD, 13.5f, ui::PUREW, Gfx::IC_ARROW_RIGHT, 16.f, true);
                ui::addHit(U, sb, [] { if (RS().ops.onStartExam) RS().ops.onStartExam(); });
            } else {
                SDL_FRect lb{pad, abY, leftBtnW, abH};
                ui::fillRRect(U, lb.x, lb.y, lb.w, lb.h, 12.f, ui::rgb(0xA32630));
                ui::labelIcon(U, lb, "Leave", ui::BOLD, 12.f, ui::PUREW, Gfx::IC_POWER, 14.f, false);
                ui::addHit(U, lb, [] { if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit(); });
                SDL_FRect rb{pad + leftBtnW + gap, abY, cw - leftBtnW - gap, abH};
                ui::fillRRect(U, rb.x, rb.y, rb.w, rb.h, 12.f, myReady ? ui::rgb(0x1E9E73) : ui::rgb(0x3E3012));
                ui::strokeRRect(U, rb.x, rb.y, rb.w, rb.h, 12.f, 1.4f, myReady ? ui::GREEN : ui::GOLD);
                ui::labelIcon(U, rb, myReady ? "Ready!" : "I'm Ready", ui::BOLD, 13.5f, myReady ? ui::PUREW : ui::GOLD,
                              myReady ? Gfx::IC_CHECK : Gfx::IC_ARROW_RIGHT, 15.f, false);
                ui::addHit(U, rb, [] { if (RS().ops.onToggleReady) RS().ops.onToggleReady(); });
            }
        }
        (void)dt;
        return;
    }

    // ---------------- left: test details ----------------
    const bool compactW = (W < 1080.f);
    const float leftX = std::max(compactW ? 16.f : 24.f, (W - 1280.f) * 0.5f), leftW = compactW ? 268.f : 320.f, leftY = 84.f, leftH = H - leftY - 18.f;
    screens::card(U, leftX, leftY, leftW, leftH, accent);
    float ix = leftX + 18.f, iw = leftW - 36.f, cy = leftY + 18.f;
    ui::drawText(U, "TEST DETAILS", ix, cy, ui::BOLD, 12.5f, ui::GOLD);
    if (st.isHost) {
        SDL_FRect eb{ix + iw - 78.f, cy - 6.f, 78.f, 26.f};
        bool eh = ui::ptIn(eb, U.mx, U.my);
        ui::box(U, eb.x, eb.y, eb.w, eb.h, 8.f, 1.2f, eh ? ui::CYAN : ui::rgb(0x3D85F7), eh ? ui::rgb(0x1D4A92) : ui::rgb(0x26375F));
        ui::icon(U, Gfx::IC_PENCIL, eb.x + 17.f, eb.y + 13.f, 14.f, ui::CYAN, 1.f, 2.2f);
        ui::drawText(U, "Edit", eb.x + 29.f, eb.y + 4.5f, ui::BOLD, 11.5f, ui::PUREW);
        ui::addHit(U, eb, [] {
            RS().draftRules = RS().room.settings;
            RS().draftRules.durationMin = std::clamp(RS().draftRules.durationMin, 1, 20);
            RS().editRulesOpen = true;
        });
    }
    cy += 26.f;
    ui::drawText(U, ui::clipToW(U, displayTestName(ts, rm.hostName), ui::BOLD, 17.f, iw), ix, cy, ui::BOLD, 17.f, ui::PUREW);
    cy += 24.f;
    ui::drawText(U, ui::clipToW(U, "Hosted by " + (rm.hostName.empty() ? std::string("Host") : rm.hostName), ui::MED, 11.f, iw), ix, cy, ui::MED, 11.f, ui::GREY);
    cy += 24.f;
    ui::hGrad(U, ix, cy, iw, 1.f, ui::rgb(0x74CEF7, 110), ui::rgb(0x74CEF7, 0));
    cy += 12.f;

    // session timeline
    for (int i = 0; i < ns; ++i) {
        ui::Color bc = (i == 1) ? ui::rgb(0xB59CFF) : ui::GOLD;
        ui::fillRRect(U, ix, cy, iw, 44.f, 11.f, ui::rgb(0x141C30));
        ui::strokeRRect(U, ix, cy, iw, 44.f, 11.f, 1.f, ui::withAlpha(bc, 90));
        ui::fillRRect(U, ix + 8.f, cy + 9.f, 26.f, 26.f, 8.f, ui::withAlpha(bc, 40));
        ui::drawCentered(U, std::to_string(i + 1), SDL_FRect{ix + 8.f, cy + 9.f, 26.f, 26.f}, ui::BOLD, 12.f, bc);
        std::string tp = sessionPassageTopic(ts, i);
        ui::drawText(U, ui::clipToW(U, "Session " + std::to_string(i + 1) + (tp.empty() ? "" : "  -  " + tp), ui::SEMI, 11.5f, iw - 100.f),
                     ix + 44.f, cy + 7.f, ui::SEMI, 11.5f, ui::WHITE);
        ui::drawText(U, std::to_string(st.sessionWords[i]) + " words", ix + 44.f, cy + 25.f, ui::REG, 11.f, ui::GREY);
        std::string d = std::to_string(sessionDurationMin(ts, i)) + " min";
        float dw = ui::textW(U, d, ui::BOLD, 11.f);
        ui::drawText(U, d, ix + iw - 12.f - dw, cy + 15.f, ui::BOLD, 11.f, ui::GOLD);
        cy += 50.f;
        if (i == 0 && ns > 1) {
            ui::drawText(U, "Break  " + screens::fmtDur(ts.breakSec), ix + 8.f, cy - 2.f, ui::SEMI, 11.f, ui::rgb(0xC7B8FF));
            cy += 20.f;
        }
    }
    cy += 6.f;
    auto kv = [&](int ic, const char* k, const std::string& v, ui::Color c) {
        ui::icon(U, ic, ix + 9.f, cy + 9.f, 16.f, c, 1.f, 2.1f);
        ui::drawText(U, k, ix + 27.f, cy + 2.f, ui::REG, 12.f, ui::GREY);
        float vw = ui::textW(U, v, ui::SEMI, 12.f);
        ui::drawText(U, v, ix + iw - vw, cy + 2.f, ui::SEMI, 12.f, c);
        cy += 27.f;
    };
    kv(Gfx::IC_GLOBE, "Language", ts.language == "hi" ? "Hindi" : "English", ui::CYAN);
    kv(Gfx::IC_DELETE, "Backspace", ts.useBackspace ? "Allowed" : "Disabled", ts.useBackspace ? ui::GREEN : ui::RED);
    kv(Gfx::IC_TYPE, "Highlight", ts.highlightRunning ? "Active" : "Off", ui::WHITE);
    if (ts.targetWpm > 0) kv(Gfx::IC_GAUGE, "Target speed", std::to_string(ts.targetWpm) + " WPM", ui::GOLD);
    if (ts.targetAccuracy > 0) kv(Gfx::IC_TARGET, "Min accuracy", std::to_string(ts.targetAccuracy) + "%", ui::GREEN);

    // ---------------- right: banner, readiness, participants, actions ----------------
    const float sx = leftX + leftW + 16.f, sw = std::max(360.f, W - sx - leftX);
    float y = 14.f;
    {   // banner
        const float bh = 56.f;
        std::string hostStr = rm.hostName.empty() ? "Host" : rm.hostName;
        ui::glassPanel(U, sx, y, sw, bh, 14.f, ui::rgb(0x2C528E, 165), ui::rgb(0x8CDBFF, 95));
        ui::gradRR(U, sx + 10.f, y + 10.f, 36.f, 36.f, 18.f, ui::rgb(0x5895F7), ui::rgb(0x2B6CD6));
        ui::drawCentered(U, ui::firstUtf8Initial(hostStr), SDL_FRect{sx + 10.f, y + 10.f, 36.f, 36.f}, ui::BOLD, 16.f, ui::PUREW);
        ui::drawText(U, ui::clipToW(U, "Waiting Room  -  " + displayTestName(ts, rm.hostName), ui::BOLD, 16.f, sw - 280.f), sx + 58.f, y + 9.f, ui::BOLD, 16.f, ui::PUREW);
        ui::drawText(U, ui::clipToW(U, "Hosted by " + hostStr, ui::MED, 11.f, sw - 280.f), sx + 58.f, y + 31.f, ui::MED, 11.f, ui::GREY);
        ui::Color dotC = !rm.hostConnected ? ui::RED : ui::GREEN;
        const char* lbl = !rm.hostConnected ? "Host Offline" : "Host Online";
        float lw2 = ui::textW(U, lbl, ui::BOLD, 11.5f) + 44.f;
        float px = sx + sw - lw2 - 14.f;
        ui::box(U, px, y + 14.f, lw2, 28.f, 14.f, 1.f, ui::withAlpha(dotC, 170), ui::withAlpha(dotC, 28));
        float pl = 0.5f + 0.5f * std::sin(U.tAnim * 4.5f);
        ui::radialGlow(U, px + 18.f, y + 28.f, 10.f, ui::withAlpha(dotC, (int)(45 + 75 * pl)));
        ui::fillRRect(U, px + 13.f, y + 23.f, 10.f, 10.f, 5.f, dotC);
        ui::drawText(U, lbl, px + 32.f, y + 14.f + (28.f - ui::fh(U, ui::BOLD, 11.5f)) * 0.5f, ui::BOLD, 11.5f, dotC);
        y += bh + 10.f;
    }
    if (!rm.hostConnected) {
        int offSec = rm.hostOfflineSinceMs > 0 ? (int)std::max(0LL, (st.serverNowMs - rm.hostOfflineSinceMs) / 1000LL) : 0;
        std::string msg = "HOST OFFLINE  |  Reconnection window before expiry: " + fmtMMSS(std::max(0, 300 - offSec));
        ui::box(U, sx, y, sw, 34.f, 10.f, 1.2f, ui::RED, ui::rgb(0x450A0F, 225));
        ui::drawText(U, msg, sx + 14.f, y + 9.f, ui::BOLD, 11.5f, ui::rgb(0xCAE0FE));
        y += 44.f;
    } else if (!st.statusBanner.empty()) {
        const bool netErr = (st.statusBanner.find("No internet") != std::string::npos || st.statusBanner.find("no internet") != std::string::npos);
        ui::box(U, sx, y, sw, 34.f, 10.f, netErr ? 1.2f : 1.f, netErr ? ui::RED : ui::CYAN, netErr ? ui::rgb(0x450A0F, 225) : ui::rgb(0x2C406E, 210));
        ui::drawText(U, ui::clipToW(U, st.statusBanner, netErr ? ui::BOLD : ui::SEMI, 11.5f, sw - 28.f), sx + 14.f, y + 9.f, netErr ? ui::BOLD : ui::SEMI, 11.5f, ui::PUREW);
        y += 44.f;
    }

    {   // readiness
        const float rh = 78.f;
        screens::card(U, sx, y, sw, rh, ui::GREEN);
        char big[32];
        std::snprintf(big, sizeof(big), "%d / %d", nReady, std::max(nTotal, 0));
        ui::drawText(U, big, sx + 20.f, y + 12.f, ui::BOLD, 26.f, ui::GREEN);
        ui::drawText(U, "READY", sx + 24.f + ui::textW(U, big, ui::BOLD, 26.f), y + 26.f, ui::BOLD, 11.2f, ui::rgb(0x98AAC3));
        float frac = nTotal > 0 ? (float)nReady / (float)nTotal : 0.f;
        float fa = ui::animTo(U, "wr.ready", frac, 8.f, frac);
        const float bx = sx + 20.f, bw = sw - 40.f;
        ui::fillRRect(U, bx, y + 52.f, bw, 9.f, 4.5f, ui::rgb(0x2B3652));
        if (fa > 0.005f) ui::fillRRect(U, bx, y + 52.f, std::max(9.f, bw * fa), 9.f, 4.5f, ui::rgb(0x2FD99B));
        std::string hint = st.isHost ? (nReady == nTotal && nTotal > 0 ? "Everyone is ready - start whenever you like" : "You can start at any time; ready status is informational")
                                     : (myReady ? "You are ready. Waiting for the host to start the test" : "Press I'm Ready so the host knows you are set");
        float hw = ui::textW(U, hint, ui::MED, 11.f);
        ui::drawText(U, ui::clipToW(U, hint, ui::MED, 11.f, sw - 220.f), sx + sw - 20.f - std::min(hw, sw - 220.f), y + 18.f, ui::MED, 11.f, ui::GREY);
        y += rh + 10.f;
    }

    // action bar geometry (bottom)
    const float abH = 56.f, abY = H - 18.f - abH;
    // participants card
    {
        const float ph = std::max(120.f, abY - 10.f - y);
        screens::card(U, sx, y, sw, ph, ui::CYAN);
        ui::icon(U, Gfx::IC_USERS, sx + 28.f, y + 24.f, 15.f, ui::CYAN, 1.f, 2.1f);
        ui::drawText(U, "PARTICIPANTS", sx + 44.f, y + 17.f, ui::BOLD, 11.5f, ui::CYAN);
        std::string cnt = std::to_string((int)st.candidates.size());
        float cwid = std::max(28.f, ui::textW(U, cnt, ui::BOLD, 10.5f) + 18.f);
        ui::box(U, sx + sw - 18.f - cwid, y + 14.f, cwid, 22.f, 11.f, 1.1f, ui::rgb(0x8CDBFF, 140), ui::rgb(0x23304F, 230));
        ui::drawCentered(U, cnt, SDL_FRect{sx + sw - 18.f - cwid, y + 14.f, cwid, 22.f}, ui::BOLD, 10.5f, ui::CYAN);

        SDL_FRect vp{sx + 8.f, y + 48.f, sw - 16.f, std::max(40.f, ph - 56.f)};
        const int cols = std::clamp((int)(vp.w / 280.f), 1, 4);
        const float gap = 10.f, cardW = (vp.w - 8.f - gap * (cols - 1)) / cols, cardH = 60.f;
        const int n = (int)st.candidates.size();
        const int rowsN = (n + cols - 1) / cols;
        st.contentH = rowsN > 0 ? (float)rowsN * (cardH + gap) - gap + 4.f : 0.f;
        st.scrollY = std::clamp(st.scrollY, 0.f, std::max(0.f, st.contentH - vp.h));
        if (n == 0) {
            ui::drawCentered(U, "Waiting for participants to join...", vp, ui::MED, 13.f, ui::GREY);
        } else {
            ui::clipRect(U, vp);
            U.hasClip = true;
            U.hitClip = vp;
            for (int i = 0; i < n; ++i) {
                const CandidateEntry& c = st.candidates[(size_t)i];
                float rx = vp.x + 4.f + (float)(i % cols) * (cardW + gap);
                float ry = vp.y + (float)(i / cols) * (cardH + gap) - st.scrollY;
                if (ry + cardH < vp.y - 2.f || ry > vp.y + vp.h + 2.f) continue;
                U.amul = ui::easeOut((U.tAnim - 0.15f - std::min((float)i * 0.04f, 0.4f)) / 0.3f);
                bool isMe = (c.participantId == st.myParticipantId);
                bool isHostRow = (!rm.ownerId.empty() && c.authUid == rm.ownerId);
                bool rd = c.ready || c.status == CandidateStatus::Ready;
                bool off = (c.status == CandidateStatus::Disconnected);
                ui::Color sc = off ? ui::RED : (isHostRow ? ui::GOLD : (rd ? ui::GREEN : ui::GREY));
                ui::box(U, rx, ry, cardW, cardH, 12.f, isMe ? 1.4f : 1.f, isMe ? ui::CYAN : ui::rgb(0x4E7CC7, 100),
                        isMe ? ui::rgb(0x314778, 220) : ui::rgb(0x172036, 215));
                ui::gradRR(U, rx + 10.f, ry + 11.f, 38.f, 38.f, 19.f, rd ? ui::rgb(0x2FD99B) : ui::rgb(0x5895F7), rd ? ui::rgb(0x168A62) : ui::rgb(0x2B6CD6));
                std::string nm = c.name.empty() ? "Candidate" : c.name;
                ui::drawCentered(U, ui::firstUtf8Initial(nm), SDL_FRect{rx + 10.f, ry + 11.f, 38.f, 38.f}, ui::BOLD, 15.f, ui::PUREW);
                if (rd) {
                    ui::fillRRect(U, rx + 33.f, ry + 34.f, 16.f, 16.f, 8.f, ui::rgb(0x0E2E22));
                    ui::icon(U, Gfx::IC_CHECK, rx + 41.f, ry + 42.f, 10.f, ui::GREEN, 1.f, 3.f);
                }
                float removeW = (st.isHost && !isMe && !isHostRow) ? 36.f : 0.f;
                ui::drawText(U, ui::clipToW(U, nm + (isMe ? " (You)" : ""), ui::SEMI, 13.f, cardW - 70.f - removeW - 6.f), rx + 58.f, ry + 9.f, ui::SEMI, 13.f, ui::WHITE);
                std::string lab = off ? "Offline" : (isHostRow ? "Host" : (rd ? "Ready" : "Not ready"));
                float lwid = ui::textW(U, lab, ui::BOLD, 10.5f) + 18.f;
                ui::box(U, rx + 58.f, ry + 31.f, lwid, 21.f, 10.5f, 1.f, sc, ui::withAlpha(sc, 28));
                ui::drawCentered(U, lab, SDL_FRect{rx + 58.f, ry + 31.f, lwid, 21.f}, ui::BOLD, 10.5f, sc);
                if (removeW > 0.f) {
                    SDL_FRect xb{rx + cardW - 40.f, ry + 14.f, 32.f, 32.f};
                    bool hv = ui::ptIn(xb, U.mx, U.my) && ui::ptIn(vp, U.mx, U.my);
                    float ha = ui::animTo(U, "wr.rm" + std::to_string(i), hv ? 1.f : 0.f, 14.f);
                    ui::fillRRect(U, xb.x, xb.y, xb.w, xb.h, 10.f, ui::lerpC(ui::rgb(0x2A1A20), ui::rgb(0x7F1D25), ha));
                    ui::icon(U, Gfx::IC_X, xb.x + 16.f, xb.y + 16.f, 13.f, ui::lerpC(ui::rgb(0xF78A93), ui::PUREW, ha), 1.f, 2.6f);
                    std::string pid = c.participantId;
                    ui::addHit(U, xb, [pid] { if (RS().ops.onRemoveCandidate) RS().ops.onRemoveCandidate(pid); });
                }
                U.amul = 1.f;
            }
            U.hasClip = false;
            SDL_SetRenderClipRect(U.ren, nullptr);
        }
    }

    // action bar
    {
        const float gap = 12.f;
        if (st.isHost) {
            float cw2 = 170.f;
            SDL_FRect cb{sx, abY, cw2, abH};
            bool ch = ui::ptIn(cb, U.mx, U.my);
            ui::fillRRect(U, cb.x, cb.y, cb.w, cb.h, 13.f, ch ? ui::rgb(0xC12C38) : ui::rgb(0xA32630));
            ui::labelIcon(U, cb, "Close Room", ui::BOLD, 13.f, ui::PUREW, Gfx::IC_X, 14.f, false);
            ui::addHit(U, cb, [] {
                if (RS().ops.onCancelRoom) RS().ops.onCancelRoom();
                if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit();
            });
            SDL_FRect sb{sx + cw2 + gap, abY, sw - cw2 - gap, abH};
            bool sh = ui::ptIn(sb, U.mx, U.my);
            float sha = ui::animTo(U, "wr.start", sh ? 1.f : 0.f, 14.f);
            ui::shadow(U, sb.x, sb.y + 2.f, sb.w, sb.h, 14.f, 4.f, 12.f, ui::GREEN, 0.28f);
            ui::fillRRect(U, sb.x, sb.y, sb.w, sb.h, 14.f, ui::lerpC(ui::rgb(0x24B47F), ui::rgb(0x2FD99B), sha));
            std::string lbl = nTotal > 0 ? "Start Test  (" + std::to_string(nReady) + "/" + std::to_string(nTotal) + " ready)" : "Start Test";
            ui::labelIcon(U, sb, lbl, ui::BOLD, 15.f, ui::PUREW, Gfx::IC_ARROW_RIGHT, 18.f, true, 3.f * sha + 1.2f * std::sin(U.tAnim * 4.f));
            ui::addHit(U, sb, [] { if (RS().ops.onStartExam) RS().ops.onStartExam(); });
        } else {
            float lw2 = 170.f;
            SDL_FRect lb{sx, abY, lw2, abH};
            bool lh = ui::ptIn(lb, U.mx, U.my);
            ui::fillRRect(U, lb.x, lb.y, lb.w, lb.h, 13.f, lh ? ui::rgb(0xC12C38) : ui::rgb(0xA32630));
            ui::labelIcon(U, lb, "Leave Room", ui::BOLD, 13.f, ui::PUREW, Gfx::IC_POWER, 15.f, false);
            ui::addHit(U, lb, [] { if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit(); });
            SDL_FRect rb{sx + lw2 + gap, abY, sw - lw2 - gap, abH};
            float ra = ui::animTo(U, "wr.rdy", myReady ? 1.f : 0.f, 12.f, myReady ? 1.f : 0.f);
            ui::fillRRect(U, rb.x, rb.y, rb.w, rb.h, 14.f, ui::lerpC(ui::rgb(0x3E3012), ui::rgb(0x1E9E73), ra));
            ui::strokeRRect(U, rb.x, rb.y, rb.w, rb.h, 14.f, 1.5f, ui::lerpC(ui::GOLD, ui::GREEN, ra));
            ui::labelIcon(U, rb, myReady ? "You're Ready  (tap to undo)" : "I'm Ready", ui::BOLD, 15.f,
                          myReady ? ui::PUREW : ui::GOLD, myReady ? Gfx::IC_CHECK : Gfx::IC_ARROW_RIGHT, 17.f, false);
            ui::addHit(U, rb, [] { if (RS().ops.onToggleReady) RS().ops.onToggleReady(); });
        }
    }
    (void)dt;
}

}  // namespace

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const RoomBackendOps& ops) {
    RSState& st = RS();
    st.ui.win = win;
    st.ui.ren = ren;
    st.ops = ops;
    st.editRulesOpen = false;
    st.rulesSliderDrag = false;
    st.rulesSliderRect = SDL_FRect{0, 0, 0, 0};
    if (ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
    st.reviewMode = false;
    st.reviewPid.clear();
    st.rvLoadedPid.clear();
    st.rvLoadedBlob.clear();
    st.rvPx = st.rvPy = st.rvPw = st.rvPh = 0;
    st.rvPtrCaptured = false;
    st.specLaunched = false;
    st.specPtrCaptured = false;
    st.scrollY = 0.f;
    st.toastT = 0.f;
    st.endConfirmT = 0.f;
    st.lastRev = 0;
    st.reviewSess = 0;
    st.sessionWords[0] = 0;
    st.sessionWords[1] = 0;
    st.ui.tAnim = 0.f;
    st.ui.down = false;
    st.ui.dragging = false;
    st.ui.hasActiveFinger = false;
    st.open = true;
    st.ui.pxW = std::max(64, fw);
    st.ui.pxH = std::max(64, fh);
    st.ui.sc = screens::screenScale(st.ui.win, st.ui.pxW, st.ui.pxH);
    st.ui.W = (float)st.ui.pxW / st.ui.sc;
    st.ui.H = (float)st.ui.pxH / st.ui.sc;
    if (win) SDL_StopTextInput(win);
}

void close() {
    RSState& st = RS();
    if (ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
    ExamTyping::Embed::closeSpectator();
    st.specLaunched = false;
    st.reviewMode = false;
    st.editRulesOpen = false;
    st.rulesSliderDrag = false;
    st.reviewPid.clear();
    st.rvLoadedPid.clear();
    st.rvLoadedBlob.clear();
    st.rvPtrCaptured = false;
    st.specPtrCaptured = false;
    st.candidates.clear();
    st.room = RoomInfo{};
    st.draftRules = TestSettings{};
    st.ops = RoomBackendOps{};
    st.statusBanner.clear();
    st.toast.clear();
    st.myParticipantId.clear();
    st.myAuthUid.clear();
    st.sessionWords[0] = 0;
    st.sessionWords[1] = 0;
    st.lastRev = 0;
    st.ui.hits.clear();
    st.ui.anim.clear();
    st.ui.down = false;
    st.ui.dragging = false;
    st.ui.hasActiveFinger = false;
    st.open = false;
}
bool isOpen() { return RS().open; }
void resetAssets() { ui::releaseAssets(RS().ui); Gfx::releaseIcons(); }

void openParticipantView(const std::string& participantId) {
    if (!RS().open || participantId.empty()) return;
    openReviewFor(participantId);
}

void closeParticipantView() {
    if (RS().reviewMode) closeReviewMode();
}

bool isParticipantViewOpen() { return RS().reviewMode; }

void updateState(const RoomInfo& room,
                 const std::vector<CandidateEntry>& candidates,
                 const std::string& myParticipantId,
                 const std::string& myAuthUid,
                 bool isHost,
                 int64_t syncedServerNowMs,
                 const std::string& statusBanner,
                 uint64_t revision) {
    RSState& st = RS();
    st.myParticipantId = myParticipantId;
    st.myAuthUid = myAuthUid;
    st.isHost = isHost;
    st.serverNowMs = syncedServerNowMs;
    st.statusBanner = statusBanner;
    // Nothing changed since the last frame: skip the (string-heavy) copy and the sort.
    if (revision != 0 && revision == st.lastRev && st.room.roomId == room.roomId && st.room.status == room.status &&
        st.room.effectiveCompleted == room.effectiveCompleted && st.room.hostConnected == room.hostConnected) return;
    st.lastRev = revision;
    st.room = room;
    st.candidates = candidates;
    st.sessionWords[0] = ui::countWords(sessionPassageText(room.settings, 0));
    st.sessionWords[1] = ui::countWords(sessionPassageText(room.settings, 1));
    sortLeaderboard(st.candidates);
}

void showToast(const std::string& msg, float durationSec) { RS().toast = msg; RS().toastT = std::max(0.5f, durationSec); }

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    RSState& st = RS();
    if (!st.open) return;
    screens::stdScale(st.ui, fw, fh);
    float vx = lx / st.ui.sc, vy = ly / st.ui.sc;

    if (st.reviewMode) {
        float leftX, leftY, leftW, leftH, rSx, rSy, rSw, rSh;
        bool rvPortrait = false;
        reviewLayout(st, leftX, leftY, leftW, leftH, rSx, rSy, rSw, rSh, rvPortrait);
        (void)leftX; (void)leftY; (void)leftW; (void)leftH; (void)rvPortrait;
        bool inStage = (vx >= rSx && vx < rSx + rSw && vy >= rSy && vy < rSy + rSh);
        int ppx, ppy, ppw, pph;
        panelPxRect(st, rSx, rSy, rSw, rSh, ppx, ppy, ppw, pph);
        float rlx = lx - (float)ppx, rly = ly - (float)ppy;
        bool rvOpen = ReviewPage::Embed::isOpen();
        // Review page always sits above the live spectator; never route through a stale one.
        bool specOpen = !rvOpen && ExamTyping::Embed::isOpen() && ExamTyping::Embed::isEmbedded();
        SDL_Rect specVp = embeddedVpRect(st, rSx, rSy, rSw, rSh);
        bool inSpec = specOpen && lx >= (float)specVp.x && lx < (float)(specVp.x + specVp.w) &&
                      ly >= (float)specVp.y && ly < (float)(specVp.y + specVp.h);
        auto syncRvClose = [&]() -> bool {
            if (ReviewPage::Embed::isOpen() &&
                ReviewPage::Embed::consumeCloseAction() != ReviewPage::CloseAction::None) {
                closeReviewMode();
                return true;
            }
            return false;
        };
        auto syncSpecClose = [&]() -> bool {
            if (!ExamTyping::Embed::isOpen() && ExamTyping::Embed::spectatorQuitByUser()) {
                closeReviewMode();
                return true;
            }
            return false;
        };
        switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) {
                if (rvOpen) {
                    ReviewPage::Embed::onEvent(e, rlx, rly, ppw, pph);
                    (void)ReviewPage::Embed::consumeCloseAction();
                }
                if (specOpen) {
                    forwardEmbeddedSpecEvent(e, specVp);
                    syncSpecClose();
                    return;
                }
                closeReviewMode();
                return;
            }
            if (specOpen) {
                forwardEmbeddedSpecEvent(e, specVp);
                if (syncSpecClose()) return;
                return;
            }
            if (rvOpen) {
                ReviewPage::Embed::onEvent(e, rlx, rly, ppw, pph);
                syncRvClose();
            }
            return;
        case SDL_EVENT_MOUSE_WHEEL: {
            if (specOpen && (inSpec || st.specPtrCaptured)) {
                forwardEmbeddedSpecEvent(e, specVp);
                syncSpecClose();
            } else if (rvOpen && inStage) {
                ReviewPage::Embed::onEvent(e, rlx, rly, ppw, pph);
                syncRvClose();
            } else {
                float dy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f) * 52.f;
                float maxS = std::max(0.f, st.reviewListContentH - st.reviewListVpH);
                st.scrollY = std::clamp(st.scrollY - dy, 0.f, maxS);
            }
            return;
        }
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: {
            // Taps outside the embedded stage fall through to the normal handler below,
            // which must see the finger state exactly as it was before this block.
            const bool prevHasFinger = st.ui.hasActiveFinger;
            const SDL_FingerID prevFinger = st.ui.activeFinger;
            if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_MOTION ||
                e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) {
                st.ui.seenFinger = true;
                if (e.type == SDL_EVENT_FINGER_DOWN) {
                    if (st.ui.hasActiveFinger) return;
                    st.ui.hasActiveFinger = true;
                    st.ui.activeFinger = e.tfinger.fingerID;
                } else if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) {
                    return;
                } else if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) {
                    st.ui.hasActiveFinger = false;
                }
            }
            if (specOpen) {
                bool forward = false;
                bool captured = st.specPtrCaptured;
                if (e.type == SDL_EVENT_MOUSE_MOTION) {
                    if (!(st.ui.seenFinger && e.motion.which == SDL_TOUCH_MOUSEID)) {
                        forward = captured || inSpec;
                        if (forward) { st.ui.mx = vx; st.ui.my = vy; }
                    }
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    if (e.button.button == SDL_BUTTON_LEFT &&
                        (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID) &&
                        (captured || inSpec)) {
                        forward = true;
                        st.specPtrCaptured = true;
                    }
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                    if (e.button.button == SDL_BUTTON_LEFT &&
                        (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID) && captured) {
                        forward = true;
                        st.specPtrCaptured = false;
                    }
                } else if (e.type == SDL_EVENT_FINGER_DOWN) {
                    if (inSpec) { forward = true; st.specPtrCaptured = true; }
                } else if (e.type == SDL_EVENT_FINGER_MOTION) {
                    if (captured) forward = true;
                } else if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) {
                    if (captured) { forward = true; st.specPtrCaptured = false; }
                }
                if (forward) {
                    forwardEmbeddedSpecEvent(e, specVp);
                    if (syncSpecClose()) return;
                    if (inSpec || captured) return;
                }
                if (inSpec) return;
            }
            if (rvOpen) {
                bool forward = false;
                bool captured = st.rvPtrCaptured;
                if (e.type == SDL_EVENT_MOUSE_MOTION) {
                    if (!(st.ui.seenFinger && e.motion.which == SDL_TOUCH_MOUSEID)) {
                        forward = captured || inStage;
                        if (forward) { st.ui.mx = vx; st.ui.my = vy; }
                    }
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
                    if (e.button.button == SDL_BUTTON_LEFT &&
                        (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID) && inStage) {
                        forward = true;
                        st.rvPtrCaptured = true;
                    }
                } else if (e.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                    if (e.button.button == SDL_BUTTON_LEFT &&
                        (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID) && st.rvPtrCaptured) {
                        forward = true;
                        st.rvPtrCaptured = false;
                    }
                } else if (e.type == SDL_EVENT_FINGER_DOWN) {
                    if (inStage) { forward = true; st.rvPtrCaptured = true; }
                } else if (e.type == SDL_EVENT_FINGER_MOTION) {
                    if (st.rvPtrCaptured) forward = true;
                } else if (e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_CANCELED) {
                    if (st.rvPtrCaptured) { forward = true; st.rvPtrCaptured = false; }
                }
                if (forward) {
                    ReviewPage::Embed::onEvent(e, rlx, rly, ppw, pph);
                    if (syncRvClose()) return;
                    if (inStage || captured) return;
                }
            }
            st.ui.hasActiveFinger = prevHasFinger;
            st.ui.activeFinger = prevFinger;
            break;
        }
        default:
            break;
        }
    }

    switch (e.type) {
    case SDL_EVENT_KEY_DOWN:
        if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) {
            if (st.editRulesOpen) st.editRulesOpen = false;
            else if (st.ops.onLeaveOrExit) st.ops.onLeaveOrExit();
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (st.editRulesOpen) break;
        st.scrollY -= e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f) * 42.f;
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (st.ui.seenFinger && e.motion.which == SDL_TOUCH_MOUSEID) break;
        if (st.rulesSliderDrag) {
            st.ui.mx = vx; st.ui.my = vy;
            setRulesDurationFromX(vx);
            break;
        }
        if (st.ui.down && !st.editRulesOpen) {
            if (!st.ui.dragging && std::hypot(vx - st.ui.downX, vy - st.ui.downY) > 8.f) st.ui.dragging = true;
            if (st.ui.dragging) st.scrollY -= (vy - st.ui.my);
        }
        st.ui.mx = vx; st.ui.my = vy;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            st.ui.mx = st.ui.downX = vx; st.ui.my = st.ui.downY = vy;
            st.ui.down = true; st.ui.dragging = false;
            if (st.editRulesOpen && inRulesSlider(vx, vy)) {
                st.rulesSliderDrag = true;
                setRulesDurationFromX(vx);
            }
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT && (!st.ui.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            st.ui.mx = vx; st.ui.my = vy;
            if (st.rulesSliderDrag) {
                setRulesDurationFromX(vx);
                st.rulesSliderDrag = false;
                st.ui.down = false; st.ui.dragging = false;
                break;
            }
            bool tap = st.ui.down && !st.ui.dragging;
            st.ui.down = false; st.ui.dragging = false;
            if (tap) {
                for (size_t i = st.ui.hits.size(); i-- > 0;) {
                    if (ui::ptIn(st.ui.hits[i].r, vx, vy)) { auto fn = st.ui.hits[i].fn; fn(); return; }
                }
            }
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        st.ui.seenFinger = true;
        if (st.ui.hasActiveFinger) break;
        st.ui.hasActiveFinger = true;
        st.ui.activeFinger = e.tfinger.fingerID;
        st.ui.mx = st.ui.downX = vx; st.ui.my = st.ui.downY = vy;
        st.ui.down = true; st.ui.dragging = false;
        if (st.editRulesOpen && inRulesSlider(vx, vy)) {
            st.rulesSliderDrag = true;
            setRulesDurationFromX(vx);
        }
        break;
    case SDL_EVENT_FINGER_MOTION:
        st.ui.seenFinger = true;
        if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) break;
        if (st.rulesSliderDrag) {
            st.ui.mx = vx; st.ui.my = vy;
            setRulesDurationFromX(vx);
            break;
        }
        if (st.ui.down && !st.editRulesOpen) {
            if (!st.ui.dragging && std::hypot(vx - st.ui.downX, vy - st.ui.downY) > 8.f) st.ui.dragging = true;
            if (st.ui.dragging) st.scrollY -= (vy - st.ui.my);
        }
        st.ui.mx = vx; st.ui.my = vy;
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        st.ui.seenFinger = true;
        if (!st.ui.hasActiveFinger || e.tfinger.fingerID != st.ui.activeFinger) break;
        st.ui.hasActiveFinger = false;
        st.ui.mx = vx; st.ui.my = vy;
        {
            if (st.rulesSliderDrag) {
                if (e.type == SDL_EVENT_FINGER_UP) setRulesDurationFromX(vx);
                st.rulesSliderDrag = false;
                st.ui.down = false; st.ui.dragging = false;
                break;
            }
            bool tap = (e.type == SDL_EVENT_FINGER_UP) && st.ui.down && !st.ui.dragging;
            st.ui.down = false; st.ui.dragging = false;
            if (tap) {
                for (size_t i = st.ui.hits.size(); i-- > 0;) {
                    if (ui::ptIn(st.ui.hits[i].r, vx, vy)) { auto fn = st.ui.hits[i].fn; fn(); return; }
                }
            }
        }
        break;
    default: break;
    }
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh) {
    RSState& st = RS();
    if (!st.open || !ren) return false;
    if (!std::isfinite(dt) || dt < 0.f) dt = 0.016f;
    st.ui.ren = ren;
    st.ui.pxW = std::max(64, fw); st.ui.pxH = std::max(64, fh);
    float targetSc = screens::screenScale(st.ui.win, st.ui.pxW, st.ui.pxH);
    if (std::fabs(targetSc - st.ui.sc) > 0.01f) { st.ui.sc = targetSc; ui::releaseAssets(st.ui); }
    else st.ui.sc = targetSc;
    st.ui.W = (float)st.ui.pxW / st.ui.sc; st.ui.H = (float)st.ui.pxH / st.ui.sc;
    ++st.ui.frame;
    st.ui.tAnim += std::clamp(dt, 0.001f, 0.05f);
    st.ui.dt = std::clamp(dt, 0.001f, 0.05f);
    st.ui.amul = 1.f;
    if (st.toastT > 0.f) st.toastT = std::max(0.f, st.toastT - dt);
    if (st.endConfirmT > 0.f) st.endConfirmT = std::max(0.f, st.endConfirmT - dt);
    st.ui.hits.clear();
    st.ui.hasClip = false;

    const float W = st.ui.W, H = st.ui.H;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    // 1. Typing Race Cyber-Space Animated Background
    ui::fillGrad(st.ui, 0, 0, W, H, ui::BG1, ui::BG0);
    ui::radialGlow(st.ui, 260.f + std::sin(st.ui.tAnim * 0.3f) * 90.f, 150.f, 300.f, ui::rgb(0x317DF7, 58));
    ui::radialGlow(st.ui, W - 260.f + std::cos(st.ui.tAnim * 0.25f) * 80.f, H - 120.f, 340.f, ui::rgb(0x31B9F7, 44));
    for (int i = 0; i < 8; ++i) {
        float sx = std::fmod(i * 197.f + st.ui.tAnim * (220.f + i * 16.f), W + 220.f) - 120.f;
        float sy = 40.f + std::fmod(i * 91.f, H - 80.f);
        ui::hGrad(st.ui, sx, sy, 85.f + i * 7.f, 1.8f, ui::rgb(0x74CEF7, 0), ui::rgb(0xA0E1FF, 52));
    }

    const RoomInfo& rm = st.room;
    const bool portrait = (W < 700.f);
    const float leftX = portrait ? 12.f : std::max((W < 1080.f) ? 16.f : 24.f, (W - 1280.f) * 0.5f);
    const float leftW = portrait ? std::max(200.f, W - 24.f) : ((W < 1080.f) ? 248.f : 296.f);
    const float stageX = portrait ? 12.f : (leftX + leftW + 16.f);
    const float stageW = portrait ? leftW : std::max(280.f, W - stageX - leftX);

    // 2. Top-Left Typing Maestro LIVE Lockup (hidden while reviewing a candidate)
    if (!st.reviewMode) {
        ui::drawText(st.ui, "TYPING", 26.f, 12.f, ui::BOLD, 24.f, ui::PUREW);
        ui::drawText(st.ui, "MAESTRO", 26.f, 38.f, ui::BOLD, 20.f, ui::CYAN);
        float bx = 136.f, by = 14.f;
        float bl = 0.5f + 0.5f * std::sin(st.ui.tAnim * 4.f);
        ui::fillRRect(st.ui, bx, by, 66.f, 26.f, 13.f, ui::rgb(0x1E1708));
        ui::strokeRRect(st.ui, bx, by, 66.f, 26.f, 13.f, 1.3f, ui::rgb(0xF5B731));
        ui::radialGlow(st.ui, bx + 16.f, by + 13.f, 12.f, ui::rgb(0xF73E4E, (Uint8)(40 + 100 * bl)));
        ui::fillRRect(st.ui, bx + 12.f, by + 9.f, 8.f, 8.f, 4.f, ui::rgb(0xF73E4E));
        ui::drawText(st.ui, "LIVE", bx + 26.f, by + (26.f - ui::fh(st.ui, ui::BOLD, 11.5f)) * 0.5f, ui::BOLD, 11.5f, ui::rgb(0xF7B931));
        ui::hGrad(st.ui, 26.f, 68.f, 250.f, 2.5f, ui::rgb(0x31B9F7, 220), ui::rgb(0x31B9F7, 0));
    }

    // 2b. Participant Review / Live Typing Mode (embedded full-height stage)
    if (st.reviewMode) {
        float rlX, rlY, rlW, rlH, rsX, rsY, rsW, rsH;
        bool rvPortrait = false;
        reviewLayout(st, rlX, rlY, rlW, rlH, rsX, rsY, rsW, rsH, rvPortrait);
        (void)rvPortrait;
        drawReviewHeader(st, rlX, 8.f, rlW);
        drawReviewList(st, rlX, rlY, rlW, rlH);
        if (st.reviewMode) drawReviewStage(st, ren, dt, rsX, rsY, rsW, rsH);
        if (st.toastT > 0.f && !st.toast.empty()) {
            float ta = std::min(1.f, st.toastT * 2.5f);
            float tw = ui::textW(st.ui, st.toast, ui::SEMI, 12.f) + 28.f;
            float tx = (W - tw) * 0.5f, ty = H - 52.f;
            ui::box(st.ui, tx, ty, tw, 32.f, 16.f, 1.f, ui::CYAN, ui::rgb(0x131B2E), ta);
            ui::drawCentered(st.ui, st.toast, SDL_FRect{tx, ty, tw, 32.f}, ui::SEMI, 12.f, ui::PUREW, ta);
        }
        return st.open;
    }

    const bool waitingUi = (rm.status == RoomStatus::Waiting);
    if (waitingUi) drawWaitingRoom(st, dt);
    if (!waitingUi) {
    const bool isLive = (rm.settings.roomMode == "live");
    const bool roomDone = (rm.status == RoomStatus::Completed || rm.effectiveCompleted);
    const bool hostOnline = rm.hostConnected || st.isHost;
    ui::Color dotC = ui::CYAN;
    const char* connLbl = "Waiting Room";
    if (isLive) {
        if (rm.status == RoomStatus::Cancelled) {
            dotC = ui::RED; connLbl = "Test Ended";
        } else {
            dotC = st.isHost ? ui::GOLD : ui::GREEN;
            connLbl = st.isHost ? "Live Analysis" : "Live Test Active";
        }
    } else if (roomDone) {
        dotC = ui::CYAN; connLbl = "Test Completed";
    } else if (!hostOnline) {
        dotC = ui::RED; connLbl = "Host Offline";
    } else if (rm.status == RoomStatus::Running) {
        dotC = ui::GREEN; connLbl = "Test Running";
    }

    int nTotal = (int)st.candidates.size(), nReady = 0, nTyping = 0, nDone = 0, nWait = 0, nDisc = 0;
    for (const auto& c : st.candidates) {
        switch (c.status) {
            case CandidateStatus::Ready:        ++nReady; break;
            case CandidateStatus::Typing:       ++nTyping; break;
            case CandidateStatus::Completed:    ++nDone; break;
            case CandidateStatus::Disconnected: ++nDisc; break;
            default:                            ++nWait; break;
        }
    }

    float stageListTop = 70.f;
    float stageListBottom = H - 18.f;
    if (portrait) {
        float y = 74.f;
        const float h = 40.f, gap = 8.f;
        const float cw1 = (stageW - gap) * 0.54f, cw2 = stageW - gap - cw1;
        std::string hostStr = rm.hostName.empty() ? "Host" : rm.hostName;
        ui::glassPanel(st.ui, stageX, y, cw1, h, 12.f, ui::rgb(0x2C528E, 165), ui::rgb(0x8CDBFF, 95));
        ui::gradRR(st.ui, stageX + 6.f, y + 6.f, 28.f, 28.f, 14.f, ui::rgb(0x5895F7), ui::rgb(0x2B6CD6));
        ui::drawCentered(st.ui, ui::firstUtf8Initial(hostStr), SDL_FRect{stageX + 6.f, y + 6.f, 28.f, 28.f}, ui::BOLD, 12.5f, ui::PUREW);
        ui::drawText(st.ui, ui::clipToW(st.ui, hostStr, ui::SEMI, 11.5f, std::max(24.f, cw1 - 46.f)),
                     stageX + 40.f, y + 12.f, ui::SEMI, 11.5f, ui::WHITE);

        float sx = stageX + cw1 + gap;
        ui::glassPanel(st.ui, sx, y, cw2, h, 12.f, ui::rgb(0x2C528E, 165), ui::rgb(0x8CDBFF, 95));
        ui::fillRRect(st.ui, sx + 10.f, y + 15.f, 10.f, 10.f, 5.f, dotC);
        ui::drawText(st.ui, ui::clipToW(st.ui, connLbl, ui::BOLD, 10.5f, std::max(24.f, cw2 - 30.f)),
                     sx + 25.f, y + 12.5f, ui::BOLD, 10.5f, dotC);
        y += h + 8.f;

        // Compact horizontal details + KPI strip
        const float stripH = 92.f;
        ui::glassPanel(st.ui, stageX, y, stageW, stripH, 13.f, ui::rgb(0x2C528E, 165), ui::rgb(0x8CDBFF, 95));
        std::string meta = displayTestName(rm.settings, rm.hostName) + "  ·  " +
                           (rm.settings.language == "hi" ? "Hindi" : "English") + "  ·  " +
                           (sessionCount(rm.settings) > 1
                                ? std::to_string(sessionDurationMin(rm.settings, 0)) + "+" + std::to_string(sessionDurationMin(rm.settings, 1)) + "m"
                                : std::to_string(std::clamp(rm.settings.durationMin, 1, 20)) + "m");
        ui::drawText(st.ui, ui::clipToW(st.ui, meta, ui::BOLD, 11.f, stageW - 24.f),
                     stageX + 12.f, y + 10.f, ui::BOLD, 11.f, ui::GOLD);
        struct SP { const char* lbl; int val; ui::Color c; } stats[4] = {
            {"TOTAL", nTotal, ui::CYAN},
            {"READY", nReady + nWait, ui::GOLD},
            {"TYPING", nTyping, ui::rgb(0x5F99F7)},
            {"DONE", nDone, ui::GREEN},
        };
        const float kw = (stageW - 24.f - 3.f * 6.f) / 4.f;
        for (int i = 0; i < 4; ++i) {
            float kx = stageX + 12.f + (float)i * (kw + 6.f), ky = y + 34.f;
            ui::box(st.ui, kx, ky, kw, 48.f, 9.f, 1.f, ui::rgb(0x4E7CC7, 110), ui::rgb(0x131B2E, 235));
            ui::drawCentered(st.ui, std::to_string(stats[i].val), SDL_FRect{kx, ky + 4.f, kw, 24.f}, ui::BOLD, 16.f, stats[i].c);
            ui::drawCentered(st.ui, stats[i].lbl, SDL_FRect{kx, ky + 28.f, kw, 14.f}, ui::SEMI, 8.5f, ui::GREY);
        }
        stageListTop = y + stripH + 8.f;

        const float abH = 44.f, abY = H - 12.f - abH;
        stageListBottom = abY - 8.f;
        const bool canEnd = (st.isHost && isLive && rm.status == RoomStatus::Running);
        if (canEnd) {
            bool confirming = (st.endConfirmT > 0.f);
            float ew = std::min(136.f, stageW * 0.42f);
            SDL_FRect eb{stageX + stageW - ew, abY, ew, abH};
            ui::fillRRect(st.ui, eb.x, eb.y, eb.w, eb.h, 11.f, confirming ? ui::rgb(0xA32630) : ui::rgb(0x5E181E));
            ui::strokeRRect(st.ui, eb.x, eb.y, eb.w, eb.h, 11.f, 1.1f, confirming ? ui::GOLD : ui::RED);
            ui::labelIcon(st.ui, eb, confirming ? "Confirm?" : "End Test", ui::BOLD, 11.5f, ui::PUREW, confirming ? Gfx::IC_X : Gfx::IC_POWER, 13.f, false);
            ui::addHit(st.ui, eb, [] {
                RSState& rs = RS();
                if (rs.endConfirmT <= 0.f) { rs.endConfirmT = 3.0f; return; }
                rs.endConfirmT = 0.f;
                if (rs.ops.onCancelRoom) rs.ops.onCancelRoom();
                if (rs.ops.onLeaveOrExit) rs.ops.onLeaveOrExit();
            });
            SDL_FRect bb{stageX, abY, stageW - ew - 8.f, abH};
            ui::fillRRect(st.ui, bb.x, bb.y, bb.w, bb.h, 11.f, ui::rgb(0x2E76E8));
            ui::labelIcon(st.ui, bb, "Back to Lobby", ui::BOLD, 12.5f, ui::PUREW, Gfx::IC_ARROW_RIGHT, 15.f, false, 0.f);
            ui::addHit(st.ui, bb, [] { if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit(); });
        } else {
            SDL_FRect bb{stageX, abY, stageW, abH};
            ui::fillRRect(st.ui, bb.x, bb.y, bb.w, bb.h, 11.f, ui::rgb(0x2E76E8));
            ui::labelIcon(st.ui, bb, "Back to Lobby", ui::BOLD, 12.5f, ui::PUREW, Gfx::IC_ARROW_RIGHT, 15.f, false, 0.f);
            ui::addHit(st.ui, bb, [] { if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit(); });
        }
    } else {
    // 3. Top Bar (Creator Pill + Host Online / Countdown + Status Badge)
    {
        float y = 14.f, h = 42.f;
        const bool canEnd = (st.isHost && isLive && rm.status == RoomStatus::Running);
        bool confirming = (st.endConfirmT > 0.f);
        float endW = canEnd ? (confirming ? 132.f : 108.f) : 0.f;
        float barAvail = std::max(220.f, stageW - (canEnd ? (endW + 10.f) : 0.f));
        float creatorW = std::min(250.f, (barAvail - 14.f) * 0.52f);
        float statusW = std::min(240.f, barAvail - 14.f - creatorW);
        std::string hostStr = rm.hostName.empty() ? "Host" : rm.hostName;
        ui::glassPanel(st.ui, stageX, y, creatorW, h, 14.f, ui::rgb(0x2C528E, 165), ui::rgb(0x8CDBFF, 95));
        std::string ini = ui::firstUtf8Initial(hostStr);
        ui::gradRR(st.ui, stageX + 8.f, y + 7.f, 28.f, 28.f, 14.f, ui::rgb(0x5895F7), ui::rgb(0x2B6CD6));
        ui::drawCentered(st.ui, ini, SDL_FRect{stageX + 8.f, y + 7.f, 28.f, 28.f}, ui::BOLD, 13.f, ui::PUREW);
        ui::drawText(st.ui, ui::clipToW(st.ui, "Creator: " + hostStr, ui::SEMI, 13.f, std::max(40.f, creatorW - 52.f)),
                     stageX + 44.f, y + 12.f, ui::SEMI, 13.f, ui::WHITE);

        float sx = stageX + creatorW + 14.f;
        ui::glassPanel(st.ui, sx, y, statusW, h, 14.f, ui::rgb(0x2C528E, 165), ui::rgb(0x8CDBFF, 95));
        {
            float pl = 0.5f + 0.5f * std::sin(st.ui.tAnim * 4.5f);
            ui::radialGlow(st.ui, sx + 19.5f, y + 20.5f, 13.f, ui::withAlpha(dotC, (int)(45 + 75 * pl)));
            ui::fillRRect(st.ui, sx + 14.f, y + 15.f, 11.f, 11.f, 5.5f, dotC);
        }
        ui::drawText(st.ui, ui::clipToW(st.ui, connLbl, ui::BOLD, 12.5f, std::max(40.f, statusW - 44.f)), sx + 34.f, y + 12.f, ui::BOLD, 12.5f, dotC);

        // Creator-only small button in the top-right to end an active Live Test early (away from Back to Lobby).
        if (canEnd) {
            float bh = 34.f;
            float bx = stageX + stageW - endW, by = y + (h - bh) * 0.5f;
            if (bx > sx + statusW + 6.f) {
                SDL_FRect eb{bx, by, endW, bh};
                bool eh = ui::ptIn(eb, st.ui.mx, st.ui.my);
                float ea = ui::animTo(st.ui, "live.end", eh ? 1.f : 0.f, 14.f);
                ui::Color bg = confirming
                                   ? ui::lerpC(ui::rgb(0xA32630), ui::rgb(0xC9303C), ea)
                                   : ui::lerpC(ui::rgb(0x2A1620), ui::rgb(0x5E181E), ea);
                ui::Color brd = confirming ? ui::GOLD : ui::lerpC(ui::rgb(0xA33844), ui::RED, ea);
                ui::fillRRect(st.ui, eb.x, eb.y, eb.w, eb.h, 10.f, bg);
                ui::strokeRRect(st.ui, eb.x, eb.y, eb.w, eb.h, 10.f, 1.1f, brd);
                ui::labelIcon(st.ui, eb, confirming ? "Confirm End?" : "End Test", ui::BOLD, 11.5f,
                              ui::PUREW, confirming ? Gfx::IC_X : Gfx::IC_POWER, 13.f, false);
                ui::addHit(st.ui, eb, [] {
                    RSState& rs = RS();
                    if (rs.endConfirmT <= 0.f) {
                        rs.endConfirmT = 3.0f;
                        return;
                    }
                    rs.endConfirmT = 0.f;
                    if (rs.ops.onCancelRoom) rs.ops.onCancelRoom();
                    if (rs.ops.onLeaveOrExit) rs.ops.onLeaveOrExit();
                });
            }
        }
    }

    // 4. LEFT SIDEBAR COLUMN: Room Test Details + Live Counts + Bottom Control Buttons!
    {
        float y = 84.f;
        float leftH = H - y - 18.f;
        ui::glassPanel(st.ui, leftX, y, leftW, leftH, 16.f, ui::rgb(0x2C528E, 165), ui::rgb(0x8CDBFF, 95));

        float ix = leftX + 16.f, iw = leftW - 32.f;
        float cy = y + 16.f;
        ui::drawText(st.ui, "TEST DETAILS", ix, cy, ui::BOLD, 14.f, ui::GOLD);
        if (st.isHost && rm.status == RoomStatus::Waiting) {
            // Edit button moved to the top-right of the Test Details heading (with pencil icon)
            SDL_FRect eb{ix + iw - 80.f, cy - 4.f, 80.f, 26.f};
            bool eh = ui::ptIn(eb, st.ui.mx, st.ui.my);
            ui::box(st.ui, eb.x, eb.y, eb.w, eb.h, 8.f, 1.2f,
                    eh ? ui::CYAN : ui::rgb(0x3D85F7), eh ? ui::rgb(0x1D4A92) : ui::rgb(0x26375F));
            drawPencilGlyph(st.ui, eb.x + 17.f, eb.y + 13.f, ui::CYAN);
            ui::drawText(st.ui, "Edit", eb.x + 29.f, eb.y + 4.5f, ui::BOLD, 11.5f, ui::PUREW);
            ui::addHit(st.ui, eb, [] {
                RS().draftRules = RS().room.settings;
                RS().draftRules.durationMin = std::clamp(RS().draftRules.durationMin, 1, 20);
                RS().editRulesOpen = true;
            });
        }
        cy += 30.f;

        auto kv = [&](int icon, const char* k, const std::string& v, ui::Color vc, ui::Color ic) {
            float badge = 25.f;
            ui::fillRRect(st.ui, ix, cy - 2.f, badge, badge, 8.f, ui::withAlpha(ic, 30));
            ui::strokeRRect(st.ui, ix, cy - 2.f, badge, badge, 8.f, 1.f, ui::withAlpha(ic, 110));
            drawDetailIcon(st.ui, icon, ix + badge * 0.5f, cy - 2.f + badge * 0.5f, ic);
            ui::drawText(st.ui, k, ix + badge + 9.f, cy + 2.f, ui::REG, 12.5f, ui::GREY);
            const float room = iw - badge - 9.f - ui::textW(st.ui, k, ui::REG, 12.5f) - 10.f;
            const std::string shown = ui::clipToW(st.ui, v, ui::SEMI, 12.5f, std::max(30.f, room));
            float vw = ui::textW(st.ui, shown, ui::SEMI, 12.5f);
            ui::drawText(st.ui, shown, ix + iw - vw, cy + 2.f, ui::SEMI, 12.5f, vc);
            cy += (H < 700.f) ? 27.f : 31.f;
        };
        kv(0, "Test", ui::clipToW(st.ui, displayTestName(rm.settings, rm.hostName), ui::SEMI, 12.5f, 150.f), ui::WHITE, ui::CYAN);
        kv(0, "Creator", ui::clipToW(st.ui, rm.hostName.empty() ? "Host" : rm.hostName, ui::SEMI, 12.5f, 132.f), ui::WHITE, ui::CYAN);
        kv(2, "Language", rm.settings.language == "hi" ? "Hindi" : "English", ui::CYAN, ui::CYAN);
        if (sessionCount(rm.settings) > 1) {
            kv(3, "Sessions", std::to_string(sessionDurationMin(rm.settings, 0)) + " + " + std::to_string(sessionDurationMin(rm.settings, 1)) + " min", ui::GOLD, ui::GOLD);
            kv(3, "Break", screens::fmtDur(rm.settings.breakSec), ui::GOLD, ui::GOLD);
        }
        else
            kv(3, "Duration", std::to_string(std::clamp(rm.settings.durationMin, 1, 20)) + " min", ui::GOLD, ui::GOLD);
        if (hasQualifyTargets(rm.settings)) {
            if (rm.settings.targetWpm > 0)
                kv(6, "Target WPM", std::to_string(rm.settings.targetWpm) + " WPM", ui::GOLD, ui::GOLD);
            if (rm.settings.targetAccuracy > 0)
                kv(7, "Min Accuracy", std::to_string(rm.settings.targetAccuracy) + "%", ui::GREEN, ui::GREEN);
        }
        kv(4, "Backspace", rm.settings.useBackspace ? "Allowed" : "Disabled",
           rm.settings.useBackspace ? ui::GREEN : ui::RED, rm.settings.useBackspace ? ui::GREEN : ui::RED);
        kv(5, "Highlight", rm.settings.highlightRunning ? "Active" : "Off", ui::WHITE, ui::GOLD);

        cy += 4.f;
        ui::hGrad(st.ui, ix, cy, iw, 1.f, ui::rgb(0x74CEF7, 110), ui::rgb(0x74CEF7, 0));
        cy += 12.f;
        ui::drawText(st.ui, "PARTICIPANT STATS", ix, cy, ui::BOLD, 12.f, ui::CYAN);
        cy += 22.f;

        // 2-row compact KPI grid inside Left column
        struct SP { const char* lbl; int val; ui::Color c; } stats[4] = {
            {"TOTAL", nTotal, ui::CYAN},
            {"READY", nReady + nWait, ui::GOLD},
            {"TYPING", nTyping, ui::rgb(0x5F99F7)},
            {"DONE", nDone, ui::GREEN},
        };
        float bw2 = (iw - 8.f) * 0.5f;
        for (int i = 0; i < 4; ++i) {
            float sx = ix + (i % 2) * (bw2 + 8.f), sy = cy + (i / 2) * 52.f;
            ui::box(st.ui, sx, sy, bw2, 48.f, 10.f, 1.f, ui::rgb(0x4E7CC7, 110), ui::rgb(0x131B2E, 235));
            ui::drawCentered(st.ui, std::to_string(stats[i].val), SDL_FRect{sx, sy + 4.f, bw2, 25.f}, ui::BOLD, 17.f, stats[i].c);
            ui::drawCentered(st.ui, stats[i].lbl, SDL_FRect{sx, sy + 29.f, bw2, 14.f}, ui::SEMI, 9.5f, ui::GREY);
        }
        cy += 112.f;
        if (nDisc > 0) {
            ui::drawText(st.ui, "Offline: " + std::to_string(nDisc), ix, cy, ui::SEMI, 11.f, ui::RED);
        }

        // Bottom Sticky Controls inside Left Sidebar (Host: Start + Close / Participant: Ready + Leave)
        float by = y + leftH - 16.f;
        if (st.isHost && rm.status == RoomStatus::Waiting) {
            by -= 42.f;
            ui::fillRRect(st.ui, ix, by, iw, 42.f, 11.f, ui::rgb(0xA32630));
            ui::labelIcon(st.ui, SDL_FRect{ix, by, iw, 42.f}, "Close Room", ui::BOLD, 13.f, ui::PUREW, Gfx::IC_X, 14.f, false);
            ui::addHit(st.ui, SDL_FRect{ix, by, iw, 42.f}, [] {
                if (RS().ops.onCancelRoom) RS().ops.onCancelRoom();
                if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit();
            });
            by -= 12.f;

            by -= 50.f;
            SDL_FRect sb{ix, by, iw, 50.f};
            bool sh = ui::ptIn(sb, st.ui.mx, st.ui.my);
            float sha = ui::animTo(st.ui, "start.hover", sh ? 1.f : 0.f, 14.f);
            ui::fillRRect(st.ui, sb.x, sb.y, sb.w, sb.h, 12.f,
                          ui::lerpC(ui::rgb(0x24B47F), ui::rgb(0x2FD99B), sha));
            ui::labelIcon(st.ui, sb, "Start Test", ui::BOLD, 14.5f, ui::PUREW, Gfx::IC_ARROW_RIGHT, 18.f, true,
                          3.f * sha + 1.2f * std::sin(st.ui.tAnim * 4.f));
            ui::addHit(st.ui, sb, [] {
                if (RS().ops.onStartExam) RS().ops.onStartExam();
            });
        } else if (!st.isHost && rm.status == RoomStatus::Waiting) {
            by -= 42.f;
            ui::fillRRect(st.ui, ix, by, iw, 42.f, 11.f, ui::rgb(0xA32630));
            ui::labelIcon(st.ui, SDL_FRect{ix, by, iw, 42.f}, "Leave Room", ui::BOLD, 13.f, ui::PUREW, Gfx::IC_POWER, 15.f, false);
            ui::addHit(st.ui, SDL_FRect{ix, by, iw, 42.f}, [] {
                if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit();
            });
            by -= 10.f;

            bool myReady = false;
            for (const auto& c : st.candidates) if (c.participantId == st.myParticipantId) myReady = c.ready;
            by -= 50.f;
            ui::box(st.ui, ix, by, iw, 50.f, 12.f, 1.4f,
                    myReady ? ui::GREEN : ui::GOLD, myReady ? ui::rgb(0x22A877) : ui::rgb(0x3E3012));
            ui::drawCentered(st.ui, myReady ? "Ready! (Tap to Unready)" : "I'm Ready",
                             SDL_FRect{ix, by, iw, 50.f}, ui::BOLD, 13.5f, myReady ? ui::PUREW : ui::GOLD);
            ui::addHit(st.ui, SDL_FRect{ix, by, iw, 50.f}, [] {
                if (RS().ops.onToggleReady) RS().ops.onToggleReady();
            });
        } else {
            by -= 44.f;
            ui::fillRRect(st.ui, ix, by, iw, 44.f, 11.f, ui::rgb(0x2E76E8));
            ui::labelIcon(st.ui, SDL_FRect{ix, by, iw, 44.f}, "Back to Lobby", ui::BOLD, 13.f, ui::PUREW, Gfx::IC_ARROW_RIGHT, 16.f, false, 0.f);
            ui::addHit(st.ui, SDL_FRect{ix, by, iw, 44.f}, [] {
                if (RS().ops.onLeaveOrExit) RS().ops.onLeaveOrExit();
            });
        }
    }
    }  // !portrait

    // 5. CENTER + RIGHT STAGE: Host Offline Alert + Merged Live Participants & Leaderboard!
    {
        float y = stageListTop;
        if (!rm.hostConnected && rm.status == RoomStatus::Waiting) {
            int offSec = rm.hostOfflineSinceMs > 0
                ? (int)std::max(0LL, (st.serverNowMs - rm.hostOfflineSinceMs) / 1000LL)
                : 0;
            int remSec = std::max(0, 300 - offSec);
            float bh = 42.f;
            ui::box(st.ui, stageX, y, stageW, bh, 12.f, 1.2f, ui::RED, ui::rgb(0x450A0F, 225));
            std::string msg = "HOST OFFLINE  |  Reconnection window before expiry: " + fmtMMSS(remSec);
            ui::drawText(st.ui, ui::clipToW(st.ui, msg, ui::BOLD, 12.f, stageW - 32.f), stageX + 16.f, y + 13.f, ui::BOLD, 12.f, ui::rgb(0xCAE0FE));
            y += bh + 10.f;
        } else if (!st.statusBanner.empty()) {
            const bool netErr = (st.statusBanner.find("No internet") != std::string::npos || st.statusBanner.find("no internet") != std::string::npos);
            float bh = 34.f;
            ui::box(st.ui, stageX, y, stageW, bh, 10.f, netErr ? 1.2f : 1.f, netErr ? ui::RED : ui::CYAN, netErr ? ui::rgb(0x450A0F, 225) : ui::rgb(0x2C406E, 210));
            ui::drawText(st.ui, ui::clipToW(st.ui, st.statusBanner, netErr ? ui::BOLD : ui::SEMI, 11.5f, stageW - 28.f), stageX + 14.f, y + 9.f, netErr ? ui::BOLD : ui::SEMI, 11.5f, ui::PUREW);
            y += bh + 10.f;
        }

        float listH = std::max(140.f, stageListBottom - y);
        ui::glassPanel(st.ui, stageX, y, stageW, listH, 16.f, ui::rgb(0x2C528E, 155), ui::rgb(0x8CDBFF, 95));

        int doneAll = 0, activeAll = 0;
        for (const auto& c : st.candidates) {
            if (c.status == CandidateStatus::Completed) ++doneAll;
            else if (c.status != CandidateStatus::Disconnected) ++activeAll;
        }
        bool allDone = (doneAll > 0 && activeAll == 0) || rm.status == RoomStatus::Completed || rm.effectiveCompleted;
        const bool compactRow = (stageW < 540.f);
        float thH = compactRow ? 34.f : 38.f;
        ui::fillRRect(st.ui, stageX + 2.f, y + 2.f, stageW - 4.f, thH, 13.f, ui::rgb(0x283758, 235));

        // Proportional table columns so narrow landscape never overlaps.
        const float cx0 = stageX + 16.f;
        const float rankW = 42.f;
        const float actW = 92.f;
        const float actX = stageX + stageW - 16.f - actW;
        const float remW = std::max(140.f, actX - (cx0 + rankW) - 10.f);
        const float nameX = cx0 + rankW + 6.f;
        const float nameW = std::clamp(remW * 0.34f, 80.f, 200.f);
        const float statX = nameX + nameW + 10.f;
        const float statW = std::clamp(remW * 0.24f, 82.f, 112.f);
        const float progX = statX + statW + 10.f;
        const float progW = std::max(60.f, actX - progX - 10.f);

        if (compactRow) {
            ui::drawText(st.ui, allDone ? "LEADERBOARD (RANKED)" : "LIVE PARTICIPANTS",
                         cx0, y + 10.f, ui::BOLD, 10.5f, allDone ? ui::GOLD : ui::CYAN);
        } else {
            ui::drawText(st.ui, "RANK", cx0, y + 12.f, ui::BOLD, 10.5f, allDone ? ui::GOLD : ui::CYAN);
            ui::drawText(st.ui, "PARTICIPANT", nameX, y + 12.f, ui::BOLD, 10.5f, ui::CYAN);
            ui::drawText(st.ui, "STATUS", statX, y + 12.f, ui::BOLD, 10.5f, ui::CYAN);
            ui::drawText(st.ui, ui::clipToW(st.ui, allDone ? "WPM · ACCURACY" : "PROGRESS / WPM", ui::BOLD, 10.5f, progW),
                         progX, y + 12.f, ui::BOLD, 10.5f, allDone ? ui::GOLD : ui::CYAN);
            ui::drawText(st.ui, "ACTIONS", actX, y + 12.f, ui::BOLD, 10.5f, ui::CYAN);
        }

        SDL_FRect listVp{stageX + 6.f, y + thH + 4.f, stageW - 12.f, std::max(40.f, listH - thH - 10.f)};
        st.scrollY = std::clamp(st.scrollY, 0.f, std::max(0.f, st.contentH - listVp.h));
        ui::clipRect(st.ui, listVp);
        st.ui.hasClip = true;
        st.ui.hitClip = listVp;

        const std::vector<CandidateEntry>& rows = st.candidates;
        const float rh = compactRow ? 68.f : 54.f;
        float rowOrigin = listVp.y - st.scrollY;
        float ry = rowOrigin + 4.f;
        if (rows.empty()) {
            ui::drawCentered(st.ui, "Waiting for participants to join from Active Tests...",
                             listVp, ui::MED, compactRow ? 12.f : 14.f, ui::GREY);
        } else {
            for (size_t i = 0; i < rows.size(); ++i) {
                if (ry + rh < listVp.y - 2.f || ry > listVp.y + listVp.h + 2.f) {
                    ry += rh + 8.f;
                    continue;
                }
                const auto& c = rows[i];
                st.ui.amul = ui::easeOut((st.ui.tAnim - 0.2f - std::min((float)i * 0.05f, 0.4f)) / 0.35f);
                bool isMe = (c.participantId == st.myParticipantId);
                bool done = (c.status == CandidateStatus::Completed);
                ui::box(st.ui, listVp.x + 6.f, ry, listVp.w - 12.f, rh, 11.f, isMe ? 1.4f : 1.f,
                        isMe ? ui::CYAN : ui::rgb(0x4E7CC7, 100),
                        isMe ? ui::rgb(0x314778, 220) : ui::rgb(0x172036, 215));

                ui::Color rkCol = ui::GREY;
                if (done) {
                    if (i == 0) rkCol = ui::GOLD;
                    else if (i == 1) rkCol = ui::WHITE;
                    else if (i == 2) rkCol = ui::rgb(0xF7BC3B);
                    else rkCol = ui::CYAN;
                }
                std::string stLabel; ui::Color stFg, stBg;
                candidateStatusStyle(st, c, stLabel, stFg, stBg);
                std::string nm = c.name + (isMe ? " (You)" : "");

                if (compactRow) {
                    // Two-line compact card row for portrait / narrow widths
                    if (done && i < 3) {
                        ui::fillRRect(st.ui, cx0, ry + 8.f, 26.f, 26.f, 13.f, ui::withAlpha(rkCol, 36));
                        ui::strokeRRect(st.ui, cx0, ry + 8.f, 26.f, 26.f, 13.f, 1.5f, rkCol);
                        ui::drawCentered(st.ui, std::to_string(i + 1), SDL_FRect{cx0, ry + 8.f, 26.f, 26.f}, ui::BOLD, 12.f, rkCol);
                    } else {
                        ui::drawText(st.ui, "#" + std::to_string(i + 1), cx0, ry + 13.f, ui::BOLD, 12.5f, rkCol);
                    }
                    float pillW = std::min(104.f, std::max(54.f, ui::textW(st.ui, stLabel, ui::BOLD, 9.5f) + 16.f));
                    float pillX = stageX + stageW - 18.f - pillW;
                    ui::box(st.ui, pillX, ry + 10.f, pillW, 22.f, 11.f, 1.f, stFg, stBg);
                    ui::drawCentered(st.ui, ui::clipToW(st.ui, stLabel, ui::BOLD, 9.5f, pillW - 10.f),
                                     SDL_FRect{pillX, ry + 10.f, pillW, 22.f}, ui::BOLD, 9.5f, stFg);
                    ui::drawText(st.ui, ui::clipToW(st.ui, nm, ui::SEMI, 12.f, std::max(40.f, pillX - (cx0 + 34.f) - 8.f)),
                                 cx0 + 34.f, ry + 12.f, ui::SEMI, 12.f, ui::WHITE);

                    float btnReserve = 0.f;
                    float ax = stageX + stageW - 18.f;
                    if (done && (c.hasReview || !c.reviewBlob.empty())) {
                        btnReserve = 82.f; ax -= 76.f;
                        std::string pid = c.participantId;
                        ui::fillRRect(st.ui, ax, ry + 36.f, 76.f, 26.f, 8.f, ui::rgb(0x2A69D0));
                        ui::labelIcon(st.ui, SDL_FRect{ax, ry + 36.f, 76.f, 26.f}, "Review", ui::BOLD, 10.5f, ui::PUREW, Gfx::IC_CHEVRON_RIGHT, 12.f, true, 0.f);
                        ui::addHit(st.ui, SDL_FRect{ax, ry + 36.f, 76.f, 26.f}, [pid] { openReviewFor(pid); });
                    } else if (st.isHost && c.status == CandidateStatus::Typing &&
                               rm.status == RoomStatus::Running && !rm.effectiveCompleted) {
                        btnReserve = 74.f; ax -= 68.f;
                        std::string pid = c.participantId;
                        ui::fillRRect(st.ui, ax, ry + 36.f, 68.f, 26.f, 8.f, ui::rgb(0x1E4C96));
                        ui::labelIcon(st.ui, SDL_FRect{ax, ry + 36.f, 68.f, 26.f}, "Live", ui::BOLD, 10.5f, ui::PUREW, Gfx::IC_CHEVRON_RIGHT, 12.f, true, 0.f);
                        ui::addHit(st.ui, SDL_FRect{ax, ry + 36.f, 68.f, 26.f}, [pid] { openReviewFor(pid); });
                    } else if (st.isHost && rm.status == RoomStatus::Waiting) {
                        btnReserve = 74.f; ax -= 68.f;
                        std::string pid = c.participantId;
                        ui::fillRRect(st.ui, ax, ry + 36.f, 68.f, 26.f, 8.f, ui::rgb(0x5E181E));
                        ui::labelIcon(st.ui, SDL_FRect{ax, ry + 36.f, 68.f, 26.f}, "Remove", ui::SEMI, 10.f, ui::PUREW, Gfx::IC_X, 10.f, false, 0.f);
                        ui::addHit(st.ui, SDL_FRect{ax, ry + 36.f, 68.f, 26.f}, [pid] { if (RS().ops.onRemoveCandidate) RS().ops.onRemoveCandidate(pid); });
                    }
                    float infoW = std::max(60.f, (stageX + stageW - 18.f - btnReserve) - cx0);
                    if (done) {
                        char statBuf[64];
                        std::snprintf(statBuf, sizeof(statBuf), "%.1f WPM  ·  %.1f%% ACC", c.netWpm, c.accuracy);
                        ui::drawText(st.ui, ui::clipToW(st.ui, statBuf, ui::BOLD, 11.5f, infoW), cx0, ry + 41.f, ui::BOLD, 11.5f, ui::GOLD);
                    } else {
                        float pct = std::clamp(c.liveProgressPct / 100.f, 0.f, 1.f);
                        float barW = std::min(120.f, infoW);
                        ui::fillRRect(st.ui, cx0, ry + 39.f, barW, 6.f, 3.f, ui::rgb(0x394766));
                        if (pct > 0.01f) ui::fillRRect(st.ui, cx0, ry + 39.f, std::max(6.f, barW * pct), 6.f, 3.f, ui::rgb(0x317DF7));
                        char lb[64];
                        std::snprintf(lb, sizeof(lb), "%d WPM · %d%% (%d%%)",
                                      (int)std::lround(c.liveWpm), (int)std::lround(c.liveAcc), (int)std::lround(pct * 100.f));
                        ui::drawText(st.ui, ui::clipToW(st.ui, lb, ui::REG, 10.f, infoW), cx0, ry + 49.f, ui::REG, 10.f, ui::GREY);
                    }
                } else {
                    if (done && i < 3) {
                        ui::fillRRect(st.ui, cx0 - 2.f, ry + 11.f, 32.f, 32.f, 16.f, ui::withAlpha(rkCol, 36));
                        ui::strokeRRect(st.ui, cx0 - 2.f, ry + 11.f, 32.f, 32.f, 16.f, 1.6f, rkCol);
                        ui::drawCentered(st.ui, std::to_string(i + 1), SDL_FRect{cx0 - 2.f, ry + 11.f, 32.f, 32.f}, ui::BOLD, 14.f, rkCol);
                    } else {
                        ui::drawText(st.ui, "#" + std::to_string(i + 1), cx0, ry + 17.f, ui::BOLD, 14.f, rkCol);
                    }
                    ui::drawText(st.ui, ui::clipToW(st.ui, nm, ui::SEMI, 13.f, nameW), nameX,
                                 ry + 17.f, ui::SEMI, 13.f, ui::WHITE);
                    ui::box(st.ui, statX, ry + 14.f, statW, 26.f, 13.f, 1.f, stFg, stBg);
                    ui::drawCentered(st.ui, ui::clipToW(st.ui, stLabel, ui::BOLD, 10.f, statW - 12.f),
                                     SDL_FRect{statX, ry + 14.f, statW, 26.f}, ui::BOLD, 10.f, stFg);

                    if (done) {
                        char wb[40], ab[40];
                        std::snprintf(wb, sizeof(wb), "%.1f WPM", c.netWpm);
                        std::snprintf(ab, sizeof(ab), "%.1f%% ACC", c.accuracy);
                        float ww = ui::textW(st.ui, wb, ui::BOLD, 12.5f);
                        ui::drawText(st.ui, wb, progX, ry + 17.f, ui::BOLD, 12.5f, ui::GOLD);
                        if (ww + 12.f + ui::textW(st.ui, ab, ui::BOLD, 11.5f) <= progW) {
                            ui::drawText(st.ui, ab, progX + ww + 12.f, ry + 18.f, ui::BOLD, 11.5f, ui::GREEN);
                        } else {
                            ui::drawText(st.ui, ab, progX, ry + 32.f, ui::BOLD, 10.5f, ui::GREEN);
                        }
                    } else {
                        float pct = std::clamp(c.liveProgressPct / 100.f, 0.f, 1.f);
                        float barW = std::min(160.f, progW);
                        ui::fillRRect(st.ui, progX, ry + 13.f, barW, 8.f, 4.f, ui::rgb(0x394766));
                        if (pct > 0.01f) {
                            float fw2 = std::max(8.f, barW * pct);
                            ui::fillRRect(st.ui, progX, ry + 13.f, fw2, 8.f, 4.f, ui::rgb(0x317DF7));
                            float pl = 0.5f + 0.5f * std::sin(st.ui.tAnim * 5.f);
                            ui::radialGlow(st.ui, progX + fw2, ry + 17.f, 11.f, ui::rgb(0x31B9F7, (Uint8)(40 + 70 * pl)));
                        }
                        char lb[96];
                        if (c.sessionTotal > 1)
                            std::snprintf(lb, sizeof(lb), "S%d/%d | %d WPM | %d%% (%d%%)", std::clamp(c.liveSession, 1, c.sessionTotal), c.sessionTotal,
                                          (int)std::lround(c.liveWpm), (int)std::lround(c.liveAcc), (int)std::lround(pct * 100.f));
                        else
                            std::snprintf(lb, sizeof(lb), "%d WPM | %d%% (%d%%)",
                                          (int)std::lround(c.liveWpm), (int)std::lround(c.liveAcc), (int)std::lround(pct * 100.f));
                        ui::drawText(st.ui, ui::clipToW(st.ui, lb, ui::REG, 10.8f, progW), progX, ry + 27.f, ui::REG, 10.8f, ui::GREY);
                    }

                    float ax = stageX + stageW - 16.f;
                    if (done && (c.hasReview || !c.reviewBlob.empty())) {
                        ax -= 92.f;
                        std::string pid = c.participantId;
                        ui::fillRRect(st.ui, ax, ry + 12.f, 92.f, 30.f, 9.f, ui::rgb(0x2A69D0));
                        ui::labelIcon(st.ui, SDL_FRect{ax, ry + 12.f, 92.f, 30.f}, "Review", ui::BOLD, 11.5f, ui::PUREW, Gfx::IC_CHEVRON_RIGHT, 14.f, true, 0.f);
                        ui::addHit(st.ui, SDL_FRect{ax, ry + 12.f, 92.f, 30.f}, [pid] {
                            openReviewFor(pid);
                        });
                    } else if (st.isHost && c.status == CandidateStatus::Typing &&
                               rm.status == RoomStatus::Running && !rm.effectiveCompleted) {
                        ax -= 92.f;
                        std::string pid = c.participantId;
                        ui::fillRRect(st.ui, ax, ry + 12.f, 92.f, 30.f, 9.f, ui::rgb(0x1E4C96));
                        ui::labelIcon(st.ui, SDL_FRect{ax, ry + 12.f, 92.f, 30.f}, "Live", ui::BOLD, 11.5f, ui::PUREW, Gfx::IC_CHEVRON_RIGHT, 14.f, true, 0.f);
                        ui::addHit(st.ui, SDL_FRect{ax, ry + 12.f, 92.f, 30.f}, [pid] {
                            openReviewFor(pid);
                        });
                    } else if (st.isHost && rm.status == RoomStatus::Waiting) {
                        ax -= 74.f;
                        std::string pid = c.participantId;
                        ui::fillRRect(st.ui, ax, ry + 12.f, 74.f, 30.f, 8.f, ui::rgb(0x5E181E));
                        ui::labelIcon(st.ui, SDL_FRect{ax, ry + 12.f, 74.f, 30.f}, "Remove", ui::SEMI, 11.f, ui::PUREW, Gfx::IC_X, 11.f, false, 0.f);
                        ui::addHit(st.ui, SDL_FRect{ax, ry + 12.f, 74.f, 30.f}, [pid] {
                            if (RS().ops.onRemoveCandidate) RS().ops.onRemoveCandidate(pid);
                        });
                    }
                }
                st.ui.amul = 1.f;
                ry += rh + 8.f;
            }
        }
        st.contentH = ry - rowOrigin;
        st.ui.hasClip = false;
        SDL_SetRenderClipRect(ren, nullptr);
    }

    }  // !waitingUi

    // 6. Edit Pre-Test Rules Modal (Host only, while Waiting)
    if (st.editRulesOpen && st.isHost && rm.status == RoomStatus::Waiting) {
        // Clear underlying hits and swallow full-screen taps so clicks never leak behind modal.
        st.ui.hits.clear();
        st.ui.hasClip = false;
        SDL_SetRenderClipRect(ren, nullptr);
        ui::addHit(st.ui, SDL_FRect{0.f, 0.f, W, H}, [] {});
        ui::fillRRect(st.ui, 0, 0, W, H, 0.f, ui::BLACK, 0.68f);
        float mw = std::min(W - 32.f, 440.f), mh = std::min(H - 32.f, 340.f);
        float mx0 = (W - mw) * 0.5f, my0 = (H - mh) * 0.5f;
        ui::glassPanel(st.ui, mx0, my0, mw, mh, 18.f, ui::rgb(0x2C528E, 195), ui::CYAN);
        ui::drawText(st.ui, "Edit Pre-Test Rules", mx0 + 22.f, my0 + 18.f, ui::BOLD, 16.f, ui::PUREW);

        float ey = my0 + 54.f, ex = mx0 + 22.f, ew = mw - 44.f;
        ui::drawText(st.ui, "Duration", ex, ey + 2.f, ui::MED, 12.f, ui::GREY);
        int rdur = std::clamp(st.draftRules.durationMin, 1, 20);
        std::string rvt = std::to_string(rdur) + (rdur == 1 ? " min" : " mins");
        float rvw = std::max(60.f, ui::textW(st.ui, rvt, ui::BOLD, 11.f) + 20.f);
        ui::box(st.ui, ex + ew - rvw, ey - 3.f, rvw, 22.f, 11.f, 1.f, ui::GOLD, ui::rgb(0x3E3012));
        ui::drawCentered(st.ui, rvt, SDL_FRect{ex + ew - rvw, ey - 3.f, rvw, 22.f}, ui::BOLD, 11.f, ui::GOLD);
        SDL_FRect rbar{ex + 12.f, ey + 33.f, ew - 24.f, 10.f};
        st.rulesSliderRect = rbar;
        ui::drawSlider(st.ui, rbar, rdur, 1, 20, ui::GOLD, ui::rgb(0x394766),
                       st.rulesSliderDrag, inRulesSlider(st.ui.mx, st.ui.my), rdur == 1 ? " min" : " mins");
        static const int kRT[5] = {1, 5, 10, 15, 20};
        for (int i = 0; i < 5; ++i) {
            float f = (float)(kRT[i] - 1) / 19.f;
            float tx = rbar.x + rbar.w * f;
            std::string lbl2 = std::to_string(kRT[i]);
            float twd = ui::textW(st.ui, lbl2, (kRT[i] == rdur) ? ui::BOLD : ui::MED, 8.5f);
            if (i == 0) tx -= 1.f;
            else if (i == 4) tx -= twd - 3.f;
            else tx -= twd * 0.5f;
            ui::drawText(st.ui, lbl2, tx, ey + 52.f, (kRT[i] == rdur) ? ui::BOLD : ui::MED, 8.5f,
                         (kRT[i] == rdur) ? ui::GOLD : ui::rgb(0x9BADC7));
        }
        ey += 76.f;

        auto erToggle = [&](const char* lbl, bool& b) {
            ui::drawText(st.ui, lbl, ex, ey + 3.f, ui::REG, 12.f, ui::WHITE);
            ui::drawToggle(st.ui, dt, ex + ew - 42.f, ey, b);
            ey += 32.f;
        };
        erToggle("Use Backspace", st.draftRules.useBackspace);
        erToggle("Highlight current word", st.draftRules.highlightRunning);
        erToggle("Highlight wrong word (while typing)", st.draftRules.highlightWrong);
        erToggle("Highlight correct/wrong word (typed)", st.draftRules.colorCorrect);
        st.draftRules.colorWrong = st.draftRules.colorCorrect;

        float by = my0 + mh - 54.f, bw2 = (ew - 12.f) * 0.5f;
        ui::box(st.ui, ex, by, bw2, 38.f, 10.f, 1.f, ui::rgb(0x526F9E), ui::rgb(0x131A2B));
        ui::drawCentered(st.ui, "Cancel", SDL_FRect{ex, by, bw2, 38.f}, ui::SEMI, 12.5f, ui::WHITE);
        ui::addHit(st.ui, SDL_FRect{ex, by, bw2, 38.f}, [] { RS().editRulesOpen = false; });

        ui::box(st.ui, ex + bw2 + 12.f, by, bw2, 38.f, 10.f, 1.2f, ui::CYAN, ui::rgb(0x2B6DD8));
        ui::drawCentered(st.ui, "Save Settings", SDL_FRect{ex + bw2 + 12.f, by, bw2, 38.f}, ui::BOLD, 12.5f, ui::PUREW);
        ui::addHit(st.ui, SDL_FRect{ex + bw2 + 12.f, by, bw2, 38.f}, [] {
            RS().editRulesOpen = false;
            if (RS().ops.onUpdatePreTestSettings) RS().ops.onUpdatePreTestSettings(RS().draftRules);
        });
    }

    if (st.toastT > 0.f && !st.toast.empty()) {
        float ta = std::min(1.f, st.toastT * 2.5f);
        float tw = ui::textW(st.ui, st.toast, ui::SEMI, 12.f) + 28.f;
        float tx = (W - tw) * 0.5f, ty = H - 52.f;
        ui::box(st.ui, tx, ty, tw, 32.f, 16.f, 1.f, ui::CYAN, ui::rgb(0x131B2E), ta);
        ui::drawCentered(st.ui, st.toast, SDL_FRect{tx, ty, tw, 32.f}, ui::SEMI, 12.f, ui::PUREW, ta);
    }
    return st.open;
}

}  // namespace RoomScreen

}  // namespace OnlineTest
