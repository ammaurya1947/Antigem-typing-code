#include "review_page.hpp"
#include "keymap_heatmap.hpp"
#include "hindi_keymap.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <list>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>
#include <zlib.h>

namespace ReviewPage {
namespace {

static bool  gExporting = false;
static float gExportPageH = 0.f;

constexpr float PI_F  = 3.14159265358979f;
constexpr float TAU_F = 6.28318530717958f;

inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
inline float sat(float v) { return clampf(v, 0.f, 1.f); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float damp(float cur, float tgt, float rate, float dt) { return cur + (tgt - cur) * (1.f - std::exp(-rate * dt)); }
float easeOutCubic(float t) { t = sat(t); float u = 1 - t; return 1 - u * u * u; }
float easeOutQuart(float t) { t = sat(t); float u = 1 - t; return 1 - u * u * u * u; }
float easeInOutCubic(float t) { t = sat(t); return t < .5f ? 4.f * t * t * t : 1.f - std::pow(-2.f * t + 2.f, 3.f) * .5f; }
float easeOutQuint(float t) { t = sat(t); float u = 1 - t; return 1 - u * u * u * u * u; }
float easeOutBack(float t) {
    t = sat(t);
    const float c1 = 0.7f, c3 = c1 + 1.f;
    float u = t - 1.f;
    return 1.f + c3 * u * u * u + c1 * u * u;
}

struct Spring {
    float x = 0, v = 0;
    void step(float target, float k, float zeta, float dt) {
        const int n = 3; float h = dt / n;
        for (int i = 0; i < n; i++) {
            float a = k * (target - x) - 2.f * zeta * std::sqrt(k) * v;
            v += a * h; x += v * h;
        }
    }
};

struct Col { float r = 0, g = 0, b = 0, a = 1; };
constexpr Col rgb(uint32_t hex, float a = 1.f) {
    return Col{((hex >> 16) & 255) / 255.f, ((hex >> 8) & 255) / 255.f, (hex & 255) / 255.f, a};
}
constexpr Col rgba(int r, int g, int b, float a) { return Col{r / 255.f, g / 255.f, b / 255.f, a}; }
Col mixc(const Col& a, const Col& b, float t) {
    return Col{lerpf(a.r, b.r, t), lerpf(a.g, b.g, t), lerpf(a.b, b.b, t), lerpf(a.a, b.a, t)};
}
Col withA(Col c, float a) { c.a = a; return c; }

// Deep midnight indigo backdrop for crisp glass & vibrant metric contrast
const uint32_t kBgHex    = 0x0B1021;
const Col      C_GLASS   = rgb(0x12182C);
const Col      C_TEXT    = rgb(0xFFFFFF);
const Col      C_SEC     = rgb(0xCBD5E1);
const Col      C_CYAN    = rgb(0x22D3EE);
const Col      C_BLUE    = rgb(0x3B82F6);
const Col      C_MAGENTA = rgb(0xFB4D6D);
const Col      C_VIOLET  = rgb(0x9D88F9);
const Col      C_AMBER   = rgb(0xFBBF24);
const Col      C_EMERALD = rgb(0x10B981);
const Col      C_DARKTXT = rgb(0x0F172A);
const Col      C_BLACK   = rgba(0, 0, 0, 1);

std::string fmt1(float v) { char b[32]; std::snprintf(b, sizeof b, "%.1f", v); return b; }

static TypingBackend::SessionResult S;

// ============================================================================
//  Batched Vector Renderer (same high-AA mesh backend as review.cpp)
// ============================================================================
struct Tilt { bool on = false; float cx = 0, cy = 0, sX = 0, cX = 1, sY = 0, cY = 1, P = 1000; };
struct Gfx {
    SDL_Renderer* ren = nullptr;
    float sc = 1, density = 1, tx = 0, ty = 0, baseTy = 0, alpha = 1;
    float ox = 0, oy = 0;
    int pxW = 1280, pxH = 720;
    bool snapText = true;
    Tilt tilt;
};
static Gfx G;
inline float PX(float x) { return (x + G.tx) * G.sc + G.ox; }
inline float PY(float y) { return (y + G.ty) * G.sc + G.oy; }

struct R {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    float cx() const { return x + w * .5f; }
    float cy() const { return y + h * .5f; }
    bool has(float px, float py) const { return px >= x && px <= x + w && py >= y && py <= y + h; }
};

inline void applyTilt(float& x, float& y) {
    if (!G.tilt.on) return;
    const Tilt& t = G.tilt;
    float dx = x - t.cx, dy = y - t.cy;
    float y1 = dy * t.cX, z1 = dy * t.sX;
    float x2 = dx * t.cY + z1 * t.sY, z2 = -dx * t.sY + z1 * t.cY;
    float s = t.P / (t.P - z2);
    x = t.cx + x2 * s; y = t.cy + y1 * s;
}
inline SDL_Vertex mkv(float x, float y, const Col& c, float u = 0, float v = 0) {
    applyTilt(x, y);
    SDL_Vertex vt;
    vt.position.x = x; vt.position.y = y;
    vt.color.r = c.r; vt.color.g = c.g; vt.color.b = c.b; vt.color.a = c.a * G.alpha;
    vt.tex_coord.x = u; vt.tex_coord.y = v;
    return vt;
}

struct Batch { std::vector<SDL_Vertex> v; std::vector<int> i; };
static Batch gB;
void flushBatch() {
    if (gB.i.empty()) { gB.v.clear(); return; }
    SDL_RenderGeometry(G.ren, nullptr, gB.v.data(), (int)gB.v.size(), gB.i.data(), (int)gB.i.size());
    gB.v.clear(); gB.i.clear();
}
inline void maybeFlush(int add) { if ((int)gB.v.size() + add > 60000) flushBatch(); }
inline int vbase() { return (int)gB.v.size(); }
inline void vtx(float x, float y, const Col& c) { gB.v.push_back(mkv(x, y, c)); }
inline void tri(int a, int b, int c) { gB.i.push_back(a); gB.i.push_back(b); gB.i.push_back(c); }

struct TQ { SDL_Texture* tex; float x[4], y[4]; float u0, u1; Col c[4]; };
static std::vector<TQ> gTQ;
void queueQuad(SDL_Texture* tex, float X, float Y, float w, float h, const Col c[4], float u0 = 0, float u1 = 1) {
    TQ q; q.tex = tex; q.u0 = u0; q.u1 = u1;
    float xs[4] = {X, X + w, X + w, X}, ys[4] = {Y, Y, Y + h, Y + h};
    for (int i = 0; i < 4; i++) { applyTilt(xs[i], ys[i]); q.x[i] = xs[i]; q.y[i] = ys[i]; q.c[i] = c[i]; q.c[i].a *= G.alpha; }
    gTQ.push_back(q);
}
void flushText() {
    if (gTQ.empty()) return;
    static std::vector<int> ord;
    ord.resize(gTQ.size());
    for (size_t i = 0; i < ord.size(); i++) ord[i] = (int)i;
    std::sort(ord.begin(), ord.end(), [](int a, int b) {
        uintptr_t ta = (uintptr_t)gTQ[a].tex, tb = (uintptr_t)gTQ[b].tex;
        return ta != tb ? ta < tb : a < b;
    });
    static std::vector<SDL_Vertex> V; static std::vector<int> I;
    V.clear(); I.clear();
    SDL_Texture* cur = gTQ[ord[0]].tex;
    auto submit = [&]() {
        if (!I.empty()) SDL_RenderGeometry(G.ren, cur, V.data(), (int)V.size(), I.data(), (int)I.size());
        V.clear(); I.clear();
    };
    for (int oi : ord) {
        const TQ& q = gTQ[oi];
        if (q.tex != cur) { submit(); cur = q.tex; }
        int b = (int)V.size();
        const float us[4] = {q.u0, q.u1, q.u1, q.u0}, vs[4] = {0, 0, 1, 1};
        for (int k = 0; k < 4; k++) {
            SDL_Vertex vt;
            vt.position.x = q.x[k]; vt.position.y = q.y[k];
            vt.color.r = q.c[k].r; vt.color.g = q.c[k].g; vt.color.b = q.c[k].b; vt.color.a = q.c[k].a;
            vt.tex_coord.x = us[k]; vt.tex_coord.y = vs[k];
            V.push_back(vt);
        }
        I.push_back(b); I.push_back(b + 1); I.push_back(b + 2); I.push_back(b); I.push_back(b + 2); I.push_back(b + 3);
    }
    submit();
    gTQ.clear();
}
void flushLayer() { flushBatch(); flushText(); }

struct StopsN {
    int n = 0; float t[6]{}; Col c[6]{};
    Col at(float u) const {
        if (n == 0) return Col{};
        u = sat(u);
        if (u <= t[0]) return c[0];
        for (int i = 1; i < n; i++)
            if (u <= t[i]) return mixc(c[i - 1], c[i], (u - t[i - 1]) / std::max(1e-5f, t[i] - t[i - 1]));
        return c[n - 1];
    }
};
StopsN stopsOf(std::initializer_list<std::pair<float, Col>> l) {
    StopsN s;
    for (auto& p : l) if (s.n < 6) { s.t[s.n] = p.first; s.c[s.n] = p.second; s.n++; }
    return s;
}
StopsN evenS(std::initializer_list<Col> l) {
    StopsN s; int n = (int)l.size(), i = 0;
    for (auto& c : l) { if (s.n < 6) { s.t[s.n] = n > 1 ? (float)i / (n - 1) : 0.f; s.c[s.n] = c; s.n++; } i++; }
    return s;
}
struct PSolid { Col c; Col operator()(float, float) const { return c; } };
struct PLinear {
    float ax, ay, bx, by; StopsN st;
    Col operator()(float px, float py) const {
        float dx = bx - ax, dy = by - ay;
        return st.at(((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy + 1e-6f));
    }
};
struct PConic {
    float cx, cy, from; StopsN st;
    Col operator()(float px, float py) const {
        float a = std::atan2(px - cx, -(py - cy)) - from;
        a = std::fmod(a, TAU_F); if (a < 0) a += TAU_F;
        return st.at(a / TAU_F);
    }
};
PLinear linearG(float x0, float y0, float x1, float y1, const StopsN& st) {
    return PLinear{PX(x0), PY(y0), PX(x1), PY(y1), st};
}
PLinear tintFill(const R& r, Col tint, float ta, Col base) {
    base.a = 1.f;
    Col t0 = mixc(base, withA(tint, 1.f), ta); t0.a = 1.f;
    return linearG(r.x, r.y, r.right(), r.bottom(), stopsOf({{0.f, t0}, {1.f, base}}));
}

struct PP { float x, y, nx, ny; };
static std::vector<PP> gP, gQ;
void perimeter(float x, float y, float w, float h, float r, float step, std::vector<PP>& out) {
    r = std::max(0.01f, std::min(r, std::min(w, h) * 0.5f));
    int n = std::clamp((int)(r / 3.2f) + 2, 3, 12);
    float cx[4] = {x + r, x + w - r, x + w - r, x + r};
    float cy[4] = {y + r, y + r, y + h - r, y + h - r};
    float a0[4] = {PI_F, 1.5f * PI_F, 0.f, 0.5f * PI_F};
    out.clear();
    static std::vector<PP> tmp;
    // Corner sin/cos are computed once per segment count, then reused.
    struct Arc { bool ok = false; float c[4][13], s[4][13]; };
    static Arc arcs[13];
    Arc& arc = arcs[n];
    if (!arc.ok) {
        for (int k = 0; k < 4; k++)
            for (int i = 0; i <= n; i++) {
                float a = a0[k] + (PI_F * 0.5f) * i / n;
                arc.c[k][i] = std::cos(a); arc.s[k][i] = std::sin(a);
            }
        arc.ok = true;
    }
    for (int k = 0; k < 4; k++) {
        tmp.clear();
        for (int i = 0; i <= n; i++) {
            float c = arc.c[k][i], s = arc.s[k][i];
            tmp.push_back({cx[k] + r * c, cy[k] + r * s, c, s});
        }
        PP lk = tmp.back();
        out.insert(out.end(), tmp.begin(), tmp.end());
        if (step > 0) {
            int k2 = (k + 1) % 4;
            float a2 = a0[k2], c2 = std::cos(a2), s2 = std::sin(a2);
            PP nf = {cx[k2] + r * c2, cy[k2] + r * s2, c2, s2};
            float len = std::hypot(nf.x - lk.x, nf.y - lk.y);
            int m = (int)(len / step);
            for (int j = 1; j < m; j++) {
                float t = (float)j / m;
                out.push_back({lk.x + (nf.x - lk.x) * t, lk.y + (nf.y - lk.y) * t, lk.nx, lk.ny});
            }
        }
    }
}
template <class F>
void fillRR(float x, float y, float w, float h, float rad, const F& f, float stepDp = 0) {
    if (w <= 0 || h <= 0) return;
    float X = PX(x), Y = PY(y), W = w * G.sc, H = h * G.sc;
    perimeter(X, Y, W, H, rad * G.sc, stepDp * G.sc, gP);
    int n = (int)gP.size();
    maybeFlush(2 * n + 1);
    int b = vbase();
    float cx = X + W * .5f, cy = Y + H * .5f;
    vtx(cx, cy, f(cx, cy));
    for (int i = 0; i < n; i++) vtx(gP[i].x - gP[i].nx * .5f, gP[i].y - gP[i].ny * .5f, f(gP[i].x, gP[i].y));
    for (int i = 0; i < n; i++) {
        Col c = f(gP[i].x, gP[i].y); c.a = 0;
        vtx(gP[i].x + gP[i].nx * .5f, gP[i].y + gP[i].ny * .5f, c);
    }
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        tri(b, b + 1 + i, b + 1 + j);
        tri(b + 1 + i, b + 1 + n + i, b + 1 + n + j);
        tri(b + 1 + i, b + 1 + n + j, b + 1 + j);
    }
}
void fillRR(float x, float y, float w, float h, float rad, Col c, float s = 0) { fillRR(x, y, w, h, rad, PSolid{c}, s); }
template <class F> void fillRR(const R& r, float rad, const F& f, float s = 0) { fillRR(r.x, r.y, r.w, r.h, rad, f, s); }
void fillRR(const R& r, float rad, Col c, float s = 0) { fillRR(r.x, r.y, r.w, r.h, rad, PSolid{c}, s); }

template <class F>
void stripN(const std::vector<PP>& p, bool closed, const float* offs, const float* al, int m, const F& f) {
    int n = (int)p.size();
    if (n < 2) return;
    maybeFlush(n * m);
    int b = vbase();
    for (int i = 0; i < n; i++) {
        Col c = f(p[i].x, p[i].y);
        for (int k = 0; k < m; k++) {
            Col cc = c; cc.a *= al[k];
            vtx(p[i].x + p[i].nx * offs[k], p[i].y + p[i].ny * offs[k], cc);
        }
    }
    int segs = closed ? n : n - 1;
    for (int s = 0; s < segs; s++) {
        int i = s, j = (s + 1) % n;
        for (int k = 0; k < m - 1; k++) {
            int a = b + i * m + k, bb = a + 1, c = b + j * m + k + 1, d = b + j * m + k;
            tri(a, bb, c); tri(a, c, d);
        }
    }
}
template <class F>
void edgeStrip(const std::vector<PP>& p, bool closed, float htPx, const F& f) {
    float in = std::max(htPx - 0.5f, 0.f);
    float offs[4] = {-htPx - 0.5f, -in, in, htPx + 0.5f};
    float al[4] = {0, 1, 1, 0};
    stripN(p, closed, offs, al, 4, f);
}
template <class F>
void strokeRR(float x, float y, float w, float h, float rad, float t, const F& f, float stepDp = 0) {
    float tp = std::max(1.f, t * G.sc);
    float X = PX(x) + tp * .5f, Y = PY(y) + tp * .5f, W = w * G.sc - tp, H = h * G.sc - tp;
    float Rr = std::max(0.5f, rad * G.sc - tp * .5f);
    if (W <= 0 || H <= 0) return;
    perimeter(X, Y, W, H, Rr, stepDp * G.sc, gP);
    edgeStrip(gP, true, tp * .5f, f);
}
void strokeRR(float x, float y, float w, float h, float rad, float t, Col c, float s = 0) { strokeRR(x, y, w, h, rad, t, PSolid{c}, s); }
template <class F> void strokeRR(const R& r, float rad, float t, const F& f, float s = 0) { strokeRR(r.x, r.y, r.w, r.h, rad, t, f, s); }
void strokeRR(const R& r, float rad, float t, Col c, float s = 0) { strokeRR(r.x, r.y, r.w, r.h, rad, t, PSolid{c}, s); }

void glowRR(float x, float y, float w, float h, float rad, float spread, Col c, float peak) {
    if (peak <= 0.002f || w <= 0 || h <= 0) return;
    perimeter(PX(x), PY(y), w * G.sc, h * G.sc, rad * G.sc, 0, gP);
    float sp = spread * G.sc;
    float offs[5] = {0, .2f * sp, .45f * sp, .72f * sp, sp};
    float al[5] = {peak, .62f * peak, .3f * peak, .1f * peak, 0};
    stripN(gP, true, offs, al, 5, PSolid{c});
}
void glowRR(const R& r, float rad, float spread, Col c, float peak) { glowRR(r.x, r.y, r.w, r.h, rad, spread, c, peak); }
void fillCircle(float cx, float cy, float r, Col c) { fillRR(cx - r, cy - r, 2 * r, 2 * r, r, PSolid{c}); }
void ringDp(float cx, float cy, float r, float t, Col c) { strokeRR(cx - r, cy - r, 2 * r, 2 * r, r, t, PSolid{c}); }

template <class F>
void strokePolyPx(const std::vector<std::pair<float, float>>& pts, float thickPx, const F& f) {
    int n = (int)pts.size();
    if (n < 2) return;
    gQ.resize(n);
    for (int i = 0; i < n; i++) {
        int a = std::max(0, i - 1), b = std::min(n - 1, i + 1);
        float dx = pts[b].first - pts[a].first, dy = pts[b].second - pts[a].second;
        float l = std::hypot(dx, dy); if (l < 1e-6f) { dx = 1; dy = 0; l = 1; }
        gQ[i] = {pts[i].first, pts[i].second, -dy / l, dx / l};
    }
    edgeStrip(gQ, false, std::max(0.5f, thickPx * .5f), f);
}
static std::vector<std::pair<float, float>> gPts;
void toPx(const std::vector<std::pair<float, float>>& dp) {
    gPts.clear();
    for (auto& q : dp) gPts.push_back({PX(q.first), PY(q.second)});
}
template <class F>
void dashedPoly(const std::vector<std::pair<float, float>>& pts, float thickPx, float dashPx, float gapPx, const F& f) {
    if (pts.size() < 2) return;
    static std::vector<std::pair<float, float>> cur; cur.clear(); bool on = true; float rem = dashPx;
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
void lineDp(float x0, float y0, float x1, float y1, float thickDp, Col c) {
    static std::vector<std::pair<float, float>> t2(2);
    t2[0] = {PX(x0), PY(y0)}; t2[1] = {PX(x1), PY(y1)};
    strokePolyPx(t2, std::max(1.f, thickDp * G.sc), PSolid{c});
    if (c.a > .98f && thickDp >= 1.3f) {  // round caps (opaque only, avoids double blend)
        fillCircle(x0, y0, thickDp * .5f, c);
        fillCircle(x1, y1, thickDp * .5f, c);
    }
}
// Polyline icon on a 24x24 grid, centred at (cx, cy).
void path24(float cx, float cy, float s, std::initializer_list<std::pair<float, float>> p, Col c) {
    const float k = s / 24.f, th = std::max(1.3f, s * .09f);
    const std::pair<float, float>* q = p.begin();
    for (size_t i = 0; i + 1 < p.size(); i++)
        lineDp(cx + (q[i].first - 12) * k, cy + (q[i].second - 12) * k,
               cx + (q[i + 1].first - 12) * k, cy + (q[i + 1].second - 12) * k, th, c);
}
template <class F> void hline(float x0, float x1, float y, float thickDp, const F& f) {
    static std::vector<std::pair<float, float>> pts;
    pts.clear();
    int n = 24;
    for (int i = 0; i <= n; i++) pts.push_back({PX(x0 + (x1 - x0) * i / n), PY(y)});
    strokePolyPx(pts, std::max(1.f, thickDp * G.sc), f);
}
void polyOutline(const float* xs, const float* ys, int n, float htPx, Col c) {
    gQ.resize(n);
    for (int i = 0; i < n; i++) {
        int a = (i + n - 1) % n, b = (i + 1) % n;
        float dx = xs[b] - xs[a], dy = ys[b] - ys[a];
        float l = std::hypot(dx, dy); if (l < 1e-6f) { dx = 1; dy = 0; l = 1; }
        gQ[i] = {xs[i], ys[i], -dy / l, dx / l};
    }
    edgeStrip(gQ, true, htPx, PSolid{c});
}
void arcPts(float cx, float cy, float r, float a0, float a1) {
    float rp = r * G.sc;
    int segs = std::max(8, (int)(std::fabs(a1 - a0) * rp / 5.f));
    gQ.resize(segs + 1);
    for (int i = 0; i <= segs; i++) {
        float a = a0 + (a1 - a0) * i / segs, c = std::cos(a), s = std::sin(a);
        gQ[i] = {PX(cx) + c * rp, PY(cy) + s * rp, c, s};
    }
}
template <class F> void arcStroke(float cx, float cy, float r, float a0, float a1, float thDp, const F& f) {
    arcPts(cx, cy, r, a0, a1);
    edgeStrip(gQ, false, thDp * G.sc * .5f, f);
}
template <class F> void arcGlow(float cx, float cy, float r, float a0, float a1, float thDp, float spreadDp, float alpha, const F& f) {
    arcPts(cx, cy, r, a0, a1);
    float ht = thDp * G.sc * .5f, sp = spreadDp * G.sc;
    float offs[6] = {-ht - sp, -ht - sp * .4f, -ht, ht, ht + sp * .4f, ht + sp};
    float al[6] = {0, alpha * .5f, alpha, alpha, alpha * .5f, 0};
    stripN(gQ, false, offs, al, 6, f);
}
template <class F> void ringStroke(float cx, float cy, float r, float thDp, const F& f) {
    float rp = r * G.sc;
    int segs = std::max(24, (int)(TAU_F * rp / 5.f));
    gQ.resize(segs);
    for (int i = 0; i < segs; i++) {
        float a = TAU_F * i / segs, c = std::cos(a), s = std::sin(a);
        gQ[i] = {PX(cx) + c * rp, PY(cy) + s * rp, c, s};
    }
    edgeStrip(gQ, true, thDp * G.sc * .5f, f);
}
void radialPx(float cx, float cy, float r, Col c, float peak, float pw) {
    if (peak <= 0.002f || r <= 1) return;
    const int K = r < 30.f ? 3 : 5, Sg = r < 30.f ? 14 : 24;
    maybeFlush(1 + K * Sg);
    int b = vbase();
    Col cc = c; cc.a = peak; vtx(cx, cy, cc);
    for (int k = 1; k <= K; k++) {
        float t = (float)k / K; Col c2 = c; c2.a = peak * std::pow(1.f - t, pw);
        for (int s = 0; s < Sg; s++) {
            float a = TAU_F * s / Sg;
            vtx(cx + std::cos(a) * r * t, cy + std::sin(a) * r * t, c2);
        }
    }
    for (int s = 0; s < Sg; s++) tri(b, b + 1 + s, b + 1 + (s + 1) % Sg);
    for (int k = 1; k < K; k++) {
        int b0 = b + 1 + (k - 1) * Sg, b1 = b + 1 + k * Sg;
        for (int s = 0; s < Sg; s++) {
            int s2 = (s + 1) % Sg;
            tri(b0 + s, b1 + s, b1 + s2); tri(b0 + s, b1 + s2, b0 + s2);
        }
    }
}
void radialDp(float cx, float cy, float r, Col c, float peak, float pw) { radialPx(PX(cx), PY(cy), r * G.sc, c, peak, pw); }
void starPx(float cx, float cy, float r, float inner, Col c, int pts = 4, float rot = 0) {
    maybeFlush(2 * pts + 1);
    int b = vbase();
    vtx(cx, cy, c);
    for (int i = 0; i < 2 * pts; i++) {
        float a = rot + PI_F * i / pts - PI_F / 2, rr = (i % 2 == 0) ? r : inner;
        vtx(cx + std::cos(a) * rr, cy + std::sin(a) * rr, c);
    }
    for (int i = 0; i < 2 * pts; i++) tri(b, b + 1 + i, b + 1 + (i + 1) % (2 * pts));
}

static SDL_Rect gViewportClip{0, 0, 1280, 720};
static bool gHasViewportClip = false;

void clipDpRect(const SDL_Rect& base, float x, float y, float w, float h) {
    flushBatch();
    SDL_Rect rc{
        (int)std::floor(PX(x)), (int)std::floor(PY(y)),
        (int)std::ceil(w * G.sc), (int)std::ceil(h * G.sc)
    };
    if (gHasViewportClip) {
        int x0 = std::max(rc.x, base.x), y0 = std::max(rc.y, base.y);
        int x1 = std::min(rc.x + rc.w, base.x + base.w), y1 = std::min(rc.y + rc.h, base.y + base.h);
        rc = SDL_Rect{x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }
    SDL_SetRenderClipRect(G.ren, &rc);
}
void clipDp(const R& r) { clipDpRect(gViewportClip, r.x, r.y, r.w, r.h); }
void clipOff() {
    flushBatch();
    SDL_SetRenderClipRect(G.ren, gHasViewportClip ? &gViewportClip : nullptr);
}

// ============================================================================
//  Embedded Font System (Latin + Devanagari fallback via LearnTypingFonts)
// ============================================================================
enum FontKind { F_SANS = 0, F_SANS_B = 1, F_MONO = 2, F_MONO_B = 3 };
static std::unordered_map<int, TTF_Font*> gFonts;
static std::list<int> gFontLru;
static std::unordered_map<int, std::list<int>::iterator> gFontLruIt;
static std::unordered_map<int, TTF_Font*> gFbFonts; // key: (bold?1:0)*4096 + px
static std::list<int> gFbFontLru;
static std::unordered_map<int, std::list<int>::iterator> gFbFontLruIt;
struct TexEntry {
    SDL_Texture* tex = nullptr;
    int w = 0, h = 0;
    uint64_t used = 0;
    bool failed = false;
    std::list<uint64_t>::iterator it;
};
struct MeasEntry {
    int w = 0, h = 0;
    std::list<uint64_t>::iterator it;
};
static std::unordered_map<uint64_t, TexEntry> gTex;
static std::list<uint64_t> gTexOrder;           // O(1) LRU order for texture cache
static std::unordered_map<uint64_t, MeasEntry> gMeasure;
static std::list<uint64_t> gMeasureOrder;       // O(1) LRU order for measure cache
static SDL_Renderer* gBoundRen = nullptr;
static uint64_t gFrame = 0;
static const uint64_t kTexLingerFrames = 120;
static const size_t kMaxTexEntries = 1024;
static const size_t kMaxMeasureEntries = 2048;
static const size_t kMaxFonts = 64;
static const size_t kMaxFbFonts = 32;

const std::vector<unsigned char>& fontBytes(int idx) {
    return TTF_ScriptText::fb64Bytes(idx);
}

uint64_t hashStr(int kind, int px, const char* s, size_t n) {
    uint64_t h = 1469598103934665603ULL;
    auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ULL; };
    mix((uint64_t)kind + 1); mix((uint64_t)px);
    for (size_t i = 0; i < n; i++) mix((unsigned char)s[i]);
    return h;
}

int fpx(float dp) { return std::max(6, (int)std::lround(dp * G.sc)); }

TTF_Font* getDevaFallback(bool bold, int px) {
    int fkey = (bold ? 1 : 0) * 4096 + px;
    auto it = gFbFonts.find(fkey);
    if (it != gFbFonts.end()) {
        auto lit = gFbFontLruIt.find(fkey);
        if (lit != gFbFontLruIt.end()) gFbFontLru.splice(gFbFontLru.end(), gFbFontLru, lit->second);
        return it->second;
    }
    TTF_Font* fb = TTF_ScriptText::openDevaFont(bold, (float)px, TTF_HINTING_NORMAL);
    if (!fb) return nullptr;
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

TTF_Font* getFont(int kind, int px) {
    int key = kind * 4096 + px;
    auto it = gFonts.find(key);
    if (it != gFonts.end()) {
        auto lit = gFontLruIt.find(key);
        if (lit != gFontLruIt.end()) gFontLru.splice(gFontLru.end(), gFontLru, lit->second);
        return it->second;
    }
    // Map kinds to embedded FB64 indices: 0->InterReg(0), 1->InterBold(3), 2->MonoReg(7), 3->MonoBold(8)
    static const int slotMap[4] = {0, 3, 7, 8};
    const auto& bytes = fontBytes(slotMap[std::clamp(kind, 0, 3)]);
    TTF_Font* f = nullptr;
    if (!bytes.empty()) {
        if (SDL_IOStream* io = SDL_IOFromConstMem(bytes.data(), bytes.size()))
            f = TTF_OpenFontIO(io, true, (float)px);
    }
    if (!f) {
        const char* sysFb = (kind >= 2) ? "/system/fonts/DroidSansMono.ttf" : "/system/fonts/Roboto-Regular.ttf";
        f = TTF_OpenFont(sysFb, (float)px);
        if (f && (kind == 1 || kind == 3)) TTF_SetFontStyle(f, TTF_STYLE_BOLD);
    }
    if (!f) return nullptr;
    TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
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

TexEntry* makeTex(uint64_t key, int kind, int px, const char* s) {
    if (!G.ren) return nullptr;
    TTF_Font* f = getFont(kind, px);
    TTF_Font* df = getDevaFallback(kind == 1 || kind == 3, px);
    TexEntry e;
    e.used = gFrame;
    if (f || df) {
        SDL_Color white = {255, 255, 255, 255};
        SDL_Surface* sf = TTF_ScriptText::renderStringBlended(f, df, s, 0, white);
        if (sf) {
            e.tex = SDL_CreateTextureFromSurface(G.ren, sf);
            e.w = sf->w; e.h = sf->h;
            SDL_DestroySurface(sf);
            if (e.tex) SDL_SetTextureScaleMode(e.tex, SDL_SCALEMODE_NEAREST);
        }
    }
    if (!e.tex) return nullptr;
    while (gTex.size() >= kMaxTexEntries && !gTexOrder.empty()) {
        uint64_t oldKey = gTexOrder.front();
        gTexOrder.pop_front();
        auto oit = gTex.find(oldKey);
        if (oit != gTex.end()) {
            if (oit->second.tex) SDL_DestroyTexture(oit->second.tex);
            gTex.erase(oit);
        }
    }
    e.failed = false;
    e.it = gTexOrder.insert(gTexOrder.end(), key);
    TexEntry& stored = (gTex[key] = e);
    return &stored;
}
TexEntry* getTex(int kind, int px, const std::string& s) {
    if (s.empty()) return nullptr;
    uint64_t key = hashStr(kind, px, s.data(), s.size());
    auto it = gTex.find(key);
    if (it != gTex.end()) {
        if (it->second.failed || !it->second.tex) return nullptr;
        it->second.used = gFrame;
        gTexOrder.splice(gTexOrder.end(), gTexOrder, it->second.it);
        return &it->second;
    }
    return makeTex(key, kind, px, s.c_str());
}
TexEntry* getGlyph(int kind, int px, char ch) {
    char b[2] = {ch, 0};
    uint64_t key = hashStr(kind, px, b, 1);
    auto it = gTex.find(key);
    if (it != gTex.end()) {
        if (it->second.failed || !it->second.tex) return nullptr;
        it->second.used = gFrame;
        gTexOrder.splice(gTexOrder.end(), gTexOrder, it->second.it);
        return &it->second;
    }
    return makeTex(key, kind, px, b);
}
void flushTextCaches(bool all) {
    if (all) {
        for (auto& kv : gTex) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
        gTex.clear();
        gTexOrder.clear();
        for (auto& kv : gFonts) if (kv.second) TTF_CloseFont(kv.second);
        gFonts.clear(); gFontLru.clear(); gFontLruIt.clear();
        for (auto& kv : gFbFonts) if (kv.second) TTF_CloseFont(kv.second);
        gFbFonts.clear(); gFbFontLru.clear(); gFbFontLruIt.clear();
        gMeasure.clear();
        gMeasureOrder.clear();
        gBoundRen = nullptr;
        return;
    }
    // O(evicted) front pop since gTexOrder is sorted oldest->newest by used frame.
    while (!gTexOrder.empty()) {
        uint64_t k = gTexOrder.front();
        auto it = gTex.find(k);
        if (it == gTex.end()) { gTexOrder.pop_front(); continue; }
        if (it->second.used + kTexLingerFrames >= gFrame) break;
        if (it->second.tex) SDL_DestroyTexture(it->second.tex);
        gTex.erase(it);
        gTexOrder.pop_front();
    }
    while (gMeasure.size() > kMaxMeasureEntries && !gMeasureOrder.empty()) {
        uint64_t k = gMeasureOrder.front();
        gMeasureOrder.pop_front();
        gMeasure.erase(k);
    }
}
int measurePx(int kind, int px, const std::string& s) {
    uint64_t key = hashStr(kind, px, s.data(), s.size());
    auto it = gMeasure.find(key);
    if (it == gMeasure.end()) {
        int w = 0, h = 0;
        TTF_Font* f = getFont(kind, px);
        TTF_Font* df = getDevaFallback(kind == 1 || kind == 3, px);
        if ((f || df) && !s.empty()) {
            TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &w, &h);
        }
        while (gMeasure.size() >= kMaxMeasureEntries && !gMeasureOrder.empty()) {
            uint64_t oldKey = gMeasureOrder.front();
            gMeasureOrder.pop_front();
            gMeasure.erase(oldKey);
        }
        auto lit = gMeasureOrder.insert(gMeasureOrder.end(), key);
        it = gMeasure.emplace(key, MeasEntry{w, h, lit}).first;
    } else {
        gMeasureOrder.splice(gMeasureOrder.end(), gMeasureOrder, it->second.it);
    }
    return it->second.w;
}
float tw(int kind, float size, const std::string& s) {
    if (s.empty()) return 0;
    return measurePx(kind, fpx(size), s) / G.sc;
}
std::string ellipsize(int kind, float size, const std::string& s, float maxW) {
    if (s.empty() || maxW <= 0.f) return "";
    if (tw(kind, size, s) <= maxW) return s;
    std::string out = s;
    while (!out.empty()) {
        size_t i = out.size() - 1;
        while (i > 0 && ((unsigned char)out[i] & 0xC0) == 0x80) --i;
        out.resize(i);
        if (out.empty()) break;
        if (tw(kind, size, out + "...") <= maxW) return out + "...";
    }
    return tw(kind, size, "...") <= maxW ? "..." : "";
}
bool hasNonAsciiStr(const std::string& s) {
    for (unsigned char c : s) if (c >= 0x80) return true;
    return false;
}
inline bool perChar(int kind, const std::string& s) { return kind >= F_MONO && !hasNonAsciiStr(s); }
inline bool snapNow() { return G.snapText && !G.tilt.on; }

float text(int kind, float size, const std::string& s, float x, float cy, Col c, int anchor = 0, float scaleY = 1.f) {
    if (s.empty() || scaleY < 0.02f) return 0;
    int px = fpx(size);
    float wdp = measurePx(kind, px, s) / G.sc;
    float X0 = PX(x - wdp * 0.5f * anchor), Yc = PY(cy);
    const Col cs[4] = {c, c, c, c};
    if (snapNow()) X0 = std::round(X0);
    if (perChar(kind, s)) {
        float adv = (float)measurePx(kind, px, "0");
        for (size_t i = 0; i < s.size(); i++) {
            if (s[i] == ' ') continue;
            TexEntry* t = getGlyph(kind, px, s[i]);
            if (!t) continue;
            float h = t->h * scaleY, Y = Yc - h * .5f;
            if (snapNow() && scaleY > 0.999f) Y = std::round(Y);
            queueQuad(t->tex, X0 + i * adv, Y, (float)t->w, h, cs);
        }
    } else {
        TexEntry* t = getTex(kind, px, s);
        if (!t) return wdp;
        float h = t->h * scaleY, Y = Yc - h * .5f;
        if (snapNow() && scaleY > 0.999f) Y = std::round(Y);
        queueQuad(t->tex, X0, Y, (float)t->w, h, cs);
    }
    return wdp;
}

template <class F>
float textGrad(int kind, float size, const std::string& s, float x, float cy, const F& f, int anchor = 0) {
    if (s.empty()) return 0;
    int px = fpx(size);
    float wdp = measurePx(kind, px, s) / G.sc;
    float X0 = PX(x - wdp * 0.5f * anchor), Yc = PY(cy);
    if (snapNow()) X0 = std::round(X0);
    TexEntry* t = getTex(kind, px, s);
    if (!t) return wdp;
    float Y = Yc - t->h * .5f; if (snapNow()) Y = std::round(Y);
    int N = std::clamp((int)(t->w / 8), 1, 64);
    for (int k = 0; k < N; k++) {
        float u0 = (float)k / N, u1 = (float)(k + 1) / N, xk = X0 + u0 * t->w, wk = (u1 - u0) * t->w;
        Col cl = f(xk, Yc), cr = f(xk + wk, Yc);
        const Col cs[4] = {cl, cr, cr, cl};
        queueQuad(t->tex, xk, Y, wk, (float)t->h, cs, u0, u1);
    }
    return wdp;
}

// ============================================================================
//  Layout & State
// ============================================================================
struct WordBox { R item, face; int idx = 0; bool wrong = false; };
struct HeatKeyRect {
    int r = 0, c = 0;
    R box;
    KeymapHeatmap::KeySpec spec;
};

struct Layout {
    float W = 0, fullH = 0, viewH = 0, footerH = 56.f, contentH = 0;
    int mode = 0;
    R card[9]; // 0 header 1 hero 2 acc 3 raw 4 cons 5 chart 6 breakdown 7 telemetry 8 paragraph
    R rank, pb, focusT, focusL, focusS, focusR, focusQ; float titleX = 0, titleCy = 0, titleMaxW = 300.f;
    R plot; float legendX = 0, legendY = 0; bool legendBelow = false; float yMin = 0, yMax = 40, avg = 0;
    std::vector<std::pair<float, float>> netCurve, rawCurve;
    R tile[9]; float groupLabelY[3] = {0, 0, 0}; float brkX = 0;

    // Telemetry + Unified HUD Heatmap Keyboard
    R handL, handR, bar, inspR, shiftBtn, board;
    float teleTitleY = 0, teleVerdictY = 0, legendHeatY = 0;
    bool verdictBelow = false;
    std::vector<HeatKeyRect> keys;

    std::vector<WordBox> words; R pbox; float paraFs = 16.f, paraLegX = 0, paraLegY = 0; bool paraLegBelow = false;
    bool heroChipsStacked = false;
};
static Layout L;
static const float kDelay[9] = {0.01f, 0.03f, 0.05f, 0.07f, 0.09f, 0.06f, 0.08f, 0.10f, 0.12f};

struct Conf { float x, y, w, h, vx, vy, rot, vr, alpha, flut, fv; Col col; };
struct Spark { float x, y, vx, vy, life, max, size; Col col; };
struct App {
    bool open = false;
    bool allowRetry = true;
    bool embedded = false;
    CloseAction pendingAction = CloseAction::None;
    SDL_Window* win = nullptr;
    float time = 0, scroll = 0, scrollTarget = 0, flingV = 0, sbAlpha = 0;
    bool ptrActive = false, ptrTouch = false;
    float ptrX = 0, ptrY = 0, pcx = 0, pcy = 0;
    bool down = false, dragging = false;
    bool fingerDown = false; SDL_FingerID fingerId = 0;
    float downX = 0, downY = 0, lastY = 0, dragV = 0; uint64_t lastTs = 0;
    bool seenFinger = false;

    float hover[9] = {0};
    float tilt[9][2] = {{0}};
    float tileHov[9] = {0};
    float keyHov[KeymapHeatmap::NUM_ROWS][20] = {{0}};
    std::vector<float> wordHov;
    Spring dial, ring;
    float tipA = 0, tipIdx = 0, popA = 0; int popId = -1;
    int openKeyR = -1, openKeyC = -1, inspKeyR = 2, inspKeyC = 4; // default F
    bool shiftOn = false;
    float shiftAnim = 0.f;
    float iAcc = 0, iWpm = 0, iErr = 0;
    int tapTile = -1;
    std::vector<float> flipT; std::vector<uint8_t> flipOn;
    float rankAng = 0, heroAng = 0;
    float shiftHov = 0, shareHov = 0, retryHov = 0, quitHov = 0;
    bool shareReq = false;
    float shareToastT = 0.f; std::string shareToastMsg;
    bool layoutDirty = true, burst = false;
    std::vector<Conf> conf; std::vector<Spark> sparks;
} A;

enum class PdfPhase { Idle, Generating, Writing, Ready, Failed };
struct PdfJob {
    PdfPhase phase = PdfPhase::Idle;
    int nextPage = 0, nPages = 0;
    float progress = 0.f;
    bool skipFrame = false, shareLaunched = false;
    std::string path, err;
    SDL_Texture* tex = nullptr;
    int pw = 0, ph = 0;
    float k = 1.f, pageHdp = 0.f;
    std::vector<std::vector<uint8_t>> pages;
    App exportA;
    Gfx exportG;
    Layout exportL;
    SDL_BlendMode savedBlend = SDL_BLENDMODE_BLEND;
    bool generating() const { return phase == PdfPhase::Generating || phase == PdfPhase::Writing; }
};
static PdfJob P;

int langIdx() { return (S.langCode == "HI") ? 1 : 0; }

std::string verdictStr() {
    float d = S.left.wpm - S.right.wpm;
    int di = (int)std::lround(std::fabs(d));
    if (std::fabs(d) <= 2) return "Balanced Hands";
    return d > 0 ? "Left +" + std::to_string(di) + " WPM Faster" : "Right +" + std::to_string(di) + " WPM Faster";
}

struct TD {
    float px, pv, headH, handsH, inspH, keyH, bpad, kgap, boardH, legH, natural, inner;
    bool verdictBelow, oneCol;
};
int heatLegendRows(float maxW) {
    const auto& lg = KeymapHeatmap::legendItems();
    float lpx = 8.6f;
    float x = 0.f;
    int rows = 1;
    for (const auto& it : lg) {
        float iw = 11.f + tw(F_SANS_B, lpx, it.label);
        if (x > 0.f && x + iw > maxW) {
            rows++;
            x = iw + 12.f;
        } else {
            x += iw + 12.f;
        }
    }
    return rows;
}
TD teleDims(float w) {
    TD d;
    d.pv = 16; d.px = w < 420 ? 12.f : 18.f; d.inner = std::max(180.f, w - 2 * d.px);
    float tW = tw(F_SANS_B, 14.8f, "Dual-Hand Telemetry"), vW = tw(F_SANS_B, 11.0f, verdictStr());
    d.verdictBelow = tW + 12 + vW > d.inner;
    d.headH = d.verdictBelow ? 38.f : 22.f;
    d.oneCol = d.inner < 250;
    d.handsH = d.oneCol ? 2 * 56.f + 8.f : 56.f;
    d.inspH = w < 520 ? 32.f : 26.f;
    d.bpad = 6.f; d.kgap = 3.f;
    float baseKeyH = (d.inner - 2 * d.bpad - 13 * d.kgap) / 15.f * 0.96f;
    d.keyH = w < 520 ? clampf(baseKeyH * 1.25f, 24.f, 32.f) : clampf(baseKeyH, 18.f, 27.f);
    d.boardH = 2 * d.bpad + 4 * d.keyH + 3 * d.kgap;
    d.legH = heatLegendRows(d.inner) * 16.f + 4.f;
    d.natural = d.pv + d.headH + 6 + d.handsH + 8 + 6 + 8 + d.inspH + 6 + d.boardH + 6 + d.legH + d.pv;
    return d;
}

const float kBrkHead = 34.f;
float brkNatural() { return 18 + kBrkHead + 214 + 18; }

void placeTele() {
    const R& c = L.card[7];
    TD d = teleDims(c.w);
    L.verdictBelow = d.verdictBelow;
    L.teleTitleY = c.y + d.pv + 11;
    L.teleVerdictY = d.verdictBelow ? c.y + d.pv + 29 : c.y + d.pv + 11;
    float hy = c.y + d.pv + d.headH + 6;
    if (d.oneCol) {
        L.handL = {c.x + d.px, hy, d.inner, 56.f};
        L.handR = {c.x + d.px, hy + 64.f, d.inner, 56.f};
    } else {
        float hw = (d.inner - 10) / 2;
        L.handL = {c.x + d.px, hy, hw, 56.f};
        L.handR = {c.x + d.px + hw + 10, hy, hw, 56.f};
    }
    L.bar = {c.x + d.px, hy + d.handsH + 8, d.inner, 6};

    float iy = L.bar.bottom() + 8;
    float sw = d.inspH >= 30.f ? 52.f : 46.f;
    float sh = d.inspH >= 30.f ? 28.f : 22.f;
    L.shiftBtn = {c.right() - d.px - sw, iy + (d.inspH - sh) * 0.5f, sw, sh};
    L.inspR    = {c.x + d.px, iy, std::max(80.f, d.inner - sw - 6.f), d.inspH};

    float chY = iy + d.inspH + 6.f;
    L.board = {c.x + d.px, chY, d.inner, d.boardH};
    L.legendHeatY = chY + d.boardH + 14.f;

    L.keys.clear();
    int li = langIdx();
    int shiftFlag = A.shiftOn ? 1 : 0;
    float rowW = L.board.w - 2 * d.bpad;
    for (int r = 0; r < KeymapHeatmap::NUM_ROWS; ++r) {
        const auto& row = KeymapHeatmap::rowLayout(li, shiftFlag, r);
        float sumF = 0.f;
        for (const auto& k : row) sumF += KeymapHeatmap::WIDE_FLEX[k.wide];
        float unit = (rowW - d.kgap * (float)(row.size() - 1)) / std::max(1.f, sumF);
        float kx = L.board.x + d.bpad;
        float ky = L.board.y + d.bpad + r * (d.keyH + d.kgap);
        for (size_t col = 0; col < row.size(); ++col) {
            float kw = unit * KeymapHeatmap::WIDE_FLEX[row[col].wide];
            L.keys.push_back({r, (int)col, R{kx, ky, kw, d.keyH}, row[col]});
            kx += kw + d.kgap;
        }
    }
}

void refreshKeyLabels() {
    int li = langIdx();
    int shiftFlag = A.shiftOn ? 1 : 0;
    for (auto& hk : L.keys) {
        const auto& row = KeymapHeatmap::rowLayout(li, shiftFlag, hk.r);
        if (hk.c >= 0 && hk.c < (int)row.size()) {
            hk.spec = row[(size_t)hk.c];
        } else {
            placeTele();
            return;
        }
    }
}

void placeBrk() {
    const R& c = L.card[6];
    float px = L.mode == 2 ? 14.f : 20.f;
    float tw3 = (c.w - 2 * px - 14) / 3.f;
    float yy = c.y + 18.f + kBrkHead + std::max(0.f, (c.h - brkNatural()) / 2);
    L.brkX = c.x + px;
    for (int g = 0; g < 3; g++) {
        L.groupLabelY[g] = yy + 6;
        for (int i = 0; i < 3; i++) L.tile[g * 3 + i] = {c.x + px + i * (tw3 + 7), yy + 16, tw3, 50};
        yy += 12 + 4 + 50 + 8;
    }
}

float chartXi(int i) {
    int n = (int)S.tlNet.size();
    float inset = 10;
    return L.plot.x + inset + (L.plot.w - 2 * inset) * (n > 1 ? (float)i / (n - 1) : 0.5f);
}
float chartYv(float v) { return L.plot.bottom() - (v - L.yMin) / std::max(1.f, L.yMax - L.yMin) * L.plot.h; }

void sampleCurve(const std::vector<float>& vals, std::vector<std::pair<float, float>>& out) {
    out.clear();
    int n = (int)vals.size();
    if (n <= 0) return;
    std::vector<std::pair<float, float>> pts;
    for (int i = 0; i < n; i++) pts.push_back({chartXi(i), chartYv(vals[i])});
    for (int i = 0; i < n - 1; i++) {
        auto P0 = pts[std::max(0, i - 1)], P1 = pts[i], P2 = pts[i + 1], P3 = pts[std::min(n - 1, i + 2)];
        const int SUB = 12;
        for (int s = 0; s < SUB; s++) {
            float t = (float)s / SUB, t2 = t * t, t3 = t2 * t, k = 0.42f;
            float m1x = (P2.first - P0.first) * k, m1y = (P2.second - P0.second) * k;
            float m2x = (P3.first - P1.first) * k, m2y = (P3.second - P1.second) * k;
            float h00 = 2 * t3 - 3 * t2 + 1, h10 = t3 - 2 * t2 + t, h01 = -2 * t3 + 3 * t2, h11 = t3 - t2;
            out.push_back({h00 * P1.first + h10 * m1x + h01 * P2.first + h11 * m2x,
                           h00 * P1.second + h10 * m1y + h01 * P2.second + h11 * m2y});
        }
    }
    out.push_back(pts.back());
}

void placeChart() {
    const R& c = L.card[5];
    float px = L.mode == 2 ? 14.f : 20.f, py = 18.f;
    float inner = std::max(80.f, c.w - 2 * px);
    float titleW = tw(F_SANS_B, 15.4f, "Speed & Mistake Timeline");
    const char* items[3] = {"Net WPM", "Raw WPM", "Errors (hover for words)"};
    float lw = 0.f;
    for (int i = 0; i < 3; ++i) lw += 16.f + tw(F_SANS_B, 12.2f, items[i]) + (i < 2 ? 14.f : 0.f);
    L.legendBelow = titleW + 16.f + lw > inner;
    int legRows = 1;
    if (L.legendBelow) {
        float lx = 0.f;
        for (int i = 0; i < 3; ++i) {
            float iw = 16.f + tw(F_SANS_B, 12.2f, items[i]);
            if (lx > 0.f && lx + iw > inner) { legRows++; lx = iw + 14.f; }
            else lx += iw + 14.f;
        }
    }
    float headH = 26.f + (L.legendBelow ? (6.f + legRows * 18.f) : 0.f);
    L.legendX = L.legendBelow ? c.x + px : c.right() - px - lw;
    L.legendY = L.legendBelow ? c.y + py + 36.f : c.y + py + 13.f;
    float top = c.y + py + headH + 10.f, bottom = c.bottom() - py - 22.f;
    float left = c.x + px + 34.f, right = c.right() - px - 6.f;
    L.plot = {left, top, std::max(40.f, right - left), std::max(60.f, bottom - top)};
    float mn = 1e9f, mx = -1e9f, sum = 0;
    for (float v : S.tlNet) { mn = std::min(mn, v); mx = std::max(mx, v); sum += v; }
    for (float v : S.tlRaw) { mn = std::min(mn, v); mx = std::max(mx, v); }
    if (S.tlNet.empty()) { mn = 0.f; mx = 40.f; }
    L.yMin = std::max(0.f, std::floor(std::min(mn, mx) / 10.f) * 10.f - 10.f);
    if (mn <= 10.f) L.yMin = 0.f;
    L.yMax = std::max(L.yMin + 20.f, std::ceil((mx + 5.f) / 10.f) * 10.f);
    L.avg = S.tlNet.empty() ? S.netWpm : sum / S.tlNet.size();
    sampleCurve(S.tlNet, L.netCurve);
    sampleCurve(S.tlRaw, L.rawCurve);
}

float paraLayout(float x, float y, float w) {
    float fs = L.mode == 2 ? 14.2f : (L.mode == 1 ? 15.5f : 16.6f);
    L.paraFs = fs;
    float cp = L.mode == 2 ? 14.f : 24.f, inner = std::max(80.f, w - 2 * cp);
    float titleW = tw(F_SANS_B, 15.4f, "Word-by-Word Paragraph Analysis");
    float leg1W = 16.f + tw(F_SANS_B, 12.2f, "Wrong Word (tap to flip)");
    float leg2W = 16.f + tw(F_SANS_B, 12.2f, "Correct Form");
    float legW = leg1W + 14.f + leg2W;
    L.paraLegBelow = titleW + 16.f + legW > inner;
    int legRows = (L.paraLegBelow && legW > inner) ? 2 : 1;
    float headH = 26.f + (L.paraLegBelow ? (6.f + legRows * 18.f) : 0.f);
    L.paraLegX = L.paraLegBelow ? x + cp : x + w - cp - legW;
    L.paraLegY = L.paraLegBelow ? y + 20.f + 36.f : y + 20.f + 13.f;
    float bpx = L.mode == 2 ? 12.f : 22.f, bpy = L.mode == 2 ? 12.f : 16.f;
    float lineH = fs * (L.mode == 2 ? 2.0f : 2.1f);
    float bx = x + cp, by = y + 20 + headH + 8, bw = inner;
    float cx = bx + bpx, right = bx + bw - bpx;
    int line = 0;
    L.words.clear();
    for (size_t i = 0; i < S.paragraph.size(); i++) {
        const auto& wr = S.paragraph[i];
        bool wrong = wr.typed != wr.expected;
        float ww = wrong ? std::max(tw(F_MONO_B, fs, wr.typed), tw(F_MONO_B, fs, wr.expected)) + 10 : tw(F_MONO, fs, wr.typed);
        if (cx + ww > right && cx > bx + bpx + 0.1f) { line++; cx = bx + bpx; }
        WordBox b;
        b.item = {cx, by + bpy + line * lineH, ww, lineH};
        b.face = {cx, b.item.cy() - fs * 0.725f, ww, fs * 1.45f};
        b.idx = (int)i; b.wrong = wrong;
        L.words.push_back(b);
        cx += ww + 8;
    }
    float boxH = S.paragraph.empty() ? (2 * bpy + lineH) : (2 * bpy + (line + 1) * lineH);
    L.pbox = {bx, by, bw, boxH};
    return 20 + headH + 8 + boxH + 20;
}

void doLayout(float W, float fullH) {
    L = Layout();
    L.W = W;
    L.fullH = fullH;
    L.footerH = 0.f;
    L.viewH = std::max(120.f, fullH);

    const float pad = W < 640 ? 14.f : (W < 1000 ? 18.f : 24.f);
    const float gap = W < 640 ? 12.f : 16.f;
    const float cw = std::min(W - 2 * pad, 1600.f);
    const float x0 = (W - cw) * .5f;
    L.mode = cw >= 980 ? 0 : (cw >= 640 ? 1 : 2);
    float y = pad;

    {   // Header card (no user name!)
        const float hp = L.mode == 2 ? 16.f : 24.f, vp = 15.f, rankW = 59.f, pbH = 34.f;
        const float focusH = 56.f, pillGap = 10.f;
        std::string badge = S.badgeText.empty() ? "Completed" : S.badgeText;
        std::string title = S.modeTitle.empty() ? "Session Review" : S.modeTitle;
        float inner = cw - 2 * hp;
        float pbW = std::min(std::max(80.f, inner - rankW - 10.f), tw(F_SANS_B, 12.8f, badge) + 46.f);
        float titleW = std::max(tw(F_SANS_B, 22.0f, title), tw(F_SANS_B, 11.0f, "UNIFIED SESSION TELEMETRY & REVIEW"));
        float focusTW = 48.f + 18.f + std::max(tw(F_SANS_B, 10.2f, "DURATION"), tw(F_MONO_B, 15.4f, S.timeLabel)) + 10.f;
        float focusLW = 48.f + 18.f + std::max(tw(F_SANS_B, 10.2f, "LANGUAGE"), tw(F_SANS_B, 14.6f, S.language)) + 10.f;
        float shareW = 48.f + 18.f + std::max(tw(F_SANS_B, 10.2f, "PDF"), tw(F_SANS_B, 14.6f, "SHARE")) + 10.f;
        float retryW = A.allowRetry ? (48.f + 18.f + std::max(tw(F_SANS_B, 10.2f, "AGAIN"), tw(F_SANS_B, 14.6f, "RETRY")) + 10.f) : 0.f;
        float quitW  = 48.f + 18.f + std::max(tw(F_SANS_B, 10.2f, "SESSION"), tw(F_SANS_B, 14.6f, "QUIT")) + 10.f;
        float wLeft = rankW + 10 + pbW + 16 + titleW;
        float rowNeed = focusTW + pillGap + focusLW + pillGap + shareW + (A.allowRetry ? (pillGap + retryW) : 0.f) + pillGap + quitW;
        R hd{x0, y, cw, 0};
        L.rank = {x0 + hp, y + vp, rankW, rankW};
        L.pb   = {L.rank.right() + 10, L.rank.cy() - pbH / 2, pbW, pbH};
        L.focusR = R{0, 0, 0, 0};
        if (wLeft + 24 + rowNeed <= inner) {
            hd.h = 2 * vp + rankW;
            L.titleX = L.pb.right() + 16; L.titleCy = L.rank.cy();
            float rightEdge = x0 + cw - hp, by = L.rank.cy() - focusH / 2;
            L.focusQ = {rightEdge - quitW, by, quitW, focusH};
            float curRight = L.focusQ.x - pillGap;
            if (A.allowRetry) {
                L.focusR = {curRight - retryW, by, retryW, focusH};
                curRight = L.focusR.x - pillGap;
            }
            L.focusS = {curRight - shareW, by, shareW, focusH};
            L.focusL = {L.focusS.x - pillGap - focusLW, by, focusLW, focusH};
            L.focusT = {L.focusL.x - pillGap - focusTW, by, focusTW, focusH};
            L.titleMaxW = std::max(60.f, L.focusT.x - 16.f - L.titleX);
        } else {
            float titleBottom;
            if (wLeft <= inner) {
                L.titleX = L.pb.right() + 16; L.titleCy = L.rank.cy();
                L.titleMaxW = std::max(60.f, x0 + cw - hp - L.titleX);
                titleBottom = y + vp + rankW;
            } else {
                L.titleX = x0 + hp; L.titleCy = y + vp + rankW + 12 + 23;
                L.titleMaxW = std::max(60.f, inner);
                titleBottom = y + vp + rankW + 12 + 46;
            }
            float fy = titleBottom + (wLeft <= inner ? 14.f : 12.f);
            if (rowNeed <= inner) {
                float extra = inner - rowNeed;
                float tW = focusTW + extra * .5f, lW = focusLW + extra * .5f;
                float bx = x0 + hp;
                L.focusT = {bx, fy, tW, focusH}; bx = L.focusT.right() + pillGap;
                L.focusL = {bx, fy, lW, focusH}; bx = L.focusL.right() + pillGap;
                L.focusS = {bx, fy, shareW, focusH}; bx = L.focusS.right() + pillGap;
                if (A.allowRetry) {
                    L.focusR = {bx, fy, retryW, focusH}; bx = L.focusR.right() + pillGap;
                }
                L.focusQ = {bx, fy, quitW, focusH};
                hd.h = (fy - y) + focusH + vp;
            } else {
                float halfW = std::max(40.f, (inner - pillGap) * .5f);
                L.focusT = {x0 + hp, fy, halfW, focusH};
                L.focusL = {L.focusT.right() + pillGap, fy, halfW, focusH};
                float fy2 = fy + focusH + pillGap;
                if (A.allowRetry) {
                    L.focusS = {x0 + hp, fy2, halfW, focusH};
                    L.focusR = {L.focusS.right() + pillGap, fy2, halfW, focusH};
                    float fy3 = fy2 + focusH + pillGap;
                    L.focusQ = {x0 + hp, fy3, inner, focusH};
                    hd.h = (fy3 - y) + focusH + vp;
                } else {
                    L.focusS = {x0 + hp, fy2, halfW, focusH};
                    L.focusQ = {L.focusS.right() + pillGap, fy2, halfW, focusH};
                    hd.h = (fy2 - y) + focusH + vp;
                }
            }
        }
        L.card[0] = hd;
        y = hd.bottom() + gap;
    }

    const float accH = L.mode == 2 ? 116.f : 124.f, pairH = 128.f, cg = 14.f;
    if (L.mode == 0) {
        float leftW = clampf(cw * 0.25f, 320.f, 380.f), rightW = cw - leftW - gap, rx = x0 + leftW + gap;
        float splitW = rightW - gap, brkW = splitW * 0.90f / 2.2f, telW = splitW - brkW;
        float bottomH = std::max(320.f, std::max(teleDims(telW).natural, brkNatural()));
        float chartH = 266.f, gridH = chartH + gap + bottomH;
        float paraH = paraLayout(x0, 0, cw);
        float total = y + gridH + gap + paraH + 20.f;
        float extra = std::min(std::max(0.f, L.viewH - total), 260.f);
        gridH += extra; chartH += extra;
        L.card[1] = {x0, y, leftW, gridH - accH - pairH - 2 * cg};
        L.card[2] = {x0, L.card[1].bottom() + cg, leftW, accH};
        float hw = (leftW - 12) / 2;
        L.card[3] = {x0, L.card[2].bottom() + cg, hw, pairH};
        L.card[4] = {x0 + hw + 12, L.card[2].bottom() + cg, hw, pairH};
        L.card[5] = {rx, y, rightW, chartH};
        L.card[6] = {rx, y + chartH + gap, brkW, bottomH};
        L.card[7] = {L.card[6].right() + gap, y + chartH + gap, telW, bottomH};
        y += gridH + gap;
    } else if (L.mode == 1) {
        float heroW = cw * 0.42f, rightW = cw - heroW - gap;
        L.card[1] = {x0, y, heroW, accH + pairH + cg};
        L.card[2] = {x0 + heroW + gap, y, rightW, accH};
        float hw = (rightW - 12) / 2;
        L.card[3] = {L.card[2].x, y + accH + cg, hw, pairH};
        L.card[4] = {L.card[3].right() + 12, y + accH + cg, hw, pairH};
        y += accH + pairH + cg + gap;
        L.card[5] = {x0, y, cw, 260};
        y += 260 + gap;
        if (cw >= 800) {
            float splitW = cw - gap, brkW = splitW * 0.90f / 2.2f, telW = splitW - brkW;
            float bh = std::max(teleDims(telW).natural, brkNatural());
            L.card[6] = {x0, y, brkW, bh};
            L.card[7] = {x0 + brkW + gap, y, telW, bh};
            y += bh + gap;
        } else {
            L.card[6] = {x0, y, cw, brkNatural()}; y += brkNatural() + gap;
            float th = teleDims(cw).natural;
            L.card[7] = {x0, y, cw, th}; y += th + gap;
        }
    } else {
        float dpW = tw(F_SANS_B, 11.8f, S.wpmDelta) + 32.f;
        float pkW = tw(F_SANS_B, 10.5f, "PEAK") + tw(F_MONO_B, 12.2f, std::to_string((int)std::lround(S.peakWpm))) + 32.f;
        L.heroChipsStacked = (dpW + pkW + 8.f > cw - 32.f);
        float heroH = L.heroChipsStacked ? 206.f : 176.f;
        L.card[1] = {x0, y, cw, heroH}; y += heroH + gap;
        L.card[2] = {x0, y, cw, accH}; y += accH + gap;
        float hw = (cw - 12) / 2;
        L.card[3] = {x0, y, hw, pairH}; L.card[4] = {x0 + hw + 12, y, hw, pairH}; y += pairH + gap;
        L.card[5] = {x0, y, cw, 248}; y += 248 + gap;
        L.card[6] = {x0, y, cw, brkNatural()}; y += brkNatural() + gap;
        float th = teleDims(cw).natural;
        L.card[7] = {x0, y, cw, th}; y += th + gap;
    }

    float ph = paraLayout(x0, y, cw);
    L.card[8] = {x0, y, cw, ph};
    L.contentH = y + ph + 20.f;
    placeChart(); placeBrk(); placeTele();
}

// ============================================================================
//  Card Helpers & Drawings
// ============================================================================
float cntP() { return easeOutCubic((A.time - 0.04f) / 0.42f); }
float stag(float delay, float dur = 0.5f) { return easeOutBack((A.time - delay) / dur); }
float rnd() { return (float)std::rand() / (float)RAND_MAX; }

void spawnConfetti() {
    A.conf.clear();
    // Celebrate only a result that earned it.
    if (!(S.badgePositive || (S.isExam && S.examTargetMet))) { A.burst = true; return; }
    const uint32_t cols[6] = {0x00F2FE, 0xFF2A85, 0x00F5A0, 0xFFB703, 0x9D4EDD, 0x4FACFE};
    float d = G.density;
    for (int i = 0; i < 70; i++) {
        Conf c;
        c.x = rnd() * G.pxW; c.y = -rnd() * G.pxH * 0.45f;
        c.w = (rnd() * 8 + 5) * d; c.h = (rnd() * 5 + 3) * d;
        c.vx = (rnd() - .5f) * 2.4f * 60 * d; c.vy = (rnd() * 2.6f + 1.6f) * 60 * d;
        c.rot = rnd() * TAU_F; c.vr = (rnd() - .5f) * 8 * 60 * (PI_F / 180);
        c.alpha = .92f; c.flut = rnd() * TAU_F; c.fv = 4 + rnd() * 5;
        c.col = rgb(cols[std::rand() % 6]);
        A.conf.push_back(c);
    }
    A.burst = false;
}

void spawnBurst(float cx, float cy) {
    const uint32_t cols[5] = {0x00F2FE, 0xFF2A85, 0x00F5A0, 0xFFB703, 0xFFFFFF};
    for (int i = 0; i < 40; i++) {
        float a = rnd() * TAU_F, sp = (60 + rnd() * 240) * G.density;
        Spark s; s.x = cx; s.y = cy; s.vx = std::cos(a) * sp; s.vy = std::sin(a) * sp;
        s.max = 0.7f + rnd() * 0.8f; s.life = s.max; s.size = (2.5f + rnd() * 4.5f) * G.density;
        s.col = rgb(cols[std::rand() % 5]);
        A.sparks.push_back(s);
    }
}

void resetAnimations() {
    A.time = 0; A.openKeyR = -1; A.openKeyC = -1; A.tapTile = -1;
    std::fill(A.flipT.begin(), A.flipT.end(), 0.f);
    std::fill(A.flipOn.begin(), A.flipOn.end(), (uint8_t)0);
    A.dial = Spring(); A.ring = Spring(); A.sparks.clear();
    spawnConfetti();
}

const float kTiltAmp[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};  // 3D tilt off: keeps text pixel-sharp
bool beginCard(int idx) {
    const R& r = L.card[idx];
    float e = easeOutQuint((A.time - kDelay[idx]) / 0.40f);
    G.alpha = e; G.ty = G.baseTy + (1 - e) * 12.f;
    G.snapText = e > 0.999f;
    float top = r.y + G.ty, bot = r.bottom() + G.ty;
    G.tilt.on = false;
    float visLim = gExporting ? gExportPageH : L.viewH;
    if (bot < -40 || top > visLim + 40 || e < 0.002f) { G.alpha = 1; G.ty = G.baseTy; return false; }
    float rx = A.tilt[idx][0], ry = A.tilt[idx][1];
    if (std::fabs(rx) > 0.01f || std::fabs(ry) > 0.01f) {
        Tilt& t = G.tilt; t.on = true;
        t.cx = PX(r.cx()); t.cy = PY(r.cy());
        float ax = rx * PI_F / 180.f, ay = ry * PI_F / 180.f;
        t.sX = std::sin(ax); t.cX = std::cos(ax); t.sY = std::sin(ay); t.cY = std::cos(ay);
        t.P = 900.f * G.sc;
    }
    return true;
}
void endCard() {
    flushLayer();
    G.alpha = 1; G.ty = G.baseTy; G.snapText = true; G.tilt.on = false;
}

void shineBand(const R& r, float t01, float bandW, float alpha) {
    if (t01 <= 0.f || t01 >= 1.f) return;
    clipDp(r);
    float x = r.x - bandW * 2 + (r.w + bandW * 4) * t01, sk = r.h * 0.35f;
    float xs[3] = {x, x + bandW * .5f, x + bandW};
    Col cs[3] = {rgba(255, 255, 255, 0), rgba(255, 255, 255, alpha), rgba(255, 255, 255, 0)};
    maybeFlush(6);
    int b = vbase();
    for (int k = 0; k < 3; k++) vtx(PX(xs[k] + sk), PY(r.y), cs[k]);
    for (int k = 0; k < 3; k++) vtx(PX(xs[k]), PY(r.bottom()), cs[k]);
    tri(b, b + 1, b + 4); tri(b, b + 4, b + 3); tri(b + 1, b + 2, b + 5); tri(b + 1, b + 5, b + 4);
    clipOff();
}

template <class F>
void glassBase(int idx, const F& fill, Col border, Col hot, float rad = 16.f) {
    const R& r = L.card[idx];
    float hv = A.hover[idx];
    fillRR(r, rad, fill);
    float sheenH = std::min(r.h * .5f, 96.f);
    fillRR(r, rad,
           linearG(0, r.y, 0, r.y + sheenH, stopsOf({{0.f, rgba(255, 255, 255, .055f)}, {1.f, rgba(255, 255, 255, 0)}})));
    Col bt = mixc(border, hot, hv);
    strokeRR(r, rad, 1.3f, linearG(0, r.y, 0, r.bottom(), stopsOf({{0.f, withA(bt, std::min(1.f, bt.a * 1.85f))}, {1.f, withA(bt, std::min(1.f, bt.a * .75f))}})));
}

void triDp(float x0, float y0, float x1, float y1, float x2, float y2, Col c) {
    maybeFlush(3); int b = vbase();
    vtx(PX(x0), PY(y0), c); vtx(PX(x1), PY(y1), c); vtx(PX(x2), PY(y2), c);
    tri(b, b + 1, b + 2);
}
void checkMark(float x, float cy, Col c) {
    lineDp(x, cy, x + 3.4f, cy + 3.4f, 1.8f, c);
    lineDp(x + 3.4f, cy + 3.4f, x + 9.f, cy - 4.f, 1.8f, c);
}
void arrowDp(float x, float cy, float len, Col c) {
    lineDp(x, cy, x + len, cy, 1.4f, c);
    lineDp(x + len, cy, x + len - 3.2f, cy - 3.2f, 1.4f, c);
    lineDp(x + len, cy, x + len - 3.2f, cy + 3.2f, 1.4f, c);
}
void iconBolt(float cx, float cy, float s, Col c) {
    static const float P[6][2] = {{.60f, 0.f}, {.15f, .55f}, {.45f, .55f}, {.38f, 1.f}, {.85f, .40f}, {.55f, .40f}};
    float xs[6], ys[6];
    for (int i = 0; i < 6; i++) { xs[i] = PX(cx + (P[i][0] - .5f) * s); ys[i] = PY(cy + (P[i][1] - .5f) * s); }
    maybeFlush(6); int b = vbase();
    for (int i = 0; i < 6; i++) vtx(xs[i], ys[i], c);
    tri(b, b + 1, b + 5); tri(b + 1, b + 2, b + 5); tri(b + 2, b + 4, b + 5); tri(b + 2, b + 3, b + 4);
    polyOutline(xs, ys, 6, std::max(0.5f, 0.35f * G.sc), c);
}
void iconTarget(float cx, float cy, float r, Col c) {
    ringDp(cx, cy, r, 1.5f, c);
    ringDp(cx, cy, r * .62f, 1.3f, withA(c, .8f));
    fillCircle(cx, cy, r * .26f, c);
    lineDp(cx, cy - r - 2.5f, cx, cy - r * .55f, 1.3f, withA(c, .9f));
    lineDp(cx, cy + r + 2.5f, cx, cy + r * .55f, 1.3f, withA(c, .9f));
    lineDp(cx - r - 2.5f, cy, cx - r * .55f, cy, 1.3f, withA(c, .9f));
    lineDp(cx + r + 2.5f, cy, cx + r * .55f, cy, 1.3f, withA(c, .9f));
}
void iconGauge(float cx, float cy, float r, Col c) {
    arcStroke(cx, cy + r * .25f, r, .85f * PI_F, 2.15f * PI_F, 1.7f, PSolid{c});
    float a = 1.72f * PI_F;
    lineDp(cx, cy + r * .25f, cx + std::cos(a) * r * .8f, cy + r * .25f + std::sin(a) * r * .8f, 1.7f, c);
    fillCircle(cx, cy + r * .25f, 1.8f, c);
}
void iconWave(float cx, float cy, float w, Col c) {
    path24(cx, cy, w * 1.25f, {{2, 12}, {6, 12}, {9, 4}, {15, 20}, {18, 12}, {22, 12}}, c);
}
void iconChip(float cx, float cy, float r, Col tint) {
    radialDp(cx, cy, r * 2.4f, tint, .22f, 1.6f);
    fillCircle(cx, cy, r, withA(tint, .16f));
    ringDp(cx, cy, r - .5f, 1.f, withA(tint, .6f));
}
void drawClock(float cx, float cy, float r, Col c) {
    ringDp(cx, cy, r, 1.6f, c);
    lineDp(cx, cy, cx, cy - r * .6f, 1.5f, c);
    lineDp(cx, cy, cx + r * .45f, cy + r * .2f, 1.5f, c);
}
void drawGlobe(float cx, float cy, float r, Col c) {
    ringDp(cx, cy, r, 1.5f, c);
    strokeRR(cx - r * .45f, cy - r, r * .9f, 2 * r, r * .45f, 1.3f, c);
    lineDp(cx - r, cy, cx + r, cy, 1.3f, c);
    lineDp(cx - r * .8f, cy - r * .5f, cx + r * .8f, cy - r * .5f, 1.1f, withA(c, .8f));
    lineDp(cx - r * .8f, cy + r * .5f, cx + r * .8f, cy + r * .5f, 1.1f, withA(c, .8f));
}
void iconShare(float cx, float cy, float s, Col c) {
    const float k = s / 24.f;
    path24(cx, cy, s, {{5.5f, 12}, {18.5f, 5.5f}}, c);
    path24(cx, cy, s, {{5.5f, 12}, {18.5f, 18.5f}}, c);
    float r = std::max(1.8f, s * .145f);
    fillCircle(cx + (5.5f - 12) * k, cy + (12 - 12) * k, r, c);
    fillCircle(cx + (18.5f - 12) * k, cy + (5.5f - 12) * k, r, c);
    fillCircle(cx + (18.5f - 12) * k, cy + (18.5f - 12) * k, r, c);
}
void iconRetry(float cx, float cy, float r, Col c) {
    arcStroke(cx, cy, r, -0.35f * PI_F, 1.38f * PI_F, 1.9f, PSolid{c});
    float a = -0.35f * PI_F;
    float ax = cx + std::cos(a) * r, ay = cy + std::sin(a) * r;
    lineDp(ax, ay, ax - 5.2f, ay - 0.6f, 1.8f, c);
    lineDp(ax, ay, ax - 0.8f, ay - 5.2f, 1.8f, c);
}
void iconQuit(float cx, float cy, float s, Col c) {
    path24(cx, cy, s, {{10, 4}, {4, 4}, {4, 20}, {10, 20}}, c);
    path24(cx, cy, s, {{9, 12}, {21, 12}}, c);
    path24(cx, cy, s, {{16, 7}, {21, 12}, {16, 17}}, c);
}

// Shrinks a button slightly while it is held down.
R pressed(R r) {
    if (A.down && !A.dragging && r.has(A.downX / G.sc, A.downY / G.sc - G.baseTy)) {
        r.x += 1.5f; r.y += 1.5f; r.w -= 3.f; r.h -= 3.f;
    }
    return r;
}

void drawHeader() {
    if (!beginCard(0)) return;
    glassBase(0, PSolid{C_GLASS}, rgba(255, 255, 255, .24f), rgba(255, 255, 255, .45f));
    const R& rk = L.rank;
    const float pulse = .5f;
    glowRR(rk, 18, 16, C_VIOLET, .18f);
    PConic holo{PX(rk.cx()), PY(rk.cy()), 0.f, evenS({C_CYAN, C_VIOLET, C_CYAN})};
    strokeRR(rk, 18, 2.6f, holo, 7.f);
    fillRR(rk.x + 2.5f, rk.y + 2.5f, rk.w - 5, rk.h - 5, 15.5f,
           linearG(rk.x, rk.y, rk.right(), rk.bottom(), stopsOf({{0.f, rgba(70, 38, 110, 1)}, {.7f, rgb(0x0B091A)}, {1.f, rgb(0x0B091A)}})));
    for (int i = 0; i < 4; i++) {
        float a = i * PI_F / 2 + PI_F / 4;
        text(F_MONO_B, 24.8f, S.rank, rk.cx() + std::cos(a) * 1.4f, rk.cy() + std::sin(a) * 1.4f, withA(C_CYAN, .20f + .1f * pulse), 1);
    }
    text(F_MONO_B, 24.8f, S.rank, rk.cx(), rk.cy(), C_TEXT, 1);

    const R& pb = L.pb;
    Col badgeCol = S.isExam ? (S.examTargetMet ? C_EMERALD : C_MAGENTA) : (S.badgePositive ? C_AMBER : C_CYAN);
    std::string badgeStr = ellipsize(F_SANS_B, 12.8f, S.badgeText.empty() ? "Completed" : S.badgeText, std::max(24.f, pb.w - 44.f));
    glowRR(pb, pb.h / 2, 14, badgeCol, .14f + .06f * pulse);
    fillRR(pb, pb.h / 2, withA(badgeCol, .16f));
    strokeRR(pb, pb.h / 2, 1.f, withA(badgeCol, .48f));
    starPx(PX(pb.x + 22), PY(pb.cy()), 6.4f * G.sc, 2.7f * G.sc, mixc(badgeCol, C_TEXT, 0.3f), 5, 0.f);
    text(F_SANS_B, 12.8f, badgeStr, pb.x + 36, pb.cy(), mixc(badgeCol, C_TEXT, 0.35f));

    std::string title = ellipsize(F_SANS_B, 22.0f, S.modeTitle.empty() ? "Session Review" : S.modeTitle, L.titleMaxW);
    text(F_SANS_B, 22.0f, title, L.titleX, L.titleCy - 9, C_TEXT);
    std::string subRaw = S.isExam && S.examTargetKeystrokes > 0
        ? ("EXAM TARGET: " + std::to_string(S.keysTotal) + " / " + std::to_string(S.examTargetKeystrokes) + " KEYSTROKES")
        : "UNIFIED SESSION TELEMETRY & REVIEW";
    std::string sub = ellipsize(F_SANS_B, 11.2f, subRaw, L.titleMaxW);
    text(F_SANS_B, 11.2f, sub, L.titleX, L.titleCy + 15, C_SEC);

    for (int k = 0; k < 2; k++) {
        bool isTime = k == 0;
        const R& b = isTime ? L.focusT : L.focusL;
        Col tint = isTime ? C_CYAN : C_MAGENTA, tint2 = isTime ? C_BLUE : C_VIOLET;
        glowRR(b, 16, 16, tint, .12f);
        fillRR(b, 16, linearG(b.x, b.y, b.right(), b.bottom(), stopsOf({{0.f, withA(tint, .2f)}, {1.f, withA(tint2, isTime ? .08f : .14f)}})));
        strokeRR(b, 16, 1.f, withA(tint, .55f));
        float ix = b.w < 155.f ? b.x + 22.f : b.x + 28.f;
        float tx = b.w < 155.f ? b.x + 40.f : b.x + 48.f;
        float maxW = std::max(24.f, b.right() - 8.f - tx);
        if (isTime) drawClock(ix, b.cy(), 10.5f, C_CYAN); else drawGlobe(ix, b.cy(), 10.5f, rgb(0xFF85B3));
        text(F_SANS_B, 11.0f, ellipsize(F_SANS_B, 11.0f, isTime ? "DURATION" : "LANGUAGE", maxW), tx, b.cy() - 10, C_SEC);
        float valFs = isTime ? 15.4f : (b.w < 165.f ? 12.6f : 14.6f);
        std::string val = ellipsize(isTime ? F_MONO_B : F_SANS_B, valFs, isTime ? S.timeLabel : S.language, maxW);
        text(isTime ? F_MONO_B : F_SANS_B, valFs, val, tx, b.cy() + 9, isTime ? C_CYAN : rgb(0xFF85B3));
    }
    {
        const R b = pressed(L.focusS);
        bool exporting = gExporting;
        bool gen = !exporting && P.generating();
        bool ready = !exporting && P.phase == PdfPhase::Ready;
        bool fail = !exporting && P.phase == PdfPhase::Failed;
        float act = clampf(A.shareHov, 0.f, 1.f);
        Col tint = fail ? rgb(0xFF4D5A) : (ready ? C_EMERALD : C_CYAN);
        Col tint2 = fail ? rgb(0xDC2626) : (ready ? C_CYAN : C_VIOLET);
        if (act > .02f) glowRR(b, 16, 16 + 4 * act, tint, .12f + .16f * act);
        fillRR(b, 16, linearG(b.x, b.y, b.right(), b.bottom(), stopsOf({{0.f, withA(tint, .20f + .08f * act)}, {1.f, withA(tint2, .14f + .08f * act)}})));
        strokeRR(b, 16, 1.f, withA(tint, .55f + .35f * act));
        float ix = b.w < 155.f ? b.x + 22.f : b.x + 28.f;
        float tx = b.w < 155.f ? b.x + 40.f : b.x + 48.f;
        float maxW = std::max(24.f, b.right() - 8.f - tx);
        if (gen) {
            const float pr = clampf(P.progress, 0.f, 1.f);
            ringDp(ix, b.cy(), 9.2f, 1.5f, withA(tint, .24f));
            if (pr >= 0.999f) {
                checkMark(ix - 4.5f, b.cy(), mixc(tint, C_TEXT, .15f));
            } else if (pr > 0.004f) {
                const float a0 = -PI_F * .5f;
                arcStroke(ix, b.cy(), 9.2f, a0, a0 + TAU_F * pr, 2.2f, PSolid{tint});
            }
            text(F_SANS_B, 11.0f, "PDF", tx, b.cy() - 10, C_SEC);
            int pct = (int)std::lround(clampf(P.progress, 0.f, 1.f) * 100.f);
            text(F_MONO_B, 15.4f, ellipsize(F_MONO_B, 15.4f, std::to_string(pct) + "%", maxW), tx, b.cy() + 9, tint);
        } else if (ready) {
            ringDp(ix, b.cy(), 9.5f, 1.5f, withA(tint, .75f));
            checkMark(ix - 4.5f, b.cy(), mixc(tint, C_TEXT, .15f));
            text(F_SANS_B, 11.0f, "PDF", tx, b.cy() - 10, C_SEC);
            text(F_SANS_B, 14.6f, ellipsize(F_SANS_B, 14.6f, "OPEN", maxW), tx, b.cy() + 9, mixc(tint, C_TEXT, .15f));
        } else if (fail) {
            iconShare(ix, b.cy(), 19.f, withA(tint, .92f));
            text(F_SANS_B, 11.0f, "PDF", tx, b.cy() - 10, C_SEC);
            text(F_SANS_B, 14.6f, ellipsize(F_SANS_B, 14.6f, "RETRY", maxW), tx, b.cy() + 9, rgb(0xFF8FA3));
        } else {
            iconShare(ix, b.cy(), 20.f, mixc(C_TEXT, C_CYAN, .40f + .35f * act));
            text(F_SANS_B, 11.0f, "PDF", tx, b.cy() - 10, C_SEC);
            text(F_SANS_B, 14.6f, ellipsize(F_SANS_B, 14.6f, "SHARE", maxW), tx, b.cy() + 9, mixc(rgb(0xFF85B3), C_TEXT, act * .4f));
        }
    }
    if (A.allowRetry && L.focusR.w > 1.f) {
        const R b = pressed(L.focusR);
        float act = clampf(A.retryHov, 0.f, 1.f);
        Col tint = C_EMERALD, tint2 = C_CYAN;
        if (act > .02f) glowRR(b, 16, 16 + 4 * act, tint, .12f + .16f * act);
        fillRR(b, 16, linearG(b.x, b.y, b.right(), b.bottom(), stopsOf({{0.f, withA(tint, .20f + .10f * act)}, {1.f, withA(tint2, .12f + .08f * act)}})));
        strokeRR(b, 16, 1.f, withA(tint, .55f + .35f * act));
        float ix = b.w < 155.f ? b.x + 22.f : b.x + 28.f;
        float tx = b.w < 155.f ? b.x + 40.f : b.x + 48.f;
        float maxW = std::max(24.f, b.right() - 8.f - tx);
        iconRetry(ix, b.cy(), 10.f, mixc(tint, C_TEXT, .15f + .25f * act));
        text(F_SANS_B, 11.0f, ellipsize(F_SANS_B, 11.0f, "AGAIN", maxW), tx, b.cy() - 10, C_SEC);
        text(F_SANS_B, 14.6f, ellipsize(F_SANS_B, 14.6f, "RETRY", maxW), tx, b.cy() + 9, mixc(tint, C_TEXT, .22f));
    }
    {
        const R b = pressed(L.focusQ);
        float act = clampf(A.quitHov, 0.f, 1.f);
        Col red = rgb(0xFF4D5A), red2 = rgb(0xDC2626);
        if (act > .02f) glowRR(b, 16, 16 + 4 * act, red, .10f + .16f * act);
        fillRR(b, 16, linearG(b.x, b.y, b.right(), b.bottom(), stopsOf({{0.f, withA(red, .20f + .10f * act)}, {1.f, withA(red2, .10f + .08f * act)}})));
        strokeRR(b, 16, 1.f, withA(red, .48f + .35f * act));
        float ix = b.w < 155.f ? b.x + 22.f : b.x + 28.f;
        float tx = b.w < 155.f ? b.x + 40.f : b.x + 48.f;
        float maxW = std::max(24.f, b.right() - 8.f - tx);
        iconQuit(ix, b.cy(), 21.f, mixc(red, C_TEXT, .10f + .18f * act));
        text(F_SANS_B, 11.0f, ellipsize(F_SANS_B, 11.0f, "SESSION", maxW), tx, b.cy() - 10, C_SEC);
        text(F_SANS_B, 14.6f, ellipsize(F_SANS_B, 14.6f, "QUIT", maxW), tx, b.cy() + 9, mixc(red, C_TEXT, .22f));
    }
    endCard();
}

void drawDial(float cx, float cy, float D) {
    float Rd = D * .5f - 6.f;
    float th = clampf(Rd * .11f, 7.f, 13.f), rT = Rd - th * .5f - 2.f;
    float scaleMax = std::max(40.f, std::ceil((std::max(S.peakWpm, S.netWpm) + 10.f) / 20.f) * 20.f);
    float val = sat(A.dial.x);
    const float a0 = .75f * PI_F, span = 1.5f * PI_F;
    float hx = PX(cx), hy = PY(cy);

    radialDp(cx, cy, Rd * 1.45f, C_CYAN, .10f, 1.8f);
    radialDp(cx + Rd * .3f, cy + Rd * .3f, Rd * 1.05f, C_MAGENTA, .06f, 1.8f);
    float rin = rT - th * .5f - 5.f;
    fillCircle(cx, cy, rin, C_GLASS);
    ringDp(cx, cy, rin, 1.f, rgba(255, 255, 255, .07f));

    {
        static std::vector<std::pair<float, float>> pts;
        pts.clear();
        float ro = (Rd + 4.f) * G.sc, rot = 0.f;
        for (int i = 0; i <= 120; i++) {
            float a = rot + TAU_F * i / 120;
            pts.push_back({hx + std::cos(a) * ro, hy + std::sin(a) * ro});
        }
        dashedPoly(pts, std::max(1.f, 1.2f * G.sc), 5.f * G.sc, 9.f * G.sc, PSolid{withA(C_CYAN, .28f)});
    }
    arcStroke(cx, cy, rT, a0, a0 + span, th, PSolid{rgba(255, 255, 255, .08f)});
    fillCircle(cx + std::cos(a0) * rT, cy + std::sin(a0) * rT, th * .5f, rgba(255, 255, 255, .08f));
    fillCircle(cx + std::cos(a0 + span) * rT, cy + std::sin(a0 + span) * rT, th * .5f, rgba(255, 255, 255, .08f));
    {
        const int N = 36;
        float r1 = rT - th * .5f - 9.f;
        for (int i = 0; i <= N; i++) {
            float f = (float)i / N, a = a0 + span * f;
            bool major = (i % 6 == 0), lit = f <= val + 0.001f;
            float len = major ? 7.f : 4.f;
            Col c = lit ? mixc(C_CYAN, C_MAGENTA, f) : rgba(255, 255, 255, .14f);
            if (lit) c.a = major ? 1.f : .75f;
            lineDp(cx + std::cos(a) * r1, cy + std::sin(a) * r1, cx + std::cos(a) * (r1 - len), cy + std::sin(a) * (r1 - len), major ? 1.6f : 1.1f, c);
        }
    }
    if (val > 0.004f) {
        float aE = a0 + span * val;
        StopsN pg = stopsOf({{0.f, C_CYAN}, {.55f, C_VIOLET}, {1.f, C_MAGENTA}});
        auto gcol = [=](float px, float py) {
            float d = std::atan2(py - hy, px - hx) - a0;
            d = std::fmod(d, TAU_F); if (d < 0) d += TAU_F;
            return pg.at(d / span);
        };
        arcGlow(cx, cy, rT, a0, aE, th, 10.f, .30f, gcol);
        arcStroke(cx, cy, rT, a0, aE, th, gcol);
        fillCircle(cx + std::cos(a0) * rT, cy + std::sin(a0) * rT, th * .5f, C_CYAN);
        float ex = cx + std::cos(aE) * rT, ey = cy + std::sin(aE) * rT;
        radialDp(ex, ey, th * 3.f, C_TEXT, .35f, 1.6f);
        fillCircle(ex, ey, th * .58f, mixc(C_TEXT, pg.at(val), .25f));
    }
    {
        float ap = a0 + span * sat(S.peakWpm / scaleMax), al = sat((A.time - 0.9f) / .4f);
        if (al > 0.01f && S.peakWpm > 0.5f) {
            Col c = withA(C_AMBER, al);
            lineDp(cx + std::cos(ap) * (rT - th * .5f - 3), cy + std::sin(ap) * (rT - th * .5f - 3),
                   cx + std::cos(ap) * (rT + th * .5f + 3), cy + std::sin(ap) * (rT + th * .5f + 3), 2.2f, c);
            fillCircle(cx + std::cos(ap) * (rT + th * .5f + 7), cy + std::sin(ap) * (rT + th * .5f + 7), 2.4f, c);
        }
    }
    float chipR = clampf(Rd * .13f, 9.f, 15.f), chipY = cy - Rd * .5f;
    iconChip(cx, chipY, chipR, C_CYAN);
    iconBolt(cx, chipY, chipR * 1.3f, rgb(0xCFFBFF));
    float numSz = Rd * .58f, numY = cy + Rd * .08f;
    int n = std::max(0, (int)std::lround(A.dial.x * scaleMax));
    std::string ns = std::to_string(n);
    float nw = tw(F_MONO_B, numSz, ns);
    radialDp(cx, numY, Rd * .7f, C_CYAN, .10f, 1.6f);
    PLinear ng = linearG(cx - nw / 2, 0, cx + nw / 2, 0, stopsOf({{0.f, rgb(0xFFFFFF)}, {.45f, C_CYAN}, {1.f, C_EMERALD}}));
    textGrad(F_MONO_B, numSz, ns, cx, numY, ng, 1);
    text(F_SANS_B, clampf(Rd * .12f, 10.f, 13.f), "WPM", cx, cy + Rd * .52f, C_CYAN, 1);
}

float deltaPill(float x, float cy, float maxW = 0.f) {
    std::string lbl = S.wpmDelta;
    if (maxW > 40.f) lbl = ellipsize(F_SANS_B, 11.8f, lbl, maxW - 32.f);
    float w = tw(F_SANS_B, 11.8f, lbl) + 32.f, h = 24.f;
    Col col = (S.deltaVal < -0.5f) ? rgb(0xFF8FA3) : C_EMERALD;
    R p{x, cy - h / 2, w, h};
    fillRR(p, h / 2, withA(col, .15f));
    strokeRR(p, h / 2, 1.f, withA(col, .35f));
    if (S.deltaVal < -0.5f)
        triDp(x + 10.5f, cy - 3.f, x + 17.5f, cy - 3.f, x + 14.f, cy + 3.5f, col);
    else
        triDp(x + 10.5f, cy + 3.f, x + 17.5f, cy + 3.f, x + 14.f, cy - 3.5f, col);
    text(F_SANS_B, 11.8f, lbl, x + 25, cy, col);
    return w;
}
float peakChip(float x, float cy) {
    std::string v = std::to_string((int)std::lround(S.peakWpm));
    float lw = tw(F_SANS_B, 10.5f, "PEAK"), vw = tw(F_MONO_B, 12.2f, v), w = lw + vw + 32.f, h = 24.f;
    R p{x, cy - h / 2, w, h};
    fillRR(p, h / 2, rgba(255, 183, 3, .12f));
    strokeRR(p, h / 2, 1.f, rgba(255, 183, 3, .40f));
    starPx(PX(x + 11), PY(cy), 4.2f * G.sc, 1.8f * G.sc, C_AMBER, 5, 0.f);
    text(F_SANS_B, 10.5f, "PEAK", x + 20, cy, C_SEC);
    text(F_MONO_B, 12.2f, v, x + 25 + lw, cy, C_AMBER);
    return w;
}

void drawHero() {
    if (!beginCard(1)) return;
    const R& r = L.card[1];
    float pad = L.mode == 2 ? 16.f : 20.f;
    glowRR(r, 16, 20.f, C_BLUE, .08f);
    fillRR(r, 16, linearG(r.x, r.y, r.right(), r.bottom(), stopsOf({{0.f, rgb(0x1B2240)}, {1.f, rgb(0x191D33)}})));
    strokeRR(r, 16, 1.f, rgba(255, 255, 255, .14f));

    bool horiz = r.w >= r.h * 1.3f;
    if (!horiz) {
        text(F_SANS_B, 11.8f, "NET SPEED", r.x + pad, r.y + pad + 8, C_SEC);
        text(F_SANS_B, 11.8f, "WPM", r.right() - pad, r.y + pad + 8, C_CYAN, 2);
        float maxW = std::max(40.f, r.w - 2 * pad);
        float dpW = tw(F_SANS_B, 11.8f, S.wpmDelta) + 32.f;
        float cw2 = tw(F_SANS_B, 10.5f, "PEAK") + tw(F_MONO_B, 12.2f, std::to_string((int)std::lround(S.peakWpm))) + 32.f;
        bool stacked = (dpW + cw2 + 8.f > maxW);
        float aTop = r.y + pad + 26, aBot = r.bottom() - pad - (stacked ? 60.f : 32.f);
        float D = clampf(std::min(maxW, aBot - aTop), 92.f, 250.f);
        drawDial(r.cx(), (aTop + aBot) / 2, D);
        if (stacked) {
            float dw = std::min(dpW, maxW);
            deltaPill(r.cx() - dw * 0.5f, r.bottom() - pad - 40.f, maxW);
            peakChip(r.cx() - cw2 * 0.5f, r.bottom() - pad - 12.f);
        } else {
            float by = r.bottom() - pad - 12.f;
            deltaPill(r.x + pad, by, maxW);
            peakChip(r.right() - pad - cw2, by);
        }
    } else {
        float D = clampf(r.h - 2 * pad, 96.f, 200.f);
        drawDial(r.x + pad + D / 2, r.cy(), D);
        float tx0 = r.x + pad + D + 18.f;
        float maxW = std::max(40.f, r.right() - pad - tx0);
        text(F_SANS_B, 11.8f, "NET SPEED", tx0, r.cy() - 38, C_SEC);
        deltaPill(tx0, r.cy() - 8, maxW);
        peakChip(tx0, r.cy() + 24);
    }
    endCard();
}

void drawAcc() {
    if (!beginCard(2)) return;
    const R& r = L.card[2];
    float pad = L.mode == 2 ? 16.f : 20.f;
    glassBase(2, tintFill(r, C_EMERALD, .14f, C_GLASS), rgba(0, 245, 160, .35f), rgba(0, 245, 160, .6f), 16.f);
    float p = clampf(A.ring.x, 0.f, 1.f);
    float shown = clampf(A.ring.x * 100.f, 0.f, 100.f);
    text(F_SANS_B, 11.8f, "ACCURACY", r.x + pad, r.cy() - 30, C_SEC);
    text(F_MONO_B, L.mode == 2 ? 32.f : 37.6f, fmt1(shown) + "%", r.x + pad, r.cy() - 3, C_EMERALD);
    const char* flowLbl = S.accuracy >= 96.f ? "Ultra Clean Flow" : (S.accuracy >= 90.f ? "Steady Precision" : "Focus on Accuracy");
    checkMark(r.x + pad, r.cy() + 28, rgb(0xA7F3D0));
    text(F_SANS_B, 12.2f, flowLbl, r.x + pad + 15, r.cy() + 28, rgb(0xA7F3D0));

    float D = std::min(92.f, r.h - 24.f), cx = r.right() - pad - D / 2, cy = r.cy();
    float Rd = D * .5f - 5.f, th = 8.f, rr = Rd - th * .5f - 1.f;
    radialDp(cx, cy, D * .9f, C_EMERALD, .12f, 1.8f);
    {
        static std::vector<std::pair<float, float>> pts;
        pts.clear();
        float ro = (Rd + 3.5f) * G.sc, rot = 0.f, hx = PX(cx), hy = PY(cy);
        for (int i = 0; i <= 90; i++) { float a = rot + TAU_F * i / 90; pts.push_back({hx + std::cos(a) * ro, hy + std::sin(a) * ro}); }
        dashedPoly(pts, std::max(1.f, 1.1f * G.sc), 4.f * G.sc, 8.f * G.sc, PSolid{withA(C_EMERALD, .30f)});
    }
    ringStroke(cx, cy, rr, th, PSolid{rgba(255, 255, 255, .10f)});
    fillCircle(cx, cy, rr - th * .5f - 1.f, rgba(0, 245, 160, .07f));
    if (p > 0.004f) {
        const float a0 = -PI_F / 2;
        float aE = a0 + TAU_F * p, hx = PX(cx), hy = PY(cy);
        auto gcol = [=](float px, float py) {
            float d = std::atan2(py - hy, px - hx) - a0;
            d = std::fmod(d, TAU_F); if (d < 0) d += TAU_F;
            return mixc(C_EMERALD, C_CYAN, sat(d / TAU_F * 1.05f));
        };
        arcGlow(cx, cy, rr, a0, aE, th, 8.f, .30f, gcol);
        arcStroke(cx, cy, rr, a0, aE, th, gcol);
        fillCircle(cx + std::cos(a0) * rr, cy + std::sin(a0) * rr, th * .5f, C_EMERALD);
        float ex = cx + std::cos(aE) * rr, ey = cy + std::sin(aE) * rr;
        radialDp(ex, ey, th * 3.f, C_TEXT, .35f, 1.6f);
        fillCircle(ex, ey, th * .55f, rgb(0xE6FFF7));
    }
    float pulse = .5f + .5f * std::sin(A.time * 2.4f);
    iconTarget(cx, cy, rr * .40f, mixc(C_EMERALD, C_TEXT, .35f + .25f * pulse));
    if (p > .9f) starPx(PX(cx + rr * .5f), PY(cy - rr * .5f), (3.5f + 1.5f * pulse) * G.sc, 1.1f * G.sc, withA(C_TEXT, .8f), 4, 0.f);
    endCard();
}

void drawPairCard(int idx, const char* kicker, const std::string& val, Col valCol, const std::string& subA,
                  const std::string& subB, Col tint, Col border, int iconKind, const std::vector<float>& series) {
    if (!beginCard(idx)) return;
    const R& r = L.card[idx];
    float pad = 18;
    glassBase(idx, tintFill(r, tint, idx == 3 ? .22f : .20f, C_GLASS), border, withA(border, .85f), 16.f);
    text(F_SANS_B, 11.8f, kicker, r.x + pad, r.y + 24, C_SEC);
    float chx = r.right() - pad - 12.f, chy = r.y + 24;
    iconChip(chx, chy, 12.f, tint);
    if (iconKind == 0) iconGauge(chx, chy - 1, 6.5f, mixc(tint, C_TEXT, .35f)); else iconWave(chx, chy, 13.f, mixc(tint, C_TEXT, .35f));
    float sz = clampf((r.w - 2 * pad) * 0.3f, 24.f, 32.8f);
    text(F_MONO_B, sz, val, r.x + pad, r.y + 56, valCol);
    float x = r.x + pad;
    float maxSubW = std::max(40.f, r.w - 2 * pad);
    float subFs = 11.8f;
    float need = tw(F_SANS, subFs, subA) + (subB.empty() ? 0.f : (4.f + tw(F_SANS_B, subFs, subB)));
    if (need > maxSubW) subFs = 10.2f;
    float bW = subB.empty() ? 0.f : (4.f + tw(F_SANS_B, subFs, subB));
    std::string aShown = ellipsize(F_SANS, subFs, subA, std::max(16.f, maxSubW - bW));
    x += text(F_SANS, subFs, aShown, x, r.y + 80, C_SEC);
    if (!subB.empty()) {
        std::string bShown = ellipsize(F_SANS_B, subFs, subB, std::max(16.f, r.right() - pad - (x + 4.f)));
        text(F_SANS_B, subFs, bShown, x + 4.f, r.y + 80, C_TEXT);
    }
    if (series.size() >= 2 && r.w > 120) {
        float sx = r.x + pad, sw = r.w - 2 * pad, sy0 = r.y + 94, sh = r.h - 94 - 14;
        float mn = 1e9f, mx = -1e9f;
        for (float v : series) { mn = std::min(mn, v); mx = std::max(mx, v); }
        float prog = easeOutCubic((A.time - 0.12f) / 0.42f) * (series.size() - 1);
        int n = (int)series.size(), full = (int)std::floor(prog);
        static std::vector<std::pair<float, float>> pts;
        pts.clear();
        auto pos = [&](int i) { return std::make_pair(sx + sw * i / (n - 1), sy0 + sh - (series[i] - mn) / std::max(1.f, mx - mn) * sh); };
        for (int i = 0; i <= full && i < n; i++) pts.push_back(pos(i));
        if (full < n - 1) {
            auto a = pos(full), b = pos(full + 1); float f = prog - full;
            pts.push_back({lerpf(a.first, b.first, f), lerpf(a.second, b.second, f)});
        }
        if (pts.size() > 1) {
            maybeFlush((int)pts.size() * 2);
            int bb = vbase();
            for (auto& q : pts) { vtx(PX(q.first), PY(q.second), withA(tint, .22f)); vtx(PX(q.first), PY(sy0 + sh), withA(tint, 0.f)); }
            for (size_t i = 0; i + 1 < pts.size(); i++) {
                int a = bb + 2 * (int)i;
                tri(a, a + 1, a + 3); tri(a, a + 3, a + 2);
            }
            toPx(pts);
            strokePolyPx(gPts, std::max(1.f, 1.7f * G.sc), PSolid{mixc(tint, C_TEXT, .25f)});
            fillCircle(pts.back().first, pts.back().second, 2.6f, C_TEXT);
            radialDp(pts.back().first, pts.back().second, 9.f, tint, .5f, 1.5f);
        }
    }
    endCard();
}

int chartHoverIdx() {
    if (!A.ptrActive || S.tlNet.empty()) return -1;
    const R& P = L.plot;
    R hit{P.x - 8, P.y - 6, P.w + 16, P.h + 28};
    if (!hit.has(A.pcx, A.pcy)) return -1;
    int n = (int)S.tlNet.size(), best = 0; float bd = 1e9f;
    for (int i = 0; i < n; i++) { float d = std::fabs(chartXi(i) - A.pcx); if (d < bd) { bd = d; best = i; } }
    return best;
}
float idxLerp(float fi, bool raw, float* xOut) {
    int n = (int)S.tlNet.size();
    if (n <= 0) { if (xOut) *xOut = L.plot.x; return 0.f; }
    fi = clampf(fi, 0.f, (float)(n - 1));
    int i0 = (int)std::floor(fi), i1 = std::min(n - 1, i0 + 1);
    float f = fi - i0;
    if (xOut) *xOut = lerpf(chartXi(i0), chartXi(i1), f);
    const std::vector<float>& v = raw ? S.tlRaw : S.tlNet;
    return lerpf(v[i0], v[i1], f);
}

void drawChart() {
    if (!beginCard(5)) return;
    const R& c = L.card[5];
    float px = L.mode == 2 ? 14.f : 20.f, py = 18.f;
    glassBase(5, PSolid{C_GLASS}, rgba(255, 255, 255, .24f), rgba(255, 255, 255, .45f));
    text(F_SANS_B, 15.4f, "Speed & Mistake Timeline", c.x + px, c.y + py + 13, C_TEXT);
    {
        float x = L.legendX, y = L.legendY;
        float rightLim = c.right() - px;
        struct It { const char* t; Col c; bool glow; } its[3] = {{"Net WPM", C_CYAN, true}, {"Raw WPM", C_VIOLET, false}, {"Errors (hover for words)", C_MAGENTA, false}};
        for (auto& it : its) {
            float iw = 16.f + tw(F_SANS_B, 12.2f, it.t);
            if (L.legendBelow && x > L.legendX && x + iw > rightLim) {
                x = L.legendX;
                y += 18.f;
            }
            if (it.glow) radialDp(x + 5, y, 12, it.c, .5f, 1.f);
            fillCircle(x + 5, y, 5, it.c);
            x += 16 + text(F_SANS_B, 12.2f, it.t, x + 16, y, C_SEC) + 14;
        }
    }
    const R& P = L.plot;
    int n = (int)S.tlNet.size();
    float step = P.h < 150 ? 20.f : 10.f;
    if (L.yMax - L.yMin > 80.f) step = 20.f;
    if (L.yMax - L.yMin > 160.f) step = 40.f;
    for (float v = L.yMin; v <= L.yMax + 0.01f; v += step) {
        float y = chartYv(v);
        hline(P.x, P.right(), y, 1.f, PSolid{rgba(255, 255, 255, .06f)});
        text(F_MONO, 11.f, std::to_string((int)v), P.x - 8, y, C_SEC, 2);
    }
    if (n <= 0) { endCard(); return; }
    bool skip = (P.w - 20) / std::max(1, n - 1) < 34.f;
    for (int i = 0; i < n; i++) {
        float x = chartXi(i);
        lineDp(x, P.y, x, P.bottom(), 1.f, rgba(255, 255, 255, .045f));
        if (!skip || i % 2 == 1 || i == n - 1) text(F_MONO, 11.f, S.tlLabels[i], x, P.bottom() + 14, C_SEC, 1);
    }
    float tipX = 0;
    if (A.tipA > 0.01f) {
        idxLerp(A.tipIdx, false, &tipX);
        fillRR(tipX - 15, P.y - 4, 30, P.h + 8, 10, linearG(0, P.y, 0, P.bottom(), stopsOf({{0.f, rgba(0, 242, 254, .03f * A.tipA)}, {.5f, rgba(0, 242, 254, .10f * A.tipA)}, {1.f, rgba(0, 242, 254, .02f * A.tipA)}})));
        lineDp(tipX, P.y, tipX, P.bottom(), 1.f, rgba(0, 242, 254, .40f * A.tipA));
    }
    float rp = easeOutQuart((A.time - 0.08f) / 0.45f);
    R reveal{P.x - 12, P.y - 14, (P.w + 24) * rp, P.h + 32};
    if (rp > 0.001f && L.netCurve.size() >= 2) {
        clipDp(reveal);
        const auto& net = L.netCurve;
        {
            maybeFlush((int)net.size() * 2);
            int b = vbase();
            float bot = PY(P.bottom());
            for (size_t i = 0; i < net.size(); i++) {
                float X = PX(net[i].first), Y = PY(net[i].second);
                float u = (net[i].first - P.x) / std::max(1.f, P.w), depth = sat((net[i].second - P.y) / std::max(1.f, P.h));
                Col base = mixc(C_CYAN, C_VIOLET, sat(u * 0.6f));
                vtx(X, Y, withA(base, 0.34f * (1.f - 0.5f * depth)));
                vtx(X, bot, withA(base, 0.f));
            }
            for (size_t i = 0; i + 1 < net.size(); i++) { int a = b + 2 * (int)i; tri(a, a + 1, a + 3); tri(a, a + 3, a + 2); }
        }
        {
            float ay = chartYv(L.avg);
            static std::vector<std::pair<float, float>> two(2);
            two[0] = {PX(P.x), PY(ay)}; two[1] = {PX(P.right()), PY(ay)};
            dashedPoly(two, std::max(1.f, 1.2f * G.sc), 4.f * G.sc, 5.f * G.sc, PSolid{withA(C_AMBER, .45f)});
        }
        if (L.rawCurve.size() >= 2) {
            toPx(L.rawCurve);
            dashedPoly(gPts, std::max(1.f, 2.f * G.sc), 6 * G.sc, 6 * G.sc, PSolid{rgba(199, 125, 255, .55f)});
        }
        PLinear lg = linearG(P.x, 0, P.right(), 0, stopsOf({{0.f, C_EMERALD}, {.5f, C_CYAN}, {1.f, C_MAGENTA}}));
        auto lgGlow = [lg](float x, float y) { Col cc = lg(x, y); cc.a = .22f; return cc; };
        toPx(net);
        strokePolyPx(gPts, 9.f * G.sc, lgGlow);
        strokePolyPx(gPts, 3.5f * G.sc, lg);
        float pulse = std::fmod(A.time * .9f, 1.f);
        for (int i = 0; i < n; i++) {
            float x = chartXi(i), y = chartYv(S.tlNet[i]);
            if (x > reveal.right()) continue;
            float pop = sat(stag(0.16f + 0.025f * i, .26f));
            float hv = A.tipA > 0.01f ? sat(1.f - std::fabs((float)i - A.tipIdx) * 1.6f) * A.tipA : 0.f;
            float rr = (3.5f + 4.f * hv) * pop;
            if (hv > 0.02f) radialDp(x, y, 22, C_CYAN, .45f * hv, 1.5f);
            fillCircle(x, y, rr + 1.6f, C_TEXT);
            fillCircle(x, y, rr, C_CYAN);
            if (S.tlErr[i] > 0) {
                float s = 6.2f, yy = y - 12.f;
                float ph = std::fmod(pulse + 0.13f * i, 1.f);
                ringDp(x, yy, 7.f + ph * 9.f, 1.2f, rgba(255, 42, 133, .55f * (1.f - ph)));
                lineDp(x - s, yy - s, x + s, yy + s, 2.8f, C_MAGENTA);
                lineDp(x - s, yy + s, x + s, yy - s, 2.8f, C_MAGENTA);
            }
        }
        {
            float x = chartXi(n - 1), y = chartYv(S.tlNet[n - 1]);
            ringDp(x, y, 6.f + pulse * 12.f, 1.4f, rgba(0, 242, 254, .6f * (1.f - pulse)));
        }
        {
            int pi = 0; for (int i = 1; i < n; i++) if (S.tlRaw[i] > S.tlRaw[pi]) pi = i;
            float x = chartXi(pi), y = chartYv(S.tlRaw[pi]);
            if (x <= reveal.right()) {
                fillCircle(x, y, 4.2f, C_AMBER);
                ringDp(x, y, 7.f, 1.2f, withA(C_AMBER, .6f));
                radialDp(x, y, 18, C_AMBER, .35f, 1.5f);
            }
        }
        clipOff();
        {
            int pi = 0; for (int i = 1; i < n; i++) if (S.tlRaw[i] > S.tlRaw[pi]) pi = i;
            float x = chartXi(pi), y = chartYv(S.tlRaw[pi]);
            if (x <= reveal.right()) text(F_SANS_B, 10.5f, "PEAK " + std::to_string((int)std::lround(S.tlRaw[pi])), x - 12, y + 1, C_AMBER, 2);
        }
        float ay = chartYv(L.avg);
        text(F_SANS_B, 10.5f, "AVG " + std::to_string((int)std::lround(L.avg)), P.right() - 4, ay - 8, withA(C_AMBER, .9f), 2);
    }
    endCard();
}

void drawBreakdown() {
    if (!beginCard(6)) return;
    glassBase(6, PSolid{C_GLASS}, rgba(255, 255, 255, .24f), rgba(255, 255, 255, .45f));
    const R& c = L.card[6];
    text(F_SANS_B, 15.4f, "Word & Keystroke Breakdown", L.brkX, c.y + 18 + 12, C_TEXT);

    const char* groups[3] = {"WORDS", "KEYSTROKES", "CORRECTIONS & MISSED"};
    const char* labels[9] = {"TOTAL", "CORRECT", "WRONG", "TOTAL", "CORRECT", "ERROR", "BACKSPACE", "EXTRA", "MISSED"};
    int vals[9] = {S.wordsTotal, S.wordsCorrect, S.wordsWrong, S.keysTotal, S.keysCorrect, S.keysError, S.backspaces, S.extra, S.missed};
    Col cols[9] = {C_TEXT, C_EMERALD, C_MAGENTA, C_CYAN, C_EMERALD, rgb(0xFF85A1), rgb(0xFFB3C6), C_AMBER, rgb(0xC77DFF)};
    float cp = cntP();
    for (int g = 0; g < 3; g++) text(F_SANS_B, 10.8f, groups[g], L.brkX, L.groupLabelY[g], C_SEC);
    float baseA = G.alpha;
    for (int i = 0; i < 9; i++) {
        float e = stag(0.12f + 0.022f * i, .26f);
        float al = sat(e);
        if (al < 0.01f) continue;
        G.alpha = baseA * al;
        float hv = A.tileHov[i];
        R t = L.tile[i];
        float sc = 0.82f + 0.18f * clampf(e, 0.f, 1.15f) + 0.03f * hv;
        float cx = t.cx(), cy = t.cy() - 2.f * hv;
        t = {cx - t.w * sc / 2, cy - t.h * sc / 2, t.w * sc, t.h * sc};
        if (hv > .02f) glowRR(t, 12, 12, cols[i], .20f * hv);
        fillRR(t, 12, linearG(0, t.y, 0, t.bottom(), stopsOf({{0.f, rgba(255, 255, 255, .10f + .06f * hv)}, {1.f, rgba(255, 255, 255, .04f + .04f * hv)}})));
        strokeRR(t, 12, 1.25f, rgba(255, 255, 255, .18f + .36f * hv));
        fillRR(t.cx() - 9, t.y + 1.5f, 18, 2.5f, 1.2f, withA(cols[i], .55f));
        text(F_MONO_B, 17.9f * sc, std::to_string((int)std::lround(vals[i] * cp)), t.cx(), t.y + 22 * sc, cols[i], 1);
        text(F_SANS_B, 10.8f, labels[i], t.cx(), t.y + 40 * sc, C_SEC, 1);
    }
    G.alpha = baseA;
    endCard();
}

// ---- Dual-Hand Telemetry + Unified HUD Heatmap Keyboard ----------------------------
void drawTele() {
    if (!beginCard(7)) return;
    const R& c = L.card[7];
    TD d = teleDims(c.w);
    glassBase(7, PSolid{C_GLASS}, rgba(255, 255, 255, .24f), rgba(255, 255, 255, .45f));
    text(F_SANS_B, 14.8f, "Dual-Hand Telemetry", c.x + d.px, L.teleTitleY, C_TEXT);
    text(F_SANS_B, 11.0f, verdictStr(), d.verdictBelow ? c.x + d.px : c.right() - d.px, L.teleVerdictY, C_CYAN, d.verdictBelow ? 0 : 2);

    float cp = cntP();
    bool leftFaster = S.left.wpm >= S.right.wpm;
    float pulse = .5f + .5f * std::sin(A.time * 2.f);
    auto hand = [&](const R& b, bool left, const TypingBackend::HandStat& h) {
        Col a = left ? C_CYAN : C_MAGENTA, a2 = left ? C_BLUE : C_VIOLET;
        bool win = (left == leftFaster);
        if (win) glowRR(b, 14, 12, a, .10f + .08f * pulse);
        fillRR(b, 14, linearG(b.x, b.y, b.right(), b.bottom(), stopsOf({{0.f, withA(a, .14f)}, {1.f, withA(a2, left ? .06f : .08f)}})));
        strokeRR(b, 14, 1.f, withA(a, win ? .6f : .35f));
        text(F_SANS_B, 11.0f, left ? "LEFT HAND" : "RIGHT HAND", b.x + 12, b.y + 15, a);
        if (win) iconBolt(b.x + 12 + tw(F_SANS_B, 11.0f, left ? "LEFT HAND" : "RIGHT HAND") + 10, b.y + 15, 10.f, C_AMBER);
        text(F_MONO_B, 12.2f, std::to_string(h.load) + "%", b.right() - 12, b.y + 15, C_TEXT, 2);
        text(F_MONO_B, 16.5f, std::to_string((int)std::lround(h.wpm * cp)), b.x + 12, b.y + 34, C_TEXT);
        text(F_SANS_B, 10.2f, "SPEED (WPM)", b.x + 12, b.y + 47, C_SEC);
        text(F_MONO_B, 16.5f, fmt1(h.acc * cp) + "%", b.right() - 12, b.y + 34, left ? C_EMERALD : rgb(0xFFB3C6), 2);
        text(F_SANS_B, 10.2f, "ACCURACY", b.right() - 12, b.y + 47, C_SEC, 2);
    };
    hand(L.handL, true, S.left);
    hand(L.handR, false, S.right);

    {   // balance bar
        const R& b = L.bar;
        fillRR(b, 3, rgba(255, 255, 255, .08f));
        float prog = easeOutCubic((A.time - 0.08f) / 0.42f);
        float lw = b.w * S.left.load / 100.f * prog, rw = b.w * S.right.load / 100.f * prog;
        if (lw > 1) fillRR(b.x, b.y, lw, b.h, 3, linearG(b.x, 0, b.x + b.w * .53f, 0, stopsOf({{0.f, C_CYAN}, {1.f, C_BLUE}})));
        if (rw > 1) fillRR(b.x + lw + 2, b.y, std::max(1.f, rw - 2), b.h, 3, linearG(b.x + b.w * .53f, 0, b.right(), 0, stopsOf({{0.f, C_VIOLET}, {1.f, C_MAGENTA}})));
    }

    // Inspector bar + SHIFT button (matches HUD Keymap Deck)
    {
        const R& ir = L.inspR;
        fillRR(ir, 8, rgb(0x070B1A, .65f));
        strokeRR(ir, 8, 1.f, rgba(255, 255, 255, .12f));
        int li = langIdx(), sh = A.shiftOn ? 1 : 0;
        const auto& rowSpec = KeymapHeatmap::rowLayout(li, sh, A.inspKeyR);
        int col = std::clamp(A.inspKeyC, 0, std::max(0, (int)rowSpec.size() - 1));
        const KeymapHeatmap::KeySpec& ik = rowSpec[(size_t)col];
        const KeymapHeatmap::KeyStats& ks = S.keyGrid[sh].at(A.inspKeyR, col);
        KeymapHeatmap::HeatPalette hp = KeymapHeatmap::heatColors(ik.special, ks.hasData(), ks.acc());

        float bdw = std::max(24.f, tw(F_SANS_B, 10.f, ik.label) + 12.f);
        R bd{ir.x + 6.f, ir.cy() - 9.f, bdw, 18.f};
        fillRR(bd, 4.f, rgb(hp.fill));
        strokeRR(bd, 4.f, 1.f, rgb(hp.border));
        text(F_SANS_B, 10.f, ik.label, bd.cx(), bd.cy(), rgb(hp.text), 1);

        float availW = std::max(0.f, ir.right() - 8.f - (bd.right() + 8.f));
        if (ks.hasData()) {
            std::string full = "Acc " + std::to_string((int)std::lround(A.iAcc)) + "%  |  WPM " + std::to_string((int)std::lround(A.iWpm))
                             + "  |  Miss " + std::to_string((int)std::lround(A.iErr)) + "%";
            std::string msg = (tw(F_SANS_B, 9.2f, full) <= availW)
                ? full
                : (std::to_string((int)std::lround(A.iAcc)) + "% · " + std::to_string((int)std::lround(A.iWpm)) + "w · " + std::to_string((int)std::lround(A.iErr)) + "%m");
            msg = ellipsize(F_SANS_B, 9.2f, msg, availW);
            text(F_SANS_B, 9.2f, msg, ir.right() - 8.f, ir.cy(), C_SEC, 2);
        } else {
            const char* full = "Untyped in session";
            std::string msg = (tw(F_SANS_B, 9.2f, full) <= availW) ? std::string(full) : std::string("Untyped");
            msg = ellipsize(F_SANS_B, 9.2f, msg, availW);
            text(F_SANS_B, 9.2f, msg, ir.right() - 8.f, ir.cy(), C_SEC, 2);
        }

        const R& sb = L.shiftBtn;
        float act = clampf(A.shiftAnim + A.shiftHov * .25f, 0.f, 1.f);
        if (A.shiftAnim > .03f) glowRR(sb, sb.h * .5f, 6.f, rgb(0x7DD3FC), .25f * A.shiftAnim);
        fillRR(sb, sb.h * .5f, mixc(rgb(0x151C2C, .92f), rgb(0x25637A), act));
        strokeRR(sb, sb.h * .5f, 1.f, mixc(rgb(0x334155), rgb(0x7DD3FC), act));
        text(F_SANS_B, 8.8f, "SHIFT", sb.cx(), sb.cy(), mixc(rgb(0xE2E8F0), rgb(0xE0F2FE), act), 1);
    }

    // Dark Keyboard Chassis (matches HUD lines 1850-1872)
    fillRR(L.board, 10, rgb(0x0B101E, .88f));
    strokeRR(L.board, 10, 1.2f, rgb(0x334155, .85f));
    float baseA = G.alpha;
    int sh = A.shiftOn ? 1 : 0;
    for (size_t i = 0; i < L.keys.size(); ++i) {
        const HeatKeyRect& hk = L.keys[i];
        float e = stag(0.14f + 0.0035f * (float)i, .24f);
        if (sat(e) < 0.01f) continue;
        G.alpha = baseA * sat(e);

        const KeymapHeatmap::KeyStats& ks = S.keyGrid[sh].at(hk.r, hk.c);
        KeymapHeatmap::HeatPalette hp = KeymapHeatmap::heatColors(hk.spec.special, ks.hasData(), ks.acc());
        Col fill = rgb(hp.fill), brd = mixc(fill, C_TEXT, .10f), tc = rgb(hp.text);
        if (hk.spec.shift && A.shiftOn) {
            fill = rgb(0x25637A); brd = mixc(fill, C_TEXT, .15f); tc = rgb(0xE0F2FE);
        }

        float hv = (hk.r < KeymapHeatmap::NUM_ROWS && hk.c < 20) ? A.keyHov[hk.r][hk.c] : 0.f;
        bool open = (A.openKeyR == hk.r && A.openKeyC == hk.c);
        float lift = open ? 1.5f : 1.3f * hv;
        R fk{hk.box.x, hk.box.y - lift, hk.box.w, hk.box.h - 2.f};

        fillRR(hk.box.x, fk.y + 2.f, fk.w, fk.h, 4.5f, rgb(0x03040C, .9f));
        if (hv > .02f || open) glowRR(fk, 4.5f, 5.f, brd, .28f * std::max(hv, open ? 1.f : 0.f));
        fillRR(fk, 4.5f, mixc(brd, C_TEXT, hv * .65f));
        fillRR(fk.x + 1.f, fk.y + 1.f, std::max(2.f, fk.w - 2.f), std::max(2.f, fk.h - 2.f), 3.6f, fill);
        if (open) strokeRR(fk.x - 1.f, fk.y - 1.f, fk.w + 2.f, fk.h + 2.f, 5.5f, 1.5f, C_TEXT);

        std::string klbl = hk.spec.label;
        if (fk.w < 34.f) {
            if (klbl == "Shift") klbl = "Sh";
            else if (klbl == "Enter") klbl = "Ent";
            else if (klbl == "Caps") klbl = "Cap";
            else if (klbl == "Tab") klbl = "Tb";
        }
        float keyFs = hk.spec.special || hk.spec.shift
            ? clampf(fk.h * .36f, 6.8f, 8.8f)
            : clampf(std::min(fk.h * .48f, fk.w * .46f), 8.2f, 11.2f);
        float maxKw = std::max(4.f, fk.w - 3.f);
        while (keyFs > 6.5f && tw(F_SANS_B, keyFs, klbl) > maxKw) keyFs -= 0.5f;
        text(F_SANS_B, keyFs, klbl, fk.cx(), fk.cy(), tc, 1);

        if (hk.spec.homing) {
            fillRR(fk.cx() - 4.f, fk.bottom() - 4.2f, 8.f, 1.6f, .8f, withA(tc, .9f));
        }
    }
    G.alpha = baseA;

    // Wrapped 5-Tier Legend Dots
    {
        const auto& lg = KeymapHeatmap::legendItems();
        float lpx = 8.6f;
        float maxW = L.board.w;
        static std::vector<std::vector<size_t>> rows;
        if (rows.empty()) rows.emplace_back();
        rows.resize(1);
        rows[0].clear();
        float rx = 0.f;
        for (size_t i = 0; i < lg.size(); ++i) {
            float iw = 11.f + tw(F_SANS_B, lpx, lg[i].label);
            if (!rows.back().empty() && rx + iw > maxW) {
                rows.emplace_back();
                rx = 0.f;
            }
            rows.back().push_back(i);
            rx += iw + 12.f;
        }
        for (size_t ri = 0; ri < rows.size(); ++ri) {
            float tot = 0.f;
            for (size_t idx : rows[ri]) tot += 11.f + tw(F_SANS_B, lpx, lg[idx].label) + 12.f;
            tot -= 12.f;
            float lx = L.board.cx() - tot * 0.5f, ly = L.legendHeatY + ri * 16.f;
            for (size_t idx : rows[ri]) {
                fillCircle(lx + 4.f, ly, 3.0f, rgb(lg[idx].dotRgb));
                lx += 11.f;
                lx += text(F_SANS_B, lpx, lg[idx].label, lx, ly, C_SEC) + 12.f;
            }
        }
    }
    endCard();
}

void drawPara() {
    if (!beginCard(8)) return;
    const R& c = L.card[8];
    float cp = L.mode == 2 ? 14.f : 24.f;
    glassBase(8, PSolid{C_GLASS}, rgba(255, 255, 255, .24f), rgba(255, 255, 255, .45f));
    text(F_SANS_B, 15.4f, "Word-by-Word Paragraph Analysis", c.x + cp, c.y + 20 + 13, C_TEXT);
    {
        float x = L.paraLegX, y = L.paraLegY;
        float leg1W = 16.f + tw(F_SANS_B, 12.2f, "Wrong Word (tap to flip)");
        float leg2W = 16.f + tw(F_SANS_B, 12.2f, "Correct Form");
        fillCircle(x + 5, y, 5, rgba(255, 77, 109, .75f));
        x += 16 + text(F_SANS_B, 12.2f, "Wrong Word (tap to flip)", x + 16, y, C_SEC) + 14;
        if (L.paraLegBelow && L.paraLegX + leg1W + 14.f + leg2W > c.right() - cp) {
            x = L.paraLegX;
            y += 18.f;
        }
        fillCircle(x + 5, y, 5, C_EMERALD);
        text(F_SANS_B, 12.2f, "Correct Form", x + 16, y, C_SEC);
    }
    fillRR(L.pbox, 18, rgba(6, 9, 20, .82f));
    strokeRR(L.pbox, 18, 1.25f, rgba(255, 255, 255, .18f));
    if (S.paragraph.empty()) {
        text(F_SANS, 13.f, "No words were completed during this session.", L.pbox.cx(), L.pbox.cy(), C_SEC, 1);
        endCard();
        return;
    }
    float fs = L.paraFs, baseA = G.alpha;
    float visLim = gExporting ? gExportPageH : L.viewH;
    for (const WordBox& wb : L.words) {
        float wTop = wb.item.y + G.ty, wBot = wb.item.bottom() + G.ty;
        if (wBot < -20.f || wTop > visLim + 20.f) continue;
        const auto& wr = S.paragraph[wb.idx];
        float rev = sat((A.time - (0.65f + std::min(1.5f, 0.02f * wb.idx))) / .35f);
        if (rev < 0.01f) continue;
        G.alpha = baseA * rev;
        float hv = (wb.idx < (int)A.wordHov.size()) ? A.wordHov[wb.idx] : 0.f;
        float lift = (1.f - rev) * 5.f - 1.2f * hv;
        if (!wb.wrong) {
            text(F_MONO, fs, wr.typed, wb.item.x, wb.item.cy() + lift, mixc(rgb(0xCBD5E1), C_TEXT, hv));
            continue;
        }
        float p = (wb.idx < (int)A.flipT.size()) ? A.flipT[wb.idx] : 0.f;
        float ang = easeInOutCubic(p) * 180.f;
        float sy = std::fabs(std::cos(ang * PI_F / 180.f));
        if (sy < 0.03f) continue;
        bool back = ang > 90.f;
        const R& f = wb.face;
        float hh = f.h * sy;
        R box{f.cx() - f.w / 2, f.cy() + lift - hh / 2, f.w, hh};
        if (!back) {
            if (hv > .02f) glowRR(box, 6 * sy, 8, rgb(0xFF4D6D), .22f * hv);
            fillRR(box, 6 * sy, rgba(255, 77, 109, .18f + .10f * hv));
            text(F_MONO_B, fs, wr.typed, f.cx(), f.cy() + lift, mixc(rgb(0xFF8FA3), rgb(0xFFB3C1), hv), 1, sy);
        } else {
            glowRR(box, 6 * sy, 8, C_EMERALD, .20f * sy);
            fillRR(box, 6 * sy, rgba(0, 245, 160, .18f));
            text(F_MONO_B, fs, wr.expected, f.cx(), f.cy() + lift, C_EMERALD, 1, sy);
        }
    }
    G.alpha = baseA;
    endCard();
}

void placePop(const R& a, float w, float h, float& ox, float& oy) {
    ox = clampf(a.cx() - w / 2, 6.f, std::max(6.f, L.W - 6 - w));
    float topLim = A.scroll + 6, botLim = A.scroll + L.viewH - 6 - h;
    oy = a.y - 9 - h;
    if (oy < topLim) oy = a.bottom() + 9;
    if (oy > botLim) oy = std::max(topLim, botLim);
}
void whiteBox(float x, float y, float w, float h) {
    glowRR(x, y, w, h, 11, 18, C_BLACK, .5f);
    fillRR(x, y, w, h, 11, rgb(0xF8FAFC, .98f));
    strokeRR(x, y, w, h, 11, 1.f, rgba(255, 255, 255, .95f));
}
void drawTilePopover(const R& anchor, const std::vector<std::string>& lines) {
    float maxPopW = std::max(80.f, L.W - 12.f);
    float mw = 60.f;
    for (auto& l : lines) mw = std::max(mw, tw(F_MONO_B, 11.2f, l));
    float w = std::min(mw + 32.f, maxPopW), h = 14 + std::max<size_t>(1, lines.size()) * 16.5f, x, y;
    placePop(anchor, w, h, x, y);
    whiteBox(x, y, w, h);
    for (size_t i = 0; i < lines.size(); i++) {
        float cy = y + 7 + 8.25f + i * 16.5f;
        fillCircle(x + 13, cy, 2.2f, C_DARKTXT);
        text(F_MONO_B, 11.2f, ellipsize(F_MONO_B, 11.2f, lines[i], w - 30.f), x + 21, cy, C_DARKTXT);
    }
}
void drawKeyPopover(const R& anchor, const KeymapHeatmap::KeySpec& spec,
                    const KeymapHeatmap::KeyStats& ks, const std::vector<TypingBackend::WordPair>& wrongWords) {
    float maxPopW = std::max(100.f, L.W - 12.f);
    std::string hdr = spec.label + " (" + std::to_string(ks.acc()) + "%)";
    std::string a = "Hits: " + std::to_string(ks.hits), b = "Err: " + std::to_string(ks.errors), wp = "WPM: " + std::to_string(ks.wpm());
    float wh = tw(F_SANS_B, 11.f, hdr), wa = tw(F_MONO_B, 10.6f, a), wb = tw(F_MONO_B, 10.6f, b), wv = tw(F_MONO_B, 10.6f, wp);
    float mw = std::max(wh, wa + wb + wv + 24);
    for (auto& p : wrongWords) mw = std::max(mw, tw(F_MONO_B, 11.0f, p.first) + tw(F_MONO_B, 11.0f, p.second) + 32);
    float w = std::min(mw + 22.f, maxPopW), rows = (float)wrongWords.size();
    float h = 14 + 34 + (rows > 0 ? 6 + rows * 16.5f : 0), x, y;
    placePop(anchor, w, h, x, y);
    whiteBox(x, y, w, h);
    float cy = y + 14.f;
    text(F_SANS_B, 11.f, ellipsize(F_SANS_B, 11.f, hdr, w - 22.f), x + 11, cy, C_DARKTXT);
    cy += 17.f;
    text(F_MONO_B, 10.6f, a, x + 11, cy, C_DARKTXT);
    text(F_MONO_B, 10.6f, b, x + 11 + wa + 10, cy, rgb(0xBE123C));
    text(F_MONO_B, 10.6f, ellipsize(F_MONO_B, 10.6f, wp, std::max(16.f, x + w - 11.f - (x + 11 + wa + wb + 20))), x + 11 + wa + wb + 20, cy, rgb(0x0284C7));
    if (rows > 0) {
        lineDp(x + 11, cy + 10, x + w - 11, cy + 10, 1.f, rgba(15, 23, 42, .12f));
        float halfWordW = std::max(20.f, (w - 50.f) * 0.5f);
        for (size_t i = 0; i < wrongWords.size(); i++) {
            float ry = cy + 20.f + i * 16.5f, rx = x + 11;
            rx += text(F_MONO_B, 11.0f, ellipsize(F_MONO_B, 11.0f, wrongWords[i].first, halfWordW), rx, ry, rgb(0xBE123C)) + 6;
            arrowDp(rx, ry, 10, C_DARKTXT); rx += 16;
            text(F_MONO_B, 11.0f, ellipsize(F_MONO_B, 11.0f, wrongWords[i].second, std::max(20.f, x + w - 11.f - rx)), rx, ry, rgb(0x047857));
        }
    }
}

void drawChartTooltip() {
    if (S.tlNet.empty()) return;
    const R& P = L.plot;
    int i = (int)std::lround(clampf(A.tipIdx, 0.f, (float)S.tlNet.size() - 1));
    float px, netV = idxLerp(A.tipIdx, false, &px);
    float py = chartYv(netV);
    static const std::vector<TypingBackend::WordPair> kEmpty;
    const auto& words = (i >= 0 && i < (int)S.tlWords.size()) ? S.tlWords[i] : kEmpty;
    std::string l1 = "Net WPM: " + std::to_string((int)std::lround(S.tlNet[i]));
    std::string l2 = "Raw WPM: " + std::to_string((int)std::lround(S.tlRaw[i]));
    std::string clean = S.tlErr[i] > 0 ? ("Key errors: " + std::to_string(S.tlErr[i])) : "Clean interval (0 mistakes)";
    float mw = std::max(tw(F_SANS_B, 12.f, l1), tw(F_SANS_B, 12.f, l2)) + 16;
    if (words.empty()) mw = std::max(mw, tw(F_SANS, 12.f, clean) + 20);
    else {
        mw = std::max(mw, tw(F_SANS_B, 12.f, "Wrong words:"));
        for (auto& p : words) mw = std::max(mw, tw(F_MONO_B, 11.5f, p.first) + tw(F_MONO_B, 11.5f, p.second) + 40);
    }
    float w = std::min(mw + 24.f, std::max(100.f, L.W - 12.f));
    float h = 12 + 18 + 17 * 2 + 8 + (words.empty() ? 17.f : 17.f * (1 + words.size())) + 6;
    float x = px + 18, y = py - h / 2;
    if (x + w > L.W - 6 || x + w > P.right() + 24) x = px - 18 - w;
    x = clampf(x, 6.f, std::max(6.f, L.W - 6 - w));
    float topLim = A.scroll + 6, botLim = A.scroll + L.viewH - 6 - h;
    y = clampf(y, topLim, std::max(topLim, botLim));
    glowRR(x, y, w, h, 12, 16, C_BLACK, .5f);
    fillRR(x, y, w, h, 12, rgba(10, 8, 24, .96f));
    strokeRR(x, y, w, h, 12, 1.f, rgba(0, 242, 254, .45f));
    float cy = y + 18;
    text(F_SANS_B, 12.f, S.tlLabels[i], x + 12, cy, C_CYAN);
    cy += 21;
    fillRR(x + 12, cy - 4, 8, 8, 2, C_CYAN);   text(F_SANS_B, 12.f, ellipsize(F_SANS_B, 12.f, l1, w - 36.f), x + 26, cy, C_TEXT); cy += 17;
    fillRR(x + 12, cy - 4, 8, 8, 2, C_VIOLET); text(F_SANS_B, 12.f, ellipsize(F_SANS_B, 12.f, l2, w - 36.f), x + 26, cy, C_TEXT); cy += 21;
    if (words.empty()) {
        if (S.tlErr[i] == 0) checkMark(x + 12, cy, C_EMERALD);
        float tx = x + (S.tlErr[i] == 0 ? 28.f : 12.f);
        text(F_SANS, 12.f, ellipsize(F_SANS, 12.f, clean, std::max(24.f, x + w - 12.f - tx)), tx, cy, C_TEXT);
    } else {
        text(F_SANS_B, 12.f, "Wrong words:", x + 12, cy, rgb(0xFF85B3)); cy += 17;
        float halfWordW = std::max(20.f, (w - 64.f) * 0.5f);
        for (auto& p : words) {
            fillCircle(x + 16, cy, 2.f, C_TEXT);
            float rx = x + 24;
            rx += text(F_MONO_B, 11.5f, ellipsize(F_MONO_B, 11.5f, p.first, halfWordW), rx, cy, rgb(0xFF8FA3)) + 6;
            arrowDp(rx, cy, 10, C_SEC); rx += 16;
            text(F_MONO_B, 11.5f, ellipsize(F_MONO_B, 11.5f, p.second, std::max(20.f, x + w - 12.f - rx)), rx, cy, C_EMERALD);
            cy += 17;
        }
    }
}

bool shareProgressActive() {
    return P.phase == PdfPhase::Generating || P.phase == PdfPhase::Writing;
}

void drawShareToast() {
    if (A.shareToastT <= 0.01f || A.shareToastMsg.empty()) return;
    const bool prog = shareProgressActive();
    const float pr = clampf(P.progress, 0.f, 1.f);
    float a = sat(A.shareToastT / 0.35f);
    float w = std::min(std::max(prog ? 190.f : 0.f, tw(F_SANS_B, 11.8f, A.shareToastMsg) + 34.f), std::max(100.f, L.W - 16.f));
    std::string shownMsg = ellipsize(F_SANS_B, 11.8f, A.shareToastMsg, std::max(40.f, w - 28.f));
    float h = prog ? 40.f : 34.f;
    float x = clampf((L.W - w) * .5f, 8.f, std::max(8.f, L.W - 8.f - w));
    float y = std::max(8.f, L.viewH - h - 18.f);
    G.tilt.on = false; G.snapText = true; G.ty = 0.f; G.alpha = a;
    glowRR(x, y, w, h, h / 2, 12, C_CYAN, .16f);
    fillRR(x, y, w, h, h / 2, rgba(10, 8, 24, .94f));
    strokeRR(x, y, w, h, h / 2, 1.f, withA(C_CYAN, .50f));
    if (prog) {
        text(F_SANS_B, 11.8f, shownMsg, x + w / 2, y + 16.5f, C_TEXT, 1);
        const float bx = x + 18.f, bw = w - 36.f, by = y + 29.f, bh = 3.f;
        fillRR(bx, by, bw, bh, bh / 2, rgba(255, 255, 255, .14f));
        const float fw = bw * pr;
        if (fw > 0.5f)
            fillRR(bx, by, std::max(bh, fw), bh, bh / 2,
                   linearG(bx, 0, bx + bw, 0, stopsOf({{0.f, C_CYAN}, {1.f, C_VIOLET}})));
    } else {
        text(F_SANS_B, 11.8f, shownMsg, x + w / 2, y + h / 2, C_TEXT, 1);
    }
    flushLayer();
    G.alpha = 1.f;
}

void drawOverlays() {
    G.tilt.on = false; G.snapText = true;
    flushLayer();
    if (A.time >= 0.35f) {
        if (A.tipA > 0.02f) {
            G.alpha = A.tipA; G.ty = G.baseTy + (1.f - A.tipA) * 6.f;
            drawChartTooltip();
            flushLayer();
        }
        if (A.popA > 0.02f && A.popId >= 0) {
            G.alpha = A.popA; G.ty = G.baseTy + (1.f - A.popA) * 6.f;
            if (A.popId >= 100) {
                int sh = A.shiftOn ? 1 : 0;
                int r = (A.popId - 100) / 32, c = (A.popId - 100) % 32;
                const auto& rowSpec = KeymapHeatmap::rowLayout(langIdx(), sh, r);
                if (c >= 0 && c < (int)rowSpec.size()) {
                    R anchor{};
                    for (const auto& hk : L.keys) if (hk.r == r && hk.c == c) { anchor = hk.box; break; }
                    static const std::vector<TypingBackend::WordPair> kEmpty;
                    const auto& ww = (r >= 0 && r < KeymapHeatmap::NUM_ROWS && c >= 0 && c < 20) ? S.keyWrongWords[sh][r][c] : kEmpty;
                    drawKeyPopover(anchor, rowSpec[(size_t)c], S.keyGrid[sh].at(r, c), ww);
                }
            } else {
                const std::vector<std::string>& d = A.popId == 6 ? S.bsDetails : (A.popId == 7 ? S.extraDetails : S.missedDetails);
                drawTilePopover(L.tile[A.popId], d);
            }
            flushLayer();
        }
    }
    drawShareToast();
    G.alpha = 1; G.ty = G.baseTy;
}

void drawBackground() {
    G.alpha = 1; G.ty = 0; G.tilt.on = false;
    Col bg = rgb(kBgHex);
    if (!A.embedded) {
        SDL_SetRenderDrawColor(G.ren, (Uint8)std::lround(bg.r * 255.f), (Uint8)std::lround(bg.g * 255.f), (Uint8)std::lround(bg.b * 255.f), 255);
        SDL_RenderClear(G.ren);
    } else {
        fillRR(0.f, 0.f, L.W, L.fullH, 0.f, bg);
    }
    for (auto& p : A.conf) {
        if (p.alpha <= 0) continue;
        float c = std::cos(p.rot), s = std::sin(p.rot), hw = p.w / 2 * std::fabs(std::cos(p.flut)) + 0.6f, hh = p.h / 2;
        float xs[4] = {-hw, hw, hw, -hw}, ys[4] = {-hh, -hh, hh, hh};
        Col col = p.col; col.a = p.alpha;
        maybeFlush(4);
        int b = vbase();
        for (int i = 0; i < 4; i++) vtx(G.ox + p.x + xs[i] * c - ys[i] * s, G.oy + p.y + xs[i] * s + ys[i] * c, col);
        tri(b, b + 1, b + 2); tri(b, b + 2, b + 3);
    }
    for (auto& s : A.sparks) {
        if (s.life <= 0) continue;
        float f = s.life / s.max;
        Col c = s.col; c.a = f;
        starPx(G.ox + s.x, G.oy + s.y, s.size * (0.4f + f), s.size * .25f, c, 4, f * 3.f);
    }
    flushBatch();
}

void drawScrollbar() {
    float mx = std::max(0.f, L.contentH - L.viewH);
    if (mx < 1.f || A.sbAlpha < 0.02f) return;
    G.ty = 0; G.alpha = std::min(1.f, A.sbAlpha);
    float th = std::max(36.f, L.viewH * L.viewH / L.contentH);
    float y = (A.scroll / mx) * (L.viewH - th);
    fillRR(L.W - 7, y + 2, 4, th - 4, 2, rgba(255, 255, 255, .30f));
    G.alpha = 1; flushBatch();
}

float scrollMax() { return std::max(0.f, L.contentH - L.viewH); }
void setPointer(float pxX, float pxY, bool touch) { A.ptrX = pxX; A.ptrY = pxY; A.ptrTouch = touch; A.ptrActive = true; }

void doClick() {
    float vx = A.ptrX / G.sc, vy = A.ptrY / G.sc;
    if (vy >= L.viewH) return;

    float cx = vx, cy = vy + A.scroll;
    A.pcx = cx; A.pcy = cy;
    A.tapTile = -1;

    if (L.focusS.has(cx, cy)) {
        if (!P.generating()) {
            A.shareReq = true;
            if (P.phase != PdfPhase::Ready) {
                A.shareToastMsg = "Preparing PDF...";
                A.shareToastT = 3.0f;
            }
        }
        return;
    }
    if (A.allowRetry && L.focusR.has(cx, cy)) {
        A.pendingAction = CloseAction::Retry;
        return;
    }
    if (L.focusQ.has(cx, cy)) {
        A.pendingAction = CloseAction::BackToHome;
        return;
    }

    if (L.shiftBtn.has(cx, cy)) {
        A.shiftOn = !A.shiftOn;
        A.openKeyR = A.openKeyC = -1;
        refreshKeyLabels();
        return;
    }
    for (const auto& hk : L.keys) {
        if (hk.box.has(cx, cy)) {
            if (hk.spec.shift) {
                A.shiftOn = !A.shiftOn;
                A.openKeyR = A.openKeyC = -1;
                refreshKeyLabels();
                return;
            }
            A.inspKeyR = hk.r;
            A.inspKeyC = hk.c;
            if (A.openKeyR == hk.r && A.openKeyC == hk.c) {
                A.openKeyR = A.openKeyC = -1;
            } else {
                A.openKeyR = hk.r;
                A.openKeyC = hk.c;
            }
            return;
        }
    }
    A.openKeyR = A.openKeyC = -1;
    for (const WordBox& wb : L.words) {
        if (wb.wrong && wb.item.has(cx, cy)) {
            A.flipOn[(size_t)wb.idx] ^= 1;
            return;
        }
    }
    if (A.ptrTouch) {
        for (int i = 6; i < 9; i++) if (L.tile[i].has(cx, cy)) { A.tapTile = i; return; }
    }
}

float uiFactor(float pw, float ph) {
    float disp = 0.f;
    if (A.win) {
        float ds = SDL_GetWindowDisplayScale(A.win);
        if (ds > 0.5f && ds < 8.f) disp = ds;
    }
    float f;
    if (ph > pw * 1.05f) {
        float logicalW = (disp > 0.f) ? (pw / disp) : pw;
        bool isPhone = logicalW < 600.f || pw < 700.f || (ph / std::max(1.f, pw)) >= 1.75f;
        float denom = isPhone ? 420.f : 760.f;
        f = clampf(pw / denom, 0.85f, isPhone ? 3.8f : 2.6f);
    } else {
        const float aspect = pw / std::max(1.f, ph);
        const bool compactLandscape = (ph <= 820.f) || (aspect >= 1.88f && ph <= 1160.f);
        if (pw < 980.f && !compactLandscape) {
            // Embedded compact pane (e.g. inside HUD on small tablets): uses stacked layout & scrolls.
            f = clampf(std::min(pw / 660.f, ph / 540.f), 1.00f, 3.0f);
        } else if (compactLandscape || disp > 1.05f) {
            float target = std::min(pw / 960.f, ph / 590.f);
            if (disp > 1.05f) target = std::max(target, std::min(disp * 0.80f, ph / 540.f));
            f = clampf(std::max(target, std::min(pw / 1280.f, ph / 780.f)), 1.00f, 3.2f);
        } else {
            f = clampf(std::min(pw / 1280.f, ph / 780.f), 0.90f, 2.4f);
        }
    }
    return std::round(f * 20.f) / 20.f;
}

// ============================================================================
//  Share as PDF - renders this exact review page offscreen, page by page
// ============================================================================
std::string findExecutable(const char* name) {
    const char* pathEnv = std::getenv("PATH");
    if (!pathEnv) return "";
    std::string s(pathEnv);
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(':', i);
        std::string dir = s.substr(i, j == std::string::npos ? std::string::npos : j - i);
        if (!dir.empty()) {
            std::string cand = dir + "/" + name;
            if (access(cand.c_str(), X_OK) == 0) return cand;
        }
        if (j == std::string::npos) break;
        i = j + 1;
    }
    return "";
}

void pdfObjNum(std::ofstream& f, std::vector<int64_t>& offs, int num) {
    offs.push_back((int64_t)f.tellp());
    f << num << " 0 obj\n";
}

bool writeReviewPdf(const std::string& path, const std::vector<std::vector<uint8_t>>& pages,
                    int pw, int ph, std::string& err) {
    std::ofstream f(path, std::ios::binary);
    if (!f) { err = "cannot write file"; return false; }
    auto put = [&](const std::string& s) {
        if (!f.fail()) f.write(s.data(), (std::streamsize)s.size());
    };
    put("%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");

    std::vector<int64_t> offs;
    offs.reserve(2 + pages.size() * 3);
    pdfObjNum(f, offs, 1);
    put("<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");

    pdfObjNum(f, offs, 2);
    std::string kids;
    for (size_t i = 0; i < pages.size(); i++) kids += std::to_string(3 + (int)i * 3) + " 0 R ";
    put("<< /Type /Pages /Kids [" + kids + "] /Count " + std::to_string(pages.size()) + " >>\nendobj\n");

    const double pageWpt = 595.276, pageHpt = 841.89;
    for (size_t i = 0; i < pages.size(); i++) {
        int pageNo = 3 + (int)i * 3, contNo = pageNo + 1, imgNo = pageNo + 2;
        char mb[80];
        std::snprintf(mb, sizeof mb, "[0 0 %.3f %.3f]", pageWpt, pageHpt);
        pdfObjNum(f, offs, pageNo);
        put(std::string("<< /Type /Page /Parent 2 0 R /MediaBox ") + mb +
            " /Resources << /XObject << /Im0 " + std::to_string(imgNo) + " 0 R >> >> /Contents " +
            std::to_string(contNo) + " 0 R >>\nendobj\n");

        char cs[160];
        std::snprintf(cs, sizeof cs, "q\n%.3f 0 0 %.3f 0 0 cm\n/Im0 Do\nQ\n", pageWpt, pageHpt);
        std::string content = cs;
        pdfObjNum(f, offs, contNo);
        put("<< /Length " + std::to_string(content.size()) + " >>\nstream\n" + content + "endstream\nendobj\n");

        const std::vector<uint8_t>& z = pages[i];
        pdfObjNum(f, offs, imgNo);
        put("<< /Type /XObject /Subtype /Image /Width " + std::to_string(pw) + " /Height " +
            std::to_string(ph) + " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode /Length " +
            std::to_string(z.size()) + " >>\nstream\n");
        if (!f.fail()) f.write((const char*)z.data(), (std::streamsize)z.size());
        put("\nendstream\nendobj\n");
        if (f.fail()) { err = "write failed"; return false; }
    }

    int64_t xrefPos = (int64_t)f.tellp();
    if (xrefPos < 0) { err = "tellp failed"; return false; }
    int nObj = 2 + (int)pages.size() * 3;
    put("xref\n0 " + std::to_string(nObj + 1) + "\n0000000000 65535 f \n");
    for (int64_t pos : offs) {
        if (pos < 0) { err = "tellp failed"; return false; }
        char line[40];
        std::snprintf(line, sizeof line, "%010lld 00000 n \n", (long long)pos);
        put(line);
    }
    put("trailer\n<< /Size " + std::to_string(nObj + 1) + " /Root 1 0 R >>\nstartxref\n" +
        std::to_string(xrefPos) + "\n%%EOF\n");
    f.flush();
    if (f.fail() || !f.good()) { err = "write failed"; return false; }
    return true;
}

bool compressPageImageSurface(const SDL_Surface* conv, std::vector<uint8_t>& out) {
    if (!conv || !conv->pixels) return false;
    const int pw = conv->w, ph = conv->h;
    const int64_t nPix = (int64_t)pw * (int64_t)ph;
    if (pw <= 0 || ph <= 0 || nPix <= 0 || nPix > (64LL << 20)) return false;
    std::vector<uint8_t> rgb((size_t)nPix * 3);
    const uint8_t* src = static_cast<const uint8_t*>(conv->pixels);
    for (int y = 0; y < ph; ++y) {
        const uint8_t* row = src + (size_t)y * (size_t)conv->pitch;
        uint8_t* dst = rgb.data() + (size_t)y * (size_t)pw * 3;
        for (int x = 0; x < pw; ++x) {
            dst[x * 3 + 0] = row[x * 4 + 0];
            dst[x * 3 + 1] = row[x * 4 + 1];
            dst[x * 3 + 2] = row[x * 4 + 2];
        }
    }
    uLongf bound = compressBound((uLong)rgb.size());
    out.resize(bound);
    if (compress2(out.data(), &bound, rgb.data(), (uLong)rgb.size(), Z_BEST_SPEED) != Z_OK) return false;
    out.resize(bound);
    return true;
}

bool launchShareSheet(const std::string& path) {
    if (const char* no = std::getenv("TYMA_NO_SHARE"); no && no[0] == '1') return false;
    std::string exe;
    const char* argv[8] = {};
    int argc = 0;
    if (!(exe = findExecutable("termux-open")).empty()) {
        argv[argc++] = exe.c_str();
        argv[argc++] = "--send";
        argv[argc++] = "--chooser";
        argv[argc++] = "--content-type";
        argv[argc++] = "application/pdf";
        argv[argc++] = path.c_str();
    } else if (!(exe = findExecutable("termux-share")).empty()) {
        argv[argc++] = exe.c_str();
        argv[argc++] = "-a";
        argv[argc++] = "send";
        argv[argc++] = "-c";
        argv[argc++] = "application/pdf";
        argv[argc++] = "-t";
        argv[argc++] = "Typing Session Review";
        argv[argc++] = path.c_str();
    } else if (!(exe = findExecutable("xdg-open")).empty()) {
        argv[argc++] = exe.c_str();
        argv[argc++] = path.c_str();
    } else {
        return false;
    }
    if (argc >= 8) return false;
    argv[argc] = nullptr;

    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        pid_t grand = fork();
        if (grand == 0) {
            setsid();
            int devNull = open("/dev/null", O_RDWR);
            if (devNull >= 0) {
                dup2(devNull, STDIN_FILENO);
                dup2(devNull, STDOUT_FILENO);
                dup2(devNull, STDERR_FILENO);
                if (devNull > 2) ::close(devNull);
            }
            execvp(argv[0], const_cast<char* const*>(argv));
            _exit(127);
        }
        _exit(grand < 0 ? 1 : 0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void resetPdfJob() {
    if (P.tex) { SDL_DestroyTexture(P.tex); P.tex = nullptr; }
    P = PdfJob();
    gExporting = false;
    gExportPageH = 0.f;
}

void failPdfJob(const std::string& err) {
    SDL_Log("Review PDF: %s", err.c_str());
    P.err = err;
    P.phase = PdfPhase::Failed;
    P.progress = 0.f;
    if (P.tex) { SDL_DestroyTexture(P.tex); P.tex = nullptr; }
    P.pages.clear();
    A.shareToastMsg = "PDF export failed";
    A.shareToastT = 3.0f;
}

void startPdfJob() {
    if (P.generating() || !G.ren) return;
    resetPdfJob();
    int maxTex = 4096;
    if (SDL_PropertiesID props = SDL_GetRendererProperties(G.ren)) {
        Sint64 mt = SDL_GetNumberProperty(props, SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER, 4096);
        if (mt > 0) maxTex = (int)std::min<Sint64>(mt, 16384);
    }
    int maxWLimit = std::min(1654, maxTex);
    float layoutW = std::max(240.f, L.W);
    float kMax = std::min(3.2f, std::min((float)maxWLimit / layoutW, ((float)maxTex * 210.f / 297.f) / layoutW));
    float k = std::min(kMax, std::max(0.25f, 1240.f / layoutW));
    int pw = std::min(maxWLimit, (int)std::lround(layoutW * k));
    int ph = std::min(maxTex, (int)std::lround((double)pw * 297.0 / 210.0));
    if (pw < 64 || ph < 64 || L.contentH <= 1.f) { failPdfJob("nothing to render"); return; }
    float pageHdp = (float)ph / k;
    int nPages = std::max(1, (int)std::ceil((L.contentH - 0.01f) / pageHdp));

    P.phase = PdfPhase::Generating;
    P.pw = pw; P.ph = ph; P.k = k; P.pageHdp = pageHdp;
    P.nPages = nPages; P.nextPage = 0; P.progress = 0.f;
    P.skipFrame = true; P.shareLaunched = false;
    P.pages.clear();
    P.pages.reserve((size_t)nPages);

    App savedA = A;
    Gfx savedG = G;
    P.exportL = L;
    SDL_GetRenderDrawBlendMode(G.ren, &P.savedBlend);
    flushTextCaches(true);
    SDL_Texture* tex = SDL_CreateTexture(G.ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, pw, ph);
    if (!tex) { failPdfJob(std::string("render target failed: ") + SDL_GetError()); return; }
    P.tex = tex;

    App ex = savedA;
    ex.time = 3.4f;
    ex.scroll = ex.scrollTarget = 0.f;
    ex.ptrActive = false;
    ex.conf.clear(); ex.sparks.clear();
    ex.tipA = 0.f; ex.popA = 0.f; ex.popId = -1;
    ex.shiftOn = false; ex.shiftAnim = 0.f; ex.shiftHov = 0.f;
    ex.openKeyR = ex.openKeyC = -1;
    ex.shareHov = ex.quitHov = 0.f;
    ex.shareReq = false;
    ex.dial = Spring(); ex.ring = Spring();
    float scaleMax = std::max(40.f, std::ceil((std::max(S.peakWpm, S.netWpm) + 10.f) / 20.f) * 20.f);
    ex.dial.x = clampf(S.netWpm / scaleMax, 0.f, 1.f);
    ex.ring.x = clampf(S.accuracy / 100.f, 0.f, 1.f);
    for (int i = 0; i < 9; i++) { ex.hover[i] = 0.f; ex.tilt[i][0] = ex.tilt[i][1] = 0.f; ex.tileHov[i] = 0.f; }
    for (int r = 0; r < KeymapHeatmap::NUM_ROWS; r++)
        for (int c = 0; c < 20; c++) ex.keyHov[r][c] = 0.f;
    std::fill(ex.wordHov.begin(), ex.wordHov.end(), 0.f);
    std::fill(ex.flipT.begin(), ex.flipT.end(), 0.f);
    std::fill(ex.flipOn.begin(), ex.flipOn.end(), (uint8_t)0);
    P.exportA = ex;

    Gfx eg = savedG;
    eg.sc = k; eg.density = 1.f;
    eg.tx = 0.f; eg.ty = 0.f; eg.baseTy = 0.f; eg.ox = 0.f; eg.oy = 0.f;
    eg.alpha = 1.f; eg.snapText = true; eg.tilt = Tilt{};
    eg.pxW = pw; eg.pxH = ph;
    P.exportG = eg;

    A.shareToastMsg = "Preparing PDF...";
    A.shareToastT = 3.0f;
}

bool renderNextPdfPage() {
    if (P.phase != PdfPhase::Generating || P.nextPage >= P.nPages) return true;
    if (!P.tex || !G.ren) { failPdfJob("render target missing"); return false; }

    App uiA = A;
    Gfx uiG = G;
    Layout uiL = L;
    SDL_Rect uiClip = gViewportClip;
    bool uiHasClip = gHasViewportClip;
    SDL_BlendMode uiBlend = SDL_BLENDMODE_BLEND;
    SDL_GetRenderDrawBlendMode(G.ren, &uiBlend);
    SDL_Texture* prevTarget = SDL_GetRenderTarget(G.ren);

    A = P.exportA;
    G = P.exportG;
    L = P.exportL;
    gExporting = true;
    gExportPageH = P.pageHdp;
    gHasViewportClip = false;

    SDL_SetRenderTarget(G.ren, P.tex);
    SDL_SetRenderDrawBlendMode(G.ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderClipRect(G.ren, nullptr);

    int p = P.nextPage;
    float pageTop = (float)p * P.pageHdp;
    G.baseTy = -pageTop; G.ty = -pageTop;
    SDL_SetRenderDrawColor(G.ren, (kBgHex >> 16) & 255, (kBgHex >> 8) & 255, kBgHex & 255, 255);
    SDL_RenderClear(G.ren);
    SDL_SetRenderClipRect(G.ren, nullptr);

    drawHeader();
    drawHero();
    drawAcc();
    {
        float cp = cntP();
        int deltaRaw = (int)std::lround(S.rawWpm - S.netWpm);
        drawPairCard(3, "RAW SPEED",
                     std::to_string((int)std::lround(S.rawWpm * cp)), rgb(0xE0C3FC),
                     "Unpenalized ", (deltaRaw >= 0 ? "+" : "") + std::to_string(deltaRaw) + " wpm",
                     C_VIOLET, rgba(157, 78, 221, .40f), 0, S.tlRaw);
        const char* cvLbl = S.consistency >= 85.f ? "Low variance" : (S.consistency >= 65.f ? "Moderate flow" : "Variable pace");
        drawPairCard(4, "CONSISTENCY",
                     std::to_string((int)std::lround(S.consistency * cp)) + "%", rgb(0xFFE08A),
                     cvLbl, "", C_AMBER, rgba(255, 183, 3, .38f), 1, S.tlNet);
    }
    drawChart();
    drawBreakdown();
    drawTele();
    drawPara();
    flushLayer();

    bool ok = true;
    std::string err;
    std::vector<uint8_t> comp;
    SDL_Surface* sf = SDL_RenderReadPixels(G.ren, nullptr);
    if (!sf) {
        err = std::string("read pixels failed: ") + SDL_GetError();
        ok = false;
    } else {
        SDL_Surface* conv = SDL_ConvertSurface(sf, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(sf);
        if (!conv || conv->w != P.pw || conv->h != P.ph) {
            if (conv) SDL_DestroySurface(conv);
            err = "unexpected page surface";
            ok = false;
        } else {
            bool compOk = compressPageImageSurface(conv, comp);
            SDL_DestroySurface(conv);
            if (!compOk) {
                err = "image compression failed";
                ok = false;
            }
        }
    }
    if (ok) P.pages.push_back(std::move(comp));

    SDL_SetRenderTarget(G.ren, prevTarget);
    SDL_SetRenderClipRect(G.ren, nullptr);
    A = uiA; G = uiG; L = uiL;
    gExporting = false; gExportPageH = 0.f;
    gViewportClip = uiClip; gHasViewportClip = uiHasClip;
    SDL_SetRenderDrawBlendMode(G.ren, uiBlend);
    flushTextCaches(true);

    if (!ok) { failPdfJob(err); return false; }
    P.nextPage++;
    return true;
}

void finishPdfJob() {
    if (P.phase != PdfPhase::Writing) return;
    std::string err;
    std::string home = std::getenv("HOME") ? std::getenv("HOME") : ".";
    std::string dir = home + "/TypingMaestro";
    SDL_CreateDirectory(dir.c_str());
    char stamp[64];
    std::time_t now = std::time(nullptr);
    std::tm lt{};
#if defined(_WIN32)
    if (localtime_s(&lt, &now) != 0) lt = std::tm{};
#else
    if (localtime_r(&now, &lt) == nullptr) lt = std::tm{};
#endif
    std::strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &lt);
    int wpm = (int)std::lround(S.netWpm);
    std::string path = dir + "/typing_review_" + std::to_string(wpm) + "wpm_" + stamp + ".pdf";

    if (!writeReviewPdf(path, P.pages, P.pw, P.ph, err)) { failPdfJob(err); return; }
    SDL_Log("Review PDF written: %s (%zu pages)", path.c_str(), P.pages.size());
    P.path = path;
    if (P.tex) { SDL_DestroyTexture(P.tex); P.tex = nullptr; }
    P.pages.clear();
    P.progress = 1.f;
    P.phase = PdfPhase::Ready;
    bool shared = false;
    if (!P.shareLaunched) {
        P.shareLaunched = true;
        shared = launchShareSheet(path);
    }
    A.shareToastMsg = shared ? "PDF ready - opening share..." : "PDF saved to TypingMaestro";
    A.shareToastT = 3.2f;
}

}  // namespace

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh,
          const TypingBackend::SessionResult& result,
          bool allowRetry, bool embedded, int oxPx, int oyPx) {
    resetPdfJob();
    A = App();
    A.win = win;
    A.embedded = embedded;
    G.ren = ren;
    G.ox = embedded ? (float)oxPx : 0.f;
    G.oy = embedded ? (float)oyPx : 0.f;
    G.pxW = std::max(64, fw);
    G.pxH = std::max(64, fh);
    A.allowRetry = allowRetry;
    A.pendingAction = CloseAction::None;

    S = result;
    if (S.tlNet.empty()) {
        S.tlLabels = {"0s", "5s"};
        S.tlNet = {S.netWpm, S.netWpm};
        S.tlRaw = {S.rawWpm, S.rawWpm};
        S.tlErr = {0, S.keysError};
        S.tlWords.resize(2);
    } else {
        const size_t n = S.tlNet.size();
        S.tlLabels.resize(n);
        S.tlRaw.resize(n, 0.f);
        S.tlErr.resize(n, 0);
        S.tlWords.resize(n);
    }

    A.flipT.assign(S.paragraph.size(), 0.f);
    A.flipOn.assign(S.paragraph.size(), 0);
    A.wordHov.assign(S.paragraph.size(), 0.f);
    A.shiftOn = false;
    A.layoutDirty = true;
    A.open = true;
    if (const char* test = std::getenv("TYMA_REVIEW_PDF_TEST"); test && test[0] == '1') {
        A.shareReq = true;
        A.shareToastMsg = "Preparing PDF...";
        A.shareToastT = 3.0f;
    }

    G.density = 1.f;
    G.sc = uiFactor((float)G.pxW, (float)G.pxH);
    doLayout(G.pxW / G.sc, G.pxH / G.sc);
    A.layoutDirty = false;
    spawnConfetti();
}

void close() {
    if (!A.open) return;
    resetPdfJob();
    flushTextCaches(true);
    A.open = false;
}

bool isOpen() { return A.open; }

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    if (!A.open) return;
    G.pxW = std::max(64, fw);
    G.pxH = std::max(64, fh);

    if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_MOTION || e.type == SDL_EVENT_FINGER_UP) {
        A.seenFinger = true;
    }
    if (A.seenFinger &&
        ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
         ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID))) {
        return;
    }

