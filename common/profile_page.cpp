// ============================================================================
//  TYPING MAESTRO  -  PROFILE SCREEN   (SDL3 + SDL3_ttf, single C++17 file)
//
//  A full app-style profile page (dark emerald glass look), same engine/style as the Result page:
//  no assets, no emoji, no icon fonts - every shape and icon is drawn by the
//  anti-aliased vector renderer below; layout is in dp and fully responsive.
//
//  Page:    top bar (frosted on scroll) | avatar with XP ring + level chip
//           display-name card right under the avatar (Edit -> inline field + Save)
//           mode pill | stats (best WPM, accuracy, streak) | level/XP card
//           weekly activity bars | achievements | support (messages, feedback,
//           privacy)
//  Modals:  Feedback (type chips, star rating, country dropdown with vector flags + search,
//           multiline text, validation, submit, thank-you) and Privacy Policy
//
//  Smoothness: low-passed frame time, critically-damped springs, momentum scroll
//  with rubber-band, press-scale on every control, staggered count-up/grow-in
//  entrances, device-pixel aligned scrolling so text never shimmers.
//
//  Performance: background and every card/popup (shadow + fill + border) are baked
//  into textures once, then drawn as single blits; off-screen cards are skipped;
//  text is cached; at most 2 bakes per frame. If frames keep missing the display
//  period the page auto-drops decorative effects ("lite", press L to toggle).
//
//  Controls (desktop preview of the touch UI):
//     mouse / touch  tap, drag-scroll, wheel       Esc  close / back
//     typing         name, phone, search, text     Tab  next field   Ctrl+V paste
//     Ctrl+Enter     submit feedback
//     M  toggle Maestro/Practice (or tap the pill)   U  cycle unread badge
//     E  edit name   F  feedback   P  privacy        R  replay intro   L  lite mode
//
//  Backend hooks (search for TODO(hook) and the demo structs):
//     ProfileData PD  - bind to your real stats (WPM, accuracy, streak, XP, week)
//     pushFeedback()  - replace with your Firebase/REST push
//     A.unread / A.userName / A.mode - bind to your AppContext equivalents
//     PRIVACY_POLICY_URL - if set, opens in the browser instead of the modal
//  All numbers shown are placeholder demo data.
//
//  FONTS: UI fonts are looked up in ./fonts then common system fonts; Devanagari
//  text falls back to the embedded Noto Sans Devanagari (same as Review/Learn).
//
//  Build:  g++ -std=c++17 -O2 profile.cpp -o profile $(pkg-config --cflags --libs sdl3 sdl3-ttf)
// ============================================================================
#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <list>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "profile_page.hpp"
#include "firebase_client.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"

namespace ProfilePage {

// ============================================================================
// 1. MATH / COLOURS
// ============================================================================
static constexpr float PI_F  = 3.14159265358979f;
static constexpr float TAU_F = 6.28318530717958f;

static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline float sat(float v) { return clampf(v, 0.f, 1.f); }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static float easeOutCubic(float t) { t = sat(t); float u = 1 - t; return 1 - u * u * u; }
static float easeOutQuart(float t) { t = sat(t); float u = 1 - t; return 1 - u * u * u * u; }
static float easeOutQuint(float t) { t = sat(t); float u = 1 - t; return 1 - u * u * u * u * u; }
static float easeOutBack(float t) {
    t = sat(t);
    const float c1 = 1.4f, c3 = c1 + 1.f;
    float u = t - 1.f;
    return 1.f + c3 * u * u * u + c1 * u * u;
}

static float easeInOutCubic(float t) { t = sat(t); return t < .5f ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3.f) / 2; }
static float easeInOutSine(float t) { return -(std::cos(PI_F * sat(t)) - 1) / 2; }
static float easeOutBackSoft(float t) {      // gentle overshoot for pops
    t = sat(t);
    const float c1 = 1.25f, c3 = c1 + 1.f;
    float u = t - 1.f;
    return 1.f + c3 * u * u * u + c1 * u * u;
}
// frame-rate independent exponential smoothing
static float expSmooth(float cur, float tgt, float rate, float dt) { return cur + (tgt - cur) * (1.f - std::exp(-rate * dt)); }
// critically-damped spring (keeps its velocity, so retargeting mid-flight stays fluid)
static float smoothDamp(float cur, float target, float& vel, float smoothT, float dt) {
    smoothT = std::max(1e-4f, smoothT);
    float om = 2.f / smoothT, x = om * dt;
    float e = 1.f / (1.f + x + 0.48f * x * x + 0.235f * x * x * x);
    float ch = cur - target, tmp = (vel + om * ch) * dt;
    vel = (vel - om * tmp) * e;
    return target + (ch + tmp) * e;
}

struct Col { float r = 0, g = 0, b = 0, a = 1; };
static constexpr Col rgb(uint32_t hex, float a = 1.f) {
    return Col{((hex >> 16) & 255) / 255.f, ((hex >> 8) & 255) / 255.f, (hex & 255) / 255.f, a};
}
static constexpr Col rgba(int r, int g, int b, float a) { return Col{r / 255.f, g / 255.f, b / 255.f, a}; }
static Col mixc(const Col& a, const Col& b, float t) {
    return Col{lerpf(a.r, b.r, t), lerpf(a.g, b.g, t), lerpf(a.b, b.b, t), lerpf(a.a, b.a, t)};
}
static Col withA(Col c, float a) { c.a = a; return c; }

// ============================================================================
// 3. VECTOR RENDERER  (anti-aliased geometry on top of SDL_RenderGeometry)
//    All public draw calls take "design pixels" (dp). G.sc converts dp->screen
//    pixels (pixel-density * responsive factor), G.ty is the scroll/anim offset.
// ============================================================================
struct Gfx {
    SDL_Renderer* ren = nullptr;
    float sc = 1, density = 1, tx = 0, ty = 0, baseTy = 0, alpha = 1;
    int pxW = 0, pxH = 0;
    bool snap = true;          // pixel-snap text; off while something animates -> sub-pixel smooth motion
};
static Gfx G;
static inline float PX(float x) { return (x + G.tx) * G.sc; }
static inline float PY(float y) { return (y + G.ty) * G.sc; }

struct R {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    float cx() const { return x + w * .5f; }
    float cy() const { return y + h * .5f; }
    bool has(float px, float py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
};

using ColFn = std::function<Col(float, float)>;           // takes SCREEN pixel coords
using Stops = std::vector<std::pair<float, Col>>;
static ColFn solid(Col c) { return [c](float, float) { return c; }; }
static Col sampleStops(const Stops& s, float t) {
    if (s.empty()) return Col{};
    t = sat(t);
    if (t <= s.front().first) return s.front().second;
    for (size_t i = 1; i < s.size(); i++)
        if (t <= s[i].first) {
            float u = (t - s[i - 1].first) / std::max(1e-5f, s[i].first - s[i - 1].first);
            return mixc(s[i - 1].second, s[i].second, u);
        }
    return s.back().second;
}
static Stops even(std::initializer_list<Col> cs) {
    Stops s; int n = (int)cs.size(), i = 0;
    for (auto& c : cs) { s.push_back({n > 1 ? (float)i / (n - 1) : 0.f, c}); i++; }
    return s;
}
// linear gradient, endpoints in dp
static ColFn linearG(float x0, float y0, float x1, float y1, Stops st) {
    float ax = PX(x0), ay = PY(y0), bx = PX(x1), by = PY(y1);
    return [=](float px, float py) {
        float dx = bx - ax, dy = by - ay;
        float t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy + 1e-6f);
        return sampleStops(st, t);
    };
}
// CSS-like conic gradient (0 = 12 o'clock, clockwise), centre in screen px
static ColFn conicG(float cx, float cy, float fromRad, Stops st) {
    return [=](float px, float py) {
        float a = std::atan2(px - cx, -(py - cy)) - fromRad;
        a = std::fmod(a, TAU_F); if (a < 0) a += TAU_F;
        return sampleStops(st, a / TAU_F);
    };
}

static inline SDL_Vertex mkv(float x, float y, const Col& c, float u = 0, float v = 0) {
    SDL_Vertex vt;
    vt.position.x = x; vt.position.y = y;
    vt.color.r = c.r; vt.color.g = c.g; vt.color.b = c.b; vt.color.a = c.a * G.alpha;
    vt.tex_coord.x = u; vt.tex_coord.y = v;
    return vt;
}
static void emit(const std::vector<SDL_Vertex>& v, const std::vector<int>& i, SDL_Texture* t = nullptr) {
    if (v.empty() || i.empty()) return;
    SDL_RenderGeometry(G.ren, t, v.data(), (int)v.size(), i.data(), (int)i.size());
}

struct PP { float x, y, nx, ny; };   // perimeter point (+ outward normal), screen px

static void perimeter(float x, float y, float w, float h, float r, float step, std::vector<PP>& out) {
    r = std::max(0.01f, std::min(r, std::min(w, h) * 0.5f));
    int n = std::clamp((int)(r / 2.2f) + 3, 3, 24);
    static float CD[25][25], SD[25][25];          // quarter-arc unit tables, built once per segment count
    static bool ready[25] = {};
    if (!ready[n]) {
        for (int i = 0; i <= n; i++) { float a = (PI_F * 0.5f) * i / n; CD[n][i] = std::cos(a); SD[n][i] = std::sin(a); }
        ready[n] = true;
    }
    static const int M[4][4] = {{-1, 0, 0, -1}, {0, 1, -1, 0}, {1, 0, 0, 1}, {0, -1, 1, 0}};
    const float cx[4] = {x + r, x + w - r, x + w - r, x + r};
    const float cy[4] = {y + r, y + r, y + h - r, y + h - r};
    out.clear();
    for (int k = 0; k < 4; k++) {
        const int* m = M[k];
        for (int i = 0; i <= n; i++) {
            float c = m[0] * CD[n][i] + m[1] * SD[n][i], s = m[2] * CD[n][i] + m[3] * SD[n][i];
            out.push_back({cx[k] + r * c, cy[k] + r * s, c, s});
        }
        if (step > 0) {
            const PP a = out.back();
            const int* m2 = M[(k + 1) % 4];
            float bx = cx[(k + 1) % 4] + r * m2[0], by = cy[(k + 1) % 4] + r * m2[2];
            float len = std::hypot(bx - a.x, by - a.y);
            int cnt = (int)(len / step);
            for (int j = 1; j < cnt; j++) {
                float t = (float)j / cnt;
                out.push_back({a.x + (bx - a.x) * t, a.y + (by - a.y) * t, a.nx, a.ny});
            }
        }
    }
}

// filled rounded rect with a 1px anti-aliased fringe
static void fillRR(float x, float y, float w, float h, float rad, const ColFn& f, float stepDp = 0) {
    if (w <= 0 || h <= 0) return;
    float X = PX(x), Y = PY(y), W = w * G.sc, H = h * G.sc;
    static std::vector<PP> p; static std::vector<SDL_Vertex> v; static std::vector<int> idx;
    perimeter(X, Y, W, H, rad * G.sc, stepDp * G.sc, p);
    int n = (int)p.size();
    v.clear(); idx.clear();
    float cx = X + W * .5f, cy = Y + H * .5f;
    v.push_back(mkv(cx, cy, f(cx, cy)));
    for (int i = 0; i < n; i++) v.push_back(mkv(p[i].x - p[i].nx * .5f, p[i].y - p[i].ny * .5f, f(p[i].x, p[i].y)));
    for (int i = 0; i < n; i++) {
        Col c = f(p[i].x, p[i].y); c.a = 0;
        v.push_back(mkv(p[i].x + p[i].nx * .5f, p[i].y + p[i].ny * .5f, c));
    }
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + j);
        idx.push_back(1 + i); idx.push_back(1 + n + i); idx.push_back(1 + n + j);
        idx.push_back(1 + i); idx.push_back(1 + n + j); idx.push_back(1 + j);
    }
    emit(v, idx);
}
static void fillRR(const R& r, float rad, const ColFn& f, float stepDp = 0) { fillRR(r.x, r.y, r.w, r.h, rad, f, stepDp); }

// strip along points with arbitrary offset/alpha profile
static void stripN(const std::vector<PP>& p, bool closed, const float* offs, const float* al, int m, const ColFn& f) {
    int n = (int)p.size();
    if (n < 2) return;
    static std::vector<SDL_Vertex> v; static std::vector<int> idx;
    v.clear(); idx.clear();
    for (int i = 0; i < n; i++) {
        Col c = f(p[i].x, p[i].y);
        for (int k = 0; k < m; k++) {
            Col cc = c; cc.a *= al[k];
            v.push_back(mkv(p[i].x + p[i].nx * offs[k], p[i].y + p[i].ny * offs[k], cc));
        }
    }
    int segs = closed ? n : n - 1;
    for (int s = 0; s < segs; s++) {
        int i = s, j = (s + 1) % n;
        for (int k = 0; k < m - 1; k++) {
            int a = i * m + k, b = i * m + k + 1, c = j * m + k + 1, d = j * m + k;
            idx.push_back(a); idx.push_back(b); idx.push_back(c);
            idx.push_back(a); idx.push_back(c); idx.push_back(d);
        }
    }
    emit(v, idx);
}
static void edgeStrip(const std::vector<PP>& p, bool closed, float htPx, const ColFn& f) {
    float in = std::max(htPx - 0.5f, 0.f);
    float offs[4] = {-htPx - 0.5f, -in, in, htPx + 0.5f};
    float al[4] = {0, 1, 1, 0};
    stripN(p, closed, offs, al, 4, f);
}
// CSS-style inside border
static void strokeRR(float x, float y, float w, float h, float rad, float t, const ColFn& f, float stepDp = 0) {
    float tp = std::max(1.f, t * G.sc);
    float X = PX(x) + tp * .5f, Y = PY(y) + tp * .5f, W = w * G.sc - tp, H = h * G.sc - tp;
    float Rr = std::max(0.5f, rad * G.sc - tp * .5f);
    if (W <= 0 || H <= 0) return;
    static std::vector<PP> p;
    perimeter(X, Y, W, H, Rr, stepDp * G.sc, p);
    edgeStrip(p, true, tp * .5f, f);
}
static void strokeRR(const R& r, float rad, float t, const ColFn& f, float stepDp = 0) { strokeRR(r.x, r.y, r.w, r.h, rad, t, f, stepDp); }
// soft outer glow / shadow
static void glowRR(float x, float y, float w, float h, float rad, float spread, Col c, float peak, float stepDp = 0) {
    static std::vector<PP> p;
    perimeter(PX(x), PY(y), w * G.sc, h * G.sc, rad * G.sc, stepDp * G.sc, p);
    float sp = spread * G.sc;
    float offs[5] = {0, .2f * sp, .45f * sp, .72f * sp, sp};
    float al[5] = {peak, .62f * peak, .3f * peak, .1f * peak, 0};
    stripN(p, true, offs, al, 5, solid(c));
}
static void glowRR(const R& r, float rad, float spread, Col c, float peak, float stepDp = 0) { glowRR(r.x, r.y, r.w, r.h, rad, spread, c, peak, stepDp); }

static void fillCircle(float cx, float cy, float r, const ColFn& f) { fillRR(cx - r, cy - r, 2 * r, 2 * r, r, f); }
static void fillCircle(float cx, float cy, float r, Col c) { fillCircle(cx, cy, r, solid(c)); }

// poly-line in screen px
static void strokePolyPx(const std::vector<std::pair<float, float>>& pts, float thickPx, const ColFn& f) {
    int n = (int)pts.size();
    if (n < 2) return;
    static std::vector<PP> p; p.resize(n);
    for (int i = 0; i < n; i++) {
        int a = std::max(0, i - 1), b = std::min(n - 1, i + 1);
        float dx = pts[b].first - pts[a].first, dy = pts[b].second - pts[a].second;
        float l = std::hypot(dx, dy); if (l < 1e-6f) { dx = 1; dy = 0; l = 1; }
        p[i] = {pts[i].first, pts[i].second, -dy / l, dx / l};
    }
    edgeStrip(p, false, std::max(0.5f, thickPx * .5f), f);
}
static std::vector<std::pair<float, float>> toPx(const std::vector<std::pair<float, float>>& dp) {
    std::vector<std::pair<float, float>> o; o.reserve(dp.size());
    for (auto& q : dp) o.push_back({PX(q.first), PY(q.second)});
    return o;
}
static void dashedPoly(const std::vector<std::pair<float, float>>& pts, float thickPx, float dashPx, float gapPx, const ColFn& f) {
    if (pts.size() < 2) return;
    std::vector<std::pair<float, float>> cur; bool on = true; float rem = dashPx;
    cur.push_back(pts[0]);
    for (size_t i = 1; i < pts.size(); i++) {
        float x0 = pts[i - 1].first, y0 = pts[i - 1].second, x1 = pts[i].first, y1 = pts[i].second;
        float len = std::hypot(x1 - x0, y1 - y0), pos = 0;
        while (len - pos > 1e-4f) {
            float step = std::min(rem, len - pos); pos += step; rem -= step;
            float t = pos / len, qx = x0 + (x1 - x0) * t, qy = y0 + (y1 - y0) * t;
            if (on) cur.push_back({qx, qy});
            if (rem <= 1e-4f) {
                if (on) { strokePolyPx(cur, thickPx, f); cur.clear(); on = false; rem = gapPx; }
                else { on = true; rem = dashPx; cur.clear(); cur.push_back({qx, qy}); }
            }
        }
    }
    if (on && cur.size() > 1) strokePolyPx(cur, thickPx, f);
}
static void lineDp(float x0, float y0, float x1, float y1, float thickDp, Col c) {
    strokePolyPx({{PX(x0), PY(y0)}, {PX(x1), PY(y1)}}, std::max(1.f, thickDp * G.sc), solid(c));
}
// radial glow in screen px (used for orbs & spotlights)
static void radialPx(float cx, float cy, float r, Col c, float peak, float pw) {
    const int K = 8, Sg = 32;
    static std::vector<SDL_Vertex> v; static std::vector<int> idx;
    v.clear(); idx.clear();
    Col cc = c; cc.a = peak; v.push_back(mkv(cx, cy, cc));
    for (int k = 1; k <= K; k++) {
        float t = (float)k / K; Col c2 = c; c2.a = peak * std::pow(1.f - t, pw);
        for (int s = 0; s < Sg; s++) {
            float a = TAU_F * s / Sg;
            v.push_back(mkv(cx + std::cos(a) * r * t, cy + std::sin(a) * r * t, c2));
        }
    }
    for (int s = 0; s < Sg; s++) { idx.push_back(0); idx.push_back(1 + s); idx.push_back(1 + (s + 1) % Sg); }
    for (int k = 1; k < K; k++) {
        int b0 = 1 + (k - 1) * Sg, b1 = 1 + k * Sg;
        for (int s = 0; s < Sg; s++) {
            int s2 = (s + 1) % Sg;
            idx.push_back(b0 + s); idx.push_back(b1 + s); idx.push_back(b1 + s2);
            idx.push_back(b0 + s); idx.push_back(b1 + s2); idx.push_back(b0 + s2);
        }
    }
    emit(v, idx);
}
static void starShape(float cx, float cy, float r, Col c) {
    std::vector<SDL_Vertex> v; std::vector<int> idx;
    v.push_back(mkv(PX(cx), PY(cy), c));
    for (int i = 0; i < 10; i++) {
        float a = -PI_F / 2 + i * PI_F / 5, rr = (i % 2 == 0) ? r : r * 0.42f;
        v.push_back(mkv(PX(cx + std::cos(a) * rr), PY(cy + std::sin(a) * rr), c));
    }
    for (int i = 0; i < 10; i++) { idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + (i + 1) % 10); }
    emit(v, idx);
}
static void arrowDp(float x, float cy, float len, Col c) {
    lineDp(x, cy, x + len, cy, 1.4f, c);
    lineDp(x + len, cy, x + len - 3.2f, cy - 3.2f, 1.4f, c);
    lineDp(x + len, cy, x + len - 3.2f, cy + 3.2f, 1.4f, c);
}
static void checkMark(float x, float cy, Col c) {
    lineDp(x, cy, x + 3.4f, cy + 3.4f, 1.8f, c);
    lineDp(x + 3.4f, cy + 3.4f, x + 9.f, cy - 4.f, 1.8f, c);
}


// ============================================================================
// 3b. SHAPES, ARCS & THE ICON SET  (everything vector, dp units)
//     No emoji, no icon fonts: every glyph below is drawn with the AA renderer.
// ============================================================================
using Pts = std::vector<std::pair<float, float>>;

static void arcPts(float cx, float cy, float r, float a0, float a1, int segs, bool closed, std::vector<PP>& out) {
    out.clear();
    float X = PX(cx), Y = PY(cy), Rp = r * G.sc;
    int cnt = closed ? segs : segs + 1;
    for (int i = 0; i < cnt; i++) {
        float a = a0 + (a1 - a0) * i / segs, c = std::cos(a), s = std::sin(a);
        out.push_back({X + c * Rp, Y + s * Rp, c, s});
    }
}
// thick arc with optional soft glow + round caps. Angles in radians (0 = 3 o'clock, clockwise on screen).
static void arcStroke(float cx, float cy, float r, float a0, float a1, float thickDp, const ColFn& f,
                      float glowDp = 0, float glowA = 0.25f, bool caps = true, bool closed = false) {
    if (std::fabs(a1 - a0) < 0.002f) return;
    static std::vector<PP> p;
    int segs = std::clamp((int)(std::fabs(a1 - a0) * r * G.sc / 4.f) + 6, 8, 220);
    arcPts(cx, cy, r, a0, a1, segs, closed, p);
    float ht = thickDp * .5f * G.sc;
    if (glowDp > 0) {
        float gp = glowDp * G.sc;
        float o[4] = {-(ht + gp), -ht, ht, ht + gp};
        float al[4] = {0, glowA, glowA, 0};
        stripN(p, closed, o, al, 4, f);
    }
    edgeStrip(p, closed, ht, f);
    if (caps && !closed) {
        Col c0 = f(p.front().x, p.front().y), c1 = f(p.back().x, p.back().y);
        fillCircle(cx + std::cos(a0) * r, cy + std::sin(a0) * r, thickDp * .5f, c0);
        fillCircle(cx + std::cos(a1) * r, cy + std::sin(a1) * r, thickDp * .5f, c1);
    }
}
static void circleStroke(float cx, float cy, float r, float thickDp, const ColFn& f) {
    arcStroke(cx, cy, r, 0, TAU_F, thickDp, f, 0, 0, false, true);
}
static void circleStroke(float cx, float cy, float r, float thickDp, Col c) { circleStroke(cx, cy, r, thickDp, solid(c)); }

static void capLine(float x0, float y0, float x1, float y1, float t, Col c) {
    lineDp(x0, y0, x1, y1, t, c);
    fillCircle(x0, y0, t * .5f, c);
    fillCircle(x1, y1, t * .5f, c);
}
static void polylineDp(const Pts& dp, float t, Col c, bool closed = false) {
    if (dp.size() < 2) return;
    Pts p = dp; if (closed) p.push_back(dp[0]);
    strokePolyPx(toPx(p), std::max(1.f, t * G.sc), solid(c));
}
// n-pointed star, star-shaped so a fan from the centre fills it; thin outline gives AA edges
static void starPts(float cx, float cy, float r, float rot, float inner, int n, Pts& out) {
    out.clear();
    for (int i = 0; i < n * 2; i++) {
        float a = rot + i * PI_F / n, rr = (i % 2 == 0) ? r : r * inner;
        out.push_back({cx + std::cos(a) * rr, cy + std::sin(a) * rr});
    }
}
static void fillStar(float cx, float cy, float r, Col c, float rot = -PI_F / 2, float inner = 0.42f, int n = 5) {
    static Pts p; starPts(cx, cy, r, rot, inner, n, p);
    static std::vector<SDL_Vertex> v; static std::vector<int> idx;
    v.clear(); idx.clear();
    v.push_back(mkv(PX(cx), PY(cy), c));
    for (auto& q : p) v.push_back(mkv(PX(q.first), PY(q.second), c));
    int m = (int)p.size();
    for (int i = 0; i < m; i++) { idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + (i + 1) % m); }
    emit(v, idx);
    Pts o = p; o.push_back(p[0]);
    strokePolyPx(toPx(o), std::max(1.f, 1.f * G.sc), solid(c));
}
static void strokeStar(float cx, float cy, float r, float t, Col c) {
    static Pts p; starPts(cx, cy, r, -PI_F / 2, 0.45f, 5, p);
    Pts o = p; o.push_back(p[0]);
    strokePolyPx(toPx(o), std::max(1.f, t * G.sc), solid(c));
}

static void iconChevron(float cx, float cy, float s, int dir, float t, Col c) {
    capLine(cx - dir * s * .45f, cy - s * .85f, cx + dir * s * .45f, cy, t, c);
    capLine(cx + dir * s * .45f, cy, cx - dir * s * .45f, cy + s * .85f, t, c);
}
static void iconClose(float cx, float cy, float s, float t, Col c) {
    capLine(cx - s, cy - s, cx + s, cy + s, t, c);
    capLine(cx + s, cy - s, cx - s, cy + s, t, c);
}
static void iconCaretDown(float cx, float cy, float s, Col c) {
    capLine(cx - s, cy - s * .4f, cx, cy + s * .5f, 1.7f, c);
    capLine(cx, cy + s * .5f, cx + s, cy - s * .4f, 1.7f, c);
}
static void iconChat(float cx, float cy, float s, float t, Col c) {
    float w = s * 2.3f, h = s * 1.65f, y0 = cy - s * .15f;
    strokeRR(cx - w / 2, y0 - h / 2, w, h, s * .5f, t, solid(c));
    polylineDp({{cx - s * .55f, y0 + h / 2 - t * .3f}, {cx - s * .75f, y0 + h / 2 + s * .5f}, {cx - s * .05f, y0 + h / 2 - t * .3f}}, t, c);
    for (int i = -1; i <= 1; i++) fillCircle(cx + i * s * .55f, y0, s * .13f, c);
}
static void iconLock(float cx, float cy, float s, float t, Col c) {
    float w = s * 1.7f, h = s * 1.2f, y0 = cy + s * .1f;
    arcStroke(cx, y0 - h * .5f, s * .5f, PI_F, TAU_F, t, solid(c), 0, 0, false);
    capLine(cx - s * .5f, y0 - h * .5f, cx - s * .5f, y0 - h * .5f + s * .12f, t, c);
    capLine(cx + s * .5f, y0 - h * .5f, cx + s * .5f, y0 - h * .5f + s * .12f, t, c);
    strokeRR(cx - w / 2, y0 - h / 2, w, h, s * .28f, t, solid(c));
    fillCircle(cx, y0, s * .14f, c);
}
static void iconBug(float cx, float cy, float s, float t, Col c) {
    strokeRR(cx - s * .5f, cy - s * .35f, s * 1.0f, s * 1.4f, s * .5f, t, solid(c));
    fillCircle(cx, cy - s * .62f, s * .3f, c);
    capLine(cx - s * .5f, cy + s * .05f, cx - s * .95f, cy - s * .1f, t, c);
    capLine(cx + s * .5f, cy + s * .05f, cx + s * .95f, cy - s * .1f, t, c);
    capLine(cx - s * .5f, cy + s * .45f, cx - s * .95f, cy + s * .6f, t, c);
    capLine(cx + s * .5f, cy + s * .45f, cx + s * .95f, cy + s * .6f, t, c);
    capLine(cx, cy - s * .3f, cx, cy + s * 1.0f, t * .8f, c);
    capLine(cx - s * .2f, cy - s * .85f, cx - s * .45f, cy - s * 1.15f, t, c);
    capLine(cx + s * .2f, cy - s * .85f, cx + s * .45f, cy - s * 1.15f, t, c);
}
static void iconBulb(float cx, float cy, float s, float t, Col c) {
    circleStroke(cx, cy - s * .2f, s * .62f, t, c);
    capLine(cx - s * .3f, cy + s * .62f, cx + s * .3f, cy + s * .62f, t, c);
    capLine(cx - s * .22f, cy + s * .92f, cx + s * .22f, cy + s * .92f, t, c);
    capLine(cx, cy - s * 1.2f, cx, cy - s * 1.45f, t, c);
    capLine(cx - s * .9f, cy - s * .75f, cx - s * 1.1f, cy - s * .95f, t, c);
    capLine(cx + s * .9f, cy - s * .75f, cx + s * 1.1f, cy - s * .95f, t, c);
}
static void iconCheck(float cx, float cy, float s, float t, Col c, float prog = 1.f) {
    float x0 = cx - s * .9f, y0 = cy + s * .05f, x1 = cx - s * .2f, y1 = cy + s * .7f, x2 = cx + s * .95f, y2 = cy - s * .65f;
    float l1 = std::hypot(x1 - x0, y1 - y0), l2 = std::hypot(x2 - x1, y2 - y1), tot = l1 + l2, d = tot * sat(prog);
    if (d <= 0.01f) return;
    if (d <= l1) { float u = d / l1; capLine(x0, y0, x0 + (x1 - x0) * u, y0 + (y1 - y0) * u, t, c); }
    else { capLine(x0, y0, x1, y1, t, c); float u = (d - l1) / l2; capLine(x1, y1, x1 + (x2 - x1) * u, y1 + (y2 - y1) * u, t, c); }
}
static void iconWarn(float cx, float cy, float s, Col c) {
    polylineDp({{cx, cy - s * .95f}, {cx + s * 1.05f, cy + s * .8f}, {cx - s * 1.05f, cy + s * .8f}}, 1.6f, c, true);
    capLine(cx, cy - s * .3f, cx, cy + s * .25f, 1.6f, c);
    fillCircle(cx, cy + s * .55f, 1.1f, c);
}
static void iconSearch(float cx, float cy, float s, Col c) {
    circleStroke(cx - s * .15f, cy - s * .15f, s * .62f, 1.7f, c);
    capLine(cx + s * .3f, cy + s * .3f, cx + s * .9f, cy + s * .9f, 1.9f, c);
}
static void spinner(float cx, float cy, float r, float thick, Col c, float t) {
    float a0 = t * 5.2f, sweep = 1.0f + 3.1f * (0.5f + 0.5f * std::sin(t * 2.6f)) * 0.55f;
    float X = PX(cx), Y = PY(cy);
    ColFn f = [=](float px, float py) {
        float a = std::atan2(py - Y, px - X) - a0; a = std::fmod(a, TAU_F); if (a < 0) a += TAU_F;
        Col cc = c; cc.a = c.a * (0.25f + 0.75f * sat(a / std::max(0.1f, sweep))); return cc;
    };
    arcStroke(cx, cy, r, a0, a0 + sweep, thick, f, 0, 0, true);
}

// ---- more icons: stats, settings, achievements -------------------------------------------------
// simple-polygon fill (ear clipping) + thin outline for anti-aliased edges
static void fillPolyDp(const Pts& pts, const ColFn& f, float outlineDp = 1.f) {
    int n = (int)pts.size();
    if (n < 3) return;
    std::vector<int> ix(n);
    for (int i = 0; i < n; i++) ix[i] = i;
    float area = 0;
    for (int i = 0; i < n; i++) { int j = (i + 1) % n; area += pts[i].first * pts[j].second - pts[j].first * pts[i].second; }
    bool ccw = area > 0;
    auto cross = [&](int a, int b, int c) {
        return (pts[b].first - pts[a].first) * (pts[c].second - pts[a].second) - (pts[b].second - pts[a].second) * (pts[c].first - pts[a].first);
    };
    auto inTri = [&](int p, int a, int b, int c) {
        float d1 = cross(a, b, p), d2 = cross(b, c, p), d3 = cross(c, a, p);
        bool neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
        return !(neg && pos);
    };
    std::vector<SDL_Vertex> v; std::vector<int> idx;
    for (auto& q : pts) { float X = PX(q.first), Y = PY(q.second); v.push_back(mkv(X, Y, f(X, Y))); }
    int guard = 0;
    while (ix.size() > 3 && guard++ < 256) {
        bool clipped = false; int m = (int)ix.size();
        for (int i = 0; i < m && !clipped; i++) {
            int a = ix[(i + m - 1) % m], b = ix[i], c = ix[(i + 1) % m];
            float cr = cross(a, b, c);
            if (ccw ? cr <= 0 : cr >= 0) continue;
            bool ok = true;
            for (int k = 0; k < m; k++) { int p = ix[k]; if (p == a || p == b || p == c) continue; if (inTri(p, a, b, c)) { ok = false; break; } }
            if (!ok) continue;
            idx.push_back(a); idx.push_back(b); idx.push_back(c);
            ix.erase(ix.begin() + i); clipped = true;
        }
        if (!clipped) break;
    }
    if (ix.size() == 3) { idx.push_back(ix[0]); idx.push_back(ix[1]); idx.push_back(ix[2]); }
    emit(v, idx);
    if (outlineDp > 0) {
        Pts o = pts; o.push_back(pts[0]);
        strokePolyPx(toPx(o), std::max(1.f, outlineDp * G.sc), f);
    }
}
static void iconBolt(float cx, float cy, float s, Col c) {
    static const float P[6][2] = {{0.20f, -1.f}, {-0.52f, 0.12f}, {-0.06f, 0.12f}, {-0.24f, 1.f}, {0.52f, -0.16f}, {0.06f, -0.16f}};
    Pts pts;
    for (auto& q : P) pts.push_back({cx + q[0] * s * 0.82f, cy + q[1] * s});
    fillPolyDp(pts, linearG(cx, cy - s, cx, cy + s, {{0.f, mixc(c, Col{1, 1, 1, 1}, .40f)}, {1.f, c}}), 0.9f);
}
static void iconFlame(float cx, float cy, float s, Col c, Col inner) {
    static const float P[][2] = {{0.05f, -1.f}, {0.38f, -0.5f}, {0.62f, -0.05f}, {0.62f, 0.38f}, {0.42f, 0.8f}, {0.0f, 1.f},
                                 {-0.42f, 0.8f}, {-0.62f, 0.38f}, {-0.56f, -0.05f}, {-0.36f, -0.32f}, {-0.22f, -0.05f}, {-0.1f, -0.5f}};
    Pts a, b;
    for (auto& q : P) { a.push_back({cx + q[0] * s * 0.9f, cy + q[1] * s}); b.push_back({cx + q[0] * s * 0.46f, cy + 0.38f * s + q[1] * s * 0.55f}); }
    fillPolyDp(a, solid(c), 0.9f);
    fillPolyDp(b, solid(inner), 0.8f);
}
static void iconTarget(float cx, float cy, float r, Col c, float t) {
    circleStroke(cx, cy, r, 1.8f, c);
    circleStroke(cx, cy, r * .58f, 1.6f, withA(c, .85f));
    fillCircle(cx, cy, r * .2f, c);
    float rot = t * 0.5f;
    for (int i = 0; i < 4; i++) {
        float a = rot + i * PI_F / 2, c0 = std::cos(a), s0 = std::sin(a);
        capLine(cx + c0 * r * .8f, cy + s0 * r * .8f, cx + c0 * r * 1.28f, cy + s0 * r * 1.28f, 1.7f, c);
    }
}
static void iconTrophy(float cx, float cy, float s, float t, Col c) {
    polylineDp({{cx - s * .62f, cy - s * .85f}, {cx + s * .62f, cy - s * .85f}, {cx + s * .5f, cy + s * .05f}, {cx + s * .2f, cy + s * .38f}, {cx - s * .2f, cy + s * .38f}, {cx - s * .5f, cy + s * .05f}}, t, c, true);
    arcStroke(cx - s * .62f, cy - s * .4f, s * .34f, PI_F * .5f, PI_F * 1.5f, t, solid(c), 0, 0, false);
    arcStroke(cx + s * .62f, cy - s * .4f, s * .34f, -PI_F * .5f, PI_F * .5f, t, solid(c), 0, 0, false);
    capLine(cx, cy + s * .38f, cx, cy + s * .75f, t, c);
    capLine(cx - s * .42f, cy + s * .92f, cx + s * .42f, cy + s * .92f, t + .3f, c);
}
static void iconKeys(float cx, float cy, float s, float t, Col c) {
    float w = s * 2.1f, h = s * 1.45f;
    strokeRR(cx - w / 2, cy - h / 2, w, h, s * .28f, t, solid(c));
    for (int i = -1; i <= 1; i++) fillCircle(cx + i * w * .22f, cy - h * .15f, s * .1f, c);
    capLine(cx - w * .26f, cy + h * .2f, cx + w * .26f, cy + h * .2f, t, c);
}
static void iconChart(float cx, float cy, float s, float t, Col c) {
    polylineDp({{cx - s, cy - s}, {cx - s, cy + s}, {cx + s, cy + s}}, t * .8f, withA(c, .6f));
    polylineDp({{cx - s * .7f, cy + s * .5f}, {cx - s * .2f, cy - s * .1f}, {cx + s * .2f, cy + s * .25f}, {cx + s * .8f, cy - s * .75f}}, t + .2f, c);
    fillCircle(cx + s * .8f, cy - s * .75f, s * .18f, c);
}
static void iconMail(float cx, float cy, float s, float t, Col c) {
    strokeRR(cx - s * 1.05f, cy - s * .72f, s * 2.1f, s * 1.44f, s * .26f, t, solid(c));
    polylineDp({{cx - s * .95f, cy - s * .5f}, {cx, cy + s * .15f}, {cx + s * .95f, cy - s * .5f}}, t, c);
}
static void iconSpeaker(float cx, float cy, float s, float t, Col c) {
    polylineDp({{cx - s * .95f, cy - s * .35f}, {cx - s * .5f, cy - s * .35f}, {cx - s * .05f, cy - s * .8f}, {cx - s * .05f, cy + s * .8f}, {cx - s * .5f, cy + s * .35f}, {cx - s * .95f, cy + s * .35f}}, t, c, true);
    arcStroke(cx + s * .05f, cy, s * .5f, -PI_F * .32f, PI_F * .32f, t, solid(c), 0, 0, true);
    arcStroke(cx + s * .05f, cy, s * .9f, -PI_F * .32f, PI_F * .32f, t, solid(withA(c, .8f)), 0, 0, true);
}
static void iconHaptic(float cx, float cy, float s, float t, Col c) {
    strokeRR(cx - s * .42f, cy - s * .85f, s * .84f, s * 1.7f, s * .22f, t, solid(c));
    capLine(cx - s * .78f, cy - s * .4f, cx - s * .78f, cy + s * .4f, t, c);
    capLine(cx + s * .78f, cy - s * .4f, cx + s * .78f, cy + s * .4f, t, c);
    capLine(cx - s * 1.1f, cy - s * .2f, cx - s * 1.1f, cy + s * .2f, t, withA(c, .8f));
    capLine(cx + s * 1.1f, cy - s * .2f, cx + s * 1.1f, cy + s * .2f, t, withA(c, .8f));
}
static void iconBell(float cx, float cy, float s, float t, Col c) {
    arcStroke(cx, cy - s * .1f, s * .68f, PI_F, TAU_F, t, solid(c), 0, 0, false);
    capLine(cx - s * .68f, cy - s * .1f, cx - s * .85f, cy + s * .5f, t, c);
    capLine(cx + s * .68f, cy - s * .1f, cx + s * .85f, cy + s * .5f, t, c);
    capLine(cx - s * .85f, cy + s * .5f, cx + s * .85f, cy + s * .5f, t, c);
    capLine(cx, cy - s * .95f, cx, cy - s * .72f, t, c);
    arcStroke(cx, cy + s * .62f, s * .26f, 0, PI_F, t, solid(c), 0, 0, false);
}
static void iconInfo(float cx, float cy, float s, float t, Col c) {
    circleStroke(cx, cy, s * .95f, t, c);
    fillCircle(cx, cy - s * .42f, t * .6f, c);
    capLine(cx, cy - s * .08f, cx, cy + s * .5f, t, c);
}
static void iconPencil(float cx, float cy, float s, float t, Col c) {
    capLine(cx - s * .15f, cy + s * .15f, cx + s * .7f, cy - s * .7f, t + 1.2f, c);
    polylineDp({{cx - s * .75f, cy + s * .75f}, {cx - s * .6f, cy + s * .2f}, {cx - s * .15f, cy + s * .6f}}, t, c, true);
}
// ============================================================================
// 4. TEXT SYSTEM  (font cache by kind+pixel size, texture cache w/ eviction)
// ============================================================================
enum FontKind { F_SANS = 0, F_SANS_B = 1, F_MONO = 2, F_MONO_B = 3 };
static std::string gFontPath[4];
static bool gSynthBold[4] = {false, false, false, false};
static std::unordered_map<int, TTF_Font*> gFonts;
static std::list<int> gFontLru;
static std::unordered_map<int, std::list<int>::iterator> gFontLruIt;
static std::unordered_map<int, TTF_Font*> gFbFonts; // Devanagari fallback: (bold?1:0)*4096 + px
static std::list<int> gFbFontLru;
static std::unordered_map<int, std::list<int>::iterator> gFbFontLruIt;
static bool gFontPickFailed = false;
static constexpr size_t kMaxFonts = 48;
static constexpr size_t kMaxFbFonts = 24;
struct TexEntry {
    SDL_Texture* tex = nullptr;
    int w = 0, h = 0;
    size_t bytes = 0;
    uint64_t used = 0;
    std::list<std::string>::iterator lruIt;
};
static std::unordered_map<std::string, TexEntry> gTex;
static std::list<std::string> gTexLru;
static size_t gTexBytes = 0;
static constexpr size_t kMaxTexEntries = 512;
static constexpr size_t kMaxTexBytes = 24u * 1024u * 1024u;
static std::unordered_map<std::string, std::pair<int, int>> gMeasure;
static uint64_t gFrame = 0;

static bool fileExists(const std::string& p) {
    SDL_PathInfo info;
    return SDL_GetPathInfo(p.c_str(), &info) && info.type == SDL_PATHTYPE_FILE;
}
static bool pickFonts(const std::string& userDir) {
    std::vector<std::string> cand[4];
    auto addDir = [&](const std::string& d) {
        if (d.empty()) return;
        std::string b = d; if (b.back() != '/' && b.back() != '\\') b += "/";
        cand[0].push_back(b + "PlusJakartaSans-Regular.ttf"); cand[0].push_back(b + "PlusJakartaSans-Medium.ttf"); cand[0].push_back(b + "sans.ttf");
        cand[1].push_back(b + "PlusJakartaSans-Bold.ttf");    cand[1].push_back(b + "sans-bold.ttf");
        cand[2].push_back(b + "JetBrainsMono-Regular.ttf");   cand[2].push_back(b + "mono.ttf");
        cand[3].push_back(b + "JetBrainsMono-Bold.ttf");      cand[3].push_back(b + "mono-bold.ttf");
    };
    addDir(userDir);
    addDir("fonts");
    if (const char* bp = SDL_GetBasePath()) addDir(std::string(bp) + "fonts");
    const char* sansR[] = {"C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf",
        "/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Helvetica.ttc",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/system/fonts/Roboto-Regular.ttf"};
    const char* sansB[] = {"C:/Windows/Fonts/segoeuib.ttf", "C:/Windows/Fonts/arialbd.ttf",
        "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf", "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf", "/system/fonts/Roboto-Bold.ttf"};
    const char* monoR[] = {"C:/Windows/Fonts/consola.ttf", "C:/Windows/Fonts/cour.ttf",
        "/System/Library/Fonts/Menlo.ttc", "/System/Library/Fonts/Supplemental/Courier New.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/dejavu/DejaVuSansMono.ttf", "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf", "/usr/share/fonts/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf", "/system/fonts/DroidSansMono.ttf"};
    const char* monoB[] = {"C:/Windows/Fonts/consolab.ttf", "C:/Windows/Fonts/courbd.ttf",
        "/System/Library/Fonts/Supplemental/Courier New Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSansMono-Bold.ttf",
        "/usr/share/fonts/dejavu/DejaVuSansMono-Bold.ttf", "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf", "/usr/share/fonts/liberation/LiberationMono-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Bold.ttf"};
    for (auto s : sansR) cand[0].push_back(s);
    for (auto s : sansB) cand[1].push_back(s);
    for (auto s : monoR) cand[2].push_back(s);
    for (auto s : monoB) cand[3].push_back(s);
    for (int k = 0; k < 4; k++)
        for (auto& c : cand[k]) if (fileExists(c)) { gFontPath[k] = c; break; }
    // fallbacks (synthesised bold / sans for mono)
    if (gFontPath[0].empty()) gFontPath[0] = gFontPath[1];
    if (gFontPath[0].empty()) gFontPath[0] = gFontPath[2];
    if (gFontPath[0].empty()) return false;
    if (gFontPath[1].empty()) { gFontPath[1] = gFontPath[0]; gSynthBold[1] = true; }
    if (gFontPath[2].empty()) gFontPath[2] = gFontPath[0];
    if (gFontPath[3].empty()) { gFontPath[3] = gFontPath[2]; gSynthBold[3] = true; }
    return true;
}
static const std::vector<unsigned char>& fontBytes(int idx) {
    return TTF_ScriptText::fb64Bytes(idx);
}
// Devanagari fallback so Hindi names / text render instead of tofu.
// Prefers the embedded Noto Sans Devanagari (same as Review/Learn), then system fonts.
static TTF_Font* getDevaFallback(bool bold, int px) {
    int fkey = (bold ? 1 : 0) * 4096 + px;
    auto it = gFbFonts.find(fkey);
    if (it != gFbFonts.end()) {
        auto lit = gFbFontLruIt.find(fkey);
        if (lit != gFbFontLruIt.end()) gFbFontLru.splice(gFbFontLru.end(), gFbFontLru, lit->second);
        return it->second;
    }
    const auto& dbytes = fontBytes(bold ? 10 : 9);
    TTF_Font* fb = nullptr;
    bool fromBoldFace = false;
    if (!dbytes.empty()) {
        if (SDL_IOStream* io = SDL_IOFromConstMem(dbytes.data(), dbytes.size())) {
            fb = TTF_OpenFontIO(io, true, (float)px);
            if (fb && bold) fromBoldFace = true;
        }
    }
    if (!fb) {
        static int sDevaIdx = -2;
        static const char* cands[] = {
            "/system/fonts/NotoSansDevanagari-VF.ttf",
            "/system/fonts/NotoSansDevanagari-Regular.ttf",
            "/system/fonts/NotoSansDevanagariUI-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSansDevanagari-Regular.ttf",
            "/usr/share/fonts/noto/NotoSansDevanagari-Regular.ttf",
            "/usr/share/fonts/truetype/lohit-devanagari/Lohit-Devanagari.ttf",
            "/Library/Fonts/Devanagari Sangam MN.ttc",
            "/System/Library/Fonts/Kohinoor.ttc",
        };
        if (sDevaIdx == -2) {
            sDevaIdx = -1;
            for (int i = 0; i < (int)(sizeof(cands) / sizeof(cands[0])); ++i) {
                if (fileExists(cands[i])) { sDevaIdx = i; break; }
            }
        }
        if (sDevaIdx >= 0) fb = TTF_OpenFont(cands[sDevaIdx], (float)px);
    }
    if (!fb) return nullptr;
    TTF_SetFontHinting(fb, TTF_HINTING_NORMAL);
    if (bold && !fromBoldFace) TTF_SetFontStyle(fb, TTF_STYLE_BOLD);
    while (gFbFonts.size() >= kMaxFbFonts && !gFbFontLru.empty()) {
        int oldKey = gFbFontLru.front();
        gFbFontLru.pop_front();
        gFbFontLruIt.erase(oldKey);
        auto oit = gFbFonts.find(oldKey);
        if (oit != gFbFonts.end()) {
            if (oit->second) TTF_CloseFont(oit->second);
            gFbFonts.erase(oit);
        }
    }
    gFbFonts[fkey] = fb;
    gFbFontLruIt[fkey] = gFbFontLru.insert(gFbFontLru.end(), fkey);
    return fb;
}
static int fpx(float dp) { return std::max(6, (int)std::lround(dp * G.sc)); }
static TTF_Font* getFont(int kind, int px) {
    int key = kind * 4096 + px;
    auto it = gFonts.find(key);
    if (it != gFonts.end()) {
        auto lit = gFontLruIt.find(key);
        if (lit != gFontLruIt.end()) gFontLru.splice(gFontLru.end(), gFontLru, lit->second);
        return it->second;
    }
    if (gFontPath[kind].empty()) return nullptr;
    TTF_Font* f = TTF_OpenFont(gFontPath[kind].c_str(), (float)px);
    if (!f) return nullptr;
    TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
    if (gSynthBold[kind]) TTF_SetFontStyle(f, TTF_STYLE_BOLD);
    while (gFonts.size() >= kMaxFonts && !gFontLru.empty()) {
        int oldKey = gFontLru.front();
        gFontLru.pop_front();
        gFontLruIt.erase(oldKey);
        auto oit = gFonts.find(oldKey);
        if (oit != gFonts.end()) {
            if (oit->second) TTF_CloseFont(oit->second);
            gFonts.erase(oit);
        }
    }
    gFonts[key] = f;
    gFontLruIt[key] = gFontLru.insert(gFontLru.end(), key);
    return f;
}
static std::string tkey(int kind, int px, const std::string& s) {
    std::string k; k.reserve(s.size() + 6);
    k.push_back((char)('0' + kind));
    k.append(reinterpret_cast<const char*>(&px), sizeof(int));
    k += s;
    return k;
}
static void evictOldestTex() {
    if (gTexLru.empty()) return;
    auto oldIt = gTex.find(gTexLru.front());
    if (oldIt != gTex.end()) {
        if (oldIt->second.tex) SDL_DestroyTexture(oldIt->second.tex);
        gTexBytes = (oldIt->second.bytes <= gTexBytes) ? (gTexBytes - oldIt->second.bytes) : 0;
        gTex.erase(oldIt);
    }
    gTexLru.pop_front();
}
static TexEntry* getTex(int kind, float size, const std::string& s) {
    if (s.empty() || !G.ren) return nullptr;
    int px = fpx(size);
    std::string key = tkey(kind, px, s);
    auto it = gTex.find(key);
    if (it != gTex.end()) {
        if (!it->second.tex) {
            gTexLru.erase(it->second.lruIt);
            gTex.erase(it);
        } else {
            it->second.used = gFrame;
            gTexLru.splice(gTexLru.end(), gTexLru, it->second.lruIt);
            return &it->second;
        }
    }
    TexEntry e;
    e.used = gFrame;
    TTF_Font* f = getFont(kind, px);
    TTF_Font* df = getDevaFallback(kind == F_SANS_B || kind == F_MONO_B, px);
    if (f || df) {
        SDL_Color white = {255, 255, 255, 255};
        SDL_Surface* sf = TTF_ScriptText::renderStringBlended(f, df, s.c_str(), s.size(), white);
        if (sf) {
            e.tex = SDL_CreateTextureFromSurface(G.ren, sf);
            e.w = sf->w; e.h = sf->h;
            if (e.tex) {
                SDL_SetTextureScaleMode(e.tex, SDL_SCALEMODE_LINEAR);
                if (e.w > 0 && e.h > 0) e.bytes = (size_t)e.w * (size_t)e.h * 4u;
            }
            SDL_DestroySurface(sf);
        }
    }
    if (!e.tex) return nullptr;
    while ((gTex.size() >= kMaxTexEntries || gTexBytes + e.bytes > kMaxTexBytes) && !gTexLru.empty()) {
        evictOldestTex();
    }
    e.lruIt = gTexLru.insert(gTexLru.end(), key);
    gTexBytes += e.bytes;
    auto ins = gTex.emplace(std::move(key), e).first;
    return &ins->second;
}
static void flushSprites(bool all);          // defined with the card renderer
static void trimSprites(size_t maxEntries);  // defined with the card renderer
static void flushTextCaches(bool all) {
    flushSprites(all);
    if (all) {
        for (auto& kv : gTex) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
        gTex.clear();
        gTexLru.clear();
        gTexBytes = 0;
    } else {
        while (!gTexLru.empty()) {
            auto it = gTex.find(gTexLru.front());
            if (it == gTex.end()) { gTexLru.pop_front(); continue; }
            if (it->second.used + 240 >= gFrame) break;
            evictOldestTex();
        }
    }
    if (all || gMeasure.size() > 2048) gMeasure.clear();
    if (all) {
        for (auto& kv : gFonts) if (kv.second) TTF_CloseFont(kv.second);
        gFonts.clear(); gFontLru.clear(); gFontLruIt.clear();
        for (auto& kv : gFbFonts) if (kv.second) TTF_CloseFont(kv.second);
        gFbFonts.clear(); gFbFontLru.clear(); gFbFontLruIt.clear();
    }
}
static void trimCachesOnClose() {
    trimSprites(16);
    while ((gTex.size() > 64 || gTexBytes > (4u << 20)) && !gTexLru.empty()) {
        evictOldestTex();
    }
}
// width in dp
static float tw(int kind, float size, const std::string& s) {
    if (s.empty()) return 0;
    int px = fpx(size);
    std::string key = tkey(kind, px, s);
    auto it = gMeasure.find(key);
    if (it == gMeasure.end()) {
        if (gMeasure.size() > 2048) gMeasure.clear();
        int w = 0, h = 0;
        TTF_Font* f = getFont(kind, px);
        TTF_Font* df = getDevaFallback(kind == F_SANS_B || kind == F_MONO_B, px);
        if (f || df) TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &w, &h);
        it = gMeasure.emplace(std::move(key), std::make_pair(w, h)).first;
    }
    return it->second.first / G.sc;
}
// draw text; (x, cy) = anchor x and vertical centre. anchor 0=left 1=centre 2=right. returns width (dp)
static float text(int kind, float size, const std::string& s, float x, float cy, Col c, int anchor = 0, float scaleY = 1.f, float scaleX = 1.f) {
    if (s.empty() || scaleY < 0.02f || c.a * G.alpha < 0.003f) return 0;
    TexEntry* t = getTex(kind, size, s);
    if (!t) return 0;
    float wdp = t->w / G.sc;
    float x0 = x - wdp * scaleX * 0.5f * anchor;
    SDL_FRect d;
    d.w = t->w * scaleX; d.h = t->h * scaleY;
    d.x = G.snap && scaleX == 1.f ? std::round(PX(x0)) : PX(x0);
    d.y = G.snap && scaleY == 1.f ? std::round(PY(cy) - d.h * 0.5f) : PY(cy) - d.h * 0.5f;
    SDL_SetTextureScaleMode(t->tex, (G.snap && scaleX == 1.f && scaleY == 1.f) ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    SDL_SetTextureColorMod(t->tex, (Uint8)(sat(c.r) * 255 + .5f), (Uint8)(sat(c.g) * 255 + .5f), (Uint8)(sat(c.b) * 255 + .5f));
    SDL_SetTextureAlphaMod(t->tex, (Uint8)(sat(c.a * G.alpha) * 255 + .5f));
    SDL_RenderTexture(G.ren, t->tex, nullptr, &d);
    return wdp * scaleX;
}

// ============================================================================
// 5. PAGE DATA, TEXT-FIELD ENGINE, SCROLLERS, APP STATE
// ============================================================================
// palette (crisp smoked-glass obsidian cards over signature emerald green canvas)
static const Col C_WHITE  = rgb(0xFFFFFF);
static const Col GOLD     = rgb(0xF59E0B);
static const Col GOLD_LT  = rgb(0xFDE68A);
static const Col GOLD_DK  = rgb(0xFBBF24);
static const Col CREAM    = rgba(0x0B, 0x22, 0x1A, 0.94f);
static const Col CREAM_DK = rgba(0x05, 0x13, 0x0E, 0.97f);
static const Col INK      = rgb(0xF8FAFC);
static const Col MUTED    = rgb(0xC2D9CF);
static const Col CHIP_B   = rgba(0x94, 0xA3, 0xB8, 0.42f);
static const Col FIELD    = rgba(0x05, 0x09, 0x16, 0.98f);
static const Col CHEV     = rgb(0x94B8A8);
static const Col BADGE_R  = rgb(0xEF4444);
static const Col ERR_R    = rgb(0xF87171);
static const Col STAR_ON  = rgb(0xFBBF24);
static const Col STAR_OFF = rgb(0x475569);
static const Col SEL_GRN  = rgba(0x34, 0xD3, 0x99, 0.28f);
static const Col PLACEH   = rgb(0x94A3B8);

struct Pal { Col g0, g1, accent, av0, av1; };
static Pal palette(float m) {   // deep emerald-obsidian canvas with crisp card contrast
    const Pal p{rgb(0x062C1F), rgb(0x020A07), rgb(0x2EE59D), rgb(0x3FCB7E), rgb(0x0E522E)};
    const Pal q{rgb(0x3B0C1A), rgb(0x100308), rgb(0xFB7185), rgb(0xE11D48), rgb(0x881337)};
    return Pal{mixc(p.g0, q.g0, m), mixc(p.g1, q.g1, m), mixc(p.accent, q.accent, m), mixc(p.av0, q.av0, m), mixc(p.av1, q.av1, m)};
}

// ---- config (same constants as the RN screen) -----------------------------
static const char* PRIVACY_POLICY_URL = "";      // set a real URL -> opens in the browser instead of the in-app modal
static const char* OFFICIAL_WEBSITE_URL = "https://ammaurya1947.github.io/typing-maestro-website/";
static const int FEEDBACK_MAX_LEN = 500, FEEDBACK_MIN_LEN = 10;
static const char* kCatId[3]    = {"bug", "suggestion", "praise"};
static const char* kCatLabel[3] = {"Bug", "Suggestion", "Praise"};
static const char* kRating[6]   = {"Tap a star to rate", "Poor", "Fair", "Good", "Great", "Excellent"};

struct Country { const char* name; const char* iso; const char* code; };
static const Country kCountries[] = {
    {"Afghanistan", "AF", "+93"}, {"Albania", "AL", "+355"}, {"Algeria", "DZ", "+213"}, {"Andorra", "AD", "+376"},
    {"Angola", "AO", "+244"}, {"Argentina", "AR", "+54"}, {"Armenia", "AM", "+374"}, {"Australia", "AU", "+61"},
    {"Austria", "AT", "+43"}, {"Azerbaijan", "AZ", "+994"}, {"Bahamas", "BS", "+1242"}, {"Bahrain", "BH", "+973"},
    {"Bangladesh", "BD", "+880"}, {"Barbados", "BB", "+1246"}, {"Belarus", "BY", "+375"}, {"Belgium", "BE", "+32"},
    {"Belize", "BZ", "+501"}, {"Benin", "BJ", "+229"}, {"Bhutan", "BT", "+975"}, {"Bolivia", "BO", "+591"},
    {"Bosnia and Herzegovina", "BA", "+387"}, {"Botswana", "BW", "+267"}, {"Brazil", "BR", "+55"},
    {"Brunei", "BN", "+673"}, {"Bulgaria", "BG", "+359"}, {"Burkina Faso", "BF", "+226"}, {"Burundi", "BI", "+257"},
    {"Cambodia", "KH", "+855"}, {"Cameroon", "CM", "+237"}, {"Canada", "CA", "+1"}, {"Cape Verde", "CV", "+238"},
    {"Central African Republic", "CF", "+236"}, {"Chad", "TD", "+235"}, {"Chile", "CL", "+56"},
    {"China", "CN", "+86"}, {"Colombia", "CO", "+57"}, {"Comoros", "KM", "+269"}, {"Congo (DRC)", "CD", "+243"},
    {"Congo (Republic)", "CG", "+242"}, {"Costa Rica", "CR", "+506"}, {"Croatia", "HR", "+385"},
    {"Cuba", "CU", "+53"}, {"Cyprus", "CY", "+357"}, {"Czech Republic", "CZ", "+420"}, {"Denmark", "DK", "+45"},
    {"Djibouti", "DJ", "+253"}, {"Dominican Republic", "DO", "+1809"}, {"Ecuador", "EC", "+593"},
    {"Egypt", "EG", "+20"}, {"El Salvador", "SV", "+503"}, {"Equatorial Guinea", "GQ", "+240"},
    {"Eritrea", "ER", "+291"}, {"Estonia", "EE", "+372"}, {"Eswatini", "SZ", "+268"}, {"Ethiopia", "ET", "+251"},
    {"Fiji", "FJ", "+679"}, {"Finland", "FI", "+358"}, {"France", "FR", "+33"}, {"Gabon", "GA", "+241"},
    {"Gambia", "GM", "+220"}, {"Georgia", "GE", "+995"}, {"Germany", "DE", "+49"}, {"Ghana", "GH", "+233"},
    {"Greece", "GR", "+30"}, {"Guatemala", "GT", "+502"}, {"Guinea", "GN", "+224"}, {"Guyana", "GY", "+592"},
    {"Haiti", "HT", "+509"}, {"Honduras", "HN", "+504"}, {"Hong Kong", "HK", "+852"}, {"Hungary", "HU", "+36"},
    {"Iceland", "IS", "+354"}, {"India", "IN", "+91"}, {"Indonesia", "ID", "+62"}, {"Iran", "IR", "+98"},
    {"Iraq", "IQ", "+964"}, {"Ireland", "IE", "+353"}, {"Israel", "IL", "+972"}, {"Italy", "IT", "+39"},
    {"Ivory Coast", "CI", "+225"}, {"Jamaica", "JM", "+1876"}, {"Japan", "JP", "+81"}, {"Jordan", "JO", "+962"},
    {"Kazakhstan", "KZ", "+7"}, {"Kenya", "KE", "+254"}, {"Kuwait", "KW", "+965"}, {"Kyrgyzstan", "KG", "+996"},
    {"Laos", "LA", "+856"}, {"Latvia", "LV", "+371"}, {"Lebanon", "LB", "+961"}, {"Lesotho", "LS", "+266"},
    {"Liberia", "LR", "+231"}, {"Libya", "LY", "+218"}, {"Liechtenstein", "LI", "+423"}, {"Lithuania", "LT", "+370"},
    {"Luxembourg", "LU", "+352"}, {"Macau", "MO", "+853"}, {"Madagascar", "MG", "+261"}, {"Malawi", "MW", "+265"},
    {"Malaysia", "MY", "+60"}, {"Maldives", "MV", "+960"}, {"Mali", "ML", "+223"}, {"Malta", "MT", "+356"},
    {"Mauritania", "MR", "+222"}, {"Mauritius", "MU", "+230"}, {"Mexico", "MX", "+52"}, {"Moldova", "MD", "+373"},
    {"Monaco", "MC", "+377"}, {"Mongolia", "MN", "+976"}, {"Montenegro", "ME", "+382"}, {"Morocco", "MA", "+212"},
    {"Mozambique", "MZ", "+258"}, {"Myanmar", "MM", "+95"}, {"Namibia", "NA", "+264"}, {"Nepal", "NP", "+977"},
    {"Netherlands", "NL", "+31"}, {"New Zealand", "NZ", "+64"}, {"Nicaragua", "NI", "+505"}, {"Niger", "NE", "+227"},
    {"Nigeria", "NG", "+234"}, {"North Korea", "KP", "+850"}, {"North Macedonia", "MK", "+389"},
    {"Norway", "NO", "+47"}, {"Oman", "OM", "+968"}, {"Pakistan", "PK", "+92"}, {"Palestine", "PS", "+970"},
    {"Panama", "PA", "+507"}, {"Papua New Guinea", "PG", "+675"}, {"Paraguay", "PY", "+595"}, {"Peru", "PE", "+51"},
    {"Philippines", "PH", "+63"}, {"Poland", "PL", "+48"}, {"Portugal", "PT", "+351"}, {"Qatar", "QA", "+974"},
    {"Romania", "RO", "+40"}, {"Russia", "RU", "+7"}, {"Rwanda", "RW", "+250"}, {"Saudi Arabia", "SA", "+966"},
    {"Senegal", "SN", "+221"}, {"Serbia", "RS", "+381"}, {"Seychelles", "SC", "+248"}, {"Sierra Leone", "SL", "+232"},
    {"Singapore", "SG", "+65"}, {"Slovakia", "SK", "+421"}, {"Slovenia", "SI", "+386"}, {"Somalia", "SO", "+252"},
    {"South Africa", "ZA", "+27"}, {"South Korea", "KR", "+82"}, {"South Sudan", "SS", "+211"},
    {"Spain", "ES", "+34"}, {"Sri Lanka", "LK", "+94"}, {"Sudan", "SD", "+249"}, {"Suriname", "SR", "+597"},
    {"Sweden", "SE", "+46"}, {"Switzerland", "CH", "+41"}, {"Syria", "SY", "+963"}, {"Taiwan", "TW", "+886"},
    {"Tajikistan", "TJ", "+992"}, {"Tanzania", "TZ", "+255"}, {"Thailand", "TH", "+66"}, {"Togo", "TG", "+228"},
    {"Trinidad and Tobago", "TT", "+1868"}, {"Tunisia", "TN", "+216"}, {"Turkey", "TR", "+90"},
    {"Turkmenistan", "TM", "+993"}, {"Uganda", "UG", "+256"}, {"Ukraine", "UA", "+380"},
    {"United Arab Emirates", "AE", "+971"}, {"United Kingdom", "GB", "+44"}, {"United States", "US", "+1"},
    {"Uruguay", "UY", "+598"}, {"Uzbekistan", "UZ", "+998"}, {"Vanuatu", "VU", "+678"}, {"Venezuela", "VE", "+58"},
    {"Vietnam", "VN", "+84"}, {"Yemen", "YE", "+967"}, {"Zambia", "ZM", "+260"}, {"Zimbabwe", "ZW", "+263"},
};
static const int kCountryCount = (int)(sizeof(kCountries) / sizeof(kCountries[0]));
static int indiaIndex() { for (int i = 0; i < kCountryCount; i++) if (std::string(kCountries[i].iso) == "IN") return i; return 0; }

// ---- small text helpers -----------------------------------------------------
static float twRaw(int kind, float size, const std::string& s) {
    return tw(kind, size, s);
}
static uint32_t decodeCpAt(const std::string& str, int j, int pe) {
    unsigned char c = (unsigned char)str[j];
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0 && j + 1 < pe) return ((c & 0x1Fu) << 6) | (str[j + 1] & 0x3Fu);
    if ((c & 0xF0) == 0xE0 && j + 2 < pe) return ((c & 0x0Fu) << 12) | ((str[j + 1] & 0x3Fu) << 6) | (str[j + 2] & 0x3Fu);
    if ((c & 0xF8) == 0xF0 && j + 3 < pe) return ((c & 0x07u) << 18) | ((str[j + 1] & 0x3Fu) << 12) | ((str[j + 2] & 0x3Fu) << 6) | (str[j + 3] & 0x3Fu);
    return 0xFFFDu;
}
struct LineSpan { int s, e; };                       // byte range [s,e); a hard '\n' belongs to the end of its line
static std::vector<LineSpan> wrapSpans(int kind, float size, const std::string& str, float maxW) {
    std::vector<LineSpan> out;
    int n = (int)str.size(), ls = 0;
    while (true) {
        int pe = ls; while (pe < n && str[pe] != '\n') pe++;
        int a = ls, lastBreak = -1, i = a;
        while (i < pe) {
            int j = i + 1; while (j < pe && (str[j] & 0xC0) == 0x80) j++;
            // Keep Devanagari combining marks / matras attached to their base syllable when mid-word wrapping.
            while (j < pe) {
                uint32_t cp = decodeCpAt(str, j, pe);
                if (!HindiKeymap::isCombiningDeva(cp)) break;
                j++; while (j < pe && (str[j] & 0xC0) == 0x80) j++;
            }
            if (str[i] == ' ') lastBreak = j;
            if (tw(kind, size, str.substr(a, j - a)) > maxW && j - a > 1) {
                int brk = (lastBreak > a) ? lastBreak : i;
                if (brk <= a) brk = j;
                out.push_back({a, brk}); a = brk; lastBreak = -1; i = brk; continue;
            }
            i = j;
        }
        out.push_back({a, pe < n ? pe + 1 : pe});
        if (pe >= n) break;
        ls = pe + 1;
    }
    return out;
}
static std::vector<std::string> wrapText(int kind, float size, const std::string& str, float maxW) {
    std::vector<std::string> o;
    for (auto& sp : wrapSpans(kind, size, str, maxW)) {
        int e = sp.e; if (e > sp.s && str[e - 1] == '\n') e--;
        std::string l = str.substr(sp.s, e - sp.s);
        while (!l.empty() && l.back() == ' ') l.pop_back();
        o.push_back(l);
    }
    return o;
}
static std::string ellipsize(int kind, float size, const std::string& s, float maxW) {
    if (tw(kind, size, s) <= maxW) return s;
    std::string t = s;
    while (!t.empty()) {
        t.pop_back();
        while (!t.empty() && (t.back() & 0xC0) == 0x80) t.pop_back();
        if (tw(kind, size, t + "...") <= maxW) return t + "...";
    }
    return "...";
}
// letter-spaced text (the RN labels use letterSpacing)
static float textSp(int kind, float size, const std::string& s, float x, float cy, Col c, float sp, int anchor = 0) {
    std::vector<float> ws; float total = 0;
    for (char ch : s) { float w = tw(kind, size, std::string(1, ch)); ws.push_back(w); total += w + sp; }
    total -= sp;
    float x0 = x - total * 0.5f * anchor;
    for (size_t i = 0; i < s.size(); i++) { if (s[i] != ' ') text(kind, size, std::string(1, s[i]), x0, cy, c); x0 += ws[i] + sp; }
    return total;
}
static R isect(const R& a, const R& b) {
    float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y), x1 = std::min(a.right(), b.right()), y1 = std::min(a.bottom(), b.bottom());
    return R{x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
}
static R scaledR(const R& r, float s) { return R{r.cx() - r.w * s * .5f, r.cy() - r.h * s * .5f, r.w * s, r.h * s}; }
static std::string trimStr(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) a++;
    while (b > a && std::isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}
static std::string lowerStr(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
static int cpCount(const std::string& s) { int n = 0; for (unsigned char c : s) if ((c & 0xC0) != 0x80) n++; return n; }
// First Unicode code point of a name, upper-cased for ASCII (so Devanagari
// initials like "र" are not cut to an invalid single byte).
static std::string firstInitial(const std::string& s) {
    if (s.empty()) return "M";
    unsigned char c = (unsigned char)s[0];
    size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
    if (n > s.size()) n = 1;
    std::string out = s.substr(0, n);
    if (n == 1) out[0] = (char)std::toupper((unsigned char)out[0]);
    return out;
}
static std::string jsonEsc(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"') o += "\\\""; else if (c == '\\') o += "\\\\"; else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r"; else if (c == '\t') o += "\\t"; else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o.push_back((char)c);
    }
    return o;
}

// ---- text field engine (caret, paste, soft-wrap, IME via SDL text input) ----------
struct Field {
    std::string s; int caret = 0, maxLen = 0; bool multi = false, digits = false;
    float hscroll = 0, vscroll = 0, blink = 0;
    // wrap cache (multiline)
    std::vector<LineSpan> spans; std::string spanTxt; float spanW = -1;
    void setText(const std::string& t) { s = t; caret = (int)s.size(); hscroll = 0; vscroll = 0; blink = 0; spanW = -1; }
    void insert(const std::string& in) {
        std::string t;
        for (unsigned char ch : in) {
            if (ch == '\r') continue;
            if (ch == '\n') {
                if (!multi) continue;
            } else if (ch < 0x20 || ch == 0x7F) {
                continue;
            }
            if (digits && !(ch >= '0' && ch <= '9')) continue;
            t.push_back((char)ch);
        }
        if (maxLen > 0) {
            int room = maxLen - cpCount(s);
            if (room <= 0) return;
            int cnt = 0; size_t i = 0;
            while (i < t.size()) { if ((t[i] & 0xC0) != 0x80) { if (cnt == room) break; cnt++; } i++; }
            t.resize(i);
        }
        if (t.empty()) return;
        s.insert(caret, t); caret += (int)t.size(); blink = 0;
    }
    void backspace() { if (caret <= 0) return; int i = caret - 1; while (i > 0 && (s[i] & 0xC0) == 0x80) i--; s.erase(i, caret - i); caret = i; blink = 0; }
    void del() { if (caret >= (int)s.size()) return; int i = caret + 1; while (i < (int)s.size() && (s[i] & 0xC0) == 0x80) i++; s.erase(caret, i - caret); blink = 0; }
    void left()  { if (caret <= 0) return; int i = caret - 1; while (i > 0 && (s[i] & 0xC0) == 0x80) i--; caret = i; blink = 0; }
    void right() { if (caret >= (int)s.size()) return; int i = caret + 1; while (i < (int)s.size() && (s[i] & 0xC0) == 0x80) i++; caret = i; blink = 0; }
    const std::vector<LineSpan>& lines(int kind, float size, float w) {
        if (std::fabs(spanW - w) > 0.25f || spanTxt != s) { spans = wrapSpans(kind, size, s, w); spanTxt = s; spanW = w; }
        return spans;
    }
};
static int lineOfCaret(const std::vector<LineSpan>& sp, int caret) {
    for (size_t i = 0; i < sp.size(); i++) if (caret >= sp[i].s && (caret < sp[i].e || i + 1 == sp.size())) return (int)i;
    return (int)sp.size() - 1;
}
static int colAtX(int kind, float size, const std::string& s, const LineSpan& ln, float x) {   // nearest caret byte index on a line
    int e = ln.e; if (e > ln.s && s[e - 1] == '\n') e--;
    int best = ln.s; float bd = 1e9f; int i = ln.s;
    while (true) {
        float d = std::fabs(twRaw(kind, size, s.substr(ln.s, i - ln.s)) - x);
        if (d < bd) { bd = d; best = i; }
        if (i >= e) break;
        i++; while (i < e && (s[i] & 0xC0) == 0x80) i++;
    }
    return best;
}

// ---- smooth scroller: spring-follow for wheel/keys, momentum + rubber-band for drags ----
struct Scroller {
    float pos = 0, target = 0, vel = 0; bool dragging = false, fling = false;
    float act = 0;                                   // scrollbar visibility
    void update(float dt, float mx) {
        float prev = pos;
        step(dt, mx);
        if (std::fabs(pos - prev) > 0.01f || dragging) act = 1.f; else act = std::max(0.f, act - dt * 0.9f);
    }
    void step(float dt, float mx) {
        if (dragging) return;
        if (pos < -0.01f || pos > mx + 0.01f) {                 // out of range -> spring back (keeps fling velocity)
            float t = pos < 0 ? 0.f : mx;
            pos = smoothDamp(pos, t, vel, 0.16f, dt); target = t; fling = false;
            if (std::fabs(pos - t) < 0.05f && std::fabs(vel) < 2.f) { pos = t; vel = 0; }
        } else if (fling) {
            pos += vel * dt; vel *= std::exp(-3.0f * dt);
            if (std::fabs(vel) < 8.f) { fling = false; vel = 0; target = pos; }
        } else {
            target = clampf(target, 0.f, mx);
            pos = smoothDamp(pos, target, vel, 0.10f, dt);
            if (std::fabs(pos - target) < 0.03f && std::fabs(vel) < 1.f) { pos = target; vel = 0; }
        }
    }
    void wheel(float dy, float mx) { fling = false; target = clampf(target + dy, 0.f, mx); }
    void jumpTo(float v) { target = v; fling = false; }
    void dragBy(float fingerDy, float mx) {
        float d = -fingerDy;
        if (pos < 0 || pos > mx) d *= 0.35f;                     // rubber-band resistance
        pos += d; target = pos; vel = 0; fling = false;
    }
    float snapped() const { return std::round(pos * G.sc) / G.sc; }   // device-pixel aligned -> text and shapes move together
};

// ---- widgets -------------------------------------------------------------------
enum Wid {
    W_BACK, W_AVATAR, W_EDIT, W_NAMEFIELD, W_SAVE,
    W_STAT0, W_STAT1, W_STAT2, W_BADGES_ALL,
    W_ACH0, W_ACH1, W_ACH2, W_ACH3, W_ACH4, W_ACH5, W_ACH6, W_ACH7, W_ACH8,
    W_MSG, W_FB, W_PRIV, W_GEAR, W_EDITNAME, W_WEB, W_COUNT
};
enum RightPage { RP_NONE, RP_MESSAGES, RP_FEEDBACK, RP_PRIVACY, RP_BADGES };
enum RightWid {
    RW_CLOSE, RW_MARK, RW_SYNC,
    RW_TAB0, RW_TAB1, RW_TAB2,
    RW_CAT0, RW_CAT1, RW_CAT2,
    RW_STAR0, RW_STAR1, RW_STAR2, RW_STAR3, RW_STAR4,
    RW_COUNTRY, RW_PHONE, RW_FBTEXT, RW_SUBMIT, RW_DD_SEARCH, RW_DD_LIST,
    RW_REPLY_INPUT, RW_REPLY_SEND, RW_REPLY_CANCEL,
    RW_BODY, RW_ITEM, RW_REPLY_BTN, RW_COUNT
};
enum Focus { FO_NONE, FO_NAME, FO_PHONE, FO_FEEDBACK, FO_SEARCH, FO_REPLY };

// ---- profile stats & 36-badge catalog (bind to live stats store via syncFromHud) ----------------
struct ProfileData {
    int bestWpm = 0, accuracy = 0, streak = 0, level = 1, xp = 0, xpNext = 500, tests = 0;
    const char* rank = "Starter";
    int week[7] = {0, 0, 0, 0, 0, 0, 0};   // practice minutes, Mon..Sun
    int today = 0;                         // index into week
};
static ProfileData PD;

enum IconId { IC_BOLT, IC_TARGET, IC_FLAME, IC_TROPHY, IC_KEYS, IC_CHART, IC_MAIL, IC_SPEAKER, IC_HAPTIC, IC_BELL, IC_CHAT, IC_LOCK, IC_INFO, IC_STAR, IC_PENCIL, IC_HAND };

enum BadgeMetric { BM_TESTS, BM_WPM, BM_ACC, BM_STREAK, BM_TODAY_MIN, BM_WEEK_MIN, BM_LEVEL };
struct BadgeDef {
    const char* name;
    const char* desc;
    int icon;
    BadgeMetric metric;
    int target;
    const char* unit;
};
static constexpr int kBadgeTotal = 36;
static const BadgeDef kBadges[kBadgeTotal] = {
    {"First Step",     "Complete your first typing session.",      IC_KEYS,   BM_TESTS,     1,   ""},
    {"Warm Up",        "Complete 5 typing sessions.",              IC_KEYS,   BM_TESTS,     5,   ""},
    {"Rhythm Starter", "Complete 10 typing sessions.",             IC_KEYS,   BM_TESTS,     10,  ""},
    {"Dedicated",      "Finish 25 typing sessions.",               IC_KEYS,   BM_TESTS,     25,  ""},
    {"Half Century",   "Finish 50 typing sessions.",               IC_KEYS,   BM_TESTS,     50,  ""},
    {"Marathoner",     "Finish 100 typing sessions.",              IC_KEYS,   BM_TESTS,     100, ""},
    {"Iron Typist",    "Complete 250 typing sessions.",            IC_KEYS,   BM_TESTS,     250, ""},
    {"Brisk Fingers",  "Reach 25 WPM typing speed.",               IC_BOLT,   BM_WPM,       25,  "wpm"},
    {"Steady Pace",    "Reach 35 WPM typing speed.",               IC_BOLT,   BM_WPM,       35,  "wpm"},
    {"Speed Spark",    "Reach 50 WPM peak typing speed.",          IC_BOLT,   BM_WPM,       50,  "wpm"},
    {"Swift Keys",     "Reach 65 WPM typing velocity.",            IC_BOLT,   BM_WPM,       65,  "wpm"},
    {"Flow State",     "Reach 75 WPM typing velocity.",            IC_BOLT,   BM_WPM,       75,  "wpm"},
    {"Sonic Keys",     "Hit 90 WPM rapid typing speed.",           IC_BOLT,   BM_WPM,       90,  "wpm"},
    {"Century Club",   "Break the 100 WPM speed barrier.",         IC_BOLT,   BM_WPM,       100, "wpm"},
    {"Velocity Pro",   "Hit 120 WPM supersonic speed.",            IC_BOLT,   BM_WPM,       120, "wpm"},
    {"Clean Slate",    "Hold 80%+ typing accuracy.",               IC_TARGET, BM_ACC,       80,  "%"},
    {"Sharp Eye",      "Maintain 85%+ typing accuracy.",           IC_TARGET, BM_ACC,       85,  "%"},
    {"Steady Hands",   "Maintain 90%+ session accuracy.",          IC_HAND  , BM_ACC,       90,  "%"},
    {"Precision Pro",  "Hold 95%+ average accuracy.",              IC_TARGET, BM_ACC,       95,  "%"},
    {"Laser Focus",    "Reach 98%+ precision accuracy.",           IC_TARGET, BM_ACC,       98,  "%"},
    {"Perfectionist",  "Complete a run at 100% clean accuracy.",   IC_STAR,   BM_ACC,       100, "%"},
    {"Daily Return",   "Practice 2 days in a row.",                IC_FLAME,  BM_STREAK,    2,   "d"},
    {"3-Day Spark",    "Practice 3 days in a row.",                IC_FLAME,  BM_STREAK,    3,   "d"},
    {"5-Day Flame",    "Keep practicing for 5 straight days.",     IC_FLAME,  BM_STREAK,    5,   "d"},
    {"Week Warrior",   "Hold a 7-day practice streak.",            IC_FLAME,  BM_STREAK,    7,   "d"},
    {"Fortnight Fire", "Hold a 14-day unbroken streak.",           IC_FLAME,  BM_STREAK,    14,  "d"},
    {"Month Master",   "Sustain a 30-day typing streak.",          IC_FLAME,  BM_STREAK,    30,  "d"},
    {"Daily Goal",     "Complete 30 minutes of practice today.",   IC_CHART,  BM_TODAY_MIN, 30,  "m"},
    {"Power Hour",     "Practice 60 minutes in a single day.",     IC_CHART,  BM_TODAY_MIN, 60,  "m"},
    {"Weekly Hustle",  "Log 120 practice minutes this week.",      IC_CHART,  BM_WEEK_MIN,  120, "m"},
    {"Deep Focus",     "Log 240 practice minutes this week.",      IC_CHART,  BM_WEEK_MIN,  240, "m"},
    {"Ultra Week",     "Log 420 practice minutes this week.",      IC_CHART,  BM_WEEK_MIN,  420, "m"},
    {"Rising Typist",  "Reach Profile Level 5.",                   IC_TROPHY, BM_LEVEL,     5,   "lv"},
    {"Fluent Hands",   "Reach Profile Level 10.",                  IC_TROPHY, BM_LEVEL,     10,  "lv"},
    {"Maestro Tier",   "Advance to Profile Level 15.",             IC_TROPHY, BM_LEVEL,     15,  "lv"},
    {"Grandmaster",    "Advance to Profile Level 20.",             IC_TROPHY, BM_LEVEL,     20,  "lv"},
};
struct BadgeEval {
    int id = 0;
    int cur = 0;
    int target = 1;
    float pct = 0.f;
    bool unlocked = false;
    std::string progLabel;
};
static int badgeMetricVal(BadgeMetric m) {
    switch (m) {
    case BM_TESTS: return PD.tests;
    case BM_WPM: return PD.bestWpm;
    case BM_ACC: return PD.accuracy;
    case BM_STREAK: return PD.streak;
    case BM_TODAY_MIN: return (PD.today >= 0 && PD.today < 7) ? PD.week[PD.today] : 0;
    case BM_WEEK_MIN: { int s = 0; for (int i = 0; i < 7; i++) s += PD.week[i]; return s; }
    case BM_LEVEL: return PD.level;
    }
    return 0;
}
static std::vector<BadgeEval> evaluateBadges() {
    std::vector<BadgeEval> out(kBadgeTotal);
    for (int i = 0; i < kBadgeTotal; i++) {
        BadgeEval e;
        e.id = i;
        e.target = std::max(1, kBadges[i].target);
        e.cur = std::max(0, badgeMetricVal(kBadges[i].metric));
        e.unlocked = (e.cur >= e.target);
        e.pct = e.unlocked ? 1.f : clampf(e.cur / (float)e.target, 0.f, 0.99f);
        int shown = std::min(e.cur, e.target);
        std::string u = kBadges[i].unit;
        if (u == "%") e.progLabel = std::to_string(shown) + "/" + std::to_string(e.target) + "%";
        else if (u == "d" || u == "m") e.progLabel = std::to_string(shown) + "/" + std::to_string(e.target) + u;
        else if (u.empty()) e.progLabel = std::to_string(shown) + "/" + std::to_string(e.target);
        else e.progLabel = std::to_string(shown) + "/" + std::to_string(e.target) + " " + u;
        out[i] = std::move(e);
    }
    return out;
}
static void selectSpotlightBadges(const std::vector<BadgeEval>& all, int outIdx[9], int& unlockedCount, int& continueCount) {
    std::vector<int> cont, done;
    for (const auto& b : all) {
        if (b.unlocked) done.push_back(b.id);
        else cont.push_back(b.id);
    }
    unlockedCount = (int)done.size();
    continueCount = (int)cont.size();
    std::stable_sort(cont.begin(), cont.end(), [&](int a, int b) {
        if (std::fabs(all[a].pct - all[b].pct) > 0.005f) return all[a].pct > all[b].pct;
        return a < b;
    });
    std::stable_sort(done.begin(), done.end(), [&](int a, int b) {
        return a > b;
    });
    auto pickDistinct = [](const std::vector<int>& pool, int limit, std::vector<int>& dst) {
        bool usedMetric[8] = {};
        std::vector<int> chosen;
        for (int id : pool) {
            if ((int)chosen.size() >= limit) break;
            int m = (int)kBadges[id].metric;
            if (!usedMetric[m]) { usedMetric[m] = true; chosen.push_back(id); }
        }
        for (int id : pool) {
            if ((int)chosen.size() >= limit) break;
            if (std::find(chosen.begin(), chosen.end(), id) == chosen.end()) chosen.push_back(id);
        }
        for (int id : chosen) dst.push_back(id);
    };
    std::vector<int> picked;
    pickDistinct(cont, std::min(5, (int)cont.size()), picked);
    pickDistinct(done, std::min(9 - (int)picked.size(), (int)done.size()), picked);
    for (int id : cont) {
        if ((int)picked.size() >= 9) break;
        if (std::find(picked.begin(), picked.end(), id) == picked.end()) picked.push_back(id);
    }
    for (int id : done) {
        if ((int)picked.size() >= 9) break;
        if (std::find(picked.begin(), picked.end(), id) == picked.end()) picked.push_back(id);
    }
    for (int i = 0; i < 9; i++) outIdx[i] = i < (int)picked.size() ? picked[i] : i;
}

struct Particle { float fx, fy, r, spd, ph, depth; };

struct MsgReply {
    std::string key;
    std::string author;
    std::string text;
    std::string time;
    long long ts = 0;
};

struct InboxMsg {
    int id = 0;
    std::string fbKey;
    bool isFeedback = false;
    std::string category, phone;
    int rating = 0;
    long long ts = 0;
    std::string from, title, time, body;
    bool read = false;
    Col tint;
    std::vector<MsgReply> replies;
};

struct App {
    SDL_Window* win = nullptr;
    bool open = false;
    bool running = true;
    bool fontsReady = false;
    bool assetsInited = false;
    bool nameEditedByUser = false;
    float time = 0, dt = 0.016f;
    // pointer (dp) - Profile (mid)
    float mx = -1e4f, my = -1e4f; bool ptrActive = false, ptrTouch = false, down = false, dragStarted = false;
    int pressId = -1, hovered = -1; float downX = 0, downY = 0, lastY = 0, dragV = 0; uint64_t lastTs = 0;
    Scroller* dragSc = nullptr;
    float hv[W_COUNT] = {0}, pr[W_COUNT] = {0};
    // model
    std::string userName = "Maestro"; int mode = 0; float modeT = 0; int unread = 3;
    bool editing = false; float editT = 0, letterPop = 1.f, avPulse = 0, badgeBump = 0;
    Field nameF;
    // right-column interactive pages (Messages, Feedback, Privacy, All Badges)
    RightPage rightPage = RP_NONE;
    float rightOpenT = 0.f;
    float rHv[RW_COUNT] = {0}, rPr[RW_COUNT] = {0};
    int category = -1, rating = 0, country = 0; bool dd = false; float ddT = 0, ddH = 0;
    Field phoneF, fbF, searchF, replyF; std::string err; float errT = 0, errH = 0;
    int replyTargetId = -1;
    bool submitting = false, submitted = false; float submitTimer = 0, thanksTimer = 0, resetIn = -1, thanksT = 0;
    float shake = 0, letterT = 1.f, statPulse[3] = {0, 0, 0};
    bool lite = false; float frameEma = 0.016f, slowT = 0, refreshHz = 60.f;
    bool toastWarn = true;
    float fT[6] = {0, 0, 0, 0, 0, 0};
    float chipT[3] = {0, 0, 0}, starT[5] = {0, 0, 0, 0, 0}, starPop[5] = {1, 1, 1, 1, 1};
    float fbBoxH = 96.f;
    std::vector<int> filtered; std::string lastQuery = "\x01";
    int ddHover = -1;
    Scroller mainSc, fbSc, pvSc, ddSc, badgeSc;
    Focus focus = FO_NONE;
    // badges showcase state
    int badgeFilter = 0; // 0 = All, 1 = Continue, 2 = Unlocked
    int selectedBadge = -1;
    // toast (Alert.alert stand-in)
    std::string toastTitle, toastMsg; float toastLeft = 0, toastA = 0;
    std::vector<Particle> parts;
    SDL_Cursor *curDefault = nullptr, *curPointer = nullptr, *curText = nullptr; int curState = -1;

    // Right-panel pointer & Messages state
    bool msgUnreadOnly = false;
    int expandedMsgId = 1;
    float msgTime = 0.f;
    Scroller msgSc;
    Scroller* rDragSc = nullptr;
    float rDragMax = 0.f;
    float rmx = -1e4f, rmy = -1e4f;
    bool rPtrActive = false, rPtrTouch = false, rDown = false, rDragStarted = false;
    float rDownX = 0, rDownY = 0, rLastY = 0, rDragV = 0;
    uint64_t rLastTs = 0;
    int rHover = -1, rHoverIdx = -1, rPress = -1, rPressIdx = -1;
    bool msgSyncing = false;
    bool msgSynced = false;
    std::string msgSyncNote = "Local";
    uint64_t fbGen = 0;
    std::vector<float> msgHv, msgPr;
    std::vector<InboxMsg> localFeedbacks;
    const std::vector<BadgeEval>& evaluateBadgesCached();
    SDL_FingerID midFingerId = 0, rightFingerId = 0;
    bool midTouchActive = false, rightTouchActive = false;
    std::vector<InboxMsg> inbox;
} A;

static std::vector<BadgeEval> gCachedBadges;
static int gBadgeSig[13] = {-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1};
static const std::vector<BadgeEval>& evaluateBadgesCached() {
    int sig[13] = {PD.tests, PD.bestWpm, PD.accuracy, PD.streak, PD.level, PD.today,
                   PD.week[0], PD.week[1], PD.week[2], PD.week[3], PD.week[4], PD.week[5], PD.week[6]};
    bool same = true;
    for (int i = 0; i < 13; ++i) if (sig[i] != gBadgeSig[i]) { same = false; break; }
    if (!same || gCachedBadges.empty()) {
        for (int i = 0; i < 13; ++i) gBadgeSig[i] = sig[i];
        gCachedBadges = evaluateBadges();
    }
    return gCachedBadges;
}

// ============================================================================
// 6. LAYOUT ENGINE  (single-screen Profile mid + modular Right Panel layouts)
// ============================================================================
struct Layout {
    float W = 0, H = 0; bool tablet = false;
    float topH = 44.f;
    R top, scrollR;
    R rect[W_COUNT]; R clip[W_COUNT]; bool on[W_COUNT] = {}, clipOn[W_COUNT] = {};
    float contentH = 0, scrollMax = 0;
    // mid single-screen profile (spacious two-card header + stats + activity + badges + nav)
    float avCx = 0, avCy = 0;
    R heroCard, levelCard, nameField, nameSave, editChip, stat[3], actCard, achCard, badgesAllBtn, ach[9], supCard;
    int achBadgeIdx[9] = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    int unlockedTotal = 0, continueTotal = 0;
    std::string nameShown; float nameDrawW = 0;
    // right-side form / popup rects (computed cleanly in right-panel coordinate space)
    R body, ddBox, ddSearch, ddList;
    R fbTypeCard, fbMsgCard, fbPhoneCard;
    float innerW = 0, fbScrollContent = 0, ddListH = 0;
    float yCatLabel = 0, yRateLabel = 0, yPhoneLabel = 0, yFbLabel = 0, yErr = 0;
    R chip[3], ratingBox, star[5], phoneRow, countryBtn, phoneInput, fbBox, submit;
    std::vector<std::string> errLines, thanksLines;
    // privacy inside right panel
    float pvContent = 0;
    std::vector<std::vector<std::string>> pvSections; float pvW = -1;
};
static Layout L;

struct PrivacySection { const char* heading; const char* body; };
static const PrivacySection kPrivacySections[] = {
    {"Effective Dec 26, 2026 - Typing Maestro",
     "Published by Typing Maestro (ammaurya1947) for package com.typingmaestro.hud across Android, Windows, macOS, and our official portal (https://ammaurya1947.github.io/typing-maestro-website/)."},
    {"1. Local Profile & Practice Data",
     "Your chosen display name, XP level, 36 achievement badges, 50-day calendar, WPM, accuracy, keymap heatmap diagnostics, custom paragraphs, and exported PDF reports are stored locally on your device inside TypingMaestro app storage."},
    {"2. Anonymous Auth & Online Tests",
     "Anywhere and Computer Lab Online Tests use a Firebase Anonymous UID without email or password sign-up. Chosen display names, live progress, and write-once exam results are synced to Firebase RTDB; stale rooms are cleaned up after 24 hours."},
    {"3. Feedback, Ratings & Message Box",
     "Bug reports, suggestions, praise, 1-5 star ratings, and replies sync via Firebase RTDB (/feedback and /messages) with our website Message Box. Optional phone numbers are never displayed publicly on the website and remain private to the submitting device and product team."},
    {"4. Device Permissions",
     "Typing Maestro uses only INTERNET and ACCESS_NETWORK_STATE (for Firebase sync, daily passages, and official website links) plus VIBRATE for optional tactile feedback. We never access contacts, camera, microphone, GPS location, or ad identifiers."},
    {"5. Zero Ads & Data Sharing",
     "We never sell, rent, or trade user data and display no third-party ads. Cloud sync runs on Google Firebase (Authentication & Realtime Database) and downloads/site hosting run on GitHub Pages & GitHub Releases."},
    {"6. Retention, Control & Deletion",
     "You can erase all local practice data anytime via OS app storage settings or uninstalling. To request deletion of a feedback thread, contact us in the Message Box or via github.com/ammaurya1947/Antigem-typing-code/issues."},
    {"7. Children & Contact",
     "Typing Maestro requires no personal registration accounts and performs no ad profiling. Full web policy: https://ammaurya1947.github.io/typing-maestro-website/privacy.html"}
};
static constexpr int kPrivacySectionCount = (int)(sizeof(kPrivacySections) / sizeof(kPrivacySections[0]));
static const char* THANKS_TXT = "Your feedback is live in Messages and on the official website.";

static void setW(int id, const R& r, bool on) { L.rect[id] = r; L.on[id] = on; L.clipOn[id] = false; }
static void setWC(int id, const R& r, bool on, const R& clip) { L.rect[id] = r; L.on[id] = on; L.clip[id] = clip; L.clipOn[id] = true; }

static std::vector<int>& filteredCountries() {
    std::string q = lowerStr(trimStr(A.searchF.s));
    if (q != A.lastQuery) {
        A.lastQuery = q; A.filtered.clear();
        for (int i = 0; i < kCountryCount; i++) {
            if (q.empty() || lowerStr(kCountries[i].name).find(q) != std::string::npos || std::string(kCountries[i].code).find(q) != std::string::npos)
                A.filtered.push_back(i);
        }
        A.ddSc.jumpTo(0); A.ddSc.pos = 0;
    }
    return A.filtered;
}

// the badge strip shows three badges: the two closest in-progress ones + the latest unlocked one
static void pickTrio(const std::vector<BadgeEval>& all, int out[3]) {
    std::vector<int> cont, done;
    for (const auto& b : all) (b.unlocked ? done : cont).push_back(b.id);
    std::stable_sort(cont.begin(), cont.end(), [&](int a, int b) {
        if (std::fabs(all[a].pct - all[b].pct) > 0.005f) return all[a].pct > all[b].pct;
        return a < b;
    });
    std::stable_sort(done.begin(), done.end(), [](int a, int b) { return a > b; });
    std::vector<int> pick;
    auto has = [&](int id) { return std::find(pick.begin(), pick.end(), id) != pick.end(); };
    for (int id : cont) {
        if (pick.size() >= 2) break;
        bool clash = false;
        for (int q : pick) if (kBadges[q].metric == kBadges[id].metric) clash = true;
        if (!clash) pick.push_back(id);
    }
    for (int id : cont) { if (pick.size() >= 2) break; if (!has(id)) pick.push_back(id); }
    if (!done.empty()) pick.push_back(done[0]);
    for (int id : done) { if (pick.size() >= 3) break; if (!has(id)) pick.push_back(id); }
    for (int id : cont) { if (pick.size() >= 3) break; if (!has(id)) pick.push_back(id); }
    for (int i = 0; i < 3; i++) out[i] = i < (int)pick.size() ? pick[i] : i;
}

static void layoutBase() {
    const float W = L.W, H = L.H;
    L.topH = 58.f;
    L.top = {0, 0, W, L.topH};
    L.scrollR = {0, L.topH, W, H - L.topH};
    const R& sr = L.scrollR;
    setW(W_BACK, {18.f, 8.f, 44.f, 44.f}, true);
    setW(W_GEAR, {W - 18.f - 44.f, 8.f, 44.f, 44.f}, true);

    const float mg = W >= 440.f ? 22.f : 14.f, gap = 13.f;
    float inner = std::min(W - 2 * mg, 560.f), cx0 = (W - inner) / 2;
    float sp = A.mainSc.snapped();
    float y = L.topH + 8.f - sp;

    // 1. Hero banner card: avatar with XP ring, eyebrow + big name + pencil, rank/level/badge pills
    const bool narrowHero = inner < 390.f;
    const float heroH = (narrowHero && A.editing) ? 156.f : 112.f;
    L.heroCard = {cx0, y, inner, heroH};
    L.avCx = cx0 + (narrowHero ? 50.f : 56.f);
    L.avCy = y + 56.f;
    setWC(W_AVATAR, {L.avCx - 38.f, L.avCy - 38.f, 76.f, 76.f}, true, sr);

    float rx0 = cx0 + (narrowHero ? 98.f : 112.f), right = cx0 + inner - 16.f;
    const char* editLbl = narrowHero ? "Edit" : "Edit Profile";
    float epw = tw(F_SANS_B, 12.5f, editLbl) + (narrowHero ? 40.f : 54.f);
    L.editChip = {right - epw, y + 39.f, epw, 34.f};
    if (narrowHero && A.editing) {
        L.nameSave = {right - 80.f, y + 104.f, 80.f, 38.f};
        L.nameField = {cx0 + 16.f, y + 104.f, std::max(100.f, (right - 80.f - 10.f) - (cx0 + 16.f)), 38.f};
    } else {
        L.nameSave = {right - 82.f, y + 40.f, 82.f, 36.f};
        L.nameField = {rx0, y + 40.f, std::max(80.f, (right - 82.f - 10.f) - rx0), 36.f};
    }
    float nameSz = narrowHero ? 22.f : 26.f;
    float nameMax = std::max(44.f, right - rx0 - 38.f);
    L.nameShown = ellipsize(F_SANS_B, nameSz, A.userName.empty() ? "Maestro" : A.userName, nameMax);
    L.nameDrawW = tw(F_SANS_B, nameSz, L.nameShown);
    setWC(W_EDITNAME, R{rx0 + L.nameDrawW + 4.f, y + 48.f - 20.f, 40.f, 40.f}, !A.editing, sr);
    setWC(W_NAMEFIELD, L.nameField, A.editing, sr);
    setWC(W_SAVE, R{L.nameSave.x - 2.f, L.nameSave.y - 4.f, L.nameSave.w + 4.f, 44.f}, A.editing, sr);
    y += heroH + gap;

    // 2. Level & XP card
    L.levelCard = {cx0, y, inner, 64.f};
    y += 64.f + gap;

    // 3. Three tinted stat cards with icon badges
    float statGap = narrowHero ? 8.f : 11.f;
    float sw = (inner - 2.f * statGap) / 3.f;
    for (int i = 0; i < 3; i++) {
        L.stat[i] = {cx0 + i * (sw + statGap), y, sw, 92.f};
        setWC(W_STAT0 + i, L.stat[i], true, sr);
    }
    y += 92.f + gap;

    // 4. This Week activity chart
    L.actCard = {cx0, y, inner, 114.f};
    y += 114.f + gap;

    // 5. Badges: 3 spotlight tiles + View All pill
    L.achCard = {cx0, y, inner, 150.f};
    float vaw = tw(F_SANS_B, 11.5f, "View All") + 38.f;
    L.badgesAllBtn = {L.achCard.right() - 14.f - vaw, y + 8.f, vaw, 32.f};
    setWC(W_BADGES_ALL, {L.badgesAllBtn.x - 2.f, L.badgesAllBtn.y - 4.f, L.badgesAllBtn.w + 4.f, 40.f}, true, sr);
    const auto& allB = evaluateBadgesCached();
    pickTrio(allB, L.achBadgeIdx);
    float tileGap = narrowHero ? 8.f : 10.f;
    float tileW = (inner - 24.f - 2.f * tileGap) / 3.f;
    for (int i = 0; i < 3; i++) {
        L.ach[i] = {cx0 + 12.f + i * (tileW + tileGap), y + 48.f, tileW, 88.f};
        setWC(W_ACH0 + i, L.ach[i], true, sr);
    }
    y += 150.f + gap;

    // 6. Navigation hub card (Messages, Send feedback, Privacy policy, Official website)
    L.supCard = {cx0, y, inner, 224.f};
    const int sup[4] = {W_MSG, W_FB, W_PRIV, W_WEB};
    for (int i = 0; i < 4; i++) setWC(sup[i], R{cx0, y + 4.f + i * 54.f, inner, 54.f}, true, sr);
    y += 224.f;

    L.contentH = (y + sp) + 22.f - L.topH;
    L.scrollMax = std::max(0.f, L.contentH - sr.h);
    if (L.scrollMax < 1.f) { L.scrollMax = 0.f; A.mainSc.pos = 0.f; A.mainSc.target = 0.f; }
}

static void doLayout(float W, float H) {
    L.W = W; L.H = H; L.tablet = W >= 700.f;
    for (int i = 0; i < W_COUNT; i++) { L.on[i] = false; L.clipOn[i] = false; }
    layoutBase();
}

// ============================================================================
// 7. DRAWING HELPERS + PAGE RENDERERS
// ============================================================================

// ---- nested clip rects (SDL only has one; this keeps a stack so inner widgets restore the outer clip) ----
static std::vector<SDL_Rect> gClips;
static void applyClip() { if (gClips.empty()) SDL_SetRenderClipRect(G.ren, nullptr); else SDL_SetRenderClipRect(G.ren, &gClips.back()); }
static void pushClipDp(const R& r) {
    SDL_Rect rc;
    rc.x = (int)std::floor(PX(r.x)); rc.y = (int)std::floor(PY(r.y));
    rc.w = std::max(0, (int)std::ceil(r.w * G.sc)); rc.h = std::max(0, (int)std::ceil(r.h * G.sc));
    if (!gClips.empty()) { SDL_Rect o; if (!SDL_GetRectIntersection(&rc, &gClips.back(), &o)) o = SDL_Rect{0, 0, 0, 0}; rc = o; }
    gClips.push_back(rc); applyClip();
}
static void popClip() { if (!gClips.empty()) gClips.pop_back(); applyClip(); }

// ---- card shapes: baked once into a texture, then blitted (shadow + fill + border = 1 draw) ----------------
// Direct path = the original vector geometry; it is also what gets baked. Sprites are baked lazily, only once a
// size has been stable for two frames, so animating heights never thrash the cache.
static void drawCardDirect(const R& r, float rad, int kind, const Col* tint) {
    Pal pal = palette(A.modeT);
    const Col baseTop = (A.mode != 0)
        ? (kind == 1 ? rgba(0x30, 0x11, 0x1D, 0.88f) : rgba(0x22, 0x0D, 0x16, 0.80f))
        : (kind == 1 ? rgba(0x0E, 0x2A, 0x22, 0.88f) : rgba(0x0A, 0x1E, 0x19, 0.78f));
    const Col baseBot = (A.mode != 0)
        ? (kind == 1 ? rgba(0x16, 0x07, 0x0E, 0.92f) : rgba(0x11, 0x06, 0x0B, 0.88f))
        : (kind == 1 ? rgba(0x06, 0x14, 0x10, 0.92f) : rgba(0x05, 0x10, 0x0D, 0.88f));
    fillRR(r, rad, linearG(r.x, r.y, r.x, r.bottom(), {{0.f, baseTop}, {1.f, baseBot}}));
    if (tint) {
        fillRR(r, rad, linearG(r.x, r.y, r.x, r.y + r.h * 0.75f,
                               {{0.f, withA(*tint, kind == 1 ? 0.14f : 0.09f)}, {1.f, withA(*tint, 0.0f)}}));
    }
    const float hlW = std::max(0.f, r.w - rad * 1.4f);
    if (hlW > 12.f) {
        Col hlCol = tint ? mixc(C_WHITE, *tint, 0.45f) : pal.accent;
        fillRR(r.x + rad * 0.7f, r.y + 0.9f, hlW, 1.2f, 0.6f,
               linearG(r.x + rad * 0.7f, 0.f, r.right() - rad * 0.7f, 0.f,
                       {{0.f, withA(hlCol, 0.0f)}, {0.5f, withA(hlCol, kind == 1 ? 0.36f : 0.22f)}, {1.f, withA(hlCol, 0.0f)}}));
    }
    Col rimTop = tint ? withA(*tint, kind == 1 ? 0.36f : 0.24f) : rgba(255, 255, 255, kind == 1 ? 0.18f : 0.13f);
    Col rimBot = rgba(255, 255, 255, 0.055f);
    strokeRR(r, rad, kind == 1 ? 1.15f : 1.0f,
             linearG(r.x, r.y, r.x, r.bottom(), {{0.f, rimTop}, {1.f, rimBot}}));
}
struct Sprite {
    SDL_Texture* tex = nullptr;
    int w = 0, h = 0, mg = 0;
    uint64_t used = 0, first = 0;
    bool seen = false;
    std::list<std::string>::iterator lruIt;
};
static std::unordered_map<std::string, Sprite> gSprites;
static std::list<std::string> gSpriteLru;
static constexpr size_t kMaxSprites = 64;
static void evictOldestSprite() {
    if (gSpriteLru.empty()) return;
    auto it = gSprites.find(gSpriteLru.front());
    if (it != gSprites.end()) {
        if (it->second.tex) SDL_DestroyTexture(it->second.tex);
        gSprites.erase(it);
    }
    gSpriteLru.pop_front();
}
static void trimSprites(size_t maxEntries) {
    while (gSprites.size() > maxEntries && !gSpriteLru.empty()) evictOldestSprite();
}
static void flushSprites(bool all) {
    if (all) {
        for (auto& kv : gSprites) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
        gSprites.clear();
        gSpriteLru.clear();
        return;
    }
    while (!gSpriteLru.empty()) {
        auto it = gSprites.find(gSpriteLru.front());
        if (it == gSprites.end()) { gSpriteLru.pop_front(); continue; }
        if (it->second.used + 240 >= gFrame) break;
        evictOldestSprite();
    }
}
static Sprite* getSprite(const R& base, float rad, int kind, const Col* tint) {
    if (A.modeT > 0.004f && A.modeT < 0.996f) return nullptr;
    int wp = (int)std::lround(base.w * G.sc), hp = (int)std::lround(base.h * G.sc);
    if (wp < 8 || hp < 8 || !G.ren) return nullptr;
    uint32_t th = tint ? (((uint32_t)(sat(tint->r) * 255.f) << 16) |
                          ((uint32_t)(sat(tint->g) * 255.f) << 8) |
                          (uint32_t)(sat(tint->b) * 255.f))
                       : 0x1000000u;
    char key[80];
    std::snprintf(key, sizeof key, "%d:%d:%d:%d:%d:%u:%d", wp, hp, (int)std::lround(rad * G.sc),
                  (int)std::lround(G.sc * 100), kind, th, A.mode);
    std::string kstr(key);
    auto it = gSprites.find(kstr);
    if (it == gSprites.end()) {
        while (gSprites.size() >= kMaxSprites && !gSpriteLru.empty()) evictOldestSprite();
        Sprite ns;
        ns.used = gFrame;
        ns.seen = true;
        ns.first = gFrame;
        ns.lruIt = gSpriteLru.insert(gSpriteLru.end(), kstr);
        gSprites.emplace(std::move(kstr), ns);
        return nullptr;
    }
    Sprite& s = it->second;
    s.used = gFrame;
    gSpriteLru.splice(gSpriteLru.end(), gSpriteLru, s.lruIt);
    if (s.tex) return &s;
    if (!s.seen) { s.seen = true; s.first = gFrame; return nullptr; }
    if (gFrame <= s.first) return nullptr;                    // wait for a second frame at the same size
    static uint64_t bakeFrame = 0; static int bakes = 0;      // at most 2 bakes per frame -> never a hitch
    if (bakeFrame != gFrame) { bakeFrame = gFrame; bakes = 0; }
    if (bakes >= 2) return nullptr;
    bakes++;
    int mg = (int)std::ceil(4.f * G.sc);
    s.w = wp + 2 * mg; s.h = hp + 2 * mg; s.mg = mg;
    s.tex = SDL_CreateTexture(G.ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, s.w, s.h);
    if (!s.tex) {
        gSpriteLru.erase(s.lruIt);
        gSprites.erase(it);
        return nullptr;
    }
    SDL_SetTextureBlendMode(s.tex, SDL_BLENDMODE_BLEND_PREMULTIPLIED);   // target holds premultiplied colour
    SDL_SetTextureScaleMode(s.tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture* prev = SDL_GetRenderTarget(G.ren);
    SDL_SetRenderTarget(G.ren, s.tex);
    SDL_SetRenderDrawColor(G.ren, 0, 0, 0, 0);
    SDL_RenderClear(G.ren);
    float stx = G.tx, sty = G.ty, sal = G.alpha; bool ssn = G.snap;
    G.tx = 0; G.ty = 0; G.alpha = 1; G.snap = true;
    SDL_SetRenderClipRect(G.ren, nullptr);
    drawCardDirect(R{mg / G.sc, mg / G.sc, base.w, base.h}, rad, kind, tint);
    G.tx = stx; G.ty = sty; G.alpha = sal; G.snap = ssn;
    SDL_SetRenderTarget(G.ren, prev);
    applyClip();
    return &s;
}
// base = the card's resting rect (cache key), at = where/how big it is drawn this frame (press scale, hover lift, entrance)
static void cardShape(const R& base, const R& at, float rad, int kind = 0, const Col* tint = nullptr) {
    if (Sprite* s = getSprite(base, rad, kind, tint)) {
        float k = at.w / std::max(1.f, base.w), mg = s->mg * k;
        SDL_FRect d{PX(at.x) - mg, PY(at.y) - mg, at.w * G.sc + 2 * mg, at.h * G.sc + 2 * mg};
        Uint8 a = (Uint8)(sat(G.alpha) * 255 + .5f);
        SDL_SetTextureAlphaMod(s->tex, a);
        SDL_SetTextureColorMod(s->tex, a, a, a);                 // premultiplied: fade rgb together with alpha
        SDL_SetTextureScaleMode(s->tex, (G.snap && std::fabs(k - 1.f) < 0.002f) ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
        SDL_RenderTexture(G.ren, s->tex, nullptr, &d);
    } else drawCardDirect(at, rad, kind, tint);
}
static bool vis(const R& r) { return r.bottom() > L.topH - 60 && r.y < L.H + 60; }      // skip off-screen cards entirely

// ---- background: baked once per size (practice + maestro), then one opaque blit (+ one cross-fade blit) ------
struct BgCache { SDL_Texture* tex[2] = {nullptr, nullptr}; int w = 0, h = 0; bool bakeFailed = false; } gBgMid, gBgRight;
static void bakeBg(BgCache& bg, int which) {
    Pal p = palette((float)which);
    SDL_Texture* prev = SDL_GetRenderTarget(G.ren);
    SDL_SetRenderTarget(G.ren, bg.tex[which]);
    SDL_SetRenderClipRect(G.ren, nullptr);
    SDL_SetRenderDrawColor(G.ren, (Uint8)(p.g1.r * 255), (Uint8)(p.g1.g * 255), (Uint8)(p.g1.b * 255), 255);
    SDL_RenderClear(G.ren);
    const float Wp = (float)bg.w, Hp = (float)bg.h, base = std::max(Wp, Hp);
    SDL_Vertex v[4] = {mkv(0, 0, mixc(p.g0, p.g1, 0.30f)), mkv(Wp, 0, mixc(p.g0, p.g1, 0.72f)), mkv(Wp, Hp, p.g1), mkv(0, Hp, mixc(p.g0, p.g1, 0.80f))};
    int ids[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(G.ren, nullptr, v, 4, ids, 6);
    radialPx(0.f, 0.f, base * 0.55f, p.accent, 0.09f, 1.7f);
    radialPx(Wp, Hp, base * 0.48f, p.accent, 0.07f, 1.7f);

    SDL_SetRenderTarget(G.ren, prev);
    applyClip();
}
static void drawBackground(BgCache& bg, const Pal& p, float widthDp, float heightDp, float scrollPos) {
    (void)p;
    G.alpha = 1; G.ty = 0; G.snap = true;
    if (bg.w != G.pxW || bg.h != G.pxH) {
        for (auto& t : bg.tex) if (t) { SDL_DestroyTexture(t); t = nullptr; }
        bg.w = G.pxW; bg.h = G.pxH;
        bg.bakeFailed = false;
    }
    if (!bg.tex[0] && !bg.bakeFailed && G.ren) {
        for (auto& t : bg.tex) if (t) { SDL_DestroyTexture(t); t = nullptr; }
        for (int i = 0; i < 2; i++) {
            bg.tex[i] = SDL_CreateTexture(G.ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, bg.w, bg.h);
            if (bg.tex[i]) bakeBg(bg, i);
            else { bg.bakeFailed = true; break; }
        }
        if (bg.bakeFailed) {
            for (auto& t : bg.tex) if (t) { SDL_DestroyTexture(t); t = nullptr; }
        }
    }
    float m = sat(A.modeT);
    if (bg.tex[0] && bg.tex[1]) {
        SDL_Texture* a = m > 0.997f ? bg.tex[1] : bg.tex[0];
        SDL_SetTextureBlendMode(a, SDL_BLENDMODE_NONE); SDL_SetTextureAlphaMod(a, 255); SDL_SetTextureColorMod(a, 255, 255, 255);
        SDL_RenderTexture(G.ren, a, nullptr, nullptr);
        if (m > 0.003f && m < 0.997f) {
            SDL_SetTextureBlendMode(bg.tex[1], SDL_BLENDMODE_BLEND);
            SDL_SetTextureAlphaMod(bg.tex[1], (Uint8)(m * 255 + .5f));
            SDL_RenderTexture(G.ren, bg.tex[1], nullptr, nullptr);
        }
    } else {                                      // render targets unavailable -> plain gradient
        Pal q = palette(m);
        SDL_SetRenderDrawColor(G.ren, (Uint8)(q.g1.r * 255), (Uint8)(q.g1.g * 255), (Uint8)(q.g1.b * 255), 255);
        SDL_RenderClear(G.ren);
    }
    return;   // minimal look: no floating dust
    float t = A.time;                             // bokeh dust with slow scroll parallax
    for (const Particle& q : A.parts) {
        float y01 = std::fmod(q.fy - t * 0.006f * q.spd + 4.f, 1.f);
        float x = q.fx * widthDp + std::sin(t * 0.3f * q.spd + q.ph) * 12.f;
        float y = y01 * heightDp - scrollPos * 0.12f * q.depth;
        float a = (0.05f + 0.05f * std::sin(t * 0.9f * q.spd + q.ph)) * (0.6f + 0.4f * q.depth);
        fillCircle(x, y, q.r, withA(C_WHITE, a));
    }
}
static float ent(float delay, float dur = 0.7f) { return easeOutQuint((A.time - delay) / dur); }
static bool beginEnt(float delay, float rise = 26.f) {      // fade + rise; text un-snaps while moving for sub-pixel smoothness
    float e = ent(delay);
    G.alpha = e; G.ty = (1.f - e) * rise; G.snap = e >= 0.999f;
    return e > 0.002f;
}
static void endEnt() { G.alpha = 1; G.ty = 0; G.snap = true; }
static void hline(float x0, float x1, float y, float t, Col c) { lineDp(x0, y, x1, y, t, c); }



// ---- background -------------------------------------------------------------


// ---- top / bottom bars --------------------------------------------------------


// ---- text input rendering --------------------------------------------------------
static float caretAlpha(const Field& f) { return sat((std::cos(f.blink * TAU_F / 1.1f) + 0.55f) * 1.6f); }
static void drawFieldSingle(Field& f, int kind, float size, const R& in, bool focused, Col col, const char* placeholder, Col phCol) {
    float cy = in.cy();
    pushClipDp(in);
    float caretX = twRaw(kind, size, f.s.substr(0, f.caret));
    float vis = in.w - 3.f;
    float tgt = f.hscroll;
    if (caretX - tgt > vis) tgt = caretX - vis;
    if (caretX - tgt < 0) tgt = caretX;
    if (twRaw(kind, size, f.s) < vis) tgt = 0;
    f.hscroll = expSmooth(f.hscroll, tgt, 30.f, A.dt);
    if (f.s.empty()) text(F_SANS, size, placeholder, in.x, cy, phCol);
    else text(kind, size, f.s, in.x - std::round(f.hscroll * G.sc) / G.sc, cy, col);
    if (focused) {
        float cx = in.x + caretX - f.hscroll;
        fillRR(cx - 0.8f, cy - size * 0.62f, 1.6f, size * 1.24f, 0.8f, solid(withA(col, caretAlpha(f))));
    }
    popClip();
}
static void drawFieldMulti(Field& f, int kind, float size, float lh, const R& in, bool focused, Col col, const char* placeholder, Col phCol) {
    auto& sp = f.lines(kind, size, in.w);
    const int li = focused ? lineOfCaret(sp, f.caret) : 0;
    const float totalH = sp.size() * lh;
    if (focused) {
        float cyTop = li * lh;
        if (cyTop - f.vscroll < 0.f) f.vscroll = cyTop;
        else if (cyTop + lh - f.vscroll > in.h) f.vscroll = cyTop + lh - in.h;
    }
    f.vscroll = clampf(f.vscroll, 0.f, std::max(0.f, totalH - in.h));
    pushClipDp(in);
    if (f.s.empty()) text(F_SANS, size, placeholder, in.x, in.y + lh / 2, phCol);
    for (size_t i = 0; i < sp.size(); i++) {
        float ly = in.y + i * lh - f.vscroll;
        if (ly + lh < in.y || ly > in.bottom()) continue;
        int e = sp[i].e; if (e > sp[i].s && f.s[e - 1] == '\n') e--;
        if (e > sp[i].s) text(kind, size, f.s.substr(sp[i].s, e - sp[i].s), in.x, ly + lh / 2, col);
    }
    if (focused) {
        float cx = in.x + twRaw(kind, size, f.s.substr(sp[li].s, f.caret - sp[li].s));
        float cy = in.y + li * lh - f.vscroll + lh / 2;
        fillRR(cx - 0.8f, cy - size * 0.66f, 1.6f, size * 1.32f, 0.8f, solid(withA(col, caretAlpha(f))));
    }
    popClip();
}

// (Name editing is now unified inside drawHeroBlock)

// ---- messages card --------------------------------------------------------------------


// ============================================================================
// 7a. COUNTRY FLAGS  (vector, drawn from compact specs - no emoji / images)
//     Spec = ops separated by '|', args by ','. Coordinates are percent of the flag box.
//       H:c,c@weight,...  V:...   stripes        R:x,y,w,h,c   rectangle     C:x,y,r,c   disc (r % of height)
//       O:x,y,r,t,c  ring           S:x,y,r,c  star         T:x0,y0,x1,y1,x2,y2,c  triangle
//       P:x,y,x,y,...,c  polygon    L:x0,y0,x1,y1,t,c  line A:x,y,r,a0,a1,c  pie slice (degrees)
//     Colours: 6-digit hex, or w / k for white / black.
// ============================================================================
// ---- country flags: compact vector specs (percent coordinates, 3:2) --------------------------------
static const struct { const char* iso; const char* spec; } kFlagSpecs[] = {
    {"AF", "V:k,CE1126,007A36|C:50,50,13,w|C:50,50,8,CE1126"},
    {"AL", "R:0,0,100,100,E41E20|P:50,18,60,32,72,28,64,44,78,56,60,58,50,82,40,58,22,56,36,44,28,28,40,32,k"},
    {"DZ", "V:006233,w|C:52,50,26,D21034|C:58,50,22,w|S:60,50,11,D21034"},
    {"AD", "V:10069F,FEDF00,D50032|R:44,36,12,28,C7B37F"},
    {"AO", "H:CC092F,k|C:50,50,15,FFCB00|S:50,50,9,CC092F"},
    {"AR", "H:74ACDF,w,74ACDF|C:50,50,9,F6B40E"},
    {"AM", "H:D90012,0033A0,F2A800"},
    {"AU", "R:0,0,100,100,012169|R:0,0,50,50,012169|L:0,0,50,50,17.0,w|L:50,0,0,50,17.0,w|L:0,0,50,50,7.0,C8102E|L:50,0,0,50,7.0,C8102E|R:20.0,0,10.0,50,w|R:0,20.0,50,10.0,w|R:22.0,0,6.0,50,C8102E|R:0,22.0,50,6.0,C8102E|S:25,75,10,w|S:75,15,5,w|S:88,40,5,w|S:75,82,5,w|S:62,46,5,w|S:78,50,3,w"},
    {"AT", "H:ED2939,w,ED2939"},
    {"AZ", "H:00B5E2,EF3340,509E2F|C:46,50,13,w|C:50,50,11,EF3340|S:58,50,6,w"},
    {"BS", "H:00ABC9,FFC72C,00ABC9|T:0,0,42,50,0,100,k"},
    {"BH", "R:0,0,100,100,CE1126|R:0,0,30,100,w|T:30,0.0,44,10.0,30,20.0,w|T:30,20.0,44,30.0,30,40.0,w|T:30,40.0,44,50.0,30,60.0,w|T:30,60.0,44,70.0,30,80.0,w|T:30,80.0,44,90.0,30,100.0,w"},
    {"BD", "R:0,0,100,100,006A4E|C:45,50,22,F42A41"},
    {"BB", "V:00267F,FFC726,00267F|R:48,22,4,56,k|R:40,22,20,5,k"},
    {"BY", "H:C8313E@2,4AA657@1|R:0,0,13,100,w|R:3,0,3,100,C8313E|R:7,0,2,100,C8313E"},
    {"BE", "V:k,FAE042,ED2939"},
    {"BZ", "R:0,0,100,100,003F87|R:0,0,100,12,CE1126|R:0,88,100,12,CE1126|C:50,50,28,w|C:50,50,23,2E8B57"},
    {"BJ", "R:0,0,100,100,008751|R:40,0,60,50,FCD116|R:40,50,60,50,E8112D"},
    {"BT", "T:0,0,100,0,0,100,FFD520|T:100,0,100,100,0,100,FF4E12|C:50,50,11,w"},
    {"BO", "H:D52B1E,F9E300,007934"},
    {"BA", "R:0,0,100,100,002F6C|T:30,0,82,0,82,100,FECB00|S:27.0,4.0,5,w|S:36.0,22.0,5,w|S:45.0,40.0,5,w|S:54.0,58.0,5,w|S:63.0,76.0,5,w|S:72.0,94.0,5,w"},
    {"BW", "R:0,0,100,100,75AADB|R:0,34,100,32,w|R:0,38,100,24,k"},
    {"BR", "R:0,0,100,100,009C3B|P:50,12,92,50,50,88,8,50,FFDF00|C:50,50,22,002776|L:30,50,70,44,5,w"},
    {"BN", "R:0,0,100,100,F7E017|L:0,16,100,58,16,w|L:0,34,100,76,12,k|C:50,50,13,CF1126"},
    {"BG", "H:w,00966E,D62612"},
    {"BF", "H:EF2B2D,009E49|S:50,50,20,FCD116"},
    {"BI", "R:0,0,100,100,w|T:0,0,100,0,50,50,CE1126|T:0,100,100,100,50,50,CE1126|T:0,0,0,100,50,50,1EB53A|T:100,0,100,100,50,50,1EB53A|L:0,0,100,100,12,w|L:100,0,0,100,12,w|C:50,50,22,w|S:50,50,7,CE1126"},
    {"KH", "H:032EA1@1,E00025@2,032EA1@1|R:36,40,28,22,w|R:44,32,12,10,w"},
    {"CM", "V:007A5E,CE1126,FCD116|S:50,50,14,FCD116"},
    {"CA", "V:D52B1E@1,w@2,D52B1E@1|P:50,16,57,34,64,30,61,46,74,40,70,52,78,58,60,63,62,76,52,70,52,86,48,86,48,70,38,76,40,63,22,58,30,52,26,40,39,46,36,30,43,34,D52B1E"},
    {"CV", "R:0,0,100,100,003893|R:0,52,100,26,w|R:0,58,100,14,CF2027|O:38,58,18,3,F7D116"},
    {"CF", "H:003082,w,289728,FFCE00|R:42,0,16,100,D21034|S:12,13,9,FFCE00"},
    {"TD", "V:002664,FECB00,C60C30"},
    {"CL", "R:0,0,100,50,w|R:0,50,100,50,D52B1E|R:0,0,33,50,0039A6|S:16.5,25,10,w"},
    {"CN", "R:0,0,100,100,DE2910|S:17,28,17,FFDE00|S:34,12,4,FFDE00|S:40,22,4,FFDE00|S:40,36,4,FFDE00|S:34,46,4,FFDE00"},
    {"CO", "H:FCD116@2,003893@1,CE1126@1"},
    {"KM", "H:FFC61E,w,CE1126,3A75C4|T:0,0,50,50,0,100,3D8E33|C:14,50,13,w|C:18,50,11,3D8E33"},
    {"CD", "R:0,0,100,100,007FFF|L:0,100,100,0,26,F7D618|L:0,100,100,0,18,CE1021|S:14,16,13,F7D618"},
    {"CG", "R:0,0,100,100,FBDE4A|T:0,0,66,0,0,100,009543|T:100,0,100,100,34,100,DC241F"},
    {"CR", "H:002B7F@1,w@1,CE1126@2,w@1,002B7F@1"},
    {"HR", "H:FF0000,w,171796|R:42,32,16,36,FF0000|R:42,32,8,12,w|R:50,44,8,12,w|R:42,56,8,12,w"},
    {"CU", "H:002A8F,w,002A8F,w,002A8F|T:0,0,45,50,0,100,CF142B|S:15,50,13,w"},
    {"CY", "R:0,0,100,100,w|P:30,50,40,38,55,36,70,42,68,54,52,60,38,58,D57800|L:36,76,64,76,3,4E5B31"},
    {"CZ", "H:w,D7141A|T:0,0,50,50,0,100,11457E"},
    {"DK", "R:0,0,100,100,C8102E|R:28,0,12,100,w|R:0,42,100,16,w"},
    {"DJ", "H:6AB2E7,12AD2B|T:0,0,46,50,0,100,w|S:14,50,11,D7141A"},
    {"DO", "R:0,0,50,50,002D62|R:50,0,50,50,CE1126|R:0,50,50,50,CE1126|R:50,50,50,50,002D62|R:44,0,12,100,w|R:0,42,100,16,w"},
    {"EC", "H:FFDD00@2,034EA2@1,ED1C24@1"},
    {"EG", "H:CE1126,w,k|C:50,50,9,C09300"},
    {"SV", "H:0F47AF,w,0F47AF|C:50,50,11,CBAA4C|C:50,50,7,3A8E3A"},
    {"GQ", "H:3E9A00,w,E32118|T:0,0,26,50,0,100,0073CE"},
    {"ER", "R:0,0,100,50,12AD2B|R:0,50,100,50,4189DD|T:0,0,100,50,0,100,EA0437|C:20,50,9,FFC726"},
    {"EE", "H:0072CE,k,w"},
    {"SZ", "H:3E5EB9@3,FFD900@1,B10C0C@6,FFD900@1,3E5EB9@3|R:30,40,40,20,w|R:30,40,20,20,k"},
    {"ET", "H:078930,FCDD09,DA121A|C:50,50,20,0F47AF|S:50,50,14,FCDD09"},
    {"FJ", "R:0,0,100,100,68BFE5|R:0,0,50,50,012169|L:0,0,50,50,17.0,w|L:50,0,0,50,17.0,w|L:0,0,50,50,7.0,C8102E|L:50,0,0,50,7.0,C8102E|R:20.0,0,10.0,50,w|R:0,20.0,50,10.0,w|R:22.0,0,6.0,50,C8102E|R:0,22.0,50,6.0,C8102E|R:60,22,28,40,w|R:60,22,14,40,CE1126"},
    {"FI", "R:0,0,100,100,w|R:26,0,18,100,003580|R:0,40,100,20,003580"},
    {"FR", "V:0055A4,w,EF4135"},
    {"GA", "H:009E60,FCD116,3A75C4"},
    {"GM", "H:CE1126@6,w@1,0C1C8C@4,w@1,3A7728@6"},
    {"GE", "R:0,0,100,100,w|R:44,0,12,100,FF0000|R:0,40,100,20,FF0000|R:19,11,6,18,FF0000|R:13,17,18,6,FF0000|R:75,11,6,18,FF0000|R:69,17,18,6,FF0000|R:19,71,6,18,FF0000|R:13,77,18,6,FF0000|R:75,71,6,18,FF0000|R:69,77,18,6,FF0000"},
    {"DE", "H:k,DD0000,FFCE00"},
    {"GH", "H:CE1126,FCD116,006B3F|S:50,50,17,k"},
    {"GR", "H:0D5EAF,w,0D5EAF,w,0D5EAF,w,0D5EAF,w,0D5EAF|R:0,0,37,55.5,0D5EAF|R:14.5,0,8,55.5,w|R:0,23.5,37,8.5,w"},
    {"GT", "V:4997D0,w,4997D0|C:50,50,11,6FA962|C:50,50,6,w"},
    {"GN", "V:CE1126,FCD116,009460"},
    {"GY", "R:0,0,100,100,009E49|T:0,0,100,50,0,100,w|T:0,6,92,50,0,94,FCD116|T:0,0,40,50,0,100,k|T:0,7,34,50,0,93,CE1126"},
    {"HT", "H:00209F,D21034|R:35,38,30,24,w|C:50,50,6,3A8E3A"},
    {"HN", "H:0073CF,w,0073CF|S:50,50,4,0073CF|S:38,50,4,0073CF|S:62,50,4,0073CF|S:44,43,3.5,0073CF|S:56,57,3.5,0073CF"},
    {"HK", "R:0,0,100,100,DE2910|S:50,50,26,w|C:50,50,7,DE2910"},
    {"HU", "H:CD2A3E,w,436F4D"},
    {"IS", "R:0,0,100,100,02529C|R:22,0,16,100,w|R:0,38,100,24,w|R:26,0,8,100,DC1E35|R:0,43,100,14,DC1E35"},
    {"IN", "H:FF9933,w,138808|O:50,50,11,2,000080|C:50,50,2,000080"},
    {"ID", "H:CE1126,w"},
    {"IR", "H:239F40,w,DA0000|O:50,50,9,2.5,DA0000"},
    {"IQ", "H:CE1126,w,k|R:36,45,28,10,007A3D"},
    {"IE", "V:169B62,w,FF883E"},
    {"IL", "R:0,0,100,100,w|R:0,8,100,14,0038B8|R:0,78,100,14,0038B8|L:50,28,67,66,3,0038B8|L:67,66,33,66,3,0038B8|L:33,66,50,28,3,0038B8|L:50,72,67,34,3,0038B8|L:67,34,33,34,3,0038B8|L:33,34,50,72,3,0038B8"},
    {"IT", "V:009246,w,CE2B37"},
    {"CI", "V:F77F00,w,009E60"},
    {"JM", "R:0,0,100,100,009B3A|T:0,0,100,0,50,50,k|T:0,100,100,100,50,50,k|L:0,0,100,100,14,FED100|L:100,0,0,100,14,FED100"},
    {"JP", "R:0,0,100,100,w|C:50,50,30,BC002D"},
    {"JO", "H:k,w,007A3D|T:0,0,46,50,0,100,CE1126|S:15,50,8,w"},
    {"KZ", "R:0,0,100,100,00AFCA|C:50,46,17,FEC50C|R:26,74,48,5,FEC50C"},
    {"KE", "H:k@3,w@.6,BB0000@3.4,w@.6,006600@3|C:50,50,16,BB0000|R:47,36,6,28,k"},
    {"KW", "H:007A3D,w,CE1126|P:0,0,26,33,26,67,0,100,k"},
    {"KG", "R:0,0,100,100,E8112D|C:50,50,24,FFEF00|C:50,50,16,E8112D"},
    {"LA", "H:CE1126@1,002868@2,CE1126@1|C:50,50,17,w"},
    {"LV", "H:9E3039@2,w@1,9E3039@2"},
    {"LB", "H:ED1C24@1,w@2,ED1C24@1|T:50,24,66,62,34,62,00A651|R:48,60,4,10,6B3F1D"},
    {"LS", "H:00209F,w,009543|T:50,32,60,64,40,64,k"},
    {"LR", "H:BF0A30,w,BF0A30,w,BF0A30,w,BF0A30,w,BF0A30,w,BF0A30|R:0,0,36,54.5,002868|S:18,27,14,w"},
    {"LY", "H:E70013@1,k@2,239E46@1|C:50,50,15,w|C:55,50,12.5,k|S:61,50,7,w"},
    {"LI", "H:002B7F,CE1126|C:22,26,9,FFD83D"},
    {"LT", "H:FDB913,006A44,C1272D"},
    {"LU", "H:ED2939,w,00A1DE"},
    {"MO", "R:0,0,100,100,00785E|C:50,56,12,w|C:50,56,7,00785E|L:28,80,72,80,3,w|S:50,18,6,FBD116|S:34,26,4,FBD116|S:66,26,4,FBD116"},
    {"MG", "R:0,0,34,100,w|R:34,0,66,50,FC3D32|R:34,50,66,50,007E3A"},
    {"MW", "H:k,CE1126,339E35|C:50,33,14,CE1126"},
    {"MY", "H:CC0001,w,CC0001,w,CC0001,w,CC0001,w,CC0001,w,CC0001,w,CC0001,w|R:0,0,50,50,010066|C:20,25,14,FFCC00|C:25,25,12,010066|S:36,25,11,FFCC00"},
    {"MV", "R:0,0,100,100,D21034|R:20,20,60,60,007E3A|C:50,50,17,w|C:56,50,15,007E3A"},
    {"ML", "V:14B53A,FCD116,CE1126"},
    {"MT", "V:w,CF142B|R:6,6,4,14,9A9A9A|R:2,10,12,4,9A9A9A"},
    {"MR", "R:0,0,100,100,00A95C|R:0,0,100,12,D01C1F|R:0,88,100,12,D01C1F|C:50,50,22,FFC400|C:50,42,20,00A95C|S:50,40,8,FFC400"},
    {"MU", "H:EA2839,1A206D,FFD500,00A551"},
    {"MX", "V:006847,w,CE1126|C:50,50,13,9C7A33|C:50,50,8,6FA962"},
    {"MD", "V:0046AE,FFD200,CC092F|C:50,50,10,A8742E"},
    {"MC", "H:CE1126,w"},
    {"MN", "V:C4272F,015197,C4272F|C:16,30,5,F9CF02|R:13,38,6,34,F9CF02"},
    {"ME", "R:0,0,100,100,C40308|R:0,0,100,5,D3AE3B|R:0,95,100,5,D3AE3B|R:0,0,3,100,D3AE3B|R:97,0,3,100,D3AE3B|C:50,50,15,D3AE3B"},
    {"MA", "R:0,0,100,100,C1272D|S:50,52,24,006233|S:50,52,13,C1272D"},
    {"MZ", "H:007168@3,w@.5,k@3,w@.5,FCE100@3|T:0,0,42,50,0,100,D21034|S:14,50,11,FCE100"},
    {"MM", "H:FECB00,34B233,EA2839|S:50,54,28,w"},
    {"NA", "R:0,0,100,100,003580|T:100,0,100,100,0,100,009543|L:0,100,100,0,30,w|L:0,100,100,0,20,D21034|C:20,20,10,FFCE00"},
    {"NP", "R:0,0,100,100,w|P:0,0,62,48,22,48,62,100,0,100,003893|P:4,8,48,46,10,46,48,92,4,92,DC143C|C:16,30,6,w|C:16,70,6,w"},
    {"NL", "H:AE1C28,w,21468B"},
    {"NZ", "R:0,0,100,100,00247D|R:0,0,50,50,012169|L:0,0,50,50,17.0,w|L:50,0,0,50,17.0,w|L:0,0,50,50,7.0,C8102E|L:50,0,0,50,7.0,C8102E|R:20.0,0,10.0,50,w|R:0,20.0,50,10.0,w|R:22.0,0,6.0,50,C8102E|R:0,22.0,50,6.0,C8102E|S:75,22,7,CC142B|S:88,50,6,CC142B|S:75,80,7,CC142B|S:62,50,6,CC142B"},
    {"NI", "H:0067C6,w,0067C6|C:50,50,10,6FA962|C:50,50,6,w"},
    {"NE", "H:E05206,w,0DB02B|C:50,50,13,E05206"},
    {"NG", "V:008751,w,008751"},
    {"KP", "H:024FA2@1,w@.2,ED1C27@3,w@.2,024FA2@1|C:35,50,17,w|S:35,50,14,ED1C27"},
    {"MK", "R:0,0,100,100,D20000|L:0,0,50,50,7,F8E92E|L:100,0,50,50,7,F8E92E|L:0,100,50,50,7,F8E92E|L:100,100,50,50,7,F8E92E|L:50,0,50,100,7,F8E92E|L:0,50,100,50,7,F8E92E|C:50,50,15,F8E92E|C:50,50,11,D20000"},
    {"NO", "R:0,0,100,100,BA0C2F|R:26,0,18,100,w|R:0,38,100,24,w|R:31,0,8,100,00205B|R:0,43,100,14,00205B"},
    {"OM", "R:0,0,100,34,w|R:0,34,100,33,DB161B|R:0,67,100,33,008000|R:0,0,30,100,DB161B|C:15,16,7,w"},
    {"PK", "R:0,0,100,100,01411C|R:0,0,25,100,w|C:62,50,26,w|C:68,44,22,01411C|S:73,36,9,w"},
    {"PS", "H:k,w,009736|T:0,0,42,50,0,100,E4312B"},
    {"PA", "R:0,0,50,50,w|R:50,0,50,50,D21034|R:0,50,50,50,005293|R:50,50,50,50,w|S:25,25,11,005293|S:75,75,11,D21034"},
    {"PG", "R:0,0,100,100,k|T:0,0,100,0,100,100,CE1126|C:70,34,12,FCD116|S:25,62,4,w|S:15,76,4,w|S:30,82,4,w|S:20,92,4,w|S:36,92,3,w"},
    {"PY", "H:D52B1E,w,0038A8|O:50,50,10,1.5,009B3A"},
    {"PE", "V:D91023,w,D91023"},
    {"PH", "H:0038A8,CE1126|T:0,0,45,50,0,100,w|C:14,50,7,FCD116|S:5,20,5,FCD116|S:5,80,5,FCD116|S:40,50,5,FCD116"},
    {"PL", "H:w,DC143C"},
    {"PT", "R:0,0,100,100,DA291C|R:0,0,40,100,046A38|C:40,50,15,FFE000|C:40,50,9,w|C:40,50,5,DA291C"},
    {"QA", "R:0,0,100,100,8A1538|R:0,0,30,100,w|T:30,0.0,43,5.6,30,11.1,w|T:30,11.1,43,16.7,30,22.2,w|T:30,22.2,43,27.8,30,33.3,w|T:30,33.3,43,38.9,30,44.4,w|T:30,44.4,43,50.0,30,55.6,w|T:30,55.6,43,61.1,30,66.7,w|T:30,66.7,43,72.2,30,77.8,w|T:30,77.8,43,83.3,30,88.9,w|T:30,88.9,43,94.4,30,100.0,w"},
    {"RO", "V:002B7F,FCD116,CE1126"},
    {"RU", "H:w,0039A6,D52B1E"},
    {"RW", "H:00A1DE@2,FAD201@1,20603D@1|C:80,24,11,FAD201"},
    {"SA", "R:0,0,100,100,006C35|R:22,32,56,10,w|R:26,62,48,4,w"},
    {"SN", "V:00853F,FDEF42,E31B23|S:50,50,18,00853F"},
    {"RS", "H:C6363C,0C4076,w|R:20,28,16,36,C6363C|R:23,32,10,16,EDB92E"},
    {"SC", "T:0,100,0,0,34,0,003F87|T:0,100,34,0,68,0,FCD856|T:0,100,68,0,100,0,D62828|T:0,100,100,0,100,50,w|T:0,100,100,50,100,100,007A3D"},
    {"SL", "H:1EB53A,w,0072C6"},
    {"SG", "H:EF3340,w|C:20,24,15,w|C:25,24,13,EF3340|S:32,12,3.5,w|S:40,20,3.5,w|S:37,32,3.5,w|S:28,32,3.5,w|S:25,19,3.5,w"},
    {"SK", "H:w,0B4EA2,EE1C25|R:18,26,18,40,EE1C25|R:25,32,4,20,w|R:20,38,14,4,w|T:18,64,27,52,36,64,0B4EA2"},
    {"SI", "H:w,005DA4,ED1C24|R:16,16,18,28,005DA4|T:16,34,25,24,34,34,w"},
    {"SO", "R:0,0,100,100,4189DD|S:50,52,26,w"},
    {"ZA", "H:DE3831@1,002395@1|L:0,0,36,50,36,w|L:0,100,36,50,36,w|L:36,50,100,50,36,w|L:0,0,36,50,26,007A4D|L:0,100,36,50,26,007A4D|L:36,50,100,50,26,007A4D|T:0,8,28,50,0,92,FFB612|T:0,16,20,50,0,84,k"},
    {"KR", "R:0,0,100,100,w|A:50,50,22,180,360,CD2E3A|A:50,50,22,0,180,0047A0|C:41,50,11,CD2E3A|C:59,50,11,0047A0|R:8,10,12,2.5,k|R:8,16,12,2.5,k|R:8,22,12,2.5,k|R:80,10,12,2.5,k|R:80,16,12,2.5,k|R:80,22,12,2.5,k|R:8,70,12,2.5,k|R:8,76,12,2.5,k|R:8,82,12,2.5,k|R:80,70,12,2.5,k|R:80,76,12,2.5,k|R:80,82,12,2.5,k"},
    {"SS", "H:k@3,w@.5,DA121A@3,w@.5,078930@3|T:0,0,40,50,0,100,0F47AF|S:14,50,11,FCDD09"},
    {"ES", "H:AA151B@1,F1BF00@2,AA151B@1|R:22,38,10,24,AA151B"},
    {"LK", "R:0,0,100,100,FFBE29|R:3,6,94,88,8D153A|R:6,10,14,80,00534E|R:20,10,14,80,EB7400|C:62,50,17,FFBE29"},
    {"SD", "H:D21034,w,k|T:0,0,42,50,0,100,007229"},
    {"SR", "H:377E3F@2,w@.5,B40A2D@4,w@.5,377E3F@2|S:50,50,19,ECC81D"},
    {"SE", "R:0,0,100,100,006AA7|R:26,0,13,100,FECC02|R:0,42,100,16,FECC02"},
    {"CH", "R:0,0,100,100,DA291C|R:44,18,12,64,w|R:30,40,40,20,w"},
    {"SY", "H:CE1126,w,k|S:34,50,9,007A3D|S:66,50,9,007A3D"},
    {"TW", "R:0,0,100,100,FE0000|R:0,0,50,50,000095|C:25,25,12,w|C:25,25,9,000095|C:25,25,7,w"},
    {"TJ", "H:CC0000@2,w@3,006600@2|C:50,50,8,F8C300"},
    {"TZ", "T:0,0,100,0,0,100,1EB53A|T:100,0,100,100,0,100,00A3DD|L:0,100,100,0,28,FCD116|L:0,100,100,0,20,k"},
    {"TH", "H:A51931@1,F4F5F8@1,2D2A4A@2,F4F5F8@1,A51931@1"},
    {"TG", "H:006A4E,FFCE00,006A4E,FFCE00,006A4E|R:0,0,40,60,D21034|S:20,30,11,w"},
    {"TT", "R:0,0,100,100,CE1126|L:0,0,100,100,30,w|L:0,0,100,100,22,k"},
    {"TN", "R:0,0,100,100,E70013|C:50,50,24,w|C:50,50,16,E70013|C:54,50,13,w|S:55,50,9,E70013"},
    {"TR", "R:0,0,100,100,E30A17|C:38,50,25,w|C:44,50,20,E30A17|S:58,50,10,w"},
    {"TM", "R:0,0,100,100,00843D|R:10,0,12,100,D22630|C:62,22,11,w|C:66,22,9,00843D"},
    {"UG", "H:k,FCDC04,D90000,k,FCDC04,D90000|C:50,50,16,w|C:50,50,9,k"},
    {"UA", "H:0057B7,FFD700"},
    {"AE", "H:00732F,w,k|R:0,0,26,100,FF0000"},
    {"GB", "R:0,0,100,100,012169|L:0,0,100,100,16,w|L:100,0,0,100,16,w|L:0,0,100,100,6,C8102E|L:100,0,0,100,6,C8102E|R:40,0,20,100,w|R:0,35,100,30,w|R:44,0,12,100,C8102E|R:0,40,100,20,C8102E"},
    {"US", "H:B22234,w,B22234,w,B22234,w,B22234,w,B22234,w,B22234,w,B22234|R:0,0,42,53.8,3C3B6E|S:6.0,8.0,2.4,w|S:13.4,8.0,2.4,w|S:20.8,8.0,2.4,w|S:28.2,8.0,2.4,w|S:35.6,8.0,2.4,w|S:6.0,17.2,2.4,w|S:13.4,17.2,2.4,w|S:20.8,17.2,2.4,w|S:28.2,17.2,2.4,w|S:35.6,17.2,2.4,w|S:6.0,26.4,2.4,w|S:13.4,26.4,2.4,w|S:20.8,26.4,2.4,w|S:28.2,26.4,2.4,w|S:35.6,26.4,2.4,w|S:6.0,35.6,2.4,w|S:13.4,35.6,2.4,w|S:20.8,35.6,2.4,w|S:28.2,35.6,2.4,w|S:35.6,35.6,2.4,w|S:6.0,44.8,2.4,w|S:13.4,44.8,2.4,w|S:20.8,44.8,2.4,w|S:28.2,44.8,2.4,w|S:35.6,44.8,2.4,w"},
    {"UY", "H:w,0038A8,w,0038A8,w,0038A8,w,0038A8,w|R:0,0,40,55.5,w|C:20,27,11,FCD116"},
    {"UZ", "H:0099B5@3,CE1126@.3,w@3,CE1126@.3,1EB53A@3|C:14,14,9,w|C:17,14,8,0099B5"},
    {"VU", "H:D21034,009543|T:0,0,45,50,0,100,k|L:0,12,42,50,6,FDCE12|L:0,88,42,50,6,FDCE12|L:42,50,100,50,6,FDCE12"},
    {"VE", "H:FFCC00,00247D,CF142B|S:25.6,65.1,3,w|S:30.1,57.3,3,w|S:37.0,51.5,3,w|S:45.5,48.4,3,w|S:54.5,48.4,3,w|S:63.0,51.5,3,w|S:69.9,57.3,3,w|S:74.4,65.1,3,w"},
    {"VN", "R:0,0,100,100,DA251D|S:50,52,28,FFFF00"},
    {"YE", "H:CE1126,w,k"},
    {"ZM", "R:0,0,100,100,198A00|R:70,50,10,50,DE2010|R:80,50,10,50,k|R:90,50,10,50,EF7D00|C:80,26,11,EF7D00"},
    {"ZW", "H:006400,FFD200,D40000,k,D40000,FFD200,006400|T:0,0,44,50,0,100,w|T:0,6,36,50,0,94,k|S:13,50,11,D40000"},
};

struct FlagOp { char t = 0; std::vector<float> v; std::vector<Col> cols; std::vector<float> wts; Col c; };
static Col flagCol(const std::string& s) {
    if (s == "w") return rgb(0xFFFFFF);
    if (s == "k") return rgb(0x000000);
    return rgb((uint32_t)std::strtoul(s.c_str(), nullptr, 16));
}
static std::vector<std::string> splitStr(const std::string& s, char d) {
    std::vector<std::string> o; std::string cur;
    for (char ch : s) { if (ch == d) { o.push_back(cur); cur.clear(); } else cur.push_back(ch); }
    o.push_back(cur);
    return o;
}
static const std::vector<FlagOp>* flagOps(const std::string& iso) {
    static std::unordered_map<std::string, std::vector<FlagOp>> cache;
    auto it = cache.find(iso);
    if (it != cache.end()) return it->second.empty() ? nullptr : &it->second;
    std::vector<FlagOp>& ops = cache[iso];
    for (const auto& e : kFlagSpecs) {
        if (iso != e.iso) continue;
        for (const std::string& part : splitStr(e.spec, '|')) {
            if (part.size() < 3 || part[1] != ':') continue;
            FlagOp op; op.t = part[0];
            std::vector<std::string> a = splitStr(part.substr(2), ',');
            if (op.t == 'H' || op.t == 'V') {
                for (auto& tok : a) {
                    size_t at = tok.find('@');
                    op.cols.push_back(flagCol(at == std::string::npos ? tok : tok.substr(0, at)));
                    op.wts.push_back(at == std::string::npos ? 1.f : (float)std::atof(tok.c_str() + at + 1));
                }
            } else {
                if (a.empty()) continue;
                op.c = flagCol(a.back());
                for (size_t i = 0; i + 1 < a.size(); i++) op.v.push_back((float)std::atof(a[i].c_str()));
            }
            ops.push_back(std::move(op));
        }
        break;
    }
    return ops.empty() ? nullptr : &ops;
}
static void fillRectDp(float x, float y, float w, float h, Col c) {
    if (w <= 0 || h <= 0) return;
    float X = PX(x), Y = PY(y), W = w * G.sc, H = h * G.sc;
    SDL_Vertex v[4] = {mkv(X, Y, c), mkv(X + W, Y, c), mkv(X + W, Y + H, c), mkv(X, Y + H, c)};
    static const int ids[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(G.ren, nullptr, v, 4, ids, 6);
}
// draws the flag of `iso` into box r (any aspect, designed for 3:2). Unknown codes get a neutral placeholder.
static void drawFlag(const R& r, const std::string& iso) {
    const std::vector<FlagOp>* ops = flagOps(iso);
    glowRR(r.x, r.y + 1.5f, r.w, r.h, 3.f, 4.f, rgba(0, 0, 0, 1), 0.16f);
    // Inset rectangular clip slightly so crisp 3dp rounded border covers corners without square bleed.
    pushClipDp(R{r.x + 0.9f, r.y + 0.9f, std::max(1.f, r.w - 1.8f), std::max(1.f, r.h - 1.8f)});
    if (!ops) fillRectDp(r.x, r.y, r.w, r.h, rgb(0xC9C4BA));
    else for (const FlagOp& op : *ops) {
        auto X = [&](float u) { return r.x + u * 0.01f * r.w; };
        auto Y = [&](float u) { return r.y + u * 0.01f * r.h; };
        const std::vector<float>& v = op.v;
        switch (op.t) {
        case 'H': case 'V': {
            float tot = 0; for (float w : op.wts) tot += w;
            if (tot <= 0.f) break;
            float acc = 0;
            for (size_t i = 0; i < op.cols.size(); i++) {
                float a = acc / tot, b = (acc + op.wts[i]) / tot; acc += op.wts[i];
                if (op.t == 'H') fillRectDp(r.x, r.y + a * r.h - 0.2f, r.w, (b - a) * r.h + 0.4f, op.cols[i]);
                else fillRectDp(r.x + a * r.w - 0.2f, r.y, (b - a) * r.w + 0.4f, r.h, op.cols[i]);
            }
            break;
        }
        case 'R': if (v.size() >= 4) fillRectDp(X(v[0]), Y(v[1]), v[2] * 0.01f * r.w, v[3] * 0.01f * r.h, op.c); break;
        case 'C': if (v.size() >= 3) fillCircle(X(v[0]), Y(v[1]), v[2] * 0.01f * r.h, op.c); break;
        case 'O': if (v.size() >= 4) circleStroke(X(v[0]), Y(v[1]), v[2] * 0.01f * r.h, v[3] * 0.01f * r.h, op.c); break;
        case 'S': if (v.size() >= 3) fillStar(X(v[0]), Y(v[1]), v[2] * 0.01f * r.h, op.c); break;
        case 'L': if (v.size() >= 5) lineDp(X(v[0]), Y(v[1]), X(v[2]), Y(v[3]), v[4] * 0.01f * r.h, op.c); break;
        case 'T': case 'P': {
            Pts pts;
            for (size_t i = 0; i + 1 < v.size(); i += 2) pts.push_back({X(v[i]), Y(v[i + 1])});
            if (pts.size() >= 3) fillPolyDp(pts, solid(op.c), 0.5f);
            break;
        }
        case 'A': if (v.size() >= 5) {
            Pts pts; float cx = X(v[0]), cy = Y(v[1]), rr = v[2] * 0.01f * r.h;
            pts.push_back({cx, cy});
            for (int i = 0; i <= 16; i++) { float a = (v[3] + (v[4] - v[3]) * i / 16.f) * PI_F / 180.f; pts.push_back({cx + std::cos(a) * rr, cy + std::sin(a) * rr}); }
            fillPolyDp(pts, solid(op.c), 0.4f);
        } break;
        }
    }
    // soft gloss + hairline so every flag reads as a small glass tile
    fillRectDp(r.x, r.y, r.w, r.h * 0.5f, rgba(255, 255, 255, 0.0f));
    {
        float X = PX(r.x), Y = PY(r.y), W = r.w * G.sc, H = r.h * G.sc * 0.55f;
        SDL_Vertex v[4] = {mkv(X, Y, rgba(255, 255, 255, 0.20f)), mkv(X + W, Y, rgba(255, 255, 255, 0.20f)), mkv(X + W, Y + H, rgba(255, 255, 255, 0.0f)), mkv(X, Y + H, rgba(255, 255, 255, 0.0f))};
        static const int ids[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(G.ren, nullptr, v, 4, ids, 6);
    }
    popClip();
    strokeRR(r, 3.f, 1.f, solid(rgba(0, 0, 0, 0.22f)));
}

// ---- scrollbar & dark glass toast ------------------------------------------------------------
static void scrollbarFor(const Scroller& s, const R& track, float contentH, float viewH) {
    if (contentH <= viewH + 1.f || s.act < 0.02f) return;
    float mx = contentH - viewH, th = std::max(28.f, track.h * viewH / contentH);
    float pos = clampf(s.pos / mx, -0.05f, 1.05f);
    float y = track.y + pos * (track.h - th);
    float a0 = G.alpha; G.alpha = a0 * sat(s.act);
    fillRR(track.right() - 3.f, y, 3.f, th, 1.5f, solid(rgba(255, 255, 255, .26f)));
    G.alpha = a0;
}

// ---- feedback body (redesigned dark-glass section cards, phone optional) ---------------------------
static void drawFormBody(const Pal& pal, float alpha) {
    const float a0 = G.alpha; G.alpha = a0 * alpha;
    const R& bd = L.body;
    pushClipDp(bd);
    const Col canvasLbl = rgba(255, 255, 255, 0.86f);
    const Col subMuted = rgba(194, 217, 207, 0.72f);

    // 1. Category & Rating Card
    cardShape(L.fbTypeCard, L.fbTypeCard, 16.f, 0, &pal.accent);
    textSp(F_SANS_B, 10.f, "WHAT'S THIS ABOUT?", L.fbTypeCard.x + 14.f, L.yCatLabel + 7.f, canvasLbl, 0.6f);
    for (int i = 0; i < 3; i++) {
        float t = A.chipT[i], h = A.rHv[RW_CAT0 + i], p = A.rPr[RW_CAT0 + i];
        R q = scaledR(L.chip[i], 1.f - 0.04f * p); q.y -= 1.f * h;
        Col catTint = (i == 0) ? rgb(0xFB7185) : (i == 1 ? rgb(0xFBBF24) : pal.accent);
        Col bg = mixc(rgba(5, 11, 20, 0.86f), withA(catTint, 0.22f), t);
        Col bc = mixc(mixc(rgba(255, 255, 255, 0.14f), rgba(255, 255, 255, 0.28f), h), withA(catTint, 0.85f), t);
        Col fg = mixc(MUTED, INK, t);
        if (t > 0.02f) glowRR(q, 13.f, 7.f, catTint, 0.22f * t);
        fillRR(q, 13.f, solid(bg));
        strokeRR(q, 13.f, t > 0.05f ? 1.4f : 1.0f, solid(bc));
        float icx = q.cx(), icy = q.y + 22.f;
        fillCircle(icx, icy, 13.f, withA(catTint, t > 0.05f ? 0.26f : 0.13f));
        if (i == 0) iconBug(icx, icy + 0.3f, 5.1f, 1.4f, t > 0.05f ? catTint : fg);
        else if (i == 1) iconBulb(icx, icy + 0.3f, 5.2f, 1.4f, t > 0.05f ? catTint : fg);
        else { if (t > 0.05f) fillStar(icx, icy, 6.0f, catTint); else strokeStar(icx, icy, 6.0f, 1.4f, fg); }
        text(F_SANS_B, 11.5f, kCatLabel[i], q.cx(), q.bottom() - 14.f, t > 0.05f ? INK : fg, 1);
    }

    hline(L.fbTypeCard.x + 14.f, L.fbTypeCard.right() - 14.f, L.yRateLabel - 10.f, 1.f, rgba(255, 255, 255, 0.09f));
    textSp(F_SANS_B, 10.f, "RATE YOUR EXPERIENCE", L.fbTypeCard.x + 14.f, L.yRateLabel + 7.f, canvasLbl, 0.6f);
    {
        std::string rBadge = A.rating ? (std::to_string(A.rating) + "/5 \xC2\xB7 " + kRating[A.rating]) : "Optional";
        Col rCol = A.rating ? GOLD_LT : MUTED;
        Col rBg = A.rating ? withA(GOLD, 0.16f) : rgba(255, 255, 255, 0.07f);
        float rw = tw(F_SANS_B, 10.f, rBadge) + 14.f;
        R rb{L.fbTypeCard.right() - 14.f - rw, L.yRateLabel - 1.f, rw, 18.f};
        fillRR(rb, 9.f, solid(rBg));
        strokeRR(rb, 9.f, 1.f, solid(A.rating ? withA(GOLD, 0.35f) : rgba(255, 255, 255, 0.12f)));
        text(F_SANS_B, 10.f, rBadge, rb.cx(), rb.cy(), rCol, 1);
    }
    {
        const R& b = L.ratingBox;
        fillRR(b, 13.f, solid(rgba(4, 9, 17, 0.72f)));
        strokeRR(b, 13.f, 1.f, solid(rgba(255, 255, 255, 0.10f)));
        for (int i = 0; i < 5; i++) {
            float t = easeOutCubic(A.starT[i]), h = A.rHv[RW_STAR0 + i], p = A.rPr[RW_STAR0 + i];
            float cx = L.star[i].cx(), cy = L.star[i].cy();
            float s = A.starPop[i] * (1.f + 0.11f * h) * (1.f - 0.08f * p);
            Col c = mixc(STAR_OFF, STAR_ON, t);
            if (t > 0.05f) glowRR(cx - 12 * s, cy - 12 * s, 24 * s, 24 * s, 12 * s, 10.f, STAR_ON, 0.28f * t);
            if (t > 0.02f) fillStar(cx, cy, 14.5f * s, withA(c, sat(t * 1.4f)));
            strokeStar(cx, cy, 14.5f * s, 1.6f, c);
        }
    }

    // 2. Message Card (main focus — placed right after rating)
    cardShape(L.fbMsgCard, L.fbMsgCard, 16.f);
    textSp(F_SANS_B, 10.f, "YOUR FEEDBACK", L.fbMsgCard.x + 14.f, L.yFbLabel + 7.f, canvasLbl, 0.6f);
    {
        int cntLen = cpCount(trimStr(A.fbF.s));
        bool readyLen = cntLen >= FEEDBACK_MIN_LEN;
        Col cCol = (cntLen >= FEEDBACK_MAX_LEN) ? ERR_R : (readyLen ? pal.accent : MUTED);
        std::string cTxt = std::to_string(cntLen) + "/" + std::to_string(FEEDBACK_MAX_LEN);
        float cwPill = tw(F_SANS_B, 10.f, cTxt) + 14.f;
        R cpR{L.fbMsgCard.right() - 14.f - cwPill, L.yFbLabel - 1.f, cwPill, 18.f};
        fillRR(cpR, 9.f, solid(withA(cCol, 0.14f)));
        text(F_SANS_B, 10.f, cTxt, cpR.cx(), cpR.cy(), cCol, 1);

        const R& b = L.fbBox; float fo = A.fT[2];
        if (fo > 0.01f) glowRR(b, 13.f, 8.f, pal.accent, 0.22f * fo);
        fillRR(b, 13.f, solid(FIELD));
        strokeRR(b, 13.f, fo > 0.05f ? 1.4f : 1.1f, solid(mixc(CHIP_B, pal.accent, fo)));
        R in{b.x + 12, b.y + 10, b.w - 24, b.h - 20};
        drawFieldMulti(A.fbF, F_SANS, 13.5f, 19.f, in, A.focus == FO_FEEDBACK, INK, "Share details, ideas, or report a bug...", PLACEH);

        float hintY = b.bottom() + 14.f;
        if (readyLen) {
            iconCheck(b.x + 7.f, hintY, 4.8f, 1.8f, pal.accent, 1.f);
            text(F_SANS, 11.f, "Looks good — ready to submit", b.x + 18.f, hintY, pal.accent);
        } else {
            text(F_SANS, 11.f, "Minimum " + std::to_string(FEEDBACK_MIN_LEN) + " characters required", b.x + 2.f, hintY, subMuted);
        }
    }

    // 3. Optional Phone Card (clearly optional, private note)
    cardShape(L.fbPhoneCard, L.fbPhoneCard, 16.f);
    {
        float lx = L.fbPhoneCard.x + 14.f;
        textSp(F_SANS_B, 10.f, "PHONE NUMBER", lx, L.yPhoneLabel + 7.f, canvasLbl, 0.6f);
        float lw = tw(F_SANS_B, 10.f, "PHONE NUMBER") + 11.f * 0.6f + 12.f;
        R opt{lx + lw, L.yPhoneLabel - 1.f, tw(F_SANS_B, 9.5f, "OPTIONAL") + 12.f, 17.f};
        fillRR(opt, 8.5f, solid(withA(pal.accent, 0.14f)));
        strokeRR(opt, 8.5f, 1.f, solid(withA(pal.accent, 0.32f)));
        text(F_SANS_B, 9.5f, "OPTIONAL", opt.cx(), opt.cy(), pal.accent, 1);

        const R& row = L.phoneRow; float fo = A.fT[1];
        if (fo > 0.01f) glowRR(row, 13.f, 8.f, pal.accent, 0.22f * fo);
        fillRR(row, 13.f, solid(FIELD));
        strokeRR(row, 13.f, fo > 0.05f ? 1.4f : 1.1f, solid(mixc(CHIP_B, pal.accent, fo)));
        const Country& c = kCountries[A.country];
        float hh = A.rHv[RW_COUNTRY], pp = A.rPr[RW_COUNTRY];
        if (hh > 0.01f || pp > 0.01f) {
            pushClipDp(L.countryBtn);
            fillRR(L.countryBtn.x, L.countryBtn.y, L.countryBtn.w + 20, L.countryBtn.h, 13.f, solid(rgba(255, 255, 255, 0.04f * hh + 0.05f * pp)));
            popClip();
        }
        drawFlag(R{row.x + 10, row.cy() - 9.5f, 28, 19}, c.iso);
        float tx = row.x + 10 + 28 + 6;
        text(F_SANS_B, 13.5f, c.code, tx, row.cy(), INK);
        float cdx = tx + tw(F_SANS_B, 13.5f, c.code) + 7 + 4;
        float flip = easeInOutCubic(A.ddT);
        capLine(cdx - 4.f, row.cy() - 1.6f * (1 - 2 * flip), cdx, row.cy() + 2.4f * (1 - 2 * flip), 1.6f, MUTED);
        capLine(cdx, row.cy() + 2.4f * (1 - 2 * flip), cdx + 4.f, row.cy() - 1.6f * (1 - 2 * flip), 1.6f, MUTED);
        lineDp(L.countryBtn.right(), row.y + 6, L.countryBtn.right(), row.bottom() - 6, 1.1f, rgba(255, 255, 255, 0.14f));
        R in{L.phoneInput.x + 10, L.phoneInput.y + 2, L.phoneInput.w - 20, L.phoneInput.h - 4};
        drawFieldSingle(A.phoneF, F_SANS, 14.f, in, A.focus == FO_PHONE, INK, "Add phone number (optional)", PLACEH);

        float pNoteY = row.bottom() + 14.f;
        iconLock(row.x + 6.f, pNoteY, 4.6f, 1.3f, subMuted);
        text(F_SANS, 11.f, "Private — never shown publicly on the website", row.x + 17.f, pNoteY, subMuted);
    }

    // Inline error alert pill
    if (A.errH > 1.f) {
        float ea = sat(A.errT);
        float a1 = G.alpha; G.alpha = a1 * ea;
        float eh = std::max(34.f, (float)L.errLines.size() * 18.f + 16.f);
        R er{bd.x, L.yErr, bd.w, eh};
        pushClipDp(R{bd.x - 2.f, L.yErr - 2.f, bd.w + 4.f, std::min(eh + 4.f, A.errH + 2.f)});
        fillRR(er, 12.f, solid(rgba(0x45, 0x0A, 0x0F, 0.78f)));
        strokeRR(er, 12.f, 1.1f, solid(withA(ERR_R, 0.65f)));
        iconWarn(er.x + 16.f, er.cy(), 6.2f, ERR_R);
        for (size_t i = 0; i < L.errLines.size(); i++)
            text(F_SANS_B, 12.f, L.errLines[i], er.x + 30.f, er.y + 17.f + i * 18.f, rgb(0xFECACA));
        popClip();
        G.alpha = a1;
    }

    // Submit CTA
    {
        R s = L.submit; float h = A.rHv[RW_SUBMIT], p = A.rPr[RW_SUBMIT];
        R q = scaledR(s, 1.f - 0.025f * p);
        q.x += std::sin(A.time * 62.f) * 6.f * A.shake;
        float dis = A.submitting ? 0.72f : 1.f;
        float a1 = G.alpha; G.alpha = a1 * dis;
        Col ctaTop = mixc(pal.accent, rgb(0x10B981), 0.35f);
        Col ctaBot = mixc(pal.accent, rgb(0x047857), 0.76f);
        if (!A.submitting) glowRR(q.x, q.y + 4, q.w, q.h, 15.f, 12.f, ctaBot, 0.28f + 0.08f * h);
        fillRR(q, 15.f, linearG(q.x, q.y, q.x, q.bottom(),
                                {{0.f, mixc(ctaTop, C_WHITE, A.submitting ? 0.f : 0.08f + 0.10f * h)},
                                 {1.f, ctaBot}}));
        strokeRR(q, 15.f, 1.f, solid(rgba(255, 255, 255, 0.22f)));
        if (A.submitting) spinner(q.cx(), q.cy(), 8.5f, 2.3f, C_WHITE, A.time);
        else {
            float twLbl = tw(F_SANS_B, 14.5f, "Submit Feedback");
            float gx = q.cx() - (twLbl + 18.f) * 0.5f;
            text(F_SANS_B, 14.5f, "Submit Feedback", gx, q.cy(), C_WHITE, 0);
            arrowDp(gx + twLbl + 10.f + 2.f * h, q.cy(), 11.f, C_WHITE);
        }
        G.alpha = a1;
    }

    // Country dropdown (floats above cards)
    if (A.ddH > 2.f) {
        auto& fl = filteredCountries();
        const R& db = L.ddBox;
        pushClipDp(R{db.x - 24, db.y - 4, db.w + 48, db.h + 36});
        glowRR(db.x, db.y + 4, db.w, db.h, 14.f, 14.f, rgba(0, 0, 0, 1), 0.42f);
        fillRR(db, 14.f, solid(rgba(12, 22, 34, 0.98f)));
        strokeRR(db, 14.f, 1.2f, solid(withA(pal.accent, 0.34f)));
        popClip();
        pushClipDp(db);
        R sr = L.ddSearch;
        iconSearch(sr.x + 20, sr.cy(), 6.2f, MUTED);
        R in{sr.x + 36, sr.y + 4, sr.w - 48, 33};
        drawFieldSingle(A.searchF, F_SANS, 13.5f, in, A.focus == FO_SEARCH, INK, "Search country or code", PLACEH);
        hline(db.x, db.right(), sr.y + 40, 1.f, rgba(255, 255, 255, 0.12f));
        R lst = L.ddList;
        pushClipDp(lst);
        float sp = A.ddSc.snapped();
        if (fl.empty()) text(F_SANS, 13.f, "No matches", lst.cx(), lst.y + 24, MUTED, 1);
        int first = std::max(0, (int)std::floor(sp / 40.f)), last = std::min((int)fl.size() - 1, (int)std::ceil((sp + lst.h) / 40.f));
        for (int i = first; i <= last; i++) {
            float y = lst.y + i * 40.f - sp;
            const Country& c = kCountries[fl[i]];
            bool sel = fl[i] == A.country, hov = (A.ddHover == i);
            if (sel || hov) fillRR(lst.x + 5, y + 2, lst.w - 10, 36, 9.f, solid(sel ? withA(pal.accent, 0.22f) : rgba(255, 255, 255, 0.07f)));
            drawFlag(R{lst.x + 14, y + 20 - 9.5f, 28, 19}, c.iso);
            text(F_SANS, 13.5f, ellipsize(F_SANS, 13.5f, c.name, lst.w - 14 - 28 - 10 - 52 - 14), lst.x + 14 + 28 + 10, y + 20, INK);
            text(F_SANS_B, 12.5f, c.code, lst.right() - 14, y + 20, MUTED, 2);
        }
        popClip();
        popClip();
        scrollbarFor(A.ddSc, R{lst.x, lst.y, lst.w - 3, lst.h}, fl.size() * 40.f, lst.h);
    }
    popClip();
    G.alpha = a0;
}
static void drawThanks(const Pal& pal, float alpha) {
    const float a0 = G.alpha; G.alpha = a0 * alpha;
    const R& bd = L.body; float cx = bd.cx(), t = A.thanksT;
    R card{bd.x, bd.y + 32.f, bd.w, 224.f};
    cardShape(card, card, 20.f, 1, &pal.accent);
    float cy = card.y + 72.f;
    float pop = easeOutBackSoft(t * 2.2f);
    radialPx(PX(cx), PY(cy), 64.f * G.sc * pop, pal.accent, 0.18f, 1.8f);
    fillCircle(cx, cy, 32.f * pop, withA(pal.accent, 0.16f));
    arcStroke(cx, cy, 30.f * pop, -PI_F / 2, -PI_F / 2 + TAU_F * easeOutQuint(t * 1.6f), 3.f, solid(pal.accent), 5.f, 0.22f, true);
    iconCheck(cx, cy + 1.f, 11.5f, 3.2f, pal.accent, easeOutCubic((t - 0.25f) * 2.f));
    for (int i = 0; i < 8; i++) {
        float a = i * TAU_F / 8 + 0.3f, d = 38.f + 32.f * easeOutQuint(t * 1.4f), fade = sat(1.f - t * 1.5f);
        fillStar(cx + std::cos(a) * d, cy + std::sin(a) * d, 3.2f * fade, withA(i % 2 ? GOLD : pal.accent, fade), a, 0.3f, 4);
    }
    text(F_SANS_B, 21.f, "Thank You!", cx, cy + 56.f, INK, 1);
    for (size_t i = 0; i < L.thanksLines.size(); i++) text(F_SANS, 13.f, L.thanksLines[i], cx, cy + 86.f + i * 20.f, MUTED, 1);
    G.alpha = a0;
}

// ---- toast (dark glass notification bar) --------------------------------------------------
static void showToast(const std::string& title, const std::string& msg, bool warn = true) { A.toastTitle = title; A.toastMsg = msg; A.toastLeft = 4.2f; A.toastWarn = warn; }
static void drawToast() {
    if (A.toastA < 0.01f) return;
    float e = easeOutCubic(A.toastA);
    float w = std::min(L.W - 32.f, 360.f);
    static std::string cMsg; static float cW = -1.f; static std::vector<std::string> lines;
    if (cMsg != A.toastMsg || std::fabs(cW - w) > 0.5f) {
        cMsg = A.toastMsg; cW = w;
        lines = wrapText(F_SANS, 13.f, A.toastMsg, w - 32 - 26);
    }
    float h = 16 + 18 + (lines.empty() ? 0.f : lines.size() * 17.f + 4) + 14;
    R r{(L.W - w) / 2, 12.f + (e - 1.f) * (h + 20), w, h};
    G.alpha = e; G.ty = 0; G.snap = e >= 0.999f;
    glowRR(r.x, r.y + 6, r.w, r.h, 16.f, 18.f, rgba(0, 0, 0, 1), 0.42f);
    fillRR(r, 16.f, solid(rgba(15, 23, 42, .96f)));
    strokeRR(r, 16.f, 1.f, solid(rgba(148, 163, 184, .24f)));
    if (A.toastWarn) iconWarn(r.x + 22, r.y + 16 + 9, 6.2f, STAR_ON);
    else iconInfo(r.x + 22, r.y + 16 + 9, 6.4f, 1.7f, rgb(0x34D399));
    text(F_SANS_B, 14.f, A.toastTitle, r.x + 40, r.y + 16 + 9, INK);
    for (size_t i = 0; i < lines.size(); i++) text(F_SANS, 13.f, lines[i], r.x + 40, r.y + 16 + 18 + 4 + 8.5f + i * 17.f, MUTED);
    G.alpha = 1; G.snap = true;
}

// ============================================================================
// 7b. THE PROFILE PAGE (single-screen layout: topbar, hero+name+xp, stats, activity, badges, next-pages)
// ============================================================================
// ---- image-style icons: filled + gradient, drawn with the same vector renderer ------------------
static ColFn vgrad(float cx, float cy, float s, Col top, Col bot) { return linearG(cx, cy - s, cx, cy + s, {{0.f, top}, {1.f, bot}}); }

static void iconCrown(float cx, float cy, float s, float rot, Col c) {
    static const float P[7][2] = {{-1.f, .72f}, {-1.f, -.5f}, {-.52f, .06f}, {0.f, -.92f}, {.52f, .06f}, {1.f, -.5f}, {1.f, .72f}};
    float cr = std::cos(rot), sr = std::sin(rot);
    auto rp = [&](float px, float py) { float x = px * s, y = py * s; return std::make_pair(cx + x * cr - y * sr, cy + x * sr + y * cr); };
    Pts pts;
    for (auto& q : P) pts.push_back(rp(q[0], q[1]));
    fillPolyDp(pts, vgrad(cx, cy, s, mixc(c, C_WHITE, .45f), c), 0.9f);
    const float J[3][2] = {{-1.f, -.5f}, {0.f, -.92f}, {1.f, -.5f}};
    for (auto& j : J) { auto q = rp(j[0], j[1]); fillCircle(q.first, q.second, s * .15f, GOLD_LT); }
    auto a = rp(-.85f, .5f), b = rp(.85f, .5f);
    lineDp(a.first, a.second, b.first, b.second, 1.f, withA(rgb(0x7A4A06), .45f));
}
static void iconTrophyFilled(float cx, float cy, float s) {
    ColFn g = vgrad(cx, cy, s, GOLD_LT, GOLD);
    arcStroke(cx - s * .78f, cy - s * .42f, s * .34f, PI_F * .5f, PI_F * 1.5f, 1.9f, solid(GOLD), 0, 0, false);
    arcStroke(cx + s * .78f, cy - s * .42f, s * .34f, -PI_F * .5f, PI_F * .5f, 1.9f, solid(GOLD), 0, 0, false);
    Pts cup = {{cx - s * .72f, cy - s * .88f}, {cx + s * .72f, cy - s * .88f}, {cx + s * .62f, cy - s * .15f}, {cx + s * .38f, cy + s * .22f},
               {cx + s * .12f, cy + s * .34f}, {cx - s * .12f, cy + s * .34f}, {cx - s * .38f, cy + s * .22f}, {cx - s * .62f, cy - s * .15f}};
    fillPolyDp(cup, g, 1.f);
    fillRR(cx - s * .14f, cy + s * .3f, s * .28f, s * .38f, 1.f, solid(GOLD));
    fillRR(cx - s * .52f, cy + s * .66f, s * 1.04f, s * .26f, s * .1f, g);
    fillStar(cx, cy - s * .42f, s * .30f, rgb(0x7A4A06));
}
static void iconMedal(float cx, float cy, float s) {
    Pts l = {{cx - s * .75f, cy + s * .25f}, {cx - s * .15f, cy + s * .45f}, {cx - s * .5f, cy + s * 1.15f}, {cx - s * .78f, cy + s * .8f}};
    Pts r = {{cx + s * .75f, cy + s * .25f}, {cx + s * .15f, cy + s * .45f}, {cx + s * .5f, cy + s * 1.15f}, {cx + s * .78f, cy + s * .8f}};
    fillPolyDp(l, solid(rgb(0xE0890B)), .8f);
    fillPolyDp(r, solid(rgb(0xE0890B)), .8f);
    float my = cy - s * .22f, mr = s * .78f;
    fillCircle(cx, my, mr, vgrad(cx, my, mr, GOLD_LT, GOLD));
    circleStroke(cx, my, mr * .82f, 1.f, withA(rgb(0x7A4A06), .45f));
    fillStar(cx, my, s * .44f, rgb(0x7A4A06));
}
static void iconHand(float cx, float cy, float s, Col c) {
    ColFn g = vgrad(cx, cy, s, mixc(c, C_WHITE, .35f), c);
    const float fw = s * .30f;
    const float xs[4] = {-.57f, -.19f, .19f, .57f}, tops[4] = {-.55f, -.92f, -.98f, -.62f};
    capLine(cx - s * .70f, cy + s * .42f, cx - s * 1.02f, cy - s * .10f, fw * 1.05f, mixc(c, C_WHITE, .12f));
    fillRR(cx - s * .76f, cy - s * .10f, s * 1.52f, s * 1.12f, s * .40f, g);
    for (int i = 0; i < 4; i++) fillRR(cx + xs[i] * s - fw / 2, cy + tops[i] * s, fw, (0.25f - tops[i]) * s, fw / 2, g);
}
static void iconShield(float cx, float cy, float s, float t, Col c) {
    Pts p = {{cx, cy - s * 1.05f}, {cx + s * .88f, cy - s * .70f}, {cx + s * .88f, cy + s * .12f}, {cx + s * .62f, cy + s * .62f}, {cx, cy + s * 1.05f},
             {cx - s * .62f, cy + s * .62f}, {cx - s * .88f, cy + s * .12f}, {cx - s * .88f, cy - s * .70f}};
    polylineDp(p, t, c, true);
    arcStroke(cx, cy - s * .08f, s * .24f, PI_F, TAU_F, t * .85f, solid(c), 0, 0, false);
    fillRR(cx - s * .36f, cy - s * .06f, s * .72f, s * .52f, s * .10f, solid(c));
}
static void iconMailFilled(float cx, float cy, float s, Col c) {
    fillRR(cx - s, cy - s * .72f, s * 2.f, s * 1.44f, s * .26f, vgrad(cx, cy, s * .72f, mixc(c, C_WHITE, .22f), mixc(c, rgba(0, 0, 0, 1), .12f)));
    polylineDp({{cx - s * .88f, cy - s * .42f}, {cx, cy + s * .22f}, {cx + s * .88f, cy - s * .42f}}, 1.5f, rgba(3, 30, 20, .85f));
}
static void iconPerson(float cx, float cy, float s, Col c) {
    ColFn g = vgrad(cx, cy, s, mixc(c, C_WHITE, .30f), c);
    fillCircle(cx, cy - s * .38f, s * .36f, g);
    fillRR(cx - s * .78f, cy + s * .08f, s * 1.56f, s * .84f, s * .42f, g);
}
static void iconGear(float cx, float cy, float s, float t, Col c) {
    Pts p; const int teeth = 8; const float Ro = s, Ri = s * .76f;
    for (int j = 0; j < teeth; j++) {
        float a = j * TAU_F / teeth;
        const float da[4] = {-.30f, -.17f, .17f, .30f};
        const float rr[4] = {Ri, Ro, Ro, Ri};
        for (int k = 0; k < 4; k++) p.push_back({cx + std::cos(a + da[k]) * rr[k], cy + std::sin(a + da[k]) * rr[k]});
    }
    polylineDp(p, t, c, true);
    circleStroke(cx, cy, s * .36f, t, c);
}
static void iconCalendar(float cx, float cy, float s, Col c) {
    strokeRR(cx - s, cy - s * .85f, s * 2.f, s * 1.85f, s * .30f, 1.7f, solid(c));
    capLine(cx - s, cy - s * .30f, cx + s, cy - s * .30f, 1.6f, c);
    capLine(cx - s * .5f, cy - s * 1.15f, cx - s * .5f, cy - s * .55f, 2.f, c);
    capLine(cx + s * .5f, cy - s * 1.15f, cx + s * .5f, cy - s * .55f, 2.f, c);
    for (int i = -1; i <= 1; i++) for (int j = 0; j < 2; j++) fillCircle(cx + i * s * .52f, cy + s * .18f + j * s * .46f, s * .13f, c);
}

static void drawIcon(int id, float cx, float cy, float s, Col c, float t) {
    switch (id) {
    case IC_HAND: iconHand(cx, cy, s, c); break;
    case IC_BOLT: iconBolt(cx, cy, s, c); break;
    case IC_TARGET: iconTarget(cx, cy, s * .8f, c, t); break;
    case IC_FLAME: iconFlame(cx, cy, s, c, mixc(c, C_WHITE, .6f)); break;
    case IC_TROPHY: iconTrophy(cx, cy, s, 1.7f, c); break;
    case IC_KEYS: iconKeys(cx, cy, s, 1.6f, c); break;
    case IC_CHART: iconChart(cx, cy, s, 1.6f, c); break;
    case IC_MAIL: iconMail(cx, cy, s, 1.6f, c); break;
    case IC_SPEAKER: iconSpeaker(cx, cy, s, 1.6f, c); break;
    case IC_HAPTIC: iconHaptic(cx, cy, s, 1.6f, c); break;
    case IC_BELL: iconBell(cx, cy, s, 1.6f, c); break;
    case IC_CHAT: iconChat(cx, cy, s, 1.7f, c); break;
    case IC_LOCK: iconLock(cx, cy, s, 1.7f, c); break;
    case IC_INFO: iconInfo(cx, cy, s, 1.7f, c); break;
    case IC_STAR: fillStar(cx, cy, s, c); break;
    case IC_PENCIL: iconPencil(cx, cy, s, 1.6f, c); break;
    }
}
static void iconTile(int id, const R& b, Col tint, float pop = 1.f) {
    R q = scaledR(b, pop);
    fillRR(q, q.w * 0.32f, solid(withA(tint, 0.14f)));
    drawIcon(id, q.cx(), q.cy(), q.w * 0.30f, tint, A.time);
}
static std::string fmtInt(int v) {
    std::string s = std::to_string(v), o;
    int n = (int)s.size();
    for (int i = 0; i < n; i++) { o.push_back(s[i]); if ((n - i - 1) % 3 == 0 && i != n - 1) o.push_back(','); }
    return o;
}
static float cnt(float delay, float dur = 1.2f) { return easeOutQuint((A.time - delay) / dur); }

// ---- top bar: back + (person icon, Profile) + settings gear, frosted once content scrolls under it ----
static void drawTopBar(const Pal& pal) {
    if (!beginEnt(0.f, -10.f)) { endEnt(); return; }
    float fr = sat(A.mainSc.pos / 24.f);
    if (fr > 0.01f) {
        fillRR(0, 0, L.W, L.topH, 0.f, linearG(0, 0, 0, L.topH, {{0.f, withA(pal.g1, 0.94f * fr)}, {1.f, withA(pal.g1, 0.78f * fr)}}));
        hline(0, L.W, L.topH - 0.5f, 1.f, withA(pal.accent, 0.14f * fr));
    }
    R b; float s;
    b = R{24.f, 14.f, 33.f, 33.f};
    { float h = A.hv[W_BACK], p = A.pr[W_BACK]; s = 1.f - 0.10f * p;
      fillCircle(b.cx(), b.cy(), b.w * 0.5f * s, rgba(8, 28, 21, 0.80f + 0.08f * h));
      circleStroke(b.cx(), b.cy(), b.w * 0.5f * s, 1.f, rgba(255, 255, 255, 0.20f + 0.14f * h + 0.08f * p)); }
    iconChevron(b.cx() - 1.f, b.cy(), 6.8f * s, -1, 2.3f, INK);
    b = R{L.W - 24.f - 33.f, 14.f, 33.f, 33.f};
    { float h = A.hv[W_GEAR], p = A.pr[W_GEAR]; s = 1.f - 0.10f * p;
      fillCircle(b.cx(), b.cy(), b.w * 0.5f * s, rgba(8, 28, 21, 0.80f + 0.08f * h));
      circleStroke(b.cx(), b.cy(), b.w * 0.5f * s, 1.f, rgba(255, 255, 255, 0.20f + 0.14f * h + 0.08f * p)); }
    iconGear(b.cx(), b.cy(), 8.2f * s, 1.7f, INK);

    float tY = 29.5f, tW = tw(F_SANS_B, 18.f, "Profile"), grp = 22.f + 10.f + tW, gx = (L.W - grp) / 2.f;
    iconPerson(gx + 11.f, tY + 0.5f, 10.5f, pal.accent);
    text(F_SANS_B, 18.f, "Profile", gx + 32.f, tY, INK);
    endEnt();
}

// ---- Hero Banner Card: avatar with XP arc ring, eyebrow/name/pencil, rank+level+badge pills ------------
static void drawHeroBlock(const Pal& pal) {
    if (!vis(L.heroCard) || !beginEnt(0.04f, 18.f)) { endEnt(); return; }
    const R& r = L.heroCard;
    cardShape(r, r, 20.f, 1, &pal.accent);

    float cx = L.avCx, cy = L.avCy, pulse = A.avPulse, press = A.pr[W_AVATAR];
    float sc = 1.f - 0.04f * press + 0.04f * pulse;
    if (pulse > 0.01f) radialPx(PX(cx), PY(cy), (58.f + 10.f * pulse) * G.sc, pal.accent, 0.22f + 0.08f * pulse, 1.8f);
    float rr = 36.5f * sc;
    circleStroke(cx, cy, rr, 2.6f, rgba(255, 255, 255, 0.10f));
    float xpFrac = clampf(PD.xp / (float)std::max(1, PD.xpNext), 0.f, 1.f) * cnt(0.35f, 1.2f);
    if (xpFrac > 0.01f) {
        arcStroke(cx, cy, rr, -PI_F / 2, -PI_F / 2 + TAU_F * xpFrac, 2.8f, solid(pal.accent), 4.f, 0.22f, true);
    }

    float ar = 30.5f * sc;
    fillCircle(cx, cy, ar, linearG(cx - ar, cy - ar, cx + ar, cy + ar, {{0.f, pal.av0}, {1.f, pal.av1}}));
    fillCircle(cx - 8 * sc, cy - 10 * sc, 20.f * sc, [=](float px, float py) {
        float dx = px - PX(cx - 8 * sc), dy = py - PY(cy - 10 * sc);
        float d = std::sqrt(dx * dx + dy * dy) / (20.f * sc * G.sc);
        return Col{1, 1, 1, 0.22f * sat(1.f - d)};
    });
    strokeRR(cx - ar, cy - ar, 2 * ar, 2 * ar, ar, 1.f, solid(rgba(255, 255, 255, 0.24f)));
    std::string letter = firstInitial(A.userName);
    float lp = A.letterPop * sc;
    text(F_SANS_B, 28.f, letter, cx, cy + 1.f, C_WHITE, 1, lp, lp);

    const bool narrowHero = r.w < 390.f;
    float rx0 = r.x + (narrowHero ? 98.f : 112.f);
    float a0 = G.alpha, e = easeInOutCubic(A.editT);
    if (e < 0.999f) {
        G.alpha = a0 * (1.f - e);
        textSp(F_SANS_B, 9.5f, "USER PROFILE", rx0, r.y + 26.f, withA(pal.accent, 0.92f), 0.7f);
        const float ny = r.y + 49.f;
        text(F_SANS_B, narrowHero ? 22.f : 26.f, L.nameShown, rx0, ny, INK);
        {
            float ex = rx0 + L.nameDrawW + 20.f, h = A.hv[W_EDITNAME];
            fillCircle(ex, ny, 13.f, withA(pal.accent, 0.12f + 0.12f * h));
            circleStroke(ex, ny, 13.f, 1.f, withA(pal.accent, 0.28f + 0.18f * h));
            iconPencil(ex, ny, 5.4f, 1.4f, INK);
        }
        int got = 0;
        for (const auto& b : evaluateBadgesCached()) got += b.unlocked ? 1 : 0;
        float bx = rx0;
        auto chip = [&](const std::string& label, Col c) {
            float w = tw(F_SANS_B, 10.5f, label) + 18.f;
            if (bx + w > r.right() - 10.f) return;
            R q{bx, r.y + 72.f, w, 22.f};
            fillRR(q, 11.f, solid(withA(c, 0.15f)));
            strokeRR(q, 11.f, 1.f, solid(withA(c, 0.30f)));
            text(F_SANS_B, 10.5f, label, q.cx(), q.cy(), c, 1);
            bx = q.right() + 6.f;
        };
        chip(PD.rank, pal.accent);
        chip("Lv " + std::to_string(PD.level), rgb(0x38BDF8));
        chip(std::to_string(got) + (got == 1 ? " badge" : " badges"), GOLD_LT);
    }
    if (e > 0.001f) {
        G.alpha = a0 * e;
        textSp(F_SANS_B, 9.5f, "EDIT DISPLAY NAME", rx0, narrowHero ? r.y + 56.f : r.y + 26.f, pal.accent, 0.6f);
        R f = L.nameField;
        float fo = A.fT[0];
        if (fo > 0.01f) glowRR(f, 12.f, 7.f, pal.accent, 0.22f * fo);
        fillRR(f, 12.f, solid(FIELD));
        strokeRR(f, 12.f, 1.4f, solid(pal.accent));
        R in{f.x + 10, f.y + 2, f.w - 20, f.h - 4};
        drawFieldSingle(A.nameF, F_SANS_B, 14.5f, in, A.focus == FO_NAME, INK, "Enter user name", PLACEH);
        R s = L.nameSave; float h = A.hv[W_SAVE], p = A.pr[W_SAVE];
        R q = scaledR(s, 1.f - 0.04f * p);
        Col ctaTop = mixc(pal.accent, rgb(0x10B981), 0.35f);
        Col ctaBot = mixc(pal.accent, rgb(0x047857), 0.72f);
        fillRR(q, 12.f, linearG(q.x, q.y, q.x, q.bottom(), {{0.f, mixc(ctaTop, C_WHITE, 0.08f + 0.10f * h)}, {1.f, ctaBot}}));
        text(F_SANS_B, 13.f, "Save", q.cx(), q.cy(), C_WHITE, 1, 1.f, 1.f - 0.04f * p);
    }
    G.alpha = a0;
    endEnt();
}

// ---- Card 2: Level & XP card ---------------------------------------------------------------------------
static void drawLevel(const Pal& pal) {
    if (!vis(L.levelCard) || !beginEnt(0.08f, 16.f)) { endEnt(); return; }
    const R& r = L.levelCard;
    cardShape(r, r, 16.f, 0, &GOLD);
    R tTile{r.x + 14.f, r.y + 11.f, 30.f, 30.f};
    fillRR(tTile, 10.f, solid(withA(GOLD, 0.16f)));
    iconTrophyFilled(tTile.cx(), tTile.cy(), 8.8f);

    std::string lv = "Level " + std::to_string(PD.level);
    text(F_SANS_B, 14.5f, lv, tTile.right() + 10.f, r.y + 20.f, INK);
    text(F_SANS, 10.5f, "Next: Level " + std::to_string(PD.level + 1), tTile.right() + 10.f, r.y + 34.f, MUTED);

    float pr = clampf((PD.xp / (float)std::max(1, PD.xpNext)) * cnt(0.45f, 1.3f), 0.f, 1.f);
    std::string pctStr = std::to_string((int)std::lround(pr * 100.f)) + "%";
    float pw = tw(F_SANS_B, 10.5f, pctStr) + 14.f;
    R pPill{r.right() - 14.f - pw, r.y + 12.f, pw, 20.f};
    fillRR(pPill, 10.f, solid(withA(pal.accent, 0.16f)));
    text(F_SANS_B, 10.5f, pctStr, pPill.cx(), pPill.cy(), pal.accent, 1);

    std::string xpStr = fmtInt((int)std::lround(PD.xp * cnt(0.45f, 1.2f))) + " / " + fmtInt(PD.xpNext) + " XP";
    text(F_SANS_B, 11.f, xpStr, pPill.x - 8.f, r.y + 22.f, MUTED, 2);

    R tr{r.x + 14.f, r.bottom() - 15.f, r.w - 28.f, 7.5f};
    fillRR(tr, 3.75f, solid(rgba(255, 255, 255, 0.09f)));
    R fr{tr.x, tr.y, std::max(7.5f, tr.w * pr), tr.h};
    if (!A.lite && pr > 0.02f) glowRR(fr, 3.75f, 6.f, pal.accent, 0.24f);
    fillRR(fr, 3.75f, linearG(fr.x, 0, fr.right(), 0, {{0.f, mixc(pal.accent, pal.av1, 0.25f)}, {1.f, mixc(pal.accent, C_WHITE, 0.22f)}}));
    endEnt();
}

// ---- stats row: three tinted glass cards with crisp rounded icon badges --------------------------------
static void drawStats(const Pal& pal) {
    (void)pal;
    if (!vis(L.stat[0]) || !beginEnt(0.13f, 18.f)) { endEnt(); return; }
    struct D { int icon; Col tint; const char* label; int val; const char* suf; };
    D d[3] = {{IC_BOLT, rgb(0xFBBF24), "Best WPM", PD.bestWpm, ""},
              {IC_TARGET, rgb(0x38BDF8), "Accuracy", PD.accuracy, "%"},
              {IC_FLAME, rgb(0xFB7185), "Day Streak", PD.streak, "d"}};
    for (int i = 0; i < 3; i++) {
        float h = A.hv[W_STAT0 + i], p = A.pr[W_STAT0 + i], pu = A.statPulse[i];
        R q = scaledR(L.stat[i], 1.f - 0.03f * p + 0.03f * pu); q.y -= 1.5f * h;
        Col t = d[i].tint;
        cardShape(L.stat[i], q, 16.f, 0, &t);
        iconTile(d[i].icon, R{q.cx() - 14.f, q.y + 10.f, 28.f, 28.f}, t, 1.f + 0.08f * pu);
        int v = (int)std::lround(d[i].val * cnt(0.35f + i * 0.08f, 1.0f));
        text(F_SANS_B, 22.f, std::to_string(v) + d[i].suf, q.cx(), q.y + 54.f, INK, 1);
        text(F_SANS, 10.8f, d[i].label, q.cx(), q.y + 76.f, MUTED, 1);
    }
    endEnt();
}

// ---- weekly activity -----------------------------------------------------------------------------------
static void drawActivity(const Pal& pal) {
    if (!vis(L.actCard) || !beginEnt(0.19f, 18.f)) { endEnt(); return; }
    const R& r = L.actCard;
    cardShape(r, r, 16.f);
    R cTile{r.x + 14.f, r.y + 11.f, 28.f, 28.f};
    fillRR(cTile, 9.f, solid(withA(pal.accent, 0.14f)));
    iconCalendar(cTile.cx(), cTile.cy(), 8.2f, pal.accent);
    text(F_SANS_B, 14.5f, "This Week", cTile.right() + 9.f, r.y + 25.f, INK);

    int weekSum = 0, mx = 1;
    for (int i = 0; i < 7; i++) { weekSum += PD.week[i]; mx = std::max(mx, PD.week[i]); }
    const int todayMin = (PD.today >= 0 && PD.today < 7) ? PD.week[PD.today] : 0;
    {
        float rx = r.right() - 14.f, ty = r.y + 25.f;
        std::string tStr = "Today " + std::to_string(todayMin) + "m";
        float tw1 = tw(F_SANS_B, 10.5f, tStr) + 14.f;
        R p1{rx - tw1, ty - 10.f, tw1, 20.f};
        fillRR(p1, 10.f, solid(withA(GOLD, 0.15f)));
        text(F_SANS_B, 10.5f, tStr, p1.cx(), p1.cy(), GOLD_LT, 1);

        std::string sStr = std::to_string(weekSum) + "m total";
        float tw2 = tw(F_SANS_B, 10.5f, sStr) + 14.f;
        R p2{p1.x - 6.f - tw2, ty - 10.f, tw2, 20.f};
        if (p2.x > cTile.right() + 86.f) {
            fillRR(p2, 10.f, solid(withA(pal.accent, 0.14f)));
            text(F_SANS_B, 10.5f, sStr, p2.cx(), p2.cy(), pal.accent, 1);
        }
    }
    float x0 = r.x + 22.f, w = r.w - 44.f, cw = w / 7.f, top = r.y + 49.f, base = r.y + 89.f, bw = std::min(18.f, cw * 0.48f);
    static const char* day[7] = {"M", "T", "W", "T", "F", "S", "S"};
    hline(r.x + 14.f, r.right() - 14.f, base + 0.5f, 1.f, rgba(255, 255, 255, 0.09f));
    for (int i = 0; i < 7; i++) {
        float cx = x0 + cw * i + cw / 2.f;
        bool today = (i == PD.today);
        fillRR(cx - bw / 2.f, top, bw, base - top, bw / 2.f, solid(rgba(255, 255, 255, 0.06f)));
        float grow = easeOutQuint((A.time - 0.35f - i * 0.05f) / 0.8f);
        float hgt = PD.week[i] > 0 ? std::max(10.f, (base - top) * PD.week[i] / (float)mx) * grow : 0.f;
        if (hgt > 0.5f) {
            R b{cx - bw / 2.f, base - hgt, bw, hgt};
            float rad = std::min(bw / 2.f, b.h * 0.5f);
            if (today) { if (!A.lite) glowRR(b, rad, 6.f, GOLD, 0.28f); fillRR(b, rad, linearG(b.x, b.y, b.x, b.bottom(), {{0.f, GOLD_LT}, {1.f, GOLD}})); }
            else fillRR(b, rad, linearG(b.x, b.y, b.x, b.bottom(), {{0.f, mixc(pal.accent, C_WHITE, 0.24f)}, {1.f, mixc(pal.accent, pal.av1, 0.35f)}}));
        }
        text(today ? F_SANS_B : F_SANS, 11.f, day[i], cx, r.y + 101.f, today ? GOLD_LT : withA(MUTED, 0.90f), 1);
    }
    endEnt();
}

// ---- badges: three spotlight tiles (2 in progress + latest unlocked) + View All pill -------------------
static Col badgeTint(BadgeMetric m, const Pal& pal) {
    switch (m) {
    case BM_ACC: return pal.accent;
    case BM_WPM: return rgb(0x22B4FF);
    case BM_STREAK: return rgb(0xFB7185);
    case BM_TESTS: return pal.accent;
    case BM_LEVEL: return rgb(0xFB923C);
    default: return rgb(0xA78BFA);
    }
}
static void drawAchievements(const Pal& pal) {
    if (!vis(L.achCard) || !beginEnt(0.24f, 18.f)) { endEnt(); return; }
    const R& r = L.achCard;
    cardShape(r, r, 16.f);
    R mTile{r.x + 14.f, r.y + 10.f, 28.f, 28.f};
    fillRR(mTile, 9.f, solid(withA(GOLD, 0.14f)));
    iconMedal(mTile.cx(), mTile.cy() + 1.f, 7.6f);
    text(F_SANS_B, 14.5f, "Badges", mTile.right() + 9.f, r.y + 24.f, INK);
    int got = 0;
    for (const auto& b : evaluateBadgesCached()) got += b.unlocked ? 1 : 0;
    {
        std::string fStr = std::to_string(got) + "/" + std::to_string(kBadgeTotal);
        float fx = mTile.right() + 17.f + tw(F_SANS_B, 14.5f, "Badges");
        float fw = tw(F_SANS_B, 10.f, fStr) + 12.f;
        R fp{fx, r.y + 15.f, fw, 18.f};
        fillRR(fp, 9.f, solid(withA(GOLD, 0.14f)));
        text(F_SANS_B, 10.f, fStr, fp.cx(), fp.cy(), GOLD_LT, 1);
    }
    {   // View All pill
        R vb = L.badgesAllBtn;
        bool act = (A.rightPage == RP_BADGES);
        float h = A.hv[W_BADGES_ALL], p = A.pr[W_BADGES_ALL];
        R q = scaledR(vb, 1.f - 0.04f * p);
        fillRR(q, 16.f, solid(withA(pal.accent, act ? 0.24f : (0.10f + 0.08f * h))));
        strokeRR(q, 16.f, 1.f, solid(withA(pal.accent, act ? 0.65f : 0.30f)));
        Col c = act ? INK : pal.accent;
        text(F_SANS_B, 11.5f, "View All", q.cx() - 7.f, q.cy(), c, 1);
        arrowDp(q.right() - 15.f + 2.f * h, q.cy(), 9.f, c);
    }

    const auto& allB = evaluateBadgesCached();
    for (int i = 0; i < 3; i++) {
        int bIdx = L.achBadgeIdx[i];
        const BadgeDef& bd = kBadges[bIdx];
        const BadgeEval& ev = allB[bIdx];
        float h = A.hv[W_ACH0 + i], p = A.pr[W_ACH0 + i];
        R q = scaledR(L.ach[i], 1.f - 0.03f * p); q.y -= 1.2f * h;

        Col tint = ev.unlocked ? GOLD : badgeTint(bd.metric, pal);
        bool sel = (A.rightPage == RP_BADGES && A.selectedBadge == bIdx);
        fillRR(q, 13.f, linearG(q.x, q.y, q.x, q.bottom(),
                                {{0.f, withA(tint, ev.unlocked ? 0.12f : 0.07f + 0.03f * h)},
                                 {1.f, rgba(255, 255, 255, 0.025f)}}));
        strokeRR(q, 13.f, sel ? 1.5f : 1.f, solid(withA(tint, sel ? 0.80f : (ev.unlocked ? 0.30f : 0.14f))));
        fillCircle(q.cx(), q.y + 22.f, 13.f, withA(tint, ev.unlocked ? 0.22f : 0.12f));
        drawIcon(bd.icon, q.cx(), q.y + 22.f, 7.6f, tint, A.time);
        float mw = q.w - 10.f;
        text(F_SANS_B, 11.f, ellipsize(F_SANS_B, 11.f, bd.name, mw), q.cx(), q.y + 47.f, INK, 1);
        text(F_SANS, 9.8f, ev.unlocked ? std::string("Unlocked") : ev.progLabel, q.cx(), q.y + 62.f, ev.unlocked ? GOLD_LT : MUTED, 1);
        R tr{q.x + 12.f, q.bottom() - 13.f, q.w - 24.f, 4.f};
        fillRR(tr, 2.f, solid(rgba(255, 255, 255, 0.09f)));
        fillRR(tr.x, tr.y, std::max(4.f, tr.w * ev.pct), tr.h, 2.f, solid(tint));
    }
    endEnt();
}

// ---- navigation rows (Messages, Send feedback, Privacy policy, Official website) -----------------------
static void drawRow(int wid, const R& r, int icon, Col tint, const char* title, const char* sub, bool last, int kind, int idx, const Pal& pal, bool active = false) {
    (void)idx;
    float h = A.hv[wid], p = A.pr[wid];
    if (active || h > 0.01f || p > 0.01f) {
        float k = active ? std::max(0.14f, 0.10f + 0.05f * h + 0.06f * p) : (0.06f * h + 0.07f * p);
        fillRR(r.x + 6, r.y + 3, r.w - 12, r.h - 6, 12.f, solid(withA(tint, k)));
        if (active) strokeRR(r.x + 6, r.y + 3, r.w - 12, r.h - 6, 12.f, 1.1f, solid(withA(tint, 0.44f)));
    }
    float s = 1.f - 0.04f * p, cy = r.cy();
    R tile{r.x + 14.f, cy - 17.f * s, 34.f * s, 34.f * s};
    fillRR(tile, 11.f * s, solid(withA(tint, 0.16f)));
    strokeRR(tile, 11.f * s, 1.f, solid(withA(tint, 0.28f)));
    float ix = tile.cx();
    if (icon == IC_MAIL) iconMailFilled(ix, cy, 9.2f * s, tint);
    else if (icon == IC_CHAT) iconChat(ix, cy, 8.2f * s, 1.7f, tint);
    else if (icon == IC_INFO) {   // globe
        circleStroke(ix, cy, 8.6f * s, 1.4f, tint);
        lineDp(ix - 8.6f * s, cy, ix + 8.6f * s, cy, 1.2f, tint);
        strokeRR(ix - 3.9f * s, cy - 8.6f * s, 7.8f * s, 17.2f * s, 3.9f * s, 1.2f, solid(tint));
    } else {
        iconShield(ix, cy, 8.2f * s, 1.5f, tint);
    }

    float tx = r.x + 60.f;
    float reserveR = (kind == 2 && A.unread > 0) ? 72.f : (active ? 82.f : 38.f);
    if (sub && *sub) {
        text(F_SANS_B, 13.8f, title, tx, cy - 7.5f, INK);
        text(F_SANS, 11.f, ellipsize(F_SANS, 11.f, sub, std::max(60.f, r.w - 60.f - reserveR)), tx, cy + 8.5f, MUTED);
    } else text(F_SANS_B, 13.8f, title, tx, cy, INK);

    float chx = r.right() - 18.f;
    iconChevron(chx + 2.5f * h, cy, 5.4f, 1, 2.0f, active ? tint : rgb(0x94A8A0));
    if (kind == 2 && A.unread > 0) {
        std::string n = std::to_string(A.unread);
        float bw = std::max(20.f, tw(F_SANS_B, 11.f, n) + 12.f), bs = 1.f + 0.18f * A.badgeBump;
        R b{r.right() - 42.f - bw / 2.f, cy - 10.f, bw, 20.f}; R q = scaledR(b, bs);
        if (!A.lite) glowRR(q, 10.f, 6.f, BADGE_R, 0.35f);
        fillRR(q, 10.f, linearG(q.x, q.y, q.x, q.bottom(), {{0.f, rgb(0xF87171)}, {1.f, BADGE_R}}));
        text(F_SANS_B, 11.f, n, q.cx(), q.cy(), C_WHITE, 1);
    } else if (active) {
        float ow = tw(F_SANS_B, 10.5f, "Open") + 14.f;
        R b{r.right() - 34.f - ow, cy - 9.5f, ow, 19.f};
        fillRR(b, 9.5f, solid(withA(tint, 0.18f)));
        text(F_SANS_B, 10.5f, "Open", b.cx(), b.cy(), tint, 1);
    }
    if (!last) hline(r.x + 60.f, r.right() - 14.f, r.bottom() - 0.5f, 1.f, rgba(255, 255, 255, 0.08f));
}
static void drawSettings(const Pal& pal) {
    if (!vis(L.supCard) || !beginEnt(0.28f, 18.f)) { endEnt(); return; }
    cardShape(L.supCard, L.supCard, 16.f);
    pushClipDp(L.supCard);
    std::string latest;
    for (const auto& m : A.inbox) if (!m.read) { latest = m.title; break; }
    const char* msgSub = A.inbox.empty() ? "No messages yet" : (latest.empty() ? "All caught up" : latest.c_str());
    drawRow(W_MSG, L.rect[W_MSG], IC_MAIL, pal.accent, "Messages", msgSub, false, 2, 0, pal, A.rightPage == RP_MESSAGES);
    drawRow(W_FB, L.rect[W_FB], IC_CHAT, rgb(0x38BDF8), "Send feedback", A.rightPage == RP_FEEDBACK ? "Open in right panel" : "Bug reports, ideas & ratings", false, 1, 0, pal, A.rightPage == RP_FEEDBACK);
    drawRow(W_PRIV, L.rect[W_PRIV], IC_LOCK, rgb(0xA78BFA), "Privacy policy", A.rightPage == RP_PRIVACY ? "Open in right panel" : "Local storage & online safety", false, 1, 0, pal, A.rightPage == RP_PRIVACY);
    drawRow(W_WEB, L.rect[W_WEB], IC_INFO, GOLD_DK, "Official website", "Updates, downloads & news", true, 1, 0, pal);
    popClip();
    endEnt();
}
static void drawProfileBody(const Pal& pal) {
    drawHeroBlock(pal);
    drawLevel(pal);
    drawStats(pal);
    drawActivity(pal);
    drawAchievements(pal);
    drawSettings(pal);
}

// ============================================================================
// 8. ACTIONS + USER PERSISTENCE + FEEDBACK->MESSAGES + REPLIES + INPUT
// ============================================================================
static std::string profileStoreDir() {
    static std::string dir;
    if (dir.empty()) {
        char* p = SDL_GetPrefPath("TypingMaestro", "Profile");
        if (p) { dir = p; SDL_free(p); }
        else {
            const char* h = std::getenv("HOME");
            dir = h ? (std::string(h) + "/") : "./";
        }
    }
    return dir;
}
static std::string escField(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') {}
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}
static std::string unescField(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[++i];
            if (n == 'n') out.push_back('\n');
            else if (n == 't') out.push_back('\t');
            else out.push_back(n);
        } else out.push_back(s[i]);
    }
    return out;
}
static std::string sanitizeName(const std::string& raw, size_t maxCp = 20) {
    std::string clean;
    clean.reserve(raw.size());
    size_t n = raw.size();
    size_t cps = 0;
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)raw[i];
        if (c < 0x20 || c == 0x7F) { ++i; continue; }
        size_t len = 1;
        if (c >= 0x80) {
            if ((c & 0xE0) == 0xC0 && i + 1 < n && ((unsigned char)raw[i + 1] & 0xC0) == 0x80) len = 2;
            else if ((c & 0xF0) == 0xE0 && i + 2 < n && ((unsigned char)raw[i + 1] & 0xC0) == 0x80 && ((unsigned char)raw[i + 2] & 0xC0) == 0x80) len = 3;
            else if ((c & 0xF8) == 0xF0 && i + 3 < n && ((unsigned char)raw[i + 1] & 0xC0) == 0x80 && ((unsigned char)raw[i + 2] & 0xC0) == 0x80 && ((unsigned char)raw[i + 3] & 0xC0) == 0x80) len = 4;
            else { ++i; continue; }
        }
        if (cps >= maxCp) break;
        clean.append(raw, i, len);
        ++cps;
        i += len;
    }
    return trimStr(clean);
}
static bool atomicWriteFile(const std::string& path, const std::string& content) {
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = content.empty() || std::fwrite(content.data(), 1, content.size(), f) == content.size();
    if (ok && std::fflush(f) != 0) ok = false;
    if (std::ferror(f)) ok = false;
    if (std::fclose(f) != 0) ok = false;
    if (!ok || std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}
static bool gUserConfigLoaded = false;
static void loadUserConfig() {
    if (gUserConfigLoaded) return;
    gUserConfigLoaded = true;
    std::string path = profileStoreDir() + "user_profile.cfg";
    std::ifstream ifs(path);
    if (!ifs) return;
    std::string s;
    while (std::getline(ifs, s)) {
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.rfind("user=", 0) == 0) {
            std::string u = sanitizeName(s.substr(5), 20);
            if (!u.empty()) { A.userName = u; A.nameEditedByUser = true; }
        }
    }
}
static void saveUserConfig() {
    std::string path = profileStoreDir() + "user_profile.cfg";
    std::string content = "user=" + sanitizeName(A.userName, 20) + "\n";
    atomicWriteFile(path, content);
}
static void saveLocalFeedbackCache() {
    std::string path = profileStoreDir() + "feedback_inbox.dat";
    std::string out;
    out.reserve(A.localFeedbacks.size() * 128);
    for (const auto& m : A.localFeedbacks) {
        out += "F\t" + escField(m.fbKey) + "\t" + escField(m.from) + "\t" + escField(m.category) + "\t" +
               std::to_string(m.rating) + "\t" + escField(m.phone) + "\t" + escField(m.time) + "\t" +
               escField(m.body) + "\t" + std::to_string(m.ts) + "\t" + (m.read ? "1" : "0") + "\n";
        for (const auto& rp : m.replies) {
            out += "R\t" + escField(rp.author) + "\t" + escField(rp.time) + "\t" + escField(rp.text) + "\t" +
                   std::to_string(rp.ts) + "\n";
        }
    }
    atomicWriteFile(path, out);
}
static void loadLocalFeedbackCache() {
    A.localFeedbacks.clear();
    std::string path = profileStoreDir() + "feedback_inbox.dat";
    std::ifstream ifs(path);
    if (!ifs) return;
    std::string line;
    int nextId = 9000;
    while (std::getline(ifs, line)) {
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        std::vector<std::string> cols;
        size_t start = 0;
        while (start <= line.size()) {
            size_t tab = line.find('\t', start);
            if (tab == std::string::npos) { cols.push_back(unescField(line.substr(start))); break; }
            cols.push_back(unescField(line.substr(start, tab - start)));
            start = tab + 1;
        }
        if (cols.empty()) continue;
        if (cols[0] == "F" && cols.size() >= 10) {
            InboxMsg m;
            m.id = nextId++;
            m.isFeedback = true;
            m.fbKey = cols[1];
            m.from = cols[2];
            m.category = cols[3];
            m.rating = (int)std::clamp<long>(std::strtol(cols[4].c_str(), nullptr, 10), 0L, 5L);
            m.phone = cols[5];
            m.time = cols[6];
            m.body = cols[7];
            m.ts = (long long)std::strtoll(cols[8].c_str(), nullptr, 10);
            m.read = (std::strtol(cols[9].c_str(), nullptr, 10) != 0);
            m.title = "Feedback \xC2\xB7 " + (m.category.empty() ? "General" : m.category) +
                      (m.rating > 0 ? (" (" + std::to_string(m.rating) + "/5)") : "");
            m.tint = rgb(0x38BDF8);
            A.localFeedbacks.push_back(std::move(m));
        } else if (cols[0] == "R" && cols.size() >= 5 && !A.localFeedbacks.empty()) {
            MsgReply rp;
            rp.author = cols[1]; rp.time = cols[2]; rp.text = cols[3];
            rp.ts = (long long)std::strtoll(cols[4].c_str(), nullptr, 10);
            A.localFeedbacks.back().replies.push_back(std::move(rp));
        }
    }
}

static Field* focusedField() {
    switch (A.focus) {
    case FO_NAME: return &A.nameF;
    case FO_PHONE: return &A.phoneF;
    case FO_FEEDBACK: return &A.fbF;
    case FO_SEARCH: return &A.searchF;
    case FO_REPLY: return &A.replyF;
    default: return nullptr;
    }
}
static R innerOf(int which);
static void revealInBody(const R& r);
static float gMidSc = 1.f, gRightSc = 1.f;
static int   gMidPxW = 1, gMidPxH = 1, gRightPxW = 1, gRightPxH = 1;
static int   gWrapMsgVersion = 1;
struct MsgWrapEntry {
    int ver = 0; float innerW = -1.f; size_t replyCount = 0;
    std::vector<std::string> body;
    std::vector<std::vector<std::string>> replies;
};
static std::unordered_map<int, MsgWrapEntry> sWrapCache;
static void syncTextInputArea(Focus f) {
    if (!A.win || f == FO_NONE) return;
    R in = innerOf(f);
    float sc = (f == FO_NAME) ? gMidSc : gRightSc;
    SDL_Rect area{(int)std::lround(in.x * sc), (int)std::lround(in.y * sc),
                  std::max(1, (int)std::lround(in.w * sc)), std::max(1, (int)std::lround(in.h * sc))};
    SDL_SetTextInputArea(A.win, &area, 0);
}
static void setFocus(Focus f) {
    if (f == A.focus) { if (f != FO_NONE) syncTextInputArea(f); return; }
    A.focus = f;
    if (f != FO_NONE) {
        syncTextInputArea(f);
        if (A.win) SDL_StartTextInput(A.win);
        if (Field* ff = focusedField()) ff->blink = 0;
        if (f == FO_PHONE) revealInBody(L.phoneRow);
        else if (f == FO_FEEDBACK) revealInBody(L.fbBox);
    } else if (A.win) {
        SDL_StopTextInput(A.win);
    }
}
static void revealInBody(const R& r) {
    if (r.y < L.body.y) A.fbSc.target -= (L.body.y - r.y) + 10.f;
    else if (r.bottom() > L.body.bottom()) A.fbSc.target += r.bottom() - L.body.bottom() + 10.f;
}
static void failValidation(const char* m) { A.err = m; A.shake = 1.f; A.fbSc.target += 120.f; }
static void rebuildInbox(const std::vector<InboxMsg>* remoteMsgs = nullptr, const std::vector<InboxMsg>* remoteFbs = nullptr);
static void syncUnreadFromInbox();

static std::vector<std::string> gUploadingLocalKeys;
static bool isUploadingLocalKey(const std::string& k) {
    return std::find(gUploadingLocalKeys.begin(), gUploadingLocalKeys.end(), k) != gUploadingLocalKeys.end();
}
static void syncPendingLocalFeedbacks() {
    struct PendingUpload { std::string oldKey, json; };
    std::vector<PendingUpload> batch;
    for (const auto& lf : A.localFeedbacks) {
        if (!lf.isFeedback) continue;
        if (lf.fbKey.rfind("local_", 0) != 0 || isUploadingLocalKey(lf.fbKey)) continue;
        if (trimStr(lf.body).empty()) continue;

        std::string cat = lowerStr(trimStr(lf.category));
        if (cat != "bug" && cat != "suggestion" && cat != "praise") cat = "suggestion";
        std::string cc;
        size_t sp = lf.phone.find(' ');
        if (sp != std::string::npos && sp > 0) cc = lf.phone.substr(0, sp);
        long long ts = lf.ts > 0 ? lf.ts : (long long)std::time(nullptr) * 1000LL;
        std::string sender = trimStr(lf.from);
        if (sender.empty()) sender = "User";

        std::string json = "{\"senderName\":\"" + jsonEsc(sender) + "\",\"category\":\"" + jsonEsc(cat) +
            "\",\"rating\":" + (lf.rating > 0 ? std::to_string(lf.rating) : std::string("null")) +
            ",\"phone\":\"" + jsonEsc(lf.phone) + "\",\"countryCode\":\"" + jsonEsc(cc) +
            "\",\"text\":\"" + jsonEsc(lf.body) + "\",\"timestamp\":" + std::to_string(ts) +
            ",\"read\":false,\"status\":\"new\",\"source\":\"app\"}";
        gUploadingLocalKeys.push_back(lf.fbKey);
        batch.push_back({lf.fbKey, std::move(json)});
    }
    for (const auto& item : batch) {
        std::string oldKey = item.oldKey;
        FirebaseClient::rtdbPushAsync("feedback", item.json, [oldKey](const FirebaseClient::Response& r) {
            gUploadingLocalKeys.erase(std::remove(gUploadingLocalKeys.begin(), gUploadingLocalKeys.end(), oldKey),
                                      gUploadingLocalKeys.end());
            if (!r.ok) return;
            std::string newKey = FirebaseClient::jsonGetString(r.body, "name");
            if (newKey.empty()) return;

            std::vector<MsgReply> queuedReplies;
            for (auto& lf : A.localFeedbacks) {
                if (lf.fbKey == oldKey) {
                    lf.fbKey = newKey;
                    queuedReplies = lf.replies;
                    break;
                }
            }
            for (const auto& rp : queuedReplies) {
                std::string rjson = "{\"author\":\"" + jsonEsc(rp.author) + "\",\"text\":\"" + jsonEsc(rp.text) +
                                    "\",\"time\":\"" + jsonEsc(rp.time.empty() ? "Just now" : rp.time) +
                                    "\",\"timestamp\":" + std::to_string(rp.ts > 0 ? rp.ts : (long long)std::time(nullptr) * 1000LL) + "}";
                FirebaseClient::rtdbPushAsync("feedback/" + newKey + "/replies", rjson, {});
            }
            saveLocalFeedbackCache();
            rebuildInbox();
            showToast("Offline feedback synced", "Uploaded to Messages inbox & official website.", false);
        });
    }
}

static void handleSubmit() {
    A.err.clear();
    if (A.category < 0) { failValidation("Please choose a feedback type."); return; }
    std::string ph = trimStr(A.phoneF.s);
    std::string fullPhone;
    std::string countryCode;
    const Country& c = kCountries[A.country];
    if (!ph.empty()) {
        bool ok = ph.size() >= 6 && ph.size() <= 14;
        for (char ch : ph) if (ch < '0' || ch > '9') ok = false;
        if (!ok) { failValidation("Phone must be 6\xE2\x80\x93" "14 digits, or leave it blank."); return; }
        fullPhone = std::string(c.code) + " " + ph;
        countryCode = c.code;
    }
    std::string t = trimStr(A.fbF.s);
    if (cpCount(t) < FEEDBACK_MIN_LEN) { failValidation("Please add a bit more detail (at least 10 characters)."); return; }

    std::string name = trimStr(A.userName); if (name.empty()) name = "User";
    long long nowMs = (long long)std::time(nullptr) * 1000LL;
    std::string catLabel = kCatLabel[A.category];
    int ratingVal = A.rating;
    std::string json = "{\"senderName\":\"" + jsonEsc(name) + "\",\"category\":\"" + kCatId[A.category] + "\",\"rating\":" +
        (ratingVal > 0 ? std::to_string(ratingVal) : std::string("null")) + ",\"phone\":\"" + jsonEsc(fullPhone) +
        "\",\"countryCode\":\"" + jsonEsc(countryCode) + "\",\"text\":\"" + jsonEsc(t) + "\",\"timestamp\":" +
        std::to_string(nowMs) + ",\"read\":false,\"status\":\"new\",\"source\":\"app\"}";

    A.submitting = true; A.dd = false; setFocus(FO_NONE);
    uint64_t gen = ++A.fbGen;
    const char* failEnv = std::getenv("TM_FAIL");
    if (failEnv && *failEnv == '1') {
        A.submitting = false;
        showToast("Couldn't send feedback", "Simulated offline failure (TM_FAIL=1).");
        return;
    }
    FirebaseClient::rtdbPushAsync("feedback", json, [=](const FirebaseClient::Response& r) {
        std::string remoteKey = r.ok ? FirebaseClient::jsonGetString(r.body, "name") : "";
        bool syncedOnline = r.ok && !remoteKey.empty();

        InboxMsg fb;
        fb.isFeedback = true;
        fb.fbKey = syncedOnline ? remoteKey : ("local_" + std::to_string(nowMs));
        fb.from = name;
        fb.category = catLabel;
        fb.rating = ratingVal;
        fb.phone = fullPhone;
        fb.ts = nowMs;
        fb.time = "Just now";
        fb.body = t;
        fb.read = false;
        fb.title = "Feedback \xC2\xB7 " + catLabel + (ratingVal > 0 ? (" (" + std::to_string(ratingVal) + "/5)") : "");
        fb.tint = rgb(0x38BDF8);

        A.localFeedbacks.insert(A.localFeedbacks.begin(), fb);
        saveLocalFeedbackCache();
        rebuildInbox();
        if (!A.inbox.empty()) A.expandedMsgId = A.inbox.front().id;

        if (gen != A.fbGen) return;
        A.submitting = false;
        A.submitted = true;
        A.thanksT = 0;
        A.thanksTimer = 1.8f;

        if (syncedOnline) {
            showToast("Feedback sent", "Live in Messages inbox & official website.", false);
        } else if (r.isNetworkError) {
            showToast("No internet connection", "Feedback saved offline — will upload when back online.", true);
        } else {
            std::string detail = (r.httpCode == 404)
                ? "Queued locally (enable RTDB in Firebase Console)."
                : "Will upload to the website when back online.";
            showToast("Saved offline \xE2\x80\x94 queued", detail, true);
        }
    });
}
static void resetForm() {
    A.category = -1; A.rating = 0; A.phoneF.setText(""); A.fbF.setText(""); A.searchF.setText(""); A.err.clear();
    A.submitting = false; A.submitted = false; A.thanksT = 0; A.country = indiaIndex(); A.dd = false; A.lastQuery = "\x01";
    A.fbSc = Scroller(); A.ddSc = Scroller();
    for (int i = 0; i < 5; i++) A.starPop[i] = 1.f;
}
static void initInboxIfEmpty();
static void syncMessagesFromFirebase();
static void openRightPage(RightPage pg) {
    if (pg != RP_FEEDBACK && A.submitting) return;
    if (A.focus != FO_NAME) setFocus(FO_NONE);
    A.dd = false;
    A.replyTargetId = -1;
    A.rightPage = pg;
    A.rightOpenT = 0.f;
    if (pg == RP_MESSAGES) {
        initInboxIfEmpty();
        syncMessagesFromFirebase();
    } else if (pg == RP_FEEDBACK) {
        A.resetIn = -1;
    } else if (pg == RP_PRIVACY) {
        A.pvSc = Scroller();
    } else if (pg == RP_BADGES) {
        A.badgeSc = Scroller();
    }
}
static void closeRightPage() {
    if (A.rightPage == RP_FEEDBACK && A.submitting) return;
    if (A.rightPage == RP_FEEDBACK) {
        A.fbGen++;
        A.dd = false;
        A.resetIn = 0.35f;
    }
    A.replyTargetId = -1;
    if (A.focus != FO_NAME) setFocus(FO_NONE);
    A.rightPage = RP_NONE;
}
static void openFeedback() { openRightPage(A.rightPage == RP_FEEDBACK ? RP_NONE : RP_FEEDBACK); }
static void saveName() {
    std::string t = trimStr(A.nameF.s);
    if (!t.empty()) {
        if (t != A.userName) { A.userName = t; A.letterT = 0; A.avPulse = 1.f; }
        A.nameEditedByUser = true;
        saveUserConfig();
    } else A.nameF.setText(A.userName);
    A.editing = false; setFocus(FO_NONE);
}
static void startEdit() { A.nameF.setText(A.userName); A.editing = true; setFocus(FO_NAME); }
static void handlePrivacy() {
    if (PRIVACY_POLICY_URL && *PRIVACY_POLICY_URL) {
        if (!SDL_OpenURL(PRIVACY_POLICY_URL)) showToast("Couldn't open link", "Please check your internet connection.");
    } else {
        openRightPage(A.rightPage == RP_PRIVACY ? RP_NONE : RP_PRIVACY);
    }
}
static void pickCountry(int idx) { A.country = idx; A.dd = false; A.searchF.setText(""); A.lastQuery = "\x01"; setFocus(FO_NONE); }

static void submitReply();


// Forward-declared right-panel reply box geometry populated in buildRightLayout
static R gReplyInputR;

// caret placement from a click (using panel-appropriate pointer coords)
static R innerOf(int which) {
    switch (which) {
    case FO_NAME:     return R{L.nameField.x + 10, L.nameField.y + 2, L.nameField.w - 20, L.nameField.h - 4};
    case FO_PHONE:    return R{L.phoneInput.x + 10, L.phoneInput.y + 2, L.phoneInput.w - 20, L.phoneInput.h - 4};
    case FO_FEEDBACK: return R{L.fbBox.x + 12, L.fbBox.y + 10, L.fbBox.w - 24, L.fbBox.h - 20};
    case FO_REPLY:    return R{gReplyInputR.x + 10, gReplyInputR.y + 2, std::max(40.f, gReplyInputR.w - 20), std::max(16.f, gReplyInputR.h - 4)};
    default:          return R{L.ddSearch.x + 36, L.ddSearch.y + 4, L.ddSearch.w - 48, 33};
    }
}
static void placeCaret(Focus fo) {
    Field* f = nullptr; int kind = F_SANS; float size = 14.5f; float px = A.rmx, py = A.rmy;
    if (fo == FO_NAME) { f = &A.nameF; kind = F_SANS_B; size = 15.f; px = A.mx; py = A.my; }
    else if (fo == FO_PHONE) { f = &A.phoneF; size = 14.5f; }
    else if (fo == FO_FEEDBACK) { f = &A.fbF; size = 13.5f; }
    else if (fo == FO_REPLY) { f = &A.replyF; size = 12.5f; }
    else { f = &A.searchF; size = 13.5f; }
    R in = innerOf(fo);
    if (fo == FO_FEEDBACK) {
        auto& sp = f->lines(kind, size, in.w);
        if (sp.empty()) return;
        int li = std::clamp((int)std::floor((py - in.y + f->vscroll) / 19.f), 0, (int)sp.size() - 1);
        f->caret = colAtX(kind, size, f->s, sp[li], px - in.x);
    } else {
        f->caret = colAtX(kind, size, f->s, LineSpan{0, (int)f->s.size()}, px - in.x + f->hscroll);
    }
    f->blink = 0;
}

static std::string extractRawSubObj(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\"";
    size_t pos = json.find(pat);
    if (pos == std::string::npos) return "";
    pos = json.find(':', pos + pat.size());
    if (pos == std::string::npos) return "";
    size_t i = pos + 1;
    while (i < json.size() && (json[i] == ' ' || json[i] == '\t' || json[i] == '\r' || json[i] == '\n')) ++i;
    if (i >= json.size() || json[i] != '{') return "";
    int depth = 0; bool inStr = false, esc = false;
    size_t start = i;
    for (; i < json.size(); ++i) {
        char ch = json[i];
        if (inStr) { if (esc) esc = false; else if (ch == '\\') esc = true; else if (ch == '"') inStr = false; continue; }
        if (ch == '"') { inStr = true; continue; }
        if (ch == '{') ++depth;
        else if (ch == '}' && --depth == 0) return json.substr(start, i - start + 1);
    }
    return "";
}
static std::vector<MsgReply> parseRepliesObj(const std::string& rawObj) {
    std::vector<MsgReply> out;
    if (rawObj.empty() || rawObj == "null") return out;
    for (const auto& e : FirebaseClient::parseJsonObjectEntries(rawObj)) {
        std::string txt = FirebaseClient::jsonGetString(e.rawJson, "text");
        if (txt.empty()) continue;
        MsgReply r;
        r.key = e.key;
        r.author = FirebaseClient::jsonGetString(e.rawJson, "author", "User");
        r.text = txt;
        r.time = FirebaseClient::jsonGetString(e.rawJson, "time", "Reply");
        r.ts = FirebaseClient::jsonGetInt(e.rawJson, "timestamp", 0);
        out.push_back(std::move(r));
    }
    return out;
}
static std::string capWord(const std::string& s) {
    if (s.empty()) return s;
    std::string o = s; o[0] = (char)std::toupper((unsigned char)o[0]); return o;
}

static std::vector<InboxMsg> gRemoteMsgs, gRemoteFeedbacks;
static void syncUnreadFromInbox() {
    int cnt = 0;
    for (const auto& m : A.inbox) if (!m.read) cnt++;
    if (cnt != A.unread) { A.unread = cnt; A.badgeBump = 1.f; }
}
static void rebuildInbox(const std::vector<InboxMsg>* remoteMsgs, const std::vector<InboxMsg>* remoteFbs) {
    gWrapMsgVersion++;
    sWrapCache.clear();
    const std::vector<InboxMsg>& rm = remoteMsgs ? *remoteMsgs : gRemoteMsgs;
    const std::vector<InboxMsg>& rf = remoteFbs ? *remoteFbs : gRemoteFeedbacks;
    std::vector<InboxMsg> merged;
    int nextId = 1;

    // 1. Remote Firebase feedback first (newest)
    for (auto m : rf) { m.id = nextId++; merged.push_back(std::move(m)); }
    // 2. Local feedback entries not yet present in remote
    for (auto m : A.localFeedbacks) {
        bool dup = false;
        for (const auto& ex : merged) {
            if ((!m.fbKey.empty() && ex.fbKey == m.fbKey) || (m.ts > 0 && ex.ts == m.ts && ex.body == m.body)) {
                dup = true; break;
            }
        }
        if (!dup) { m.id = nextId++; merged.push_back(std::move(m)); }
    }
    // 3. Remote announcements / messages only (no hard-coded fallback messages)
    for (auto m : rm) { m.id = nextId++; merged.push_back(std::move(m)); }

    int prevExp = A.expandedMsgId;
    A.inbox = std::move(merged);
    if (A.inbox.empty()) A.expandedMsgId = -1;
    else if (prevExp <= 0) A.expandedMsgId = A.inbox.front().id;
    A.msgHv.assign(A.inbox.size(), 0.f);
    A.msgPr.assign(A.inbox.size(), 0.f);
    syncUnreadFromInbox();
}

static int gMsgSyncPending = 0;
static bool gMsgSyncAnyOk = false;
static bool gMsgLastNetErr = false;
static int gMsgLastHttpCode = 0;
static void syncMessagesFromFirebase() {
    initInboxIfEmpty();
    syncPendingLocalFeedbacks();
    if (A.msgSyncing) return;
    A.msgSyncing = true;
    A.msgSyncNote = "Syncing...";
    gMsgSyncPending = 2;
    gMsgSyncAnyOk = false;
    gMsgLastNetErr = false;
    gMsgLastHttpCode = 0;

    auto finishOne = []() {
        if (--gMsgSyncPending <= 0) {
            gMsgSyncPending = 0;
            A.msgSyncing = false;
            if (!gMsgSyncAnyOk) {
                A.msgSynced = false;
                if (gMsgLastHttpCode == 404) {
                    A.msgSyncNote = "RTDB off";
                } else if (gMsgLastNetErr) {
                    A.msgSyncNote = "No internet";
                    showToast("No internet connection", "Showing saved messages. Connect and tap retry to sync.", true);
                } else {
                    A.msgSyncNote = "Offline";
                }
            }
        }
    };

    // Fetch announcements + submitted feedback threads concurrently
    FirebaseClient::rtdbGetAsync("messages", [finishOne](const FirebaseClient::Response& r) {
        if (!r.ok) {
            gMsgLastHttpCode = r.httpCode;
            if (r.isNetworkError) gMsgLastNetErr = true;
            finishOne();
            return;
        }
        gMsgSyncAnyOk = true;
        A.msgSynced = true;
        A.msgSyncNote = "Synced";
        std::string trimmed = trimStr(r.body);
        gRemoteMsgs.clear();
        if (!trimmed.empty() && trimmed != "null") {
            auto entries = FirebaseClient::parseJsonObjectEntries(trimmed);
            static const Col kTints[4] = {rgb(0x34D399), rgb(0xFBBF24), rgb(0x38BDF8), rgb(0xA78BFA)};
            for (size_t i = entries.size(); i > 0; --i) {
                const auto& e = entries[i - 1];
                std::string title = FirebaseClient::jsonGetString(e.rawJson, "title");
                std::string body = FirebaseClient::jsonGetString(e.rawJson, "body");
                if (title.empty() && body.empty()) continue;
                InboxMsg m;
                m.isFeedback = false;
                m.fbKey = e.key;
                m.from = FirebaseClient::jsonGetString(e.rawJson, "from", "Typing Maestro");
                m.title = title.empty() ? "Announcement" : title;
                m.time = FirebaseClient::jsonGetString(e.rawJson, "time", "Now");
                m.body = body;
                m.read = FirebaseClient::jsonGetBool(e.rawJson, "read", false);
                m.tint = kTints[(i - 1) % 4];
                m.replies = parseRepliesObj(extractRawSubObj(e.rawJson, "replies"));
                gRemoteMsgs.push_back(std::move(m));
            }
        }
        rebuildInbox(&gRemoteMsgs, &gRemoteFeedbacks);
        finishOne();
    });

    FirebaseClient::rtdbGetAsync("feedback", [finishOne](const FirebaseClient::Response& r) {
        if (!r.ok) {
            gMsgLastHttpCode = r.httpCode;
            if (r.isNetworkError) gMsgLastNetErr = true;
            finishOne();
            return;
        }
        gMsgSyncAnyOk = true;
        A.msgSynced = true;
        A.msgSyncNote = "Synced";
        gRemoteFeedbacks.clear();
        std::string trimmed = trimStr(r.body);
        if (!trimmed.empty() && trimmed != "null") {
            auto entries = FirebaseClient::parseJsonObjectEntries(trimmed);
            for (size_t i = entries.size(); i > 0; --i) {
                const auto& e = entries[i - 1];
                std::string txt = FirebaseClient::jsonGetString(e.rawJson, "text");
                if (txt.empty()) continue;
                InboxMsg m;
                m.isFeedback = true;
                m.fbKey = e.key;
                m.from = FirebaseClient::jsonGetString(e.rawJson, "senderName", "Anonymous");
                m.category = capWord(FirebaseClient::jsonGetString(e.rawJson, "category", "Feedback"));
                m.rating = (int)FirebaseClient::jsonGetInt(e.rawJson, "rating", 0);
                m.phone = FirebaseClient::jsonGetString(e.rawJson, "phone");
                m.ts = FirebaseClient::jsonGetInt(e.rawJson, "timestamp", 0);
                m.body = txt;
                m.read = FirebaseClient::jsonGetBool(e.rawJson, "read", false);
                std::string src = lowerStr(FirebaseClient::jsonGetString(e.rawJson, "source"));
                m.time = (src == "website") ? "Website" : "App";
                m.title = "Feedback \xC2\xB7 " + m.category +
                          (m.rating > 0 ? (" (" + std::to_string(m.rating) + "/5)") : "");
                m.tint = rgb(0x38BDF8);
                m.replies = parseRepliesObj(extractRawSubObj(e.rawJson, "replies"));
                gRemoteFeedbacks.push_back(std::move(m));
            }
        }
        rebuildInbox(&gRemoteMsgs, &gRemoteFeedbacks);
        finishOne();
    });
}

static void initInboxIfEmpty() {
    if (!A.inbox.empty()) return;
    rebuildInbox();
}

static void submitReply() {
    std::string txt = trimStr(A.replyF.s);
    if (txt.empty()) { showToast("Reply is empty", "Type a reply before sending."); return; }
    std::string who = trimStr(A.userName);
    if (who.empty()) who = "User";
    long long nowMs = (long long)std::time(nullptr) * 1000LL;
    MsgReply rp{"", who, txt, "Just now", nowMs};

    InboxMsg* target = nullptr;
    for (auto& m : A.inbox) {
        if (m.id == A.replyTargetId) { target = &m; break; }
    }
    if (!target) {
        A.replyTargetId = -1;
        setFocus(FO_NONE);
        return;
    }

    target->replies.push_back(rp);
    target->read = true;
    auto matchAndAppend = [&](std::vector<InboxMsg>& vec) {
        for (auto& e : vec) {
            if ((!e.fbKey.empty() && e.fbKey == target->fbKey) ||
                (e.ts > 0 && e.ts == target->ts && e.body == target->body)) {
                e.replies.push_back(rp);
                e.read = true;
                break;
            }
        }
    };
    matchAndAppend(A.localFeedbacks);
    matchAndAppend(target->isFeedback ? gRemoteFeedbacks : gRemoteMsgs);
    saveLocalFeedbackCache();

    if (!target->fbKey.empty() && target->fbKey.rfind("local_", 0) != 0) {
        std::string path = std::string(target->isFeedback ? "feedback/" : "messages/") + target->fbKey + "/replies";
        std::string json = "{\"author\":\"" + jsonEsc(who) + "\",\"text\":\"" + jsonEsc(txt) +
                           "\",\"time\":\"Just now\",\"timestamp\":" + std::to_string(nowMs) + "}";
        FirebaseClient::rtdbPushAsync(path, json, [](const FirebaseClient::Response& res) {
            if (!res.ok) {
                if (res.isNetworkError) showToast("No internet connection", "Reply saved locally on this device.", true);
                else if (res.httpCode == 404) showToast("Reply saved locally", "Enable Firebase RTDB to sync replies online.", true);
                else showToast("Reply saved locally", "Could not sync reply right now.", true);
            }
        });
    }
    syncUnreadFromInbox();
    A.replyF.setText("");
    A.replyTargetId = -1;
    setFocus(FO_NONE);
    showToast("Reply posted", "Saved as " + who + ".", false);
}

static void buildRightLayout(float W, float H);
static void scrollToBadgeCard(int bIdx);
static void activate(int id) {
    switch (id) {
    case W_BACK: A.open = false; closeRightPage(); setFocus(FO_NONE); break;
    case W_AVATAR: A.avPulse = 1.f; A.badgeBump = 1.f; break;
    case W_EDIT: case W_EDITNAME: startEdit(); break;
    case W_GEAR: showToast("Settings", "Settings are coming soon.", false); break;
    case W_STAT0: case W_STAT1: case W_STAT2: A.statPulse[id - W_STAT0] = 1.f; break;
    case W_BADGES_ALL:
        A.badgeFilter = 0;
        A.selectedBadge = -1;
        openRightPage(A.rightPage == RP_BADGES ? RP_NONE : RP_BADGES);
        break;
    case W_ACH0: case W_ACH1: case W_ACH2: case W_ACH3: case W_ACH4: case W_ACH5: case W_ACH6: case W_ACH7: case W_ACH8: {
        int slot = id - W_ACH0;
        int bIdx = L.achBadgeIdx[slot];
        A.selectedBadge = bIdx;
        A.badgeFilter = 0;
        openRightPage(RP_BADGES);
        scrollToBadgeCard(bIdx);
        break;
    }
    case W_NAMEFIELD: setFocus(FO_NAME); placeCaret(FO_NAME); break;
    case W_SAVE: saveName(); break;
    case W_MSG: openRightPage(A.rightPage == RP_MESSAGES ? RP_NONE : RP_MESSAGES); break;
    case W_FB: openFeedback(); break;
    case W_PRIV: handlePrivacy(); break;
    case W_WEB:
        if (!*OFFICIAL_WEBSITE_URL) showToast("Website not set", "The official link has not been added yet.");
        else if (!SDL_OpenURL(OFFICIAL_WEBSITE_URL)) showToast("Couldn't open link", "Please check your internet connection.");
        break;
    default: break;
    }
}

static bool widgetHas(int id, float x, float y) {
    if (!L.on[id] || !L.rect[id].has(x, y)) return false;
    return !L.clipOn[id] || L.clip[id].has(x, y);
}
static int hitTest(float x, float y) {
    static const int base[] = {W_BACK, W_GEAR, W_SAVE, W_NAMEFIELD, W_EDIT, W_EDITNAME, W_BADGES_ALL, W_MSG, W_FB, W_PRIV, W_WEB,
                               W_ACH0, W_ACH1, W_ACH2, W_ACH3, W_ACH4, W_ACH5, W_ACH6, W_ACH7, W_ACH8, W_STAT0, W_STAT1, W_STAT2, W_AVATAR};
    for (int id : base) if (widgetHas(id, x, y)) return id;
    return -1;
}
static Scroller* scrollerAt(float x, float y, float& mx) {
    if (L.scrollR.has(x, y)) { mx = L.scrollMax; return &A.mainSc; }
    return nullptr;
}
static float gDragMax = 0;
static void setPtr(float pxX, float pxY, bool touch) { A.mx = pxX / G.sc; A.my = pxY / G.sc; A.ptrTouch = touch; A.ptrActive = true; }
static void onDown(uint64_t evTs) {
    A.down = true; A.dragStarted = false; A.downX = A.mx; A.downY = A.my; A.lastY = A.my; A.dragV = 0; A.lastTs = evTs;
    A.pressId = hitTest(A.mx, A.my);
    A.dragSc = scrollerAt(A.mx, A.my, gDragMax);
    if (A.dragSc) { A.dragSc->fling = false; A.dragSc->vel = 0; A.dragSc->target = A.dragSc->pos; }
}
static void onMove(uint64_t evTs) {
    if (!A.down || !A.dragSc) return;
    if (!A.dragStarted && std::hypot(A.mx - A.downX, A.my - A.downY) > 9.f) {
        A.dragStarted = true; A.dragSc->dragging = true; A.pressId = -1;
    }
    if (A.dragStarted) {
        float dy = A.my - A.lastY;
        A.dragSc->dragBy(dy, gDragMax);
        if (evTs > A.lastTs) {
            float dts = std::max(1e-3f, (float)(evTs - A.lastTs) * 1e-9f);
            A.dragV = lerpf(A.dragV, -dy / dts, 0.4f);
            A.lastTs = evTs;
        }
        A.lastY = A.my;
    }
}
static void onUp() {
    if (!A.down) return;
    A.down = false;
    if (A.dragStarted && A.dragSc) {
        A.dragSc->dragging = false;
        if (std::fabs(A.dragV) > 60.f) { A.dragSc->vel = clampf(A.dragV, -4500.f, 4500.f); A.dragSc->fling = true; }
        else A.dragSc->target = A.dragSc->pos;
    } else {
        int id = hitTest(A.mx, A.my);
        if (id >= 0 && id == A.pressId) activate(id);
        else if (id < 0) setFocus(FO_NONE);
    }
    A.dragSc = nullptr; A.dragStarted = false; A.pressId = -1;
    if (A.ptrTouch) A.ptrActive = false;
}

static void keyEdit(Field& f, SDL_Keycode k, SDL_Keymod mod) {
    bool ctrl = (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
    if (ctrl && k == SDLK_V) { if (char* t = SDL_GetClipboardText()) { f.insert(t); SDL_free(t); } return; }
    switch (k) {
    case SDLK_BACKSPACE: f.backspace(); break;
    case SDLK_DELETE: f.del(); break;
    case SDLK_LEFT: f.left(); break;
    case SDLK_RIGHT: f.right(); break;
    case SDLK_HOME: if (f.multi) { auto& sp = f.lines(F_SANS, 13.5f, innerOf(FO_FEEDBACK).w); f.caret = sp[lineOfCaret(sp, f.caret)].s; } else f.caret = 0; f.blink = 0; break;
    case SDLK_END: if (f.multi) { auto& sp = f.lines(F_SANS, 13.5f, innerOf(FO_FEEDBACK).w); int e = sp[lineOfCaret(sp, f.caret)].e; if (e > 0 && e <= (int)f.s.size() && f.s[e - 1] == '\n') e--; f.caret = e; } else f.caret = (int)f.s.size(); f.blink = 0; break;
    case SDLK_UP: case SDLK_DOWN:
        if (f.multi) {
            float w = innerOf(FO_FEEDBACK).w;
            auto& sp = f.lines(F_SANS, 13.5f, w);
            int li = lineOfCaret(sp, f.caret), to = li + (k == SDLK_DOWN ? 1 : -1);
            if (to >= 0 && to < (int)sp.size()) {
                float x = twRaw(F_SANS, 13.5f, f.s.substr(sp[li].s, f.caret - sp[li].s));
                f.caret = colAtX(F_SANS, 13.5f, f.s, sp[to], x); f.blink = 0;
            }
        }
        break;
    default: break;
    }
}
static void handleKey(const SDL_KeyboardEvent& k) {
    SDL_Keycode key = k.key; SDL_Keymod mod = k.mod;
    bool ctrl = (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
    if (key == SDLK_ESCAPE || key == SDLK_AC_BACK) {
        if (A.dd) { A.dd = false; setFocus(FO_NONE); }
        else if (A.focus == FO_REPLY || A.replyTargetId >= 0) { A.replyTargetId = -1; setFocus(FO_NONE); }
        else if (A.editing) { A.editing = false; setFocus(FO_NONE); }
        else if (A.rightPage != RP_NONE) { closeRightPage(); }
        else { A.open = false; closeRightPage(); setFocus(FO_NONE); }
        return;
    }
    if (Field* f = focusedField()) {
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            if (A.focus == FO_NAME) saveName();
            else if (A.focus == FO_PHONE) { setFocus(FO_FEEDBACK); revealInBody(L.fbBox); }
            else if (A.focus == FO_FEEDBACK) { if (ctrl) handleSubmit(); else f->insert("\n"); }
            else if (A.focus == FO_SEARCH) { auto& fl = filteredCountries(); if (!fl.empty()) pickCountry(fl[0]); }
            else if (A.focus == FO_REPLY) submitReply();
            return;
        }
        if (key == SDLK_TAB) {
            if (A.focus == FO_PHONE) { setFocus(FO_FEEDBACK); revealInBody(L.fbBox); }
            else if (A.focus == FO_FEEDBACK) { setFocus(FO_PHONE); revealInBody(L.phoneRow); }
            return;
        }
        keyEdit(*f, key, mod);
        return;
    }
    float page = L.scrollR.h * 0.85f;
    if (key == SDLK_DOWN) A.mainSc.wheel(60, L.scrollMax);
    else if (key == SDLK_UP) A.mainSc.wheel(-60, L.scrollMax);
    else if (key == SDLK_PAGEDOWN || key == SDLK_SPACE) A.mainSc.wheel(page, L.scrollMax);
    else if (key == SDLK_PAGEUP) A.mainSc.wheel(-page, L.scrollMax);
    else if (key == SDLK_HOME) A.mainSc.jumpTo(0);
    else if (key == SDLK_END) A.mainSc.jumpTo(L.scrollMax);
    else if (!k.repeat && key == SDLK_E) startEdit();
    else if (!k.repeat && key == SDLK_F) openFeedback();
    else if (!k.repeat && key == SDLK_P) handlePrivacy();
    else if (!k.repeat && key == SDLK_B) { A.badgeFilter = 0; openRightPage(RP_BADGES); }
    else if (!k.repeat && key == SDLK_R) A.time = 0;
    else if (!k.repeat && key == SDLK_L) A.lite = !A.lite;
}

// ============================================================================
// 9. UNIFIED RIGHT-PANEL VIEWS (Messages, Feedback, Privacy, Badges) + EMBED
// ============================================================================

static float uiFactor(float lw, float lh) {
    // Portrait phone screens & compact embedded panes keep readable scale while scrolling vertically.
    const bool portraitPhone = (lh > lw * 1.45f);
    const float denomW = portraitPhone ? 410.f : (lw < 480.f ? 465.f : 505.f);
    const float denomH = portraitPhone ? 520.f : 520.f;
    float f = clampf(std::min(lw / denomW, lh / denomH), 0.90f, 3.8f);
    return std::round(f * 20.f) / 20.f;
}
static float msgFactor(float rw, float rh) {
    float f = clampf(std::min(rw / 370.f, rh / 500.f), 0.90f, 3.6f);
    return std::round(f * 20.f) / 20.f;
}
static void updateAnims(float dt) {
    A.modeT = expSmooth(A.modeT, (float)A.mode, 5.5f, dt);
    A.editT = expSmooth(A.editT, A.editing ? 1.f : 0.f, 10.f, dt);
    A.letterT = std::min(1.f, A.letterT + dt / 0.55f);
    for (int i = 0; i < 3; i++) A.statPulse[i] *= std::exp(-4.f * dt);
    A.letterPop = lerpf(0.55f, 1.f, easeOutBackSoft(A.letterT));
    A.avPulse *= std::exp(-3.2f * dt); A.badgeBump *= std::exp(-4.f * dt); A.shake *= std::exp(-5.f * dt);
    const Focus fs[5] = {FO_NAME, FO_PHONE, FO_FEEDBACK, FO_SEARCH, FO_REPLY};
    for (int i = 0; i < 5; i++) A.fT[i] = expSmooth(A.fT[i], A.focus == fs[i] ? 1.f : 0.f, 16.f, dt);
    for (int i = 0; i < 3; i++) A.chipT[i] = expSmooth(A.chipT[i], A.category == i ? 1.f : 0.f, 14.f, dt);
    for (int i = 0; i < 5; i++) {
        A.starT[i] = expSmooth(A.starT[i], A.rating > i ? 1.f : 0.f, 12.f, dt);
        A.starPop[i] = expSmooth(A.starPop[i], 1.f, 11.f, dt);
    }
    A.errT = expSmooth(A.errT, A.err.empty() ? 0.f : 1.f, 14.f, dt);
    float errTarget = A.err.empty() ? 0.f : std::max(34.f, (float)L.errLines.size() * 18.f + 16.f);
    A.errH = expSmooth(A.errH, errTarget, 16.f, dt); if (std::fabs(A.errH - errTarget) < 0.3f) A.errH = errTarget;
    float ddTarget = A.dd ? 41.f + L.ddListH : 0.f;
    A.ddH = expSmooth(A.ddH, ddTarget, 18.f, dt); if (std::fabs(A.ddH - ddTarget) < 0.4f) A.ddH = ddTarget;
    A.ddT = expSmooth(A.ddT, A.dd ? 1.f : 0.f, 14.f, dt);
    if (A.submitted) A.thanksT = std::min(1.f, A.thanksT + dt / 1.1f);
    if (A.submitted && A.thanksTimer > 0) {
        A.thanksTimer -= dt;
        if (A.thanksTimer <= 0) {
            if (A.rightPage == RP_FEEDBACK) A.rightPage = RP_NONE;
            setFocus(FO_NONE);
            A.resetIn = 0.35f;
        }
    }
    if (A.resetIn >= 0) { A.resetIn -= dt; if (A.resetIn < 0) { resetForm(); A.resetIn = -1; } }
    A.toastLeft = std::max(0.f, A.toastLeft - dt);
    A.toastA = expSmooth(A.toastA, A.toastLeft > 0 ? 1.f : 0.f, 12.f, dt);
    for (Field* f : {&A.nameF, &A.phoneF, &A.fbF, &A.searchF, &A.replyF}) f->blink += dt;
    A.mainSc.update(dt, L.scrollMax);
}
static void updateHover(float dt) {
    A.hovered = (A.ptrActive && !A.dragStarted) ? hitTest(A.mx, A.my) : -1;
    for (int i = 0; i < W_COUNT; i++) {
        float h = (A.hovered == i && !A.ptrTouch) ? 1.f : 0.f;
        float p = (A.down && A.pressId == i && A.hovered == i) ? 1.f : 0.f;
        A.hv[i] = expSmooth(A.hv[i], h, 14.f, dt);
        A.pr[i] = expSmooth(A.pr[i], p, p > 0.5f ? 32.f : 16.f, dt);
    }
    if (A.ptrActive && !A.ptrTouch) {
        int want = (A.hovered == W_NAMEFIELD) ? 2 : (A.hovered >= 0 ? 1 : 0);
        if (want != A.curState) {
            SDL_Cursor* cur = (want == 2 ? A.curText : want == 1 ? A.curPointer : A.curDefault);
            if (cur) { A.curState = want; SDL_SetCursor(cur); }
        }
    }
}

// ---- Unified Right-Panel Layout ---------------------------------------------------------------
struct RightHit { R r; R clip; bool hasClip = false; int id; int idx = -1; };
struct RightLayout {
    float W = 0, H = 0, topH = 54.f, filterY = 64.f, listTop = 104.f, scrollMax = 0, contentH = 0;
    R closeBtn, markBtn, syncBtn, tab[3], listR;
    std::vector<RightHit> hits;
    // messages
    std::vector<int> visIdx;
    std::vector<R> cardR;
    std::vector<R> replyBtnR;
    std::vector<std::vector<std::string>> cardLines;
    std::vector<std::vector<std::vector<std::string>>> replyLines;
    R replyInputR, replySendR, replyCancelR;
    // badges showcase
    int bCountAll = kBadgeTotal, bCountCont = 0, bCountDone = 0;
    std::vector<BadgeEval> bAll;
    std::vector<int> bVisIdx;
    std::vector<R> bCardR;
    std::vector<std::vector<std::string>> bDescLines;
} RL;

static void addRightHit(int id, const R& r, int idx = -1) { RL.hits.push_back({r, R{}, false, id, idx}); }
static void addRightHitClip(int id, const R& r, const R& clip, int idx = -1) { RL.hits.push_back({r, clip, true, id, idx}); }

// phone number is shown only on feedback sent from this device
static bool showPhone(const InboxMsg& m) {
    if (!m.isFeedback || m.phone.empty()) return false;
    for (const auto& lf : A.localFeedbacks) if (!lf.fbKey.empty() && lf.fbKey == m.fbKey) return true;
    return false;
}
static void buildRightLayout(float W, float H) {
    RL.W = W; RL.H = H; RL.topH = 54.f;
    RL.hits.clear();
    RL.closeBtn = {W - 14.f - 36.f, 9.f, 36.f, 36.f};
    addRightHit(RW_CLOSE, {W - 14.f - 44.f, 5.f, 44.f, 44.f});

    if (A.rightPage == RP_MESSAGES) {
        std::string markLbl = "Read all";
        float mw = tw(F_SANS_B, 11.f, markLbl) + 18.f;
        RL.markBtn = {RL.closeBtn.x - 6.f - mw, 11.f, mw, 32.f};
        if (A.unread > 0) addRightHit(RW_MARK, {RL.markBtn.x - 4.f, 5.f, RL.markBtn.w + 8.f, 44.f});

        std::string syncLbl = A.msgSyncNote.empty() ? "Sync" : A.msgSyncNote;
        float sw = tw(F_SANS_B, 10.5f, syncLbl) + 18.f;
        float syncRight = (A.unread > 0) ? (RL.markBtn.x - 6.f) : (RL.closeBtn.x - 6.f);
        RL.syncBtn = {syncRight - sw, 11.f, sw, 32.f};
        addRightHit(RW_SYNC, {RL.syncBtn.x - 4.f, 5.f, RL.syncBtn.w + 8.f, 44.f});

        RL.filterY = RL.topH + 10.f;
        std::string allLbl = "All (" + std::to_string(A.inbox.size()) + ")";
        std::string unLbl = "Unread (" + std::to_string(A.unread) + ")";
        float wAll = tw(F_SANS_B, 11.5f, allLbl) + 24.f;
        float wUn = tw(F_SANS_B, 11.5f, unLbl) + 24.f;
        RL.tab[0] = {14.f, RL.filterY, wAll, 32.f};
        RL.tab[1] = {RL.tab[0].right() + 8.f, RL.filterY, wUn, 32.f};
        addRightHit(RW_TAB0, {RL.tab[0].x, RL.tab[0].y - 4.f, RL.tab[0].w, 42.f});
        addRightHit(RW_TAB1, {RL.tab[1].x, RL.tab[1].y - 4.f, RL.tab[1].w, 42.f});

        RL.listTop = RL.filterY + 32.f + 10.f;
        RL.listR = {0.f, RL.listTop, W, std::max(40.f, H - RL.listTop)};

        RL.visIdx.clear(); RL.cardR.clear(); RL.replyBtnR.clear(); RL.cardLines.clear(); RL.replyLines.clear();
        RL.replyInputR = RL.replySendR = RL.replyCancelR = R{};
        float cardW = std::max(120.f, W - 28.f), innerW = std::max(80.f, cardW - 28.f);
        float sp = A.msgSc.snapped(), y = RL.listTop + 2.f - sp, startY = y;
        for (size_t i = 0; i < A.inbox.size(); ++i) {
            const InboxMsg& m = A.inbox[i];
            if (A.msgUnreadOnly && m.read) continue;
            bool exp = (m.id == A.expandedMsgId);
            auto& cw = sWrapCache[m.id];
            if (cw.ver != gWrapMsgVersion || std::fabs(cw.innerW - innerW) > 0.5f || cw.replyCount != m.replies.size()) {
                cw.ver = gWrapMsgVersion; cw.innerW = innerW; cw.replyCount = m.replies.size();
                cw.body = wrapText(F_SANS, 12.f, m.body, innerW);
                cw.replies.clear();
                for (const auto& rp : m.replies) {
                    cw.replies.push_back(wrapText(F_SANS, 11.5f, rp.text, std::max(60.f, innerW - 20.f)));
                }
            }
            const auto& lines = cw.body;
            int showLines = exp ? (int)lines.size() : std::min(2, (int)lines.size());
            float extraH = 0.f;
            if (exp) {
                if (showPhone(m)) extraH += 18.f;
                for (const auto& rl : cw.replies) extraH += 22.f + rl.size() * 16.f + 8.f;
                if (A.replyTargetId == m.id) extraH += 88.f;
                else extraH += 36.f;
            }
            float ch = 14.f + 16.f + 6.f + 18.f + 6.f + showLines * 17.5f + extraH + 12.f;
            RL.visIdx.push_back((int)i);
            R cr{14.f, y, cardW, ch};
            RL.cardR.push_back(cr);
            RL.cardLines.push_back(lines);
            RL.replyLines.push_back(exp ? cw.replies : std::vector<std::vector<std::string>>{});

            R rbtn{};
            if (exp) {
                if (A.replyTargetId == m.id) {
                    float boxY = cr.bottom() - 88.f;
                    RL.replyInputR = R{cr.x + 14.f, boxY, innerW, 38.f};
                    gReplyInputR = RL.replyInputR;
                    RL.replySendR = R{cr.right() - 14.f - 68.f, boxY + 44.f, 68.f, 34.f};
                    RL.replyCancelR = R{RL.replySendR.x - 8.f - 68.f, boxY + 44.f, 68.f, 34.f};
                    addRightHitClip(RW_REPLY_INPUT, RL.replyInputR, RL.listR);
                    addRightHitClip(RW_REPLY_SEND, {RL.replySendR.x, RL.replySendR.y - 4.f, RL.replySendR.w, 42.f}, RL.listR);
                    addRightHitClip(RW_REPLY_CANCEL, {RL.replyCancelR.x, RL.replyCancelR.y - 4.f, RL.replyCancelR.w, 42.f}, RL.listR);
                } else {
                    float bw = 76.f;
                    rbtn = R{cr.right() - 14.f - bw, cr.bottom() - 38.f, bw, 30.f};
                    addRightHitClip(RW_REPLY_BTN, {rbtn.x - 4.f, rbtn.y - 6.f, rbtn.w + 8.f, 42.f}, RL.listR, (int)i);
                }
            }
            RL.replyBtnR.push_back(rbtn);
            addRightHitClip(RW_ITEM, cr, RL.listR, (int)i);
            y += ch + 10.f;
        }
        RL.contentH = std::max(0.f, (y - startY) + 12.f);
        RL.scrollMax = std::max(0.f, RL.contentH - RL.listR.h);
    } else if (A.rightPage == RP_FEEDBACK) {
        L.body = {14.f, RL.topH + 8.f, std::max(140.f, W - 28.f), std::max(100.f, H - RL.topH - 16.f)};
        RL.listR = L.body;
        L.innerW = std::max(120.f, L.body.w - 28.f);

        float y = 2.f;
        // Card 1: Category (3 equal tactile cards) + Rating stars
        float c1Top = y;
        y += 14.f;
        L.yCatLabel = y; y += 20.f;
        float chipGap = 8.f;
        float chipW = (L.innerW - 2.f * chipGap) / 3.f;
        float chipY0 = y;
        float chipH = 62.f;
        y += chipH + 22.f;
        L.yRateLabel = y; y += 24.f;
        float rateY = y;
        float rateH = 56.f;
        y += rateH + 14.f;
        float c1H = y - c1Top;
        y += 12.f;

        // Card 2: Your feedback text (primary focus)
        float c2Top = y;
        y += 14.f;
        L.yFbLabel = y; y += 22.f;
        int fbLines = (int)A.fbF.lines(F_SANS, 13.5f, L.innerW - 24).size();
        float fbH = clampf(fbLines * 19.f + 22.f + 3.f, 108.f, 185.f);
        float fbY = y; y += fbH + 26.f;
        float c2H = y - c2Top;
        y += 12.f;

        // Card 3: Optional phone number
        float c3Top = y;
        y += 14.f;
        L.yPhoneLabel = y; y += 22.f;
        float phoneY = y; y += 44.f + 24.f;
        float c3H = y - c3Top;
        y += 12.f;

        std::string errTxt = A.err;
        static std::string errKey; static float errW = -1;
        if (errKey != errTxt || std::fabs(errW - L.innerW) > 0.5f) {
            errKey = errTxt; errW = L.innerW; L.errLines.clear();
            if (!errTxt.empty()) L.errLines = wrapText(F_SANS_B, 12.f, errTxt, std::max(80.f, L.body.w - 44.f));
        }
        L.yErr = y; y += A.errH;
        y += (A.errH > 1.f ? 14.f : 2.f);
        float subY = y; y += 48.f + 14.f;

        auto& fl = filteredCountries();
        L.ddListH = std::min(190.f, std::max(44.f, fl.size() * 40.f));
        float ddNeed = phoneY + 44 + 5 + A.ddH + 14;
        L.fbScrollContent = std::max(y, ddNeed);
        RL.contentH = L.fbScrollContent;
        RL.scrollMax = std::max(0.f, L.fbScrollContent - L.body.h);

        static float thanksW = -1;
        if (std::fabs(thanksW - L.innerW) > 0.5f) {
            thanksW = L.innerW;
            L.thanksLines = wrapText(F_SANS, 13.f, THANKS_TXT, L.innerW);
        }

        float sp = A.fbSc.snapped(), by = L.body.y - sp;
        float cx = L.body.x + 14.f;
        L.fbTypeCard = {L.body.x, by + c1Top, L.body.w, c1H};
        L.fbMsgCard = {L.body.x, by + c2Top, L.body.w, c2H};
        L.fbPhoneCard = {L.body.x, by + c3Top, L.body.w, c3H};
        for (int i = 0; i < 3; i++) {
            L.chip[i] = {cx + i * (chipW + chipGap), by + chipY0, chipW, chipH};
        }
        L.ratingBox = {cx, by + rateY, L.innerW, rateH};
        float starStep = std::min(44.f, (L.innerW - 20.f) / 5.f);
        float starStart = L.ratingBox.cx() - starStep * 2.5f;
        for (int i = 0; i < 5; i++) {
            L.star[i] = {starStart + i * starStep + (starStep - 36.f) * 0.5f, L.ratingBox.y + 8.f, 36.f, 40.f};
        }
        L.fbBox = {cx, by + fbY, L.innerW, fbH};
        L.phoneRow = {cx, by + phoneY, L.innerW, 44.f};
        float cbW = 10 * 2 + 28 + 6 + tw(F_SANS_B, 13.5f, kCountries[A.country].code) + 7 + 10;
        L.countryBtn = {L.phoneRow.x, L.phoneRow.y, cbW, 44.f};
        L.phoneInput = {L.phoneRow.x + cbW, L.phoneRow.y, L.phoneRow.w - cbW, 44.f};
        L.submit = {L.body.x, by + subY, L.body.w, 48.f};
        L.yCatLabel += by; L.yRateLabel += by; L.yPhoneLabel += by; L.yFbLabel += by; L.yErr += by;

        L.ddBox = {L.phoneRow.x, L.phoneRow.bottom() + 5, L.innerW, A.ddH};
        L.ddSearch = {L.ddBox.x, L.ddBox.y, L.ddBox.w, std::min(40.f, A.ddH)};
        L.ddList = {L.ddBox.x, L.ddBox.y + 40, L.ddBox.w, std::max(0.f, A.ddH - 40)};

        if (!A.submitted) {
            if (A.dd && A.ddH > 30.f) {
                addRightHitClip(RW_DD_SEARCH, L.ddSearch, isect(L.ddBox, L.body));
                addRightHitClip(RW_DD_LIST, L.ddList, isect(L.ddList, L.body));
            }
            addRightHitClip(RW_SUBMIT, L.submit, L.body);
            for (int i = 0; i < 3; i++) addRightHitClip(RW_CAT0 + i, L.chip[i], L.body);
            for (int i = 0; i < 5; i++) addRightHitClip(RW_STAR0 + i, {L.star[i].x - 2.f, L.star[i].y - 2.f, 40.f, 44.f}, L.body);
            addRightHitClip(RW_COUNTRY, L.countryBtn, L.body);
            addRightHitClip(RW_PHONE, L.phoneInput, L.body);
            addRightHitClip(RW_FBTEXT, L.fbBox, L.body);
            addRightHit(RW_BODY, L.body);
        }
    } else if (A.rightPage == RP_PRIVACY) {
        RL.listTop = RL.topH + 10.f;
        RL.listR = {14.f, RL.listTop, std::max(140.f, W - 28.f), std::max(80.f, H - RL.listTop - 14.f)};
        float innerW = std::max(100.f, RL.listR.w - 32.f);
        if (std::fabs(L.pvW - innerW) > 0.5f || (int)L.pvSections.size() != kPrivacySectionCount) {
            L.pvW = innerW;
            L.pvSections.clear();
            L.pvSections.reserve(kPrivacySectionCount);
            for (int i = 0; i < kPrivacySectionCount; ++i) {
                L.pvSections.push_back(wrapText(F_SANS, 12.6f, kPrivacySections[i].body, innerW));
            }
        }
        float totalH = 14.f;
        for (int i = 0; i < kPrivacySectionCount; ++i) {
            totalH += 20.f + (float)L.pvSections[i].size() * 19.f + (i + 1 < kPrivacySectionCount ? 14.f : 12.f);
        }
        L.pvContent = totalH;
        RL.contentH = L.pvContent;
        float viewH = std::max(40.f, RL.listR.h - 24.f);
        RL.scrollMax = std::max(0.f, L.pvContent - viewH);
    } else if (A.rightPage == RP_BADGES) {
        RL.bAll = evaluateBadgesCached();
        RL.bCountAll = kBadgeTotal; RL.bCountCont = 0; RL.bCountDone = 0;
        for (const auto& b : RL.bAll) { if (b.unlocked) RL.bCountDone++; else RL.bCountCont++; }

        RL.filterY = RL.topH + 10.f;
        std::string t0 = "All (" + std::to_string(RL.bCountAll) + ")";
        std::string t1 = "Continue (" + std::to_string(RL.bCountCont) + ")";
        std::string t2 = "Done (" + std::to_string(RL.bCountDone) + ")";
        float w0 = tw(F_SANS_B, 11.f, t0) + 18.f;
        float w1 = tw(F_SANS_B, 11.f, t1) + 18.f;
        float w2 = tw(F_SANS_B, 11.f, t2) + 18.f;
        float maxRowW = W - 14.f;
        RL.tab[0] = {14.f, RL.filterY, w0, 30.f};
        RL.tab[1] = {RL.tab[0].right() + 6.f, RL.filterY, w1, 30.f};
        if (RL.tab[1].right() + 6.f + w2 > maxRowW) {
            RL.tab[2] = {14.f, RL.filterY + 36.f, w2, 30.f};
            RL.listTop = RL.filterY + 66.f + 10.f;
        } else {
            RL.tab[2] = {RL.tab[1].right() + 6.f, RL.filterY, w2, 30.f};
            RL.listTop = RL.filterY + 30.f + 10.f;
        }
        addRightHit(RW_TAB0, {RL.tab[0].x, RL.tab[0].y - 5.f, RL.tab[0].w, 40.f});
        addRightHit(RW_TAB1, {RL.tab[1].x, RL.tab[1].y - 5.f, RL.tab[1].w, 40.f});
        addRightHit(RW_TAB2, {RL.tab[2].x, RL.tab[2].y - 5.f, RL.tab[2].w, 40.f});

        RL.listR = {0.f, RL.listTop, W, std::max(40.f, H - RL.listTop)};

        RL.bVisIdx.clear(); RL.bCardR.clear(); RL.bDescLines.clear();
        for (const auto& b : RL.bAll) {
            if (A.badgeFilter == 1 && b.unlocked) continue;
            if (A.badgeFilter == 2 && !b.unlocked) continue;
            RL.bVisIdx.push_back(b.id);
        }
        if (A.badgeFilter == 0) {
            std::stable_sort(RL.bVisIdx.begin(), RL.bVisIdx.end(), [&](int a, int b) {
                if (RL.bAll[a].unlocked != RL.bAll[b].unlocked) return !RL.bAll[a].unlocked;
                if (!RL.bAll[a].unlocked && std::fabs(RL.bAll[a].pct - RL.bAll[b].pct) > 0.005f)
                    return RL.bAll[a].pct > RL.bAll[b].pct;
                return a < b;
            });
        }
        float cardW = std::max(120.f, W - 28.f), ch = 68.f;
        float sp = A.badgeSc.snapped(), y = RL.listTop + 2.f - sp, startY = y;
        for (int bIdx : RL.bVisIdx) {
            R cr{14.f, y, cardW, ch};
            RL.bCardR.push_back(cr);
            addRightHitClip(RW_ITEM, cr, RL.listR, bIdx);
            y += ch + 8.f;
        }
        RL.contentH = std::max(0.f, (y - startY) + 10.f);
        RL.scrollMax = std::max(0.f, RL.contentH - RL.listR.h);
    }
}

static void scrollToBadgeCard(int bIdx) {
    float savedSc = G.sc; int savedW = G.pxW, savedH = G.pxH;
    G.sc = std::max(0.5f, gRightSc); G.pxW = gRightPxW; G.pxH = gRightPxH;
    buildRightLayout(gRightPxW / std::max(0.5f, gRightSc), gRightPxH / std::max(0.5f, gRightSc));
    G.sc = savedSc; G.pxW = savedW; G.pxH = savedH;
    int visRow = 0;
    for (size_t k = 0; k < RL.bVisIdx.size(); ++k) {
        if (RL.bVisIdx[k] == bIdx) { visRow = (int)k; break; }
    }
    A.badgeSc.jumpTo(clampf(visRow * 76.f - 80.f, 0.f, RL.scrollMax));
}

static int rightHitTest(float x, float y, int* outIdx = nullptr) {
    for (const auto& h : RL.hits) {
        if (!h.r.has(x, y)) continue;
        if (h.hasClip && !h.clip.has(x, y)) continue;
        if (outIdx) *outIdx = h.idx;
        return h.id;
    }
    if (outIdx) *outIdx = -1;
    return -1;
}
static Scroller* rightScrollerAt(float x, float y, float& mx) {
    if (A.rightPage == RP_MESSAGES) { mx = RL.scrollMax; return &A.msgSc; }
    if (A.rightPage == RP_FEEDBACK) {
        if (A.dd && A.ddH > 30.f && L.ddList.has(x, y) && L.body.has(x, y)) {
            mx = std::max(0.f, filteredCountries().size() * 40.f - L.ddListH);
            return &A.ddSc;
        }
        if (L.body.has(x, y)) { mx = RL.scrollMax; return &A.fbSc; }
        return nullptr;
    }
    if (A.rightPage == RP_PRIVACY) { mx = RL.scrollMax; return &A.pvSc; }
    if (A.rightPage == RP_BADGES) { mx = RL.scrollMax; return &A.badgeSc; }
    return nullptr;
}
static void rightActivate(int id, int idx = -1) {
    if (id == RW_CLOSE) { closeRightPage(); return; }
    if (A.rightPage == RP_MESSAGES) {
        if (id == RW_SYNC) { syncMessagesFromFirebase(); return; }
        if (id == RW_MARK) {
            for (auto& m : A.inbox) {
                if (!m.read && !m.fbKey.empty() && m.fbKey.rfind("local_", 0) != 0)
                    FirebaseClient::rtdbPatchAsync((m.isFeedback ? "feedback/" : "messages/") + m.fbKey, "{\"read\":true}", {});
                m.read = true;
            }
            for (auto& lf : A.localFeedbacks) lf.read = true;
            saveLocalFeedbackCache();
            syncUnreadFromInbox();
            return;
        }
        if (id == RW_TAB0) { A.msgUnreadOnly = false; A.msgSc.jumpTo(0); return; }
        if (id == RW_TAB1) { A.msgUnreadOnly = true; A.msgSc.jumpTo(0); return; }
        if (id == RW_REPLY_INPUT) { setFocus(FO_REPLY); placeCaret(FO_REPLY); return; }
        if (id == RW_REPLY_SEND) { submitReply(); return; }
        if (id == RW_REPLY_CANCEL) { A.replyTargetId = -1; setFocus(FO_NONE); return; }
        if (id == RW_REPLY_BTN) {
            int mIdx = idx;
            if (mIdx >= 0 && mIdx < (int)A.inbox.size()) {
                InboxMsg& m = A.inbox[mIdx];
                A.expandedMsgId = m.id;
                A.replyTargetId = m.id;
                A.replyF.setText("");
                setFocus(FO_REPLY);
            }
            return;
        }
        if (id != RW_ITEM) return;
        int mIdx = idx;
        if (mIdx >= 0 && mIdx < (int)A.inbox.size()) {
            InboxMsg& m = A.inbox[mIdx];
            if (A.expandedMsgId == m.id) {
                A.expandedMsgId = -1;
                if (A.replyTargetId == m.id) { A.replyTargetId = -1; setFocus(FO_NONE); }
            } else {
                A.expandedMsgId = m.id;
            }
            if (!m.read) {
                m.read = true;
                for (auto& lf : A.localFeedbacks) {
                    if ((!lf.fbKey.empty() && lf.fbKey == m.fbKey) || (lf.ts > 0 && lf.ts == m.ts && lf.body == m.body)) lf.read = true;
                }
                saveLocalFeedbackCache();
                if (!m.fbKey.empty() && m.fbKey.rfind("local_", 0) != 0)
                    FirebaseClient::rtdbPatchAsync((m.isFeedback ? "feedback/" : "messages/") + m.fbKey, "{\"read\":true}", {});
                syncUnreadFromInbox();
            }
        }
    } else if (A.rightPage == RP_FEEDBACK) {
        if (id >= RW_CAT0 && id <= RW_CAT2) { A.category = id - RW_CAT0; A.dd = false; setFocus(FO_NONE); }
        else if (id >= RW_STAR0 && id <= RW_STAR4) {
            int n = id - RW_STAR0 + 1;
            A.rating = (n == A.rating) ? 0 : n; A.dd = false; setFocus(FO_NONE);
            for (int i = 0; i < 5; i++) if (i < A.rating) A.starPop[i] = 0.55f;
        } else if (id == RW_COUNTRY) {
            A.dd = !A.dd;
            if (A.dd) { setFocus(FO_SEARCH); A.fbSc.target = std::max(0.f, (L.phoneRow.y - L.body.y) + A.fbSc.snapped() - 8.f); }
            else setFocus(FO_NONE);
        } else if (id == RW_PHONE) { A.dd = false; setFocus(FO_PHONE); placeCaret(FO_PHONE); }
        else if (id == RW_FBTEXT) { A.dd = false; setFocus(FO_FEEDBACK); placeCaret(FO_FEEDBACK); }
        else if (id == RW_SUBMIT) { if (!A.submitting) handleSubmit(); }
        else if (id == RW_DD_SEARCH) { setFocus(FO_SEARCH); placeCaret(FO_SEARCH); }
        else if (id == RW_DD_LIST) {
            auto& fl = filteredCountries();
            int i = (int)std::floor((A.rmy - L.ddList.y + A.ddSc.snapped()) / 40.f);
            if (i >= 0 && i < (int)fl.size()) pickCountry(fl[i]);
        } else if (id == RW_BODY || id < 0) {
            if (A.dd) A.dd = false;
            setFocus(FO_NONE);
        }
    } else if (A.rightPage == RP_BADGES) {
        if (id == RW_TAB0) { A.badgeFilter = 0; A.badgeSc.jumpTo(0); }
        else if (id == RW_TAB1) { A.badgeFilter = 1; A.badgeSc.jumpTo(0); }
        else if (id == RW_TAB2) { A.badgeFilter = 2; A.badgeSc.jumpTo(0); }
        else if (id == RW_ITEM) {
            int bIdx = idx;
            if (bIdx >= 0 && bIdx < kBadgeTotal) {
                A.selectedBadge = bIdx;
                auto allB = evaluateBadges();
                showToast(std::string(kBadges[bIdx].name) + (allB[bIdx].unlocked ? " - Unlocked" : (" - " + allB[bIdx].progLabel)), kBadges[bIdx].desc, false);
            }
        }
    }
}

static void initAssetsIfNeeded(SDL_Window* win, SDL_Renderer* ren) {
    A.win = win;
    G.ren = ren;
    if (!A.fontsReady && !gFontPickFailed) {
        const char* envDir = std::getenv("TM_FONT_DIR");
        A.fontsReady = pickFonts(envDir ? envDir : "");
        if (!A.fontsReady) gFontPickFailed = true;
    }
    if (!A.curDefault) A.curDefault = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    if (!A.curPointer) A.curPointer = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    if (!A.curText) A.curText = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
    if (!A.assetsInited) {
        A.assetsInited = true;
        A.nameF.maxLen = 20; A.phoneF.maxLen = 14; A.phoneF.digits = true;
        A.fbF.maxLen = FEEDBACK_MAX_LEN; A.fbF.multi = true; A.searchF.maxLen = 40;
        A.replyF.maxLen = 240;
        loadUserConfig();
        loadLocalFeedbackCache();
        A.country = indiaIndex();
        if (win) {
            if (const SDL_DisplayMode* dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(win)))
                if (dm->refresh_rate > 20.f) A.refreshHz = dm->refresh_rate;
        }
        A.parts.clear();
        for (int i = 0; i < 18; i++) {
            float r1 = std::fmod(i * 0.6180339f, 1.f), r2 = std::fmod(i * 0.7548776f + 0.3f, 1.f), r3 = std::fmod(i * 0.5698403f + 0.1f, 1.f);
            A.parts.push_back({r1, r2, 1.6f + 3.4f * r3, 0.5f + r1, r2 * TAU_F, 0.3f + 0.7f * r3});
        }
        initInboxIfEmpty();
    }
}

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int midW, int midH, int rightW, int rightH) {
    initAssetsIfNeeded(win, ren);
    A.open = true;
    A.running = true;
    A.time = 0.f;
    A.editing = false;
    setFocus(FO_NONE);
    A.mainSc = Scroller();
    gMidPxW = std::max(64, midW); gMidPxH = std::max(64, midH);
    gMidSc = uiFactor((float)gMidPxW, (float)gMidPxH);
    gRightPxW = std::max(64, rightW); gRightPxH = std::max(64, rightH);
    gRightSc = msgFactor((float)gRightPxW, (float)gRightPxH);
    syncMessagesFromFirebase();
}

void prefetch(SDL_Window* win, SDL_Renderer* ren) {
    initAssetsIfNeeded(win, ren);
    syncMessagesFromFirebase();
}

void close() {
    A.open = false;
    closeRightPage();
    A.editing = false;
    setFocus(FO_NONE);
    sWrapCache.clear();
    trimCachesOnClose();
}

bool isOpen() { return A.open; }
bool isRightOpen() { return A.open && A.rightPage != RP_NONE; }
void closeRight() { closeRightPage(); }
void openRightMessages() { if (A.open) openRightPage(RP_MESSAGES); }
void openRightFeedback() { if (A.open) openRightPage(RP_FEEDBACK); }
void openRightPrivacy() { if (A.open) openRightPage(RP_PRIVACY); }
void openRightBadges() { if (A.open) { A.badgeFilter = 0; openRightPage(RP_BADGES); } }
void clearFocus() { setFocus(FO_NONE); }

bool isMessagesOpen() { return A.open && A.rightPage == RP_MESSAGES; }
void setMessagesOpen(bool open) {
    if (!A.open) return;
    if (open) openRightPage(RP_MESSAGES);
    else if (A.rightPage == RP_MESSAGES) closeRightPage();
}
void closeMessages() { if (A.rightPage == RP_MESSAGES) closeRightPage(); }

void syncFromHud(const std::string& name, int bestWpm, int accuracy, int streak, int tests) {
    if (!A.nameEditedByUser && !name.empty()) A.userName = name;
    if (bestWpm >= 0) PD.bestWpm = bestWpm;
    if (accuracy >= 0) PD.accuracy = accuracy;
    if (streak >= 0) PD.streak = streak;
    if (tests >= 0) {
        PD.tests = tests;
        int totalXp = tests * 120 + std::max(0, bestWpm) * 10;
        PD.level = 1 + totalXp / 500;
        PD.xp = totalXp % 500;
        PD.xpNext = 500;
        PD.rank = PD.level >= 10 ? "Maestro" : (PD.level >= 5 ? "Pro Typist" : (tests > 0 ? "Typist" : "Starter"));
    }
}

std::string userName() {
    loadUserConfig();
    return A.userName;
}
bool hasSavedUserName() {
    loadUserConfig();
    return A.nameEditedByUser;
}
void setUserName(const std::string& name) {
    loadUserConfig();
    std::string t = sanitizeName(name, 20);
    if (t.empty()) return;
    A.userName = t;
    A.nameEditedByUser = true;
    A.nameF.setText(t);
    A.letterT = 0; A.avPulse = 1.f;
    saveUserConfig();
}
bool maestroMode() { return A.mode != 0; }
int unreadCount() { return A.unread; }

void onEventMid(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph) {
    if (!A.open || !A.fontsReady) return;
    gMidPxW = std::max(64, pw); gMidPxH = std::max(64, ph);
    gMidSc = uiFactor((float)gMidPxW, (float)gMidPxH);
    G.pxW = gMidPxW; G.pxH = gMidPxH; G.sc = gMidSc; G.density = 1.f;
    doLayout(gMidPxW / gMidSc, gMidPxH / gMidSc);

    switch (e.type) {
    case SDL_EVENT_KEY_DOWN: handleKey(e.key); break;
    case SDL_EVENT_TEXT_INPUT:
        if (A.focus == FO_NAME) if (Field* f = focusedField()) f->insert(e.text.text);
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: if (!A.ptrTouch) A.ptrActive = false; break;
    case SDL_EVENT_MOUSE_MOTION:
        if (e.motion.which == SDL_TOUCH_MOUSEID) break;
        if (!inside && !A.down) { A.ptrActive = false; break; }
        A.ptrTouch = false; A.ptrActive = true;
        A.mx = lx / gMidSc; A.my = ly / gMidSc;
        onMove(e.motion.timestamp);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.which == SDL_TOUCH_MOUSEID || e.button.button != SDL_BUTTON_LEFT) break;
        if (!inside) { if (A.focus == FO_NAME) setFocus(FO_NONE); break; }
        A.ptrTouch = false; A.ptrActive = true;
        A.mx = lx / gMidSc; A.my = ly / gMidSc;
        onDown(e.button.timestamp);
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.which == SDL_TOUCH_MOUSEID || e.button.button != SDL_BUTTON_LEFT) break;
        A.mx = lx / gMidSc; A.my = ly / gMidSc;
        onUp();
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (inside) {
            A.mx = lx / gMidSc; A.my = ly / gMidSc;
            float dy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f), mxv = 0;
            if (Scroller* s = scrollerAt(A.mx, A.my, mxv)) s->wheel(-dy * 64.f, mxv);
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        if (!inside) { if (A.focus == FO_NAME) setFocus(FO_NONE); break; }
        if (A.midTouchActive) break;
        A.midTouchActive = true; A.midFingerId = e.tfinger.fingerID;
        A.mx = lx / gMidSc; A.my = ly / gMidSc; A.ptrTouch = true; A.ptrActive = true;
        onDown(e.tfinger.timestamp);
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (!A.midTouchActive || e.tfinger.fingerID != A.midFingerId) break;
        if (!inside && !A.down) break;
        A.mx = lx / gMidSc; A.my = ly / gMidSc; A.ptrTouch = true; A.ptrActive = true;
        onMove(e.tfinger.timestamp);
        break;
    case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED:
        if (!A.midTouchActive || e.tfinger.fingerID != A.midFingerId) break;
        A.midTouchActive = false;
        A.mx = lx / gMidSc; A.my = ly / gMidSc; A.ptrTouch = true; A.ptrActive = true;
        if (e.type == SDL_EVENT_FINGER_CANCELED) A.pressId = -1;
        onUp();
        break;
    default: break;
    }
}

void onEventRight(const SDL_Event& e, float lx, float ly, bool inside, int rw, int rh) {
    if (!A.open || A.rightPage == RP_NONE || !A.fontsReady) return;
    gRightPxW = std::max(64, rw); gRightPxH = std::max(64, rh);
    gRightSc = msgFactor((float)gRightPxW, (float)gRightPxH);
    G.pxW = gRightPxW; G.pxH = gRightPxH; G.sc = gRightSc; G.density = 1.f;
    buildRightLayout(gRightPxW / gRightSc, gRightPxH / gRightSc);

    auto rDownFn = [&](uint64_t evTs) {
        A.rDown = true; A.rDragStarted = false; A.rDownX = A.rmx; A.rDownY = A.rmy; A.rLastY = A.rmy; A.rDragV = 0; A.rLastTs = evTs;
        A.rPress = rightHitTest(A.rmx, A.rmy, &A.rPressIdx);
        A.rDragSc = rightScrollerAt(A.rmx, A.rmy, A.rDragMax);
        if (A.rDragSc) { A.rDragSc->fling = false; A.rDragSc->vel = 0; A.rDragSc->target = A.rDragSc->pos; }
    };
    auto rMoveFn = [&](uint64_t evTs) {
        if (!A.rDown || !A.rDragSc) return;
        if (!A.rDragStarted && std::hypot(A.rmx - A.rDownX, A.rmy - A.rDownY) > 9.f && A.rDragMax > 0.f) {
            A.rDragStarted = true; A.rDragSc->dragging = true; A.rPress = -1; A.rPressIdx = -1;
        }
        if (A.rDragStarted) {
            float dy = A.rmy - A.rLastY;
            A.rDragSc->dragBy(dy, A.rDragMax);
            if (evTs > A.rLastTs) {
                float dts = std::max(1e-3f, (float)(evTs - A.rLastTs) * 1e-9f);
                A.rDragV = lerpf(A.rDragV, -dy / dts, 0.4f);
                A.rLastTs = evTs;
            }
            A.rLastY = A.rmy;
        }
    };
    auto rUpFn = [&]() {
        if (!A.rDown) return;
        A.rDown = false;
        if (A.rDragStarted && A.rDragSc) {
            A.rDragSc->dragging = false;
            if (std::fabs(A.rDragV) > 60.f) { A.rDragSc->vel = clampf(A.rDragV, -4500.f, 4500.f); A.rDragSc->fling = true; }
            else A.rDragSc->target = A.rDragSc->pos;
        } else {
            int idx = -1;
            int id = rightHitTest(A.rmx, A.rmy, &idx);
            if (id != -1 && id == A.rPress && idx == A.rPressIdx) rightActivate(id, idx);
            else if (id == -1 && A.rPress == -1) rightActivate(-1, -1);
        }
        A.rDragSc = nullptr; A.rDragStarted = false; A.rPress = -1; A.rPressIdx = -1;
        if (A.rPtrTouch) A.rPtrActive = false;
    };

    switch (e.type) {
    case SDL_EVENT_KEY_DOWN:
        if (e.key.key == SDLK_AC_BACK) {
            if (A.dd) { A.dd = false; setFocus(FO_NONE); }
            else if (A.focus == FO_REPLY || A.replyTargetId >= 0) { A.replyTargetId = -1; setFocus(FO_NONE); }
            else closeRightPage();
        } else {
            handleKey(e.key);
        }
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (A.focus != FO_NONE && A.focus != FO_NAME)
            if (Field* f = focusedField()) f->insert(e.text.text);
        break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: if (!A.rPtrTouch) A.rPtrActive = false; break;
    case SDL_EVENT_MOUSE_MOTION:
        if (e.motion.which == SDL_TOUCH_MOUSEID) break;
        if (!inside && !A.rDown) { A.rPtrActive = false; break; }
        A.rPtrTouch = false; A.rPtrActive = true;
        A.rmx = lx / gRightSc; A.rmy = ly / gRightSc;
        rMoveFn(e.motion.timestamp);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.which == SDL_TOUCH_MOUSEID || e.button.button != SDL_BUTTON_LEFT) break;
        if (!inside) { if (A.focus != FO_NAME) setFocus(FO_NONE); break; }
        A.rPtrTouch = false; A.rPtrActive = true;
        A.rmx = lx / gRightSc; A.rmy = ly / gRightSc;
        rDownFn(e.button.timestamp);
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.which == SDL_TOUCH_MOUSEID || e.button.button != SDL_BUTTON_LEFT) break;
        A.rmx = lx / gRightSc; A.rmy = ly / gRightSc;
        rUpFn();
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (inside) {
            A.rmx = lx / gRightSc; A.rmy = ly / gRightSc;
            float dy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f), mxv = 0;
            if (Scroller* s = rightScrollerAt(A.rmx, A.rmy, mxv)) s->wheel(-dy * 64.f, mxv);
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        if (!inside) { if (A.focus != FO_NAME) setFocus(FO_NONE); break; }
        if (A.rightTouchActive) break;
        A.rightTouchActive = true; A.rightFingerId = e.tfinger.fingerID;
        A.rmx = lx / gRightSc; A.rmy = ly / gRightSc; A.rPtrTouch = true; A.rPtrActive = true;
        rDownFn(e.tfinger.timestamp);
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (!A.rightTouchActive || e.tfinger.fingerID != A.rightFingerId) break;
        if (!inside && !A.rDown) break;
        A.rmx = lx / gRightSc; A.rmy = ly / gRightSc; A.rPtrTouch = true; A.rPtrActive = true;
        rMoveFn(e.tfinger.timestamp);
        break;
    case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED:
        if (!A.rightTouchActive || e.tfinger.fingerID != A.rightFingerId) break;
        A.rightTouchActive = false;
        A.rmx = lx / gRightSc; A.rmy = ly / gRightSc; A.rPtrTouch = true; A.rPtrActive = true;
        if (e.type == SDL_EVENT_FINGER_CANCELED) { A.rPress = -1; A.rPressIdx = -1; }
        rUpFn();
        break;
    default: break;
    }
}

bool stepAndDrawMid(SDL_Renderer* ren, float rawDt, int pw, int ph) {
    if (!A.open) return false;
    initAssetsIfNeeded(A.win, ren);
    if (!A.fontsReady) return false;

    float dt = clampf(rawDt, 0.0005f, 0.05f);
    A.dt = dt;
    A.time += dt;
    gFrame++;

    gMidPxW = std::max(64, pw); gMidPxH = std::max(64, ph);
    float newSc = uiFactor((float)gMidPxW, (float)gMidPxH);
    if (std::fabs(newSc - gMidSc) > 1e-4f) gMidSc = newSc;
    G.pxW = gMidPxW; G.pxH = gMidPxH; G.sc = gMidSc; G.density = 1.f;

    doLayout(gMidPxW / gMidSc, gMidPxH / gMidSc);
    updateAnims(dt);
    updateHover(dt);

    gClips.clear(); applyClip();
    Pal pal = palette(A.modeT);
    drawBackground(gBgMid, pal, L.W, L.H, A.mainSc.pos);
    pushClipDp(R{0, 0, L.W, L.H});
    drawProfileBody(pal);
    popClip();
    if (L.scrollMax > 1.f && A.mainSc.act > 0.02f) {
        float th = std::max(30.f, L.scrollR.h * L.scrollR.h / L.contentH);
        float y = L.scrollR.y + clampf(A.mainSc.pos / L.scrollMax, -0.05f, 1.05f) * (L.scrollR.h - th);
        fillRR(L.W - 6.f, y, 3.f, th, 1.5f, solid(rgba(255, 255, 255, 0.40f * sat(A.mainSc.act))));
    }
    drawTopBar(pal);
    drawToast();
    SDL_SetRenderClipRect(G.ren, nullptr);
    if (gFrame % 240 == 0) flushTextCaches(false);
    return A.open;
}

bool stepAndDrawRight(SDL_Renderer* ren, float rawDt, int rw, int rh) {
    if (!A.open || A.rightPage == RP_NONE) return false;
    initAssetsIfNeeded(A.win, ren);
    if (!A.fontsReady) return false;

    float dt = clampf(rawDt, 0.0005f, 0.05f);
    A.rightOpenT = std::min(1.f, A.rightOpenT + dt / 0.30f);
    A.msgTime += dt;
    gFrame++;

    gRightPxW = std::max(64, rw); gRightPxH = std::max(64, rh);
    gRightSc = msgFactor((float)gRightPxW, (float)gRightPxH);
    G.pxW = gRightPxW; G.pxH = gRightPxH; G.sc = gRightSc; G.density = 1.f;

    buildRightLayout(gRightPxW / gRightSc, gRightPxH / gRightSc);
    A.msgSc.update(dt, A.rightPage == RP_MESSAGES ? RL.scrollMax : 0.f);
    A.fbSc.update(dt, A.rightPage == RP_FEEDBACK ? RL.scrollMax : 0.f);
    A.pvSc.update(dt, A.rightPage == RP_PRIVACY ? RL.scrollMax : 0.f);
    A.badgeSc.update(dt, A.rightPage == RP_BADGES ? RL.scrollMax : 0.f);
    A.ddSc.update(dt, (A.rightPage == RP_FEEDBACK && A.dd) ? std::max(0.f, filteredCountries().size() * 40.f - L.ddListH) : 0.f);

    A.rHover = (A.rPtrActive && !A.rDragStarted) ? rightHitTest(A.rmx, A.rmy, &A.rHoverIdx) : -1;
    for (int i = 0; i < RW_COUNT; ++i) {
        float h = (A.rHover == i && !A.rPtrTouch) ? 1.f : 0.f;
        float p = (A.rDown && A.rPress == i && A.rHover == i) ? 1.f : 0.f;
        A.rHv[i] = expSmooth(A.rHv[i], h, 14.f, dt);
        A.rPr[i] = expSmooth(A.rPr[i], p, p > 0.5f ? 32.f : 16.f, dt);
    }
    if (A.rightPage == RP_MESSAGES) {
        for (size_t i = 0; i < A.inbox.size(); ++i) {
            float h = (A.rHover == RW_ITEM && A.rHoverIdx == (int)i && !A.rPtrTouch) ? 1.f : 0.f;
            float p = (A.rDown && A.rPress == RW_ITEM && A.rPressIdx == (int)i &&
                       A.rHover == RW_ITEM && A.rHoverIdx == (int)i) ? 1.f : 0.f;
            A.msgHv[i] = expSmooth(A.msgHv[i], h, 14.f, dt);
            A.msgPr[i] = expSmooth(A.msgPr[i], p, p > 0.5f ? 32.f : 16.f, dt);
        }
    }
    A.ddHover = -1;
    if (A.rightPage == RP_FEEDBACK && A.dd && A.rPtrActive && !A.rPtrTouch && L.ddList.has(A.rmx, A.rmy) && L.body.has(A.rmx, A.rmy))
        A.ddHover = (int)std::floor((A.rmy - L.ddList.y + A.ddSc.snapped()) / 40.f);
    if (A.rPtrActive && !A.rPtrTouch) {
        int want = (A.rHover == RW_PHONE || A.rHover == RW_FBTEXT || A.rHover == RW_DD_SEARCH || A.rHover == RW_REPLY_INPUT) ? 2 :
                   (A.rHover >= 0 && A.rHover != RW_BODY ? 1 : 0);
        if (want != A.curState) {
            SDL_Cursor* cur = (want == 2 ? A.curText : want == 1 ? A.curPointer : A.curDefault);
            if (cur) { A.curState = want; SDL_SetCursor(cur); }
        }
    }

    gClips.clear(); applyClip();
    Pal pal = palette(A.modeT);
    drawBackground(gBgRight, pal, RL.W, RL.H,
                   A.rightPage == RP_MESSAGES ? A.msgSc.pos :
                   A.rightPage == RP_FEEDBACK ? A.fbSc.pos :
                   A.rightPage == RP_PRIVACY  ? A.pvSc.pos : A.badgeSc.pos);

    float enter = easeOutCubic(A.rightOpenT);
    G.alpha = enter;
    G.ty = (1.f - enter) * 14.f;
    G.snap = enter >= 0.999f;

    // Header bar
    const char* title = A.rightPage == RP_MESSAGES ? "Messages" :
                        A.rightPage == RP_FEEDBACK ? "Send Feedback" :
                        A.rightPage == RP_PRIVACY  ? "Privacy Policy" : "All Badges";
    float titleMax = (A.rightPage == RP_MESSAGES) ? std::max(60.f, RL.syncBtn.x - 24.f) : std::max(80.f, RL.closeBtn.x - 24.f);
    text(F_SANS_B, 15.5f, ellipsize(F_SANS_B, 15.5f, title, titleMax), 16.f, 27.f, INK, 0);
    if (A.rightPage == RP_MESSAGES) {
        std::string sl = A.msgSyncNote.empty() ? "Sync" : A.msgSyncNote;
        fillRR(RL.syncBtn, 12.f, solid(rgba(7, 13, 30, 0.56f + 0.14f * A.rHv[RW_SYNC])));
        strokeRR(RL.syncBtn, 12.f, 1.f, solid(rgba(255, 255, 255, A.msgSynced ? 0.34f : 0.22f)));
        text(F_SANS_B, 10.5f, sl, RL.syncBtn.cx(), RL.syncBtn.cy(), A.msgSynced ? GOLD_LT : rgb(0xE2E8F0), 1);
        if (A.unread > 0) {
            fillRR(RL.markBtn, 14.f, solid(rgba(7, 13, 30, 0.68f + 0.14f * A.rHv[RW_MARK])));
            strokeRR(RL.markBtn, 14.f, 1.f, solid(withA(pal.accent, 0.52f)));
            text(F_SANS_B, 11.f, "Read all", RL.markBtn.cx(), RL.markBtn.cy(), INK, 1);
        }
    }
    {
        R c = RL.closeBtn;
        fillCircle(c.cx(), c.cy(), c.w * 0.5f, rgba(7, 13, 30, 0.52f + 0.18f * A.rHv[RW_CLOSE]));
        circleStroke(c.cx(), c.cy(), c.w * 0.5f, 1.f, rgba(255, 255, 255, 0.22f));
        iconClose(c.cx(), c.cy(), 4.8f, 2.1f, INK);
    }
    hline(0, RL.W, RL.topH + 0.5f, 1.f, rgba(255, 255, 255, 0.14f));

    auto drawFilterChip = [&](const R& cr, const std::string& lbl, bool active, float hov) {
        Col bg = active ? mixc(FIELD, rgb(0x047857), 0.72f) : rgba(7, 13, 30, 0.62f + 0.14f * hov);
        Col fg = active ? INK : rgb(0xE2E8F0);
        if (active) glowRR(cr, cr.h / 2, 6.f, pal.accent, 0.18f);
        fillRR(cr, cr.h / 2, solid(bg));
        strokeRR(cr, cr.h / 2, 1.f, solid(active ? withA(pal.accent, 0.72f) : rgba(255, 255, 255, 0.22f)));
        text(F_SANS_B, 11.f, lbl, cr.cx(), cr.cy(), fg, 1);
    };

    if (A.rightPage == RP_MESSAGES) {
        drawFilterChip(RL.tab[0], "All (" + std::to_string(A.inbox.size()) + ")", !A.msgUnreadOnly, A.rHv[RW_TAB0]);
        drawFilterChip(RL.tab[1], "Unread (" + std::to_string(A.unread) + ")", A.msgUnreadOnly, A.rHv[RW_TAB1]);

        pushClipDp(RL.listR);
        if (RL.visIdx.empty()) {
            R emptyCard{14.f, RL.listTop + 16.f, std::max(120.f, RL.W - 28.f), 132.f};
            cardShape(emptyCard, emptyCard, 18.f, 1, &pal.accent);
            iconTile(IC_MAIL, R{emptyCard.cx() - 20.f, emptyCard.y + 20.f, 40.f, 40.f}, pal.accent);
            const bool noMsgsAtAll = A.inbox.empty();
            text(F_SANS_B, 14.5f, noMsgsAtAll ? "No messages yet" : "You're all caught up", emptyCard.cx(), emptyCard.y + 78.f, INK, 1);
            text(F_SANS, 11.5f,
                 ellipsize(F_SANS, 11.5f,
                           noMsgsAtAll ? "Announcements and feedback replies will appear here." : "No unread messages remaining.",
                           emptyCard.w - 28.f),
                 emptyCard.cx(), emptyCard.y + 100.f, MUTED, 1);
        } else {
            for (size_t k = 0; k < RL.visIdx.size(); ++k) {
                int idx = RL.visIdx[k];
                const InboxMsg& m = A.inbox[idx];
                const R& cr = RL.cardR[k];
                if (cr.bottom() < RL.listTop - 20.f || cr.y > RL.H + 20.f) continue;

                float hv = A.msgHv[idx], pr = A.msgPr[idx];
                R q = scaledR(cr, 1.f - 0.02f * pr);
                q.y -= 1.5f * hv;
                bool exp = (m.id == A.expandedMsgId);
                const Col* tintPtr = (!m.read || exp) ? &m.tint : nullptr;
                cardShape(cr, q, 15.f, 0, tintPtr);
                if (exp) strokeRR(q, 15.f, 1.2f, solid(withA(pal.accent, 0.34f)));

                float ix = q.x + 14.f, rx = q.right() - 14.f, row1 = q.y + 20.f;
                fillCircle(ix + 15.f, q.y + 30.f, 15.f, withA(m.tint, 0.16f));
                text(F_SANS_B, 13.f, firstInitial(m.from), ix + 15.f, q.y + 30.f, m.tint, 1);
                ix += 40.f;
                float twTime = tw(F_SANS, 10.5f, m.time);
                text(F_SANS_B, 11.f, ellipsize(F_SANS_B, 11.f, m.from, std::max(40.f, rx - twTime - 22.f - ix)), ix, row1, MUTED);
                text(F_SANS, 10.5f, m.time, rx, row1, MUTED, 2);
                if (!m.read) fillCircle(rx - twTime - 9.f, row1, 3.5f, pal.accent);
                float row2 = row1 + 20.f;
                text(F_SANS_B, 13.5f, ellipsize(F_SANS_B, 13.5f, m.title, rx - ix), ix, row2, INK);
                float bodyY = row2 + 20.f;
                const auto& lines = RL.cardLines[k];
                int showLines = exp ? (int)lines.size() : std::min(2, (int)lines.size());
                for (int li = 0; li < showLines; ++li) {
                    std::string txt = lines[li];
                    if (!exp && li == showLines - 1 && (int)lines.size() > showLines)
                        txt = ellipsize(F_SANS, 12.f, txt + "...", q.w - 28.f);
                    text(F_SANS, 12.f, txt, q.x + 14.f, bodyY + li * 17.5f, rgb(0xCBD5E1));
                }
                if (exp) {
                    float ry = bodyY + showLines * 17.5f + 4.f;
                    if (showPhone(m)) {
                        text(F_SANS_B, 10.5f, "Contact: " + m.phone, q.x + 14.f, ry + 6.f, MUTED);
                        ry += 18.f;
                    }
                    if (!RL.replyLines.empty() && k < RL.replyLines.size()) {
                        for (size_t ri = 0; ri < m.replies.size(); ++ri) {
                            const MsgReply& rp = m.replies[ri];
                            const auto& rlines = RL.replyLines[k][ri];
                            float boxH = 20.f + rlines.size() * 16.f + 4.f;
                            R rbox{q.x + 14.f, ry, q.w - 28.f, boxH};
                            fillRR(rbox, 9.f, solid(rgba(255, 255, 255, 0.05f)));
                            fillRR(rbox.x, rbox.y + 4.f, 3.f, rbox.h - 8.f, 1.5f, solid(pal.accent));
                            text(F_SANS_B, 10.5f, rp.author, rbox.x + 10.f, rbox.y + 11.f, pal.accent);
                            text(F_SANS, 10.f, rp.time, rbox.right() - 8.f, rbox.y + 11.f, MUTED, 2);
                            for (size_t rli = 0; rli < rlines.size(); ++rli) {
                                text(F_SANS, 11.5f, rlines[rli], rbox.x + 10.f, rbox.y + 24.f + rli * 16.f, INK);
                            }
                            ry += boxH + 6.f;
                        }
                    }
                    if (A.replyTargetId == m.id) {
                        R rin = RL.replyInputR;
                        float fo = A.fT[4];
                        if (fo > 0.01f) glowRR(rin, 9.f, 6.f, pal.accent, 0.22f * fo);
                        fillRR(rin, 9.f, solid(FIELD));
                        strokeRR(rin, 9.f, 1.3f, solid(mixc(CHIP_B, pal.accent, fo)));
                        R in{rin.x + 10.f, rin.y + 2.f, std::max(40.f, rin.w - 20.f), std::max(16.f, rin.h - 4.f)};
                        std::string ph = "Reply as " + (A.userName.empty() ? "Maestro" : A.userName) + "...";
                        drawFieldSingle(A.replyF, F_SANS, 12.5f, in, A.focus == FO_REPLY, INK, ph.c_str(), PLACEH);

                        R rcan = RL.replyCancelR;
                        fillRR(rcan, 8.f, solid(rgba(255, 255, 255, 0.08f + 0.06f * A.rHv[RW_REPLY_CANCEL])));
                        text(F_SANS_B, 11.f, "Cancel", rcan.cx(), rcan.cy(), MUTED, 1);

                        R rsnd = RL.replySendR;
                        Col ctaFill = mixc(pal.accent, rgb(0x047857), 0.68f);
                        fillRR(rsnd, 8.f, linearG(rsnd.x, rsnd.y, rsnd.x, rsnd.bottom(),
                               {{0.f, mixc(ctaFill, C_WHITE, 0.10f + 0.10f * A.rHv[RW_REPLY_SEND])}, {1.f, mixc(ctaFill, rgba(0, 0, 0, 1), 0.16f)}}));
                        text(F_SANS_B, 11.f, "Send", rsnd.cx(), rsnd.cy(), C_WHITE, 1);
                    } else if (k < RL.replyBtnR.size() && RL.replyBtnR[k].w > 1.f) {
                        R rb = RL.replyBtnR[k];
                        fillRR(rb, 12.f, solid(withA(pal.accent, 0.14f)));
                        strokeRR(rb, 12.f, 1.f, solid(withA(pal.accent, 0.36f)));
                        iconChat(rb.x + 16.f, rb.cy(), 5.0f, 1.4f, pal.accent);
                        text(F_SANS_B, 11.f, "Reply", rb.x + 28.f, rb.cy(), pal.accent);
                    }
                }
            }
        }
        popClip();
        scrollbarFor(A.msgSc, R{RL.W - 5.f, RL.listR.y + 4.f, 3.f, RL.listR.h - 8.f}, RL.contentH, RL.listR.h);
    } else if (A.rightPage == RP_FEEDBACK) {
        float formA = 1.f - sat(A.thanksT * 4.f), thA = sat((A.thanksT - 0.12f) / 0.3f);
        if (formA > 0.01f) drawFormBody(pal, formA);
        if (A.submitted && thA > 0.01f) drawThanks(pal, thA);
        if (!A.submitted) scrollbarFor(A.fbSc, R{RL.W - 5.f, L.body.y + 4.f, 3.f, L.body.h - 8.f}, RL.contentH, L.body.h);
    } else if (A.rightPage == RP_PRIVACY) {
        R card = RL.listR;
        card.h = std::min(card.h, L.pvContent + 24.f);
        cardShape(card, card, 16.f, 0, &pal.accent);
        R in{card.x + 16.f, card.y + 12.f, card.w - 32.f, std::max(40.f, card.h - 24.f)};
        pushClipDp(in);
        float y = in.y + 6.f - A.pvSc.snapped();
        for (int s = 0; s < kPrivacySectionCount && s < (int)L.pvSections.size(); ++s) {
            text(F_SANS_B, 13.2f, kPrivacySections[s].heading, in.x, y + 8.f, s == 0 ? pal.accent : INK);
            y += 20.f;
            const auto& lines = L.pvSections[s];
            for (size_t i = 0; i < lines.size(); i++) {
                text(F_SANS, 12.6f, lines[i], in.x, y + i * 19.f + 9.f, rgb(0xCBD5E1));
            }
            y += (float)lines.size() * 19.f + 14.f;
        }
        popClip();
        scrollbarFor(A.pvSc, R{RL.W - 5.f, card.y + 8.f, 3.f, card.h - 16.f}, L.pvContent, in.h);
    } else if (A.rightPage == RP_BADGES) {
        drawFilterChip(RL.tab[0], "All (" + std::to_string(RL.bCountAll) + ")", A.badgeFilter == 0, A.rHv[RW_TAB0]);
        drawFilterChip(RL.tab[1], "Continue (" + std::to_string(RL.bCountCont) + ")", A.badgeFilter == 1, A.rHv[RW_TAB1]);
        drawFilterChip(RL.tab[2], "Done (" + std::to_string(RL.bCountDone) + ")", A.badgeFilter == 2, A.rHv[RW_TAB2]);

        pushClipDp(RL.listR);
        for (size_t k = 0; k < RL.bVisIdx.size(); ++k) {
            int bIdx = RL.bVisIdx[k];
            const BadgeDef& bd = kBadges[bIdx];
            const BadgeEval& ev = RL.bAll[bIdx];
            const R& cr = RL.bCardR[k];
            if (cr.bottom() < RL.listTop - 20.f || cr.y > RL.H + 20.f) continue;

            float hv = (A.rHover == RW_ITEM && A.rHoverIdx == bIdx && !A.rPtrTouch) ? 1.f : 0.f;
            float pr = (A.rDown && A.rPress == RW_ITEM && A.rPressIdx == bIdx &&
                        A.rHover == RW_ITEM && A.rHoverIdx == bIdx) ? 1.f : 0.f;
            R q = scaledR(cr, 1.f - 0.02f * pr); q.y -= 1.f * hv;
            Col tint = ev.unlocked ? GOLD : pal.accent;
            bool sel = (A.selectedBadge == bIdx);
            cardShape(cr, q, 14.f, 0, &tint);
            if (sel) strokeRR(q, 14.f, 1.5f, solid(withA(tint, 0.65f)));

            float mcx = q.x + 30.f, mcy = q.cy(), mrd = 18.f;
            if (ev.unlocked) {
                if (!A.lite) radialPx(PX(mcx), PY(mcy), 28.f * G.sc, GOLD, 0.16f, 1.8f);
                fillCircle(mcx, mcy, mrd, linearG(mcx, mcy - mrd, mcx, mcy + mrd, {{0.f, GOLD_LT}, {1.f, GOLD}}));
                drawIcon(bd.icon, mcx, mcy, 8.5f, rgb(0x3B2300), A.time);
            } else {
                fillCircle(mcx, mcy, mrd, solid(rgba(255, 255, 255, 0.06f)));
                arcStroke(mcx, mcy, mrd - 2.f, -PI_F / 2, -PI_F / 2 + TAU_F * ev.pct, 2.3f, solid(pal.accent), 0, 0, true);
                drawIcon(bd.icon, mcx, mcy, 8.0f, pal.accent, A.time);
            }

            float tx = q.x + 58.f, rx = q.right() - 14.f;
            std::string badgeTag = ev.unlocked ? "Unlocked" : ev.progLabel;
            Col tagCol = ev.unlocked ? GOLD_DK : pal.accent;
            float twTag = tw(F_SANS_B, 10.f, badgeTag) + 12.f;
            R tagR{rx - twTag, q.y + 9.f, twTag, 18.f};
            text(F_SANS_B, 13.f, ellipsize(F_SANS_B, 13.f, bd.name, std::max(50.f, tagR.x - tx - 8.f)), tx, q.y + 18.f, INK);
            fillRR(tagR, 9.f, solid(withA(tagCol, 0.16f)));
            text(F_SANS_B, 10.f, badgeTag, tagR.cx(), tagR.cy(), tagCol, 1);

            text(F_SANS, 11.f, ellipsize(F_SANS, 11.f, bd.desc, q.w - 72.f), tx, q.y + 36.f, MUTED);

            R tr{tx, q.bottom() - 13.f, rx - tx, 4.5f};
            fillRR(tr, 2.25f, solid(rgba(255, 255, 255, 0.08f)));
            float fw = std::max(4.5f, tr.w * ev.pct);
            fillRR(tr.x, tr.y, fw, tr.h, 2.25f, solid(ev.unlocked ? GOLD : pal.accent));
        }
        popClip();
        scrollbarFor(A.badgeSc, R{RL.W - 5.f, RL.listR.y + 4.f, 3.f, RL.listR.h - 8.f}, RL.contentH, RL.listR.h);
    }

    G.alpha = 1.f; G.ty = 0.f; G.snap = true;
    SDL_SetRenderClipRect(G.ren, nullptr);
    if (gFrame % 240 == 0) flushTextCaches(false);
    return true;
}

void resetAssets() {
    flushTextCaches(true);
    for (auto& t : gBgMid.tex) if (t) { SDL_DestroyTexture(t); t = nullptr; }
    gBgMid.w = gBgMid.h = 0; gBgMid.bakeFailed = false;
    for (auto& t : gBgRight.tex) if (t) { SDL_DestroyTexture(t); t = nullptr; }
    gBgRight.w = gBgRight.h = 0; gBgRight.bakeFailed = false;
    sWrapCache.clear();
    gCachedBadges.clear();
    for (int& v : gBadgeSig) v = -1;
    gFontPickFailed = false;
    A.fontsReady = false;
    if (A.curDefault) { SDL_DestroyCursor(A.curDefault); A.curDefault = nullptr; }
    if (A.curPointer) { SDL_DestroyCursor(A.curPointer); A.curPointer = nullptr; }
    if (A.curText) { SDL_DestroyCursor(A.curText); A.curText = nullptr; }
    A.curState = -1;
}

}  // namespace Embed
}  // namespace ProfilePage