    switch (e.type) {
    case SDL_EVENT_QUIT:
        A.pendingAction = CloseAction::BackToHome;
        break;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e.key.key;
        float page = L.viewH * 0.85f;
        if (k == SDLK_ESCAPE || k == SDLK_AC_BACK) {
            A.pendingAction = CloseAction::BackToHome;
        } else if (k == SDLK_R && !e.key.repeat) {
            resetAnimations();
        } else if (k == SDLK_LSHIFT || k == SDLK_RSHIFT) {
            if (!e.key.repeat) { A.shiftOn = !A.shiftOn; refreshKeyLabels(); }
        } else if (k == SDLK_DOWN) A.scrollTarget += 70;
        else if (k == SDLK_UP) A.scrollTarget -= 70;
        else if (k == SDLK_PAGEDOWN || k == SDLK_SPACE) A.scrollTarget += page;
        else if (k == SDLK_PAGEUP) A.scrollTarget -= page;
        else if (k == SDLK_HOME) A.scrollTarget = 0;
        else if (k == SDLK_END) A.scrollTarget = scrollMax();
        A.sbAlpha = 1;
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        setPointer(lx, ly, false);
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT) {
            setPointer(lx, ly, false);
            A.down = true; A.dragging = false; A.flingV = 0; A.dragV = 0;
            A.downX = lx; A.downY = ly; A.lastY = ly; A.lastTs = e.button.timestamp;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT && A.down) {
            A.down = false;
            setPointer(lx, ly, false);
            if (std::hypot(lx - A.downX, ly - A.downY) < 10.f * G.density) doClick();
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        float dy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f);
        A.scrollTarget -= dy * 84.f; A.flingV = 0; A.sbAlpha = 1;
        break;
    }
    case SDL_EVENT_FINGER_DOWN:
        if (A.fingerDown) break;
        A.fingerDown = true; A.fingerId = e.tfinger.fingerID;
        A.down = true; A.dragging = false; A.flingV = 0; A.dragV = 0;
        A.downX = lx; A.downY = ly; A.lastY = ly; A.lastTs = e.tfinger.timestamp;
        A.ptrActive = false;
        break;
    case SDL_EVENT_FINGER_MOTION:
        if (!A.fingerDown || e.tfinger.fingerID != A.fingerId || !A.down) break;
        // Touch slop scaled with the panel: a finger tap easily wobbles >10 physical px,
        // which used to mark it as a scroll drag and suppress the button click.
        if (!A.dragging && std::hypot(lx - A.downX, ly - A.downY) > 22.f * G.sc * G.density) A.dragging = true;
        if (A.dragging) {
            float dyDp = (ly - A.lastY) / std::max(0.5f, G.sc);
            double dts = (e.tfinger.timestamp > A.lastTs) ? std::max(1e-3, (double)(e.tfinger.timestamp - A.lastTs) * 1e-9) : 1e-3;
            A.scrollTarget = clampf(A.scrollTarget - dyDp, 0.f, scrollMax());
            A.scroll = A.scrollTarget;
            A.dragV = lerpf(A.dragV, (float)(-dyDp / dts), 0.4f);
            A.sbAlpha = 1; A.ptrActive = false;
        }
        A.lastY = ly; A.lastTs = e.tfinger.timestamp;
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        if (!A.fingerDown || e.tfinger.fingerID != A.fingerId) break;
        A.fingerDown = false;
        if (!A.down) { A.ptrActive = false; break; }
        A.down = false;
        if (!A.dragging && e.type == SDL_EVENT_FINGER_UP) {
            setPointer(lx, ly, true);
            doClick();
        } else if (A.dragging && e.type == SDL_EVENT_FINGER_UP) {
            A.flingV = clampf(A.dragV, -5000.f, 5000.f);
        }
        A.dragging = false;
        A.ptrActive = false;
        break;
    default: break;
    }
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh) {
    if (!A.open || !ren) return false;
    if (gBoundRen != ren) {
        flushTextCaches(true);
        gBoundRen = ren;
    }
    G.ren = ren;
    gFrame++;
    dt = std::clamp(dt, 0.0005f, 0.05f);

    int pw = std::max(64, fw), ph = std::max(64, fh);
    float newSc = uiFactor((float)pw, (float)ph);
    if (pw != G.pxW || ph != G.pxH || std::fabs(newSc - G.sc) > 1e-4f) {
        bool scChanged = std::fabs(newSc - G.sc) > 1e-4f;
        G.pxW = pw; G.pxH = ph; G.sc = newSc; G.density = 1.f;
        if (scChanged) flushTextCaches(true);
        A.layoutDirty = true;
    }
    if (A.layoutDirty) { doLayout(pw / G.sc, ph / G.sc); A.layoutDirty = false; }

    if (A.shareReq) {
        A.shareReq = false;
        if (P.phase == PdfPhase::Ready && !P.path.empty()) {
            bool shared = launchShareSheet(P.path);
            A.shareToastMsg = shared ? "Opening PDF..." : "PDF saved to TypingMaestro";
            A.shareToastT = 3.0f;
        } else if (!P.generating()) {
            startPdfJob();
        }
    }
    if (P.phase == PdfPhase::Generating) {
        if (!P.skipFrame) {
            if (renderNextPdfPage() && P.phase == PdfPhase::Generating) {
                if (P.nextPage >= P.nPages) {
                    P.phase = PdfPhase::Writing;
                    P.progress = 0.9f;
                } else {
                    P.progress = 0.9f * (float)P.nextPage / (float)std::max(1, P.nPages);
                }
            }
        } else {
            P.skipFrame = false;
        }
    } else if (P.phase == PdfPhase::Writing) {
        finishPdfJob();
    }
    if (P.phase == PdfPhase::Generating || P.phase == PdfPhase::Writing) {
        int pct = (int)std::lround(clampf(P.progress, 0.f, 1.f) * 100.f);
        const char* stage = P.phase == PdfPhase::Generating ? "Generating PDF... " : "Writing PDF... ";
        A.shareToastMsg = std::string(stage) + std::to_string(pct) + "%";
        A.shareToastT = 3.0f;
    }

    A.time += dt;
    A.rankAng = std::fmod(A.rankAng + dt * TAU_F / 4.f, TAU_F);
    A.heroAng = std::fmod(A.heroAng + dt * TAU_F / 6.f, TAU_F);
    float scaleMax = std::max(40.f, std::ceil((std::max(S.peakWpm, S.netWpm) + 10.f) / 20.f) * 20.f);
    A.dial.step(A.time > 0.25f ? S.netWpm / scaleMax : 0.f, 120.f, 0.9f, dt);
    A.ring.step(A.time > 0.35f ? S.accuracy / 100.f : 0.f, 100.f, 0.95f, dt);
    if (!A.burst && A.time > 0.8f) {
        spawnBurst(L.rank.cx() * G.sc, (L.rank.cy() - A.scroll) * G.sc);
        A.burst = true;
    }

    if (!A.down && std::fabs(A.flingV) > 20.f) {
        A.scrollTarget = clampf(A.scrollTarget + A.flingV * dt, 0.f, scrollMax());
        A.scroll = A.scrollTarget; A.flingV *= std::exp(-3.5f * dt); A.sbAlpha = 1;
    }
    A.scrollTarget = clampf(A.scrollTarget, 0.f, scrollMax());
    float prevS = A.scroll;
    A.scroll = damp(A.scroll, A.scrollTarget, 16.f, dt);
    if (std::fabs(A.scrollTarget - A.scroll) < 0.05f) A.scroll = A.scrollTarget;
    A.scroll = clampf(A.scroll, 0.f, scrollMax());
    if (std::fabs(A.scroll - prevS) > 0.01f) A.sbAlpha = 1;
    A.sbAlpha = std::max(0.f, A.sbAlpha - dt * 0.7f);
    G.baseTy = -std::round(A.scroll * G.sc) / G.sc; G.ty = G.baseTy;
    A.pcx = A.ptrX / G.sc; A.pcy = A.ptrY / G.sc - G.baseTy;

    bool mouseHover = A.ptrActive && !A.ptrTouch;
    float ptrViewY = A.ptrY / G.sc;
    bool inScrollView = (ptrViewY < L.viewH);

    for (int i = 0; i < 9; i++) {
        bool in = A.ptrActive && inScrollView && L.card[i].has(A.pcx, A.pcy);
        A.hover[i] = damp(A.hover[i], in ? 1.f : 0.f, 10.f, dt);
        float rx = 0, ry = 0;
        if (in && mouseHover && kTiltAmp[i] > 0) {
            const R& r = L.card[i];
            ry = ((A.pcx - r.x) / std::max(1.f, r.w) - .5f) * 2.f * kTiltAmp[i];
            rx = -((A.pcy - r.y) / std::max(1.f, r.h) - .5f) * 2.f * kTiltAmp[i];
        }
        A.tilt[i][0] = damp(A.tilt[i][0], rx, 9.f, dt);
        A.tilt[i][1] = damp(A.tilt[i][1], ry, 9.f, dt);
    }
    for (int i = 0; i < 9; i++) {
        bool in = i >= 6 && inScrollView && (A.tapTile == i || (mouseHover && L.tile[i].has(A.pcx, A.pcy)));
        A.tileHov[i] = damp(A.tileHov[i], in ? 1.f : 0.f, 14.f, dt);
    }
    for (int r = 0; r < KeymapHeatmap::NUM_ROWS; r++)
        for (int c = 0; c < 20; c++)
            A.keyHov[r][c] = damp(A.keyHov[r][c], 0.f, 16.f, dt);

    int hovKR = -1, hovKC = -1;
    if (mouseHover && inScrollView) {
        for (const auto& hk : L.keys) {
            if (hk.box.has(A.pcx, A.pcy)) {
                hovKR = hk.r; hovKC = hk.c;
                A.inspKeyR = hk.r; A.inspKeyC = hk.c;
                if (hk.r < KeymapHeatmap::NUM_ROWS && hk.c < 20) A.keyHov[hk.r][hk.c] = 1.f;
                break;
            }
        }
    }
    A.shiftAnim = damp(A.shiftAnim, A.shiftOn ? 1.f : 0.f, 20.f, dt);
    A.shiftHov = damp(A.shiftHov, (mouseHover && inScrollView && L.shiftBtn.has(A.pcx, A.pcy)) ? 1.f : 0.f, 16.f, dt);
    A.shareHov = damp(A.shareHov, (mouseHover && inScrollView && L.focusS.has(A.pcx, A.pcy)) ? 1.f : 0.f, 16.f, dt);
    A.retryHov = damp(A.retryHov, (mouseHover && inScrollView && A.allowRetry && L.focusR.has(A.pcx, A.pcy)) ? 1.f : 0.f, 16.f, dt);
    A.quitHov  = damp(A.quitHov,  (mouseHover && inScrollView && L.focusQ.has(A.pcx, A.pcy)) ? 1.f : 0.f, 16.f, dt);
    A.shareToastT = std::max(0.f, A.shareToastT - dt);

    // Inspector metrics animation
    {
        int sh = A.shiftOn ? 1 : 0;
        const auto& ks = S.keyGrid[sh].at(A.inspKeyR, A.inspKeyC);
        A.iAcc = damp(A.iAcc, (float)ks.acc(), 18.f, dt);
        A.iWpm = damp(A.iWpm, (float)ks.wpm(), 18.f, dt);
        A.iErr = damp(A.iErr, (float)ks.errPct(), 18.f, dt);
    }

    for (const WordBox& wb : L.words) {
        bool in = wb.wrong && mouseHover && inScrollView && wb.item.has(A.pcx, A.pcy);
        A.wordHov[(size_t)wb.idx] = damp(A.wordHov[(size_t)wb.idx], in ? 1.f : 0.f, 16.f, dt);
    }
    for (size_t i = 0; i < A.flipT.size(); i++)
        A.flipT[i] = clampf(A.flipT[i] + (A.flipOn[i] ? 1.f : -1.f) * dt / 0.40f, 0.f, 1.f);

    int ci = inScrollView ? chartHoverIdx() : -1;
    int wantPop = -1;
    if (A.openKeyR >= 0 && A.openKeyC >= 0) wantPop = 100 + A.openKeyR * 32 + A.openKeyC;
    else if (hovKR >= 0 && hovKC >= 0) wantPop = 100 + hovKR * 32 + hovKC;
    else for (int i = 6; i < 9; i++) if (A.tapTile == i || (mouseHover && inScrollView && L.tile[i].has(A.pcx, A.pcy))) wantPop = i;

    if (ci >= 0 && wantPop < 0) {
        if (A.tipA < 0.05f) A.tipIdx = (float)ci; else A.tipIdx = damp(A.tipIdx, (float)ci, 22.f, dt);
        A.tipA = damp(A.tipA, 1.f, 18.f, dt);
    } else A.tipA = damp(A.tipA, 0.f, 18.f, dt);
    if (wantPop >= 0) {
        if (wantPop != A.popId) { A.popId = wantPop; A.popA = 0.f; }
        A.popA = damp(A.popA, 1.f, 20.f, dt);
    } else A.popA = damp(A.popA, 0.f, 20.f, dt);

    for (auto& p : A.conf) {
        p.vy += 18.f * G.density * dt;
        p.x += (p.vx + std::sin(p.flut) * 22.f * G.density) * dt; p.y += p.vy * dt; p.rot += p.vr * dt;
        p.flut += p.fv * dt;
        if (p.y > G.pxH * .7f) p.alpha -= dt * 1.1f;
    }
    A.conf.erase(std::remove_if(A.conf.begin(), A.conf.end(), [](const Conf& c) { return c.alpha <= 0; }), A.conf.end());
    for (auto& s : A.sparks) { s.vx *= std::exp(-2.8f * dt); s.vy *= std::exp(-2.8f * dt); s.x += s.vx * dt; s.y += s.vy * dt; s.life -= dt; }
    A.sparks.erase(std::remove_if(A.sparks.begin(), A.sparks.end(), [](const Spark& s) { return s.life <= 0.f; }), A.sparks.end());

    // Render cleanly with clip separating scrollable dashboard and fixed bottom footer buttons
    SDL_Texture* prevTarget = SDL_GetRenderTarget(G.ren);
    if (prevTarget) SDL_SetRenderTarget(G.ren, prevTarget);
    SDL_SetRenderDrawBlendMode(G.ren, SDL_BLENDMODE_BLEND);
    SDL_Rect panelClip{(int)std::floor(G.ox), (int)std::floor(G.oy), pw, ph};
    SDL_SetRenderClipRect(G.ren, A.embedded ? &panelClip : nullptr);
    drawBackground();

    gViewportClip = SDL_Rect{(int)std::floor(G.ox), (int)std::floor(G.oy), pw, (int)std::floor(L.viewH * G.sc)};
    gHasViewportClip = true;
    if (!A.embedded) SDL_SetRenderClipRect(G.ren, &gViewportClip);

    drawHeader();
    drawHero();
    drawAcc();
    {
        float cp = cntP();
        int deltaRaw = (int)std::lround(S.rawWpm - S.netWpm);
        drawPairCard(3, "RAW SPEED",
                     std::to_string((int)std::lround(S.rawWpm * cp)), rgb(0xE0C3FC),
                     "Unpenalized ", (deltaRaw >= 0 ? "+" : "") + std::to_string(deltaRaw) + " wpm",
                     C_VIOLET, rgba(157, 78, 221, .40f), 0, S.tlRaw);
        const char* cvLbl = S.consistency >= 85.f ? "Low variance" : (S.consistency >= 65.f ? "Moderate flow" : "Variable pace");
        drawPairCard(4, "CONSISTENCY",
                     std::to_string((int)std::lround(S.consistency * cp)) + "%", rgb(0xFFE08A),
                     cvLbl, "", C_AMBER, rgba(255, 183, 3, .38f), 1, S.tlNet);
    }
    drawChart();
    drawBreakdown();
    drawTele();
    drawPara();
    drawOverlays();
    drawScrollbar();

    gHasViewportClip = false;
    SDL_SetRenderClipRect(G.ren, A.embedded ? &panelClip : nullptr);
    flushLayer();
    SDL_SetRenderClipRect(G.ren, nullptr);
    if (gFrame % 60 == 0) {
        flushTextCaches(false);
    }

    if (A.pendingAction != CloseAction::None) {
        return false;
    }
    return true;
}

void resetAssets() {
    resetPdfJob();
    flushTextCaches(true);
    A.layoutDirty = true;
}

CloseAction consumeCloseAction() {
    CloseAction out = A.pendingAction;
    A.pendingAction = CloseAction::None;
    return out;
}

const TypingBackend::SessionResult& session() { return S; }

}  // namespace Embed
}  // namespace ReviewPage
