#include "exam_config.hpp"
#include "app_prefs.hpp"
#include "ar_typing_bank.hpp"
#include "exam_logos.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"
#include "typing_test_setup.hpp"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ExamConfig {
namespace {

constexpr float PI_F = 3.14159265358979f;

SDL_Window*   g_win = nullptr;
SDL_Renderer* g_ren = nullptr;
bool  g_open        = false;
float g_W           = 430.f;
float g_H           = 660.f;
float g_dens        = 1.f;
float g_dt          = 0.016f;
float g_alpha       = 1.f;
std::string g_playerName = "User";

// -----------------------------------------------------------------------------
// Colors
// -----------------------------------------------------------------------------
SDL_Color rgba(int r, int g, int b, float a = 1.f) {
    return SDL_Color{(Uint8)r, (Uint8)g, (Uint8)b, (Uint8)std::lround(std::clamp(a, 0.f, 1.f) * 255.f)};
}
SDL_Color hex(const std::string& s) {
    unsigned v = 0;
    std::sscanf(s.c_str() + (s[0] == '#' ? 1 : 0), "%x", &v);
    return SDL_Color{(Uint8)((v >> 16) & 255), (Uint8)((v >> 8) & 255), (Uint8)(v & 255), 255};
}
SDL_Color withA(SDL_Color c, float f) {
    c.a = (Uint8)std::lround(c.a * std::clamp(f, 0.f, 1.f));
    return c;
}
SDL_Color lerpColor(SDL_Color a, SDL_Color b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    auto l = [&](Uint8 x, Uint8 y) { return (Uint8)std::lround(x + (y - x) * t); };
    return SDL_Color{l(a.r, b.r), l(a.g, b.g), l(a.b, b.b), l(a.a, b.a)};
}
SDL_FColor fc(SDL_Color c) {
    return SDL_FColor{c.r / 255.f, c.g / 255.f, c.b / 255.f, (c.a / 255.f) * g_alpha};
}

const SDL_Color WHITE = {255, 255, 255, 255};
const SDL_Color BLACK = {0, 0, 0, 255};
const SDL_Color INK   = {15, 41, 66, 255};    // #0F2942
const SDL_Color INK2  = {45, 65, 86, 255};    // #2D4156 crisp secondary label slate
const SDL_Color MUTED = {62, 82, 102, 255};   // #3E5266 crisp uppercase captions
const SDL_Color VALC  = {15, 31, 48, 255};    // #0F1F30 crisp description value
const SDL_Color BTN1  = {20, 94, 150, 255};   // #145E96
const SDL_Color BTN2  = {12, 58, 96, 255};    // #0C3A60

using ColorFn = std::function<SDL_Color(float, float)>;
ColorFn solid(SDL_Color c) { return [c](float, float) { return c; }; }
ColorFn vgrad(SDL_Color a, SDL_Color b, float y0, float y1) {
    return [=](float, float y) { return lerpColor(a, b, (y - y0) / std::max(0.001f, y1 - y0)); };
}
ColorFn hgrad(SDL_Color a, SDL_Color b, float x0, float x1) {
    return [=](float x, float) { return lerpColor(a, b, (x - x0) / std::max(0.001f, x1 - x0)); };
}

// -----------------------------------------------------------------------------
// Anti-aliased Geometry Primitives (strict card-rendering-rules compliance)
// -----------------------------------------------------------------------------
struct R4 {
    float tl, tr, br, bl;
    R4(float r = 0) : tl(r), tr(r), br(r), bl(r) {}
    R4(float a, float b, float c, float d) : tl(a), tr(b), br(c), bl(d) {}
};
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
float fringeW() { return 1.0f / std::max(0.75f, g_dens); }

void perimInto(float x, float y, float w, float h, R4 r, std::vector<SDL_FPoint>& p) {
    float m = std::max(0.f, std::min(w, h) * 0.5f);
    r.tl = clampf(r.tl, 0.f, m);
    r.tr = clampf(r.tr, 0.f, m);
    r.br = clampf(r.br, 0.f, m);
    r.bl = clampf(r.bl, 0.f, m);
    const int SEG = 10;
    p.clear();
    p.reserve(4 * (SEG + 1));
    auto arc = [&](float cx, float cy, float rad, float a0) {
        for (int i = 0; i <= SEG; i++) {
            float a = (a0 + 90.f * i / SEG) * PI_F / 180.f;
            p.push_back({cx + rad * std::cos(a), cy + rad * std::sin(a)});
        }
    };
    arc(x + r.tl,     y + r.tl,     r.tl, 180.f);
    arc(x + w - r.tr, y + r.tr,     r.tr, 270.f);
    arc(x + w - r.br, y + h - r.br, r.br, 0.f);
    arc(x + r.bl,     y + h - r.bl, r.bl, 90.f);
}

float polyArea(const std::vector<SDL_FPoint>& p) {
    double a = 0;
    for (size_t i = 0; i < p.size(); i++) {
        size_t j = (i + 1) % p.size();
        a += (double)p[i].x * p[j].y - (double)p[j].x * p[i].y;
    }
    return (float)(a * 0.5);
}

void offsetPolyInto(const std::vector<SDL_FPoint>& p, float d, std::vector<SDL_FPoint>& o) {
    int n = (int)p.size();
    float sgn = polyArea(p) >= 0 ? 1.f : -1.f;
    o.resize(n);
    auto dist = [&](int a, int b) { return std::hypot(p[a].x - p[b].x, p[a].y - p[b].y); };
    for (int i = 0; i < n; i++) {
        int a = i, b = i;
        for (int k = 1; k < n; k++) { int t = (i - k + n) % n; if (dist(t, i) > 1e-4f) { a = t; break; } }
        for (int k = 1; k < n; k++) { int t = (i + k) % n; if (dist(t, i) > 1e-4f) { b = t; break; } }
        float d1x = p[i].x - p[a].x, d1y = p[i].y - p[a].y, d2x = p[b].x - p[i].x, d2y = p[b].y - p[i].y;
        float l1 = std::hypot(d1x, d1y), l2 = std::hypot(d2x, d2y), nx = 0, ny = 0;
        if (l1 > 0) { nx += d1y / l1; ny += -d1x / l1; }
        if (l2 > 0) { nx += d2y / l2; ny += -d2x / l2; }
        float l = std::hypot(nx, ny);
        if (l > 1e-6f) { nx /= l; ny /= l; }
        o[i] = {p[i].x + sgn * nx * d, p[i].y + sgn * ny * d};
    }
}

void emit(std::vector<SDL_Vertex>& v, std::vector<int>& idx) {
    if (!g_ren || v.empty() || idx.empty()) return;
    SDL_RenderGeometry(g_ren, nullptr, v.data(), (int)v.size(), idx.data(), (int)idx.size());
}

void fillPolyFn(const std::vector<SDL_FPoint>& p, const ColorFn& cf, bool aa = true) {
    int n = (int)p.size();
    if (n < 3) return;
    SDL_FPoint cen{0, 0};
    for (auto& q : p) { cen.x += q.x; cen.y += q.y; }
    cen.x /= n; cen.y /= n;
    static std::vector<SDL_Vertex> v;
    static std::vector<int> idx;
    static std::vector<SDL_FPoint> o;
    v.clear(); idx.clear();
    v.push_back({cen, fc(cf(cen.x, cen.y)), {0, 0}});
    for (auto& q : p) v.push_back({q, fc(cf(q.x, q.y)), {0, 0}});
    for (int i = 0; i < n; i++) { idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + (i + 1) % n); }
    if (aa) {
        offsetPolyInto(p, fringeW(), o);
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
void fillPoly(const std::vector<SDL_FPoint>& p, SDL_Color c) {
    if (c.a == 0) return;
    fillPolyFn(p, solid(c));
}
void fillRRect(float x, float y, float w, float h, R4 r, SDL_Color c) {
    if (c.a == 0 || w <= 0.f || h <= 0.f) return;
    static std::vector<SDL_FPoint> p;
    perimInto(x, y, w, h, r, p);
    fillPoly(p, c);
}
void fillRRectG(float x, float y, float w, float h, R4 r, const ColorFn& cf) {
    if (w <= 0.f || h <= 0.f) return;
    static std::vector<SDL_FPoint> p;
    perimInto(x, y, w, h, r, p);
    fillPolyFn(p, cf);
}

void strip(const std::vector<SDL_FPoint>& a, const std::vector<SDL_FPoint>& b, SDL_Color ca, SDL_Color cb) {
    int n = (int)a.size();
    static std::vector<SDL_Vertex> v;
    static std::vector<int> idx;
    v.clear(); idx.clear();
    for (auto& q : a) v.push_back({q, fc(ca), {0, 0}});
    for (auto& q : b) v.push_back({q, fc(cb), {0, 0}});
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        idx.push_back(i); idx.push_back(j); idx.push_back(n + i);
        idx.push_back(j); idx.push_back(n + j); idx.push_back(n + i);
    }
    emit(v, idx);
}

void ringRRect(float x, float y, float w, float h, R4 r, float bw, SDL_Color c) {
    if (c.a == 0 || w <= 2.f * bw || h <= 2.f * bw) return;
    static std::vector<SDL_FPoint> o, in, tmp;
    perimInto(x, y, w, h, r, o);
    R4 ri(std::max(0.f, r.tl - bw), std::max(0.f, r.tr - bw), std::max(0.f, r.br - bw), std::max(0.f, r.bl - bw));
    perimInto(x + bw, y + bw, w - 2.f * bw, h - 2.f * bw, ri, in);
    SDL_Color c0 = c;
    c0.a = 0;
    strip(o, in, c, c);
    offsetPolyInto(o, fringeW(), tmp);
    strip(o, tmp, c, c0);
    offsetPolyInto(in, -fringeW(), tmp);
    strip(in, tmp, c, c0);
}

void fillRect(float x, float y, float w, float h, SDL_Color c) {
    if (c.a == 0 || !g_ren) return;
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

// Hollow outer drop-shadow halo along rounded card perimeter (no full-rect/interior fill!)
void softShadow(float x, float y, float w, float h, R4 r, float blur, float alpha, float dy) {
    if (alpha <= 0.002f || w <= 0.f || h <= 0.f) return;
    static std::vector<SDL_FPoint> pIn, pM, p0, p1, p2;
    perimInto(x, y + dy, w, h, r, pIn);
    offsetPolyInto(pIn, -0.35f, pM);
    offsetPolyInto(pIn, 0.25f * blur, p0);
    offsetPolyInto(pIn, 0.58f * blur, p1);
    offsetPolyInto(pIn, blur, p2);
    SDL_Color cZero = rgba(10, 14, 24, 0.f);
    SDL_Color c0    = rgba(10, 14, 24, alpha * 0.85f);
    SDL_Color c1    = rgba(10, 14, 24, alpha * 0.35f);
    strip(pM, p0, cZero, c0);
    strip(p0, p1, c0, c1);
    strip(p1, p2, c1, cZero);
}

void radialGlow(float cx, float cy, float r, SDL_Color c) {
    const int N = 40;
    static std::vector<SDL_Vertex> v;
    static std::vector<int> idx;
    v.clear(); idx.clear();
    v.reserve(N + 1);
    idx.reserve(N * 3);
    SDL_Color e = c;
    e.a = 0;
    v.push_back({{cx, cy}, fc(c), {0, 0}});
    for (int i = 0; i < N; i++) {
        float a = 2.f * PI_F * i / N;
        v.push_back({{cx + r * std::cos(a), cy + r * std::sin(a)}, fc(e), {0, 0}});
    }
    for (int i = 0; i < N; i++) { idx.push_back(0); idx.push_back(1 + i); idx.push_back(1 + (i + 1) % N); }
    emit(v, idx);
}

void thickLine(float x1, float y1, float x2, float y2, float th, SDL_Color c) {
    float dx = x2 - x1, dy = y2 - y1, len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.0001f || !g_ren) return;
    float ux = -dy / len, uy = dx / len, h = th * 0.5f, f = fringeW();
    SDL_Color c0 = c;
    c0.a = 0;
    SDL_Vertex v[8] = {
        {{x1 + ux * h, y1 + uy * h}, fc(c), {0, 0}},       {{x1 - ux * h, y1 - uy * h}, fc(c), {0, 0}},
        {{x2 - ux * h, y2 - uy * h}, fc(c), {0, 0}},       {{x2 + ux * h, y2 + uy * h}, fc(c), {0, 0}},
        {{x1 + ux * (h + f), y1 + uy * (h + f)}, fc(c0), {0, 0}}, {{x2 + ux * (h + f), y2 + uy * (h + f)}, fc(c0), {0, 0}},
        {{x1 - ux * (h + f), y1 - uy * (h + f)}, fc(c0), {0, 0}}, {{x2 - ux * (h + f), y2 - uy * (h + f)}, fc(c0), {0, 0}},
    };
    int idx[6] = {0, 1, 2, 0, 2, 3};
    int idx2[12] = {0, 3, 5, 0, 5, 4, 1, 2, 7, 1, 7, 6};
    SDL_RenderGeometry(g_ren, nullptr, v, 8, idx, 6);
    SDL_RenderGeometry(g_ren, nullptr, v, 8, idx2, 12);
}
void fillTriRaw(SDL_FPoint a, SDL_FPoint b, SDL_FPoint c, SDL_Color col) {
    if (!g_ren) return;
    SDL_Vertex v[3] = {{a, fc(col), {0, 0}}, {b, fc(col), {0, 0}}, {c, fc(col), {0, 0}}};
    SDL_RenderGeometry(g_ren, nullptr, v, 3, nullptr, 0);
}
void fillCircle(float cx, float cy, float r, SDL_Color c) { fillRRect(cx - r, cy - r, 2.f * r, 2.f * r, r, c); }
void ringCircle(float cx, float cy, float r, float bw, SDL_Color c) { ringRRect(cx - r, cy - r, 2.f * r, 2.f * r, r, bw, c); }

// dir: 0 left, 1 down, 2 up
void chevron(float cx, float cy, float sz, float th, SDL_Color c, int dir) {
    SDL_FPoint a, m, b;
    if (dir == 0)      { a = {cx + sz * 0.45f, cy - sz}; m = {cx - sz * 0.45f, cy}; b = {cx + sz * 0.45f, cy + sz}; }
    else if (dir == 2) { a = {cx - sz, cy + sz * 0.45f}; m = {cx, cy - sz * 0.45f}; b = {cx + sz, cy + sz * 0.45f}; }
    else               { a = {cx - sz, cy - sz * 0.45f}; m = {cx, cy + sz * 0.45f}; b = {cx + sz, cy - sz * 0.45f}; }
    thickLine(a.x, a.y, m.x, m.y, th, c);
    thickLine(m.x, m.y, b.x, b.y, th, c);
    fillCircle(m.x, m.y, th * 0.5f, c);
    fillCircle(a.x, a.y, th * 0.5f, c);
    fillCircle(b.x, b.y, th * 0.5f, c);
}

enum { IC_KEYBOARD, IC_BOLT, IC_TARGET, IC_WARNING, IC_TIMER, IC_BACKSPACE, IC_SPARKLES, IC_GLOBE, IC_GEAR, IC_CHART, IC_SCORE };

void star4(float cx, float cy, float R, SDL_Color c) {
    std::vector<SDL_FPoint> p;
    for (int i = 0; i < 8; i++) {
        float a = (i * 45.f - 90.f) * PI_F / 180.f, r = (i % 2 == 0) ? R : R * 0.28f;
        p.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
    }
    fillPoly(p, c);
}

void drawIcon(int k, float x, float y, float s) {
    auto X = [&](float u) { return x + u * s; };
    auto Y = [&](float v) { return y + v * s; };
    float cx = X(0.5f), cy = Y(0.5f);
    switch (k) {
        case IC_KEYBOARD: {
            fillRRect(X(0), Y(0.22f), s, s * 0.56f, s * 0.1f, hex("#D8DFE8"));
            ringRRect(X(0), Y(0.22f), s, s * 0.56f, s * 0.1f, s * 0.07f, hex("#8B939E"));
            SDL_Color kc = hex("#64748B");
            for (int r = 0; r < 2; r++)
                for (int i = 0; i < 5; i++) fillRect(X(0.12f + i * 0.17f), Y(0.32f + r * 0.16f), s * 0.11f, s * 0.09f, kc);
            fillRect(X(0.25f), Y(0.63f), s * 0.5f, s * 0.08f, kc);
            break;
        }
        case IC_BOLT: {
            SDL_FPoint P1{X(0.60f), Y(0.00f)}, P2{X(0.15f), Y(0.55f)}, P3{X(0.45f), Y(0.55f)},
                       P4{X(0.35f), Y(1.00f)}, P5{X(0.85f), Y(0.40f)}, P6{X(0.55f), Y(0.40f)};
            SDL_Color c = hex("#F59E0B");
            fillTriRaw(P1, P2, P6, c); fillTriRaw(P2, P3, P6, c); fillTriRaw(P3, P5, P6, c); fillTriRaw(P3, P4, P5, c);
            break;
        }
        case IC_TARGET: {
            fillCircle(cx, cy, s * 0.47f, hex("#E53935"));
            fillCircle(cx, cy, s * 0.34f, WHITE);
            fillCircle(cx, cy, s * 0.22f, hex("#E53935"));
            fillCircle(cx, cy, s * 0.10f, WHITE);
            thickLine(cx, cy, X(0.92f), Y(0.08f), s * 0.09f, hex("#5C6BC0"));
            break;
        }
        case IC_WARNING: {
            fillPoly({{X(0.5f), Y(0.04f)}, {X(0.99f), Y(0.93f)}, {X(0.01f), Y(0.93f)}}, hex("#FFC107"));
            thickLine(X(0.5f), Y(0.36f), X(0.5f), Y(0.64f), s * 0.12f, hex("#212121"));
            fillCircle(X(0.5f), Y(0.78f), s * 0.07f, hex("#212121"));
            break;
        }
        case IC_TIMER: {
            SDL_Color d = hex("#263238");
            ringCircle(X(0.5f), Y(0.58f), s * 0.38f, s * 0.09f, d);
            thickLine(X(0.5f), Y(0.04f), X(0.5f), Y(0.2f), s * 0.1f, d);
            thickLine(X(0.38f), Y(0.04f), X(0.62f), Y(0.04f), s * 0.09f, d);
            thickLine(X(0.5f), Y(0.58f), X(0.5f), Y(0.34f), s * 0.08f, d);
            thickLine(X(0.5f), Y(0.58f), X(0.66f), Y(0.66f), s * 0.08f, d);
            break;
        }
        case IC_BACKSPACE: {
            SDL_Color d = hex("#263238");
            float t = s * 0.09f;
            SDL_FPoint A{X(0.03f), Y(0.5f)}, B{X(0.30f), Y(0.2f)}, C{X(0.97f), Y(0.2f)}, D{X(0.97f), Y(0.8f)}, E{X(0.30f), Y(0.8f)};
            thickLine(A.x, A.y, B.x, B.y, t, d); thickLine(B.x, B.y, C.x, C.y, t, d);
            thickLine(C.x, C.y, D.x, D.y, t, d); thickLine(D.x, D.y, E.x, E.y, t, d);
            thickLine(E.x, E.y, A.x, A.y, t, d);
            thickLine(X(0.50f), Y(0.38f), X(0.76f), Y(0.62f), t, d);
            thickLine(X(0.76f), Y(0.38f), X(0.50f), Y(0.62f), t, d);
            break;
        }
        case IC_SPARKLES: {
            SDL_Color c = hex("#F59E0B");
            star4(X(0.38f), Y(0.60f), s * 0.36f, c);
            star4(X(0.78f), Y(0.24f), s * 0.20f, c);
            star4(X(0.80f), Y(0.80f), s * 0.15f, c);
            break;
        }
        case IC_GLOBE: {
            fillCircle(cx, cy, s * 0.47f, hex("#1E88E5"));
            SDL_Color l = rgba(255, 255, 255, 0.78f);
            ringRRect(X(0.30f), Y(0.03f), s * 0.40f, s * 0.94f, s * 0.20f, s * 0.06f, l);
            thickLine(X(0.03f), cy, X(0.97f), cy, s * 0.06f, l);
            thickLine(X(0.11f), Y(0.30f), X(0.89f), Y(0.30f), s * 0.06f, l);
            thickLine(X(0.11f), Y(0.70f), X(0.89f), Y(0.70f), s * 0.06f, l);
            break;
        }
        case IC_GEAR: {
            SDL_Color c = hex("#DCE6F2");
            for (int i = 0; i < 8; i++) {
                float a = i * 45.f * PI_F / 180.f;
                thickLine(cx + s * 0.26f * std::cos(a), cy + s * 0.26f * std::sin(a),
                          cx + s * 0.47f * std::cos(a), cy + s * 0.47f * std::sin(a), s * 0.20f, c);
            }
            ringCircle(cx, cy, s * 0.36f, s * 0.22f, c);
            break;
        }
        case IC_CHART: {
            fillRect(X(0.10f), Y(0.52f), s * 0.22f, s * 0.43f, hex("#42A5F5"));
            fillRect(X(0.39f), Y(0.12f), s * 0.22f, s * 0.83f, hex("#EF5350"));
            fillRect(X(0.68f), Y(0.36f), s * 0.22f, s * 0.59f, hex("#66BB6A"));
            break;
        }
        case IC_SCORE: {
            fillPoly({{X(0.26f), Y(0.04f)}, {X(0.46f), Y(0.04f)}, {X(0.55f), Y(0.42f)}, {X(0.36f), Y(0.42f)}}, hex("#42A5F5"));
            fillPoly({{X(0.74f), Y(0.04f)}, {X(0.54f), Y(0.04f)}, {X(0.45f), Y(0.42f)}, {X(0.64f), Y(0.42f)}}, hex("#EF5350"));
            fillCircle(cx, Y(0.64f), s * 0.33f, hex("#F59E0B"));
            fillCircle(cx, Y(0.64f), s * 0.22f, hex("#FDE68A"));
            star4(cx, Y(0.64f), s * 0.15f, hex("#B45309"));
            break;
        }
    }
}

// -----------------------------------------------------------------------------
// Crisp Bundled Inter Text Cache (LearnTypingFonts::FB64)
// -----------------------------------------------------------------------------
struct Tex {
    SDL_Texture* t = nullptr;
    float w = 0, h = 0;
    size_t bytes = 0;
    std::list<std::string>::iterator lruIt;
};

struct WEntry {
    float w = 0.f;
    std::list<std::string>::iterator lruIt;
};

struct FontEntry {
    TTF_Font* f = nullptr;
    std::list<int>::iterator lruIt;
};

struct ToggleWrapCache {
    float gw = -1.f;
    float dens = -1.f;
    std::string label;
    std::string sub;
    std::vector<std::string> lLines;
    std::vector<std::string> sLines;
    float lh = 0.f;
    float sh = 0.f;
};

void appendIntKey(std::string& out, int v) {
    char buf[24];
    int n = std::snprintf(buf, sizeof(buf), "%d", v);
    if (n > 0) out.append(buf, (size_t)n);
}

void popLastUtf8(std::string& t) {
    while (!t.empty() && ((unsigned char)t.back() & 0xC0) == 0x80) t.pop_back();
    if (!t.empty()) t.pop_back();
}

enum Wt { WT_REG = 0, WT_MED = 1, WT_SEMI = 2, WT_BOLD = 3 };

struct FontStore {
    std::unordered_map<int, FontEntry> fonts;
    std::list<int> fontLru;
    std::unordered_map<int, FontEntry> devaFonts;
    std::list<int> devaFontLru;
    std::unordered_map<std::string, Tex> texCache;
    std::list<std::string> texLru;
    size_t texBytes = 0;
    std::unordered_map<std::string, WEntry> wCache;
    std::list<std::string> wLru;
    std::unordered_map<std::string, ToggleWrapCache> toggleCache;
    uint64_t frame = 1;
    SDL_Renderer* boundRen = nullptr;
    static constexpr size_t kMaxFonts = 96;
    static constexpr size_t kMaxDevaFonts = 48;
    static constexpr size_t kMaxWCache = 2048;
    static constexpr size_t kMaxTexCache = 1200;
    static constexpr size_t kMaxTexBytes = 16u * 1024u * 1024u;
};

FontStore& fstore() {
    static FontStore s;
    return s;
}

const std::vector<unsigned char>& fontBytes(int idx) {
    return TTF_ScriptText::fb64Bytes(idx);
}

void trimTexCacheOnly() {
    FontStore& st = fstore();
    for (auto& kv : st.texCache) if (kv.second.t) SDL_DestroyTexture(kv.second.t);
    st.texCache.clear();
    st.texLru.clear();
    st.texBytes = 0;
}

void clearTextCaches() {
    FontStore& st = fstore();
    trimTexCacheOnly();
    st.wCache.clear();
    st.wLru.clear();
    st.toggleCache.clear();
}

void dropAllAssets() {
    clearTextCaches();
    ExamLogos::clearCache();
    FontStore& st = fstore();
    for (auto& kv : st.fonts) if (kv.second.f) TTF_CloseFont(kv.second.f);
    st.fonts.clear();
    st.fontLru.clear();
    for (auto& kv : st.devaFonts) if (kv.second.f) TTF_CloseFont(kv.second.f);
    st.devaFonts.clear();
    st.devaFontLru.clear();
    st.boundRen = nullptr;
}

TTF_Font* fontWt(float sz, int wt) {
    wt = std::clamp(wt, 0, 3);
    int px = std::max(8, (int)std::lround(sz * g_dens));
    int key = px * 8 + wt;
    FontStore& st = fstore();
    auto it = st.fonts.find(key);
    if (it != st.fonts.end()) {
        st.fontLru.splice(st.fontLru.begin(), st.fontLru, it->second.lruIt);
        return it->second.f;
    }
    while (st.fonts.size() >= FontStore::kMaxFonts && !st.fontLru.empty()) {
        int oldKey = st.fontLru.back();
        st.fontLru.pop_back();
        auto oit = st.fonts.find(oldKey);
        if (oit != st.fonts.end()) {
            if (oit->second.f) TTF_CloseFont(oit->second.f);
            st.fonts.erase(oit);
        }
    }

    TTF_Font* f = nullptr;
    const auto& data = fontBytes(wt);
    if (!data.empty()) {
        if (SDL_IOStream* io = SDL_IOFromConstMem(data.data(), data.size())) {
            f = TTF_OpenFontIO(io, true, (float)px);
        }
    }
    if (!f) {
        const char* fb = (wt >= WT_SEMI) ? "/system/fonts/Roboto-Bold.ttf" : "/system/fonts/Roboto-Regular.ttf";
        f = TTF_OpenFont(fb, (float)px);
        if (!f) f = TTF_OpenFont("/system/fonts/DroidSans.ttf", (float)px);
    }
    if (f) TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
    st.fontLru.push_front(key);
    st.fonts.emplace(key, FontEntry{f, st.fontLru.begin()});
    return f;
}

TTF_Font* devaFontWt(float sz, int wt) {
    bool bold = (wt >= WT_SEMI);
    int px = std::max(8, (int)std::lround(sz * g_dens));
    int key = px * 2 + (bold ? 1 : 0);
    FontStore& st = fstore();
    auto it = st.devaFonts.find(key);
    if (it != st.devaFonts.end()) {
        st.devaFontLru.splice(st.devaFontLru.begin(), st.devaFontLru, it->second.lruIt);
        return it->second.f;
    }
    while (st.devaFonts.size() >= FontStore::kMaxDevaFonts && !st.devaFontLru.empty()) {
        int oldKey = st.devaFontLru.back();
        st.devaFontLru.pop_back();
        auto oit = st.devaFonts.find(oldKey);
        if (oit != st.devaFonts.end()) {
            if (oit->second.f) TTF_CloseFont(oit->second.f);
            st.devaFonts.erase(oit);
        }
    }
    TTF_Font* df = TTF_ScriptText::openDevaFont(bold, (float)px, TTF_HINTING_NORMAL);
    st.devaFontLru.push_front(key);
    st.devaFonts.emplace(key, FontEntry{df, st.devaFontLru.begin()});
    return df;
}

float textH(float sz, bool bold = false) {
    TTF_Font* f = fontWt(sz, bold ? WT_SEMI : WT_REG);
    return f ? (float)TTF_GetFontHeight(f) / g_dens : sz * 1.25f;
}

float textW(const std::string& s, float sz, int wt = WT_REG, float ls = 0.f) {
    if (s.empty()) return 0.f;
    FontStore& st = fstore();
    int px = std::max(8, (int)std::lround(sz * g_dens));
    thread_local std::string wk;
    wk.clear();
    wk.reserve(s.size() + 20);
    appendIntKey(wk, px);
    wk.push_back(':');
    appendIntKey(wk, wt);
    wk.push_back(':');
    wk.append(s);
    auto wit = st.wCache.find(wk);
    float out = 0.f;
    if (wit != st.wCache.end()) {
        st.wLru.splice(st.wLru.begin(), st.wLru, wit->second.lruIt);
        out = wit->second.w / g_dens;
    } else {
        while (st.wCache.size() >= FontStore::kMaxWCache && !st.wLru.empty()) {
            st.wCache.erase(st.wLru.back());
            st.wLru.pop_back();
        }
        TTF_Font* f = fontWt(sz, wt);
        TTF_Font* df = devaFontWt(sz, wt);
        if (!f && !df) return s.size() * sz * 0.5f;
        int w = 0, h = 0;
        TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &w, &h);
        std::string storedKey = wk;
        st.wLru.push_front(storedKey);
        st.wCache.emplace(std::move(storedKey), WEntry{(float)w, st.wLru.begin()});
        out = (float)w / g_dens;
    }
    if (ls > 0.f && s.size() > 1) {
        int cps = 0;
        for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++cps;
        if (cps > 1) out += ls * (cps - 1);
    }
    return out;
}

Tex makeTex(const std::string& s, float sz, int wt) {
    Tex tx;
    if (s.empty() || !g_ren) return tx;
    FontStore& st = fstore();
    if (st.boundRen != g_ren) {
        clearTextCaches();
        st.boundRen = g_ren;
    }
    int px = std::max(8, (int)std::lround(sz * g_dens));
    thread_local std::string k;
    k.clear();
    k.reserve(s.size() + 20);
    appendIntKey(k, px);
    k.push_back(':');
    appendIntKey(k, wt);
    k.push_back(':');
    k.append(s);
    auto it = st.texCache.find(k);
    if (it != st.texCache.end()) {
        st.texLru.splice(st.texLru.begin(), st.texLru, it->second.lruIt);
        return it->second;
    }
    TTF_Font* f = fontWt(sz, wt);
    TTF_Font* df = devaFontWt(sz, wt);
    if (f || df) {
        SDL_Surface* sf = TTF_ScriptText::renderStringBlended(f, df, s.c_str(), s.size(), SDL_Color{255, 255, 255, 255});
        if (sf) {
            tx.t = SDL_CreateTextureFromSurface(g_ren, sf);
            if (tx.t) {
                SDL_SetTextureBlendMode(tx.t, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(tx.t, SDL_SCALEMODE_NEAREST);
                tx.w = (float)sf->w / g_dens;
                tx.h = (float)sf->h / g_dens;
                tx.bytes = (size_t)std::max(0, sf->w) * (size_t)std::max(0, sf->h) * 4u;
            }
            SDL_DestroySurface(sf);
        }
    }
    if (!tx.t) return tx;
    while ((st.texCache.size() >= FontStore::kMaxTexCache ||
            (tx.bytes > 0 && st.texBytes + tx.bytes > FontStore::kMaxTexBytes)) &&
           !st.texLru.empty()) {
        const std::string& oldKey = st.texLru.back();
        auto oit = st.texCache.find(oldKey);
        if (oit != st.texCache.end()) {
            if (oit->second.t) SDL_DestroyTexture(oit->second.t);
            st.texBytes = (st.texBytes > oit->second.bytes) ? (st.texBytes - oit->second.bytes) : 0;
            st.texCache.erase(oit);
        }
        st.texLru.pop_back();
    }
    std::string storedKey = k;
    st.texLru.push_front(storedKey);
    tx.lruIt = st.texLru.begin();
    st.texBytes += tx.bytes;
    st.texCache.emplace(std::move(storedKey), tx);
    return tx;
}

void drawTextWt(const std::string& s, float x, float y, float sz, SDL_Color c, int wt) {
    if (s.empty() || !g_ren || c.a == 0) return;
    Tex tx = makeTex(s, sz, wt);
    if (!tx.t) return;
    SDL_SetTextureColorMod(tx.t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(tx.t, (Uint8)std::lround(c.a * g_alpha));
    // Snap origin to physical pixel grid for razor-sharp rendering
    float sx = std::round(x * g_dens) / g_dens;
    float sy = std::round(y * g_dens) / g_dens;
    SDL_FRect d{sx, sy, tx.w, tx.h};
    SDL_RenderTexture(g_ren, tx.t, nullptr, &d);
}
void drawTextCxWt(const std::string& s, float cx, float y, float sz, SDL_Color c, int wt) {
    drawTextWt(s, cx - textW(s, sz, wt) * 0.5f, y, sz, c, wt);
}
void drawTextSp(const std::string& s, float x, float y, float sz, SDL_Color c, bool bold, float /*ls*/) {
    drawTextWt(s, x, y, sz, c, bold ? WT_SEMI : WT_REG);
}

void wrapTextLines(const std::string& s, float sz, float maxW, int maxLines, int wt, std::vector<std::string>& lines) {
    lines.clear();
    size_t pos = 0;
    while (true) {
        size_t nl = s.find('\n', pos);
        size_t end = (nl == std::string::npos) ? s.size() : nl;
        std::string cur;
        bool anyWord = false;
        size_t i = pos;
        while (i < end) {
            while (i < end && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) ++i;
            if (i >= end) break;
            size_t j = i;
            while (j < end && s[j] != ' ' && s[j] != '\t' && s[j] != '\r') ++j;
            anyWord = true;
            std::string w = s.substr(i, j - i);
            std::string cand = cur.empty() ? w : (cur + " " + w);
            if (textW(cand, sz, wt) <= maxW) {
                cur = std::move(cand);
            } else {
                if (!cur.empty()) { lines.push_back(std::move(cur)); cur.clear(); }
                if (textW(w, sz, wt) <= maxW) {
                    cur = std::move(w);
                } else {
                    std::string chunk;
                    for (size_t k = 0; k < w.size();) {
                        unsigned char uc = (unsigned char)w[k];
                        size_t cl = (uc < 0x80) ? 1 : ((uc & 0xE0) == 0xC0) ? 2 : ((uc & 0xF0) == 0xE0) ? 3 : 4;
                        if (k + cl > w.size()) cl = w.size() - k;
                        std::string piece = w.substr(k, cl);
                        if (!chunk.empty() && textW(chunk + piece, sz, wt) > maxW) {
                            lines.push_back(std::move(chunk));
                            chunk.clear();
                        }
                        chunk += piece;
                        k += cl;
                    }
                    cur = std::move(chunk);
                }
            }
            i = j;
        }
        if (!cur.empty()) lines.push_back(std::move(cur));
        else if (!anyWord && nl != std::string::npos) lines.push_back("");
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    if ((int)lines.size() > maxLines && maxLines > 0) {
        lines.resize(maxLines);
        std::string& L = lines.back();
        while (!L.empty() && textW(L + "...", sz, wt) > maxW) popLastUtf8(L);
        while (!L.empty() && L.back() == ' ') L.pop_back();
        L += "...";
    }
}

float textWrapped(const std::string& s, float x, float y, float sz, SDL_Color c, float maxW,
                  float lh, int maxLines, int wt, bool draw) {
    static std::vector<std::string> lines;
    wrapTextLines(s, sz, maxW, maxLines, wt, lines);
    if (draw) {
        float th = textH(sz, wt >= WT_SEMI);
        for (size_t k = 0; k < lines.size(); k++) {
            drawTextWt(lines[k], x, y + (float)k * lh + (lh - th) * 0.5f, sz, c, wt);
        }
    }
    return (float)std::max(1, (int)lines.size()) * lh;
}

// -----------------------------------------------------------------------------
// Input + Animation Helpers (mouse + touch)
// -----------------------------------------------------------------------------
float g_mx = -1e5f, g_my = -1e5f, g_downX = 0.f, g_downY = 0.f, g_clickX = 0.f, g_clickY = 0.f;
bool  g_mouseDown = false, g_dragging = false, g_click = false, g_seenFinger = false;
float g_dragDY = 0.f, g_scrollVel = 0.f, g_scrollActivity = 0.f, g_prevScroll = 0.f;
bool  g_inActive = true;
float g_inTop = 0.f, g_inBot = 1e6f;

void setInput(bool active, float clipTop, float clipBot) {
    g_inActive = active;
    g_inTop = clipTop;
    g_inBot = clipBot;
}
bool hitRect(float x, float y, float w, float h, float px, float py) {
    float top = std::max(y, g_inTop), bot = std::min(y + h, g_inBot);
    return g_inActive && px >= x && px <= x + w && py >= top && py <= bot;
}
bool pressedIn(float x, float y, float w, float h) { return g_mouseDown && !g_dragging && hitRect(x, y, w, h, g_mx, g_my); }
bool tapped(float x, float y, float w, float h)    { return g_click && hitRect(x, y, w, h, g_clickX, g_clickY); }

std::unordered_map<std::string, float> g_anim;
float animTo(const std::string& k, float target, float speed = 15.f) {
    auto it = g_anim.find(k);
    if (it == g_anim.end()) return g_anim[k] = target;
    it->second += (target - it->second) * (1.f - std::exp(-speed * g_dt));
    if (std::fabs(target - it->second) < 0.002f) it->second = target;
    return it->second;
}

// -----------------------------------------------------------------------------
// Exam Dataset & Parsing
// -----------------------------------------------------------------------------
// -----------------------------------------------------------------------------
// Scoring model: one rule per sub-exam (penalties, marks, qualification)
// Every number below is taken from the exam descriptions further down in this
// file. Where a description says "not published" / "reported", the rule says so
// in its `note` instead of guessing a formula.
// -----------------------------------------------------------------------------
// BEGIN SCORING
std::string num(double v, int dec = 2) {  // up to `dec` decimals, trailing zeros trimmed
    char b[64];
    std::snprintf(b, sizeof(b), "%.*f", dec, v);
    std::string s = b;
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    if (s == "-0") s = "0";
    return s;
}
std::string f1(double v) { char b[64]; std::snprintf(b, sizeof(b), "%.1f", v); return b; }
std::string f2(double v) { char b[64]; std::snprintf(b, sizeof(b), "%.2f", v); return b; }
double round2(double v) { return std::round(v * 100.0) / 100.0; }

enum class Calc {
    KeystrokePen,     // net keystrokes = gross - pen x weighted mistakes          (AIIMS)
    WordPen,          // net words = typed - pen x (mistakes - free allowance)     (HC Ministerial, DDA, RRB ...)
    CorrectWords,     // net speed = correct words / time                          (BHU, CBSE, KVS ...)
    ErrorPct,         // error % against a category cap                            (SSC, MPSC, Bihar, Patna HC ...)
    MarksPerMistake,  // marks = max - per x weighted mistakes                     (Allahabad HC, Bombay HC, SC ...)
    MarksPerWord,     // marks = correct words x rate (capped)                     (RSSB, NHM)
    MarksPerKdph,     // marks = net KDPH x rate (capped)                          (Rajasthan HC)
    NetKdph           // net KDPH = gross - pen x extra wrong keys                 (UKPSC, UKSSSC)
};

struct Slab { double from; double val; };

struct ScoreRule {
    Calc   calc = Calc::CorrectWords;
    double minWpm[2]   = {0, 0};     // [en, hi]
    double minKdph[2]  = {0, 0};
    double minGross[2] = {0, 0};     // minimum gross keystrokes
    double minTyped[2] = {0, 0};     // minimum typed words
    double minAcc = 0;               // minimum accuracy %
    double halfW = 0.5;              // weight of a half mistake (1 = every mistake counts full)
    double pen = 0;                  // penalty unit (words / keystrokes depending on calc)
    double freePct[3] = {0, 0, 0};   // free allowance as fraction of typed words / keystrokes, per category
    double freeCnt = 0;              // free allowance as a count of mistakes
    double freeNeedsTyped = 0;       // % allowance only applies once this many words are typed
    bool   freeNeedsGross = false;   // % allowance only applies once minGross is reached
    double cap[2][3] = {{0, 0, 0}, {0, 0, 0}};  // max error %, [lang][category]
    bool   denomPassage = false;     // error % taken on passage words instead of typed words
    double maxMarks = 0;
    double perMistake[2] = {0, 0};
    double perWord[2] = {0, 0};
    double perKdph = 0;
    double minMarks[3] = {0, 0, 0};  // minimum marks to qualify, per category
    double cutoff = 0;               // informational next-stage cut-off
    double relax[3] = {0, 0, 0};     // relaxation of the minimum speed, per category (fraction)
    std::vector<Slab> slabs[2];      // marks / scaled-score slabs, [lang]
    bool   slabsPercent = false;
    std::vector<std::string> tiers;  // category names (empty = no category-wise limits)
    bool   qualifyKnown = true;      // false = no published pass rule
    std::string chip;                // one-line penalty summary
    std::string note;                // assumptions / unpublished items
};

struct RB {  // tiny fluent builder so the table below stays readable
    ScoreRule r;
    explicit RB(Calc c) { r.calc = c; }
    static void two(double* d, double a, double b) { d[0] = a; d[1] = b < 0 ? a : b; }
    static void three(double* d, double a, double b, double c) { d[0] = a; d[1] = b < 0 ? a : b; d[2] = c < 0 ? d[1] : c; }
    RB& wpm(double e, double h = -1)      { two(r.minWpm, e, h); return *this; }
    RB& kdph(double e, double h = -1)     { two(r.minKdph, e, h); return *this; }
    RB& gross(double e, double h = -1)    { two(r.minGross, e, h); return *this; }
    RB& typed(double e, double h = -1)    { two(r.minTyped, e, h); return *this; }
    RB& acc(double a)                     { r.minAcc = a; return *this; }
    RB& half(double w)                    { r.halfW = w; return *this; }
    RB& penalty(double p)                 { r.pen = p; return *this; }
    RB& freePct(double a, double b = -1, double c = -1) { three(r.freePct, a, b, c); return *this; }
    RB& freeCount(double n)               { r.freeCnt = n; return *this; }
    RB& freeAfterTyped(double w)          { r.freeNeedsTyped = w; return *this; }
    RB& freeAfterGross()                  { r.freeNeedsGross = true; return *this; }
    RB& capEn(double a, double b = -1, double c = -1) { three(r.cap[0], a, b, c); return *this; }
    RB& capHi(double a, double b = -1, double c = -1) { three(r.cap[1], a, b, c); return *this; }
    RB& passage()                         { r.denomPassage = true; return *this; }
    RB& marks(double m)                   { r.maxMarks = m; return *this; }
    RB& perMistake(double e, double h = -1) { two(r.perMistake, e, h); return *this; }
    RB& perWord(double e, double h = -1)  { two(r.perWord, e, h); return *this; }
    RB& perKdph(double v)                 { r.perKdph = v; return *this; }
    RB& minMarks(double a, double b = -1, double c = -1) { three(r.minMarks, a, b, c); return *this; }
    RB& cutoff(double v)                  { r.cutoff = v; return *this; }
    RB& relax(double a, double b, double c) { r.relax[0] = a; r.relax[1] = b; r.relax[2] = c; return *this; }
    RB& slabsEn(std::vector<Slab> s)      { r.slabs[0] = std::move(s); return *this; }
    RB& slabsHi(std::vector<Slab> s)      { r.slabs[1] = std::move(s); return *this; }
    RB& percent()                         { r.slabsPercent = true; return *this; }
    RB& tiers(std::vector<std::string> t) { r.tiers = std::move(t); return *this; }
    RB& noQualify()                       { r.qualifyKnown = false; return *this; }
    RB& chip(const std::string& s)        { r.chip = s; return *this; }
    RB& note(const std::string& s)        { r.note = s; return *this; }
    operator ScoreRule() const            { return r; }
};

const std::map<std::string, ScoreRule>& scoreTable() {
    static const std::map<std::string, ScoreRule> T = [] {
        std::map<std::string, ScoreRule> m;

        // ---- AIIMS ----
        m["AIIMS|CRE"] = RB(Calc::KeystrokePen).gross(2625, 2250).wpm(35, 30).penalty(50).half(0.5)
            .chip("-50 keystrokes for every mistake (half mistake counts 0.5)")
            .note("Gross below the minimum strokes = Insufficient Attempt.");
        m["AIIMS|DEO Gr A"] = RB(Calc::KeystrokePen).gross(2000).kdph(8000).penalty(50).half(0.5)
            .chip("-50 keystrokes for every mistake (half mistake counts 0.5)")
            .note("Net speed is checked against 8000 KDPH (the 27 wpm in the notice is a rounded figure).");

        // ---- BHU ----
        m["BHU|Junior Clerk"] = RB(Calc::CorrectWords).wpm(30, 25).typed(450, 375).acc(85)
            .chip("No extra penalty - only correct words count in Net WPM");

        // ---- Head Constable Ministerial ----
        const char* hcm = "5% of typed words ignored, then -10 words per extra mistake";
        m["HEAD CONSTABLE MINISTERIAL|CRPF/CISF"] = RB(Calc::WordPen).wpm(35, 30).penalty(10).half(1).freePct(0.05).chip(hcm);
        m["HEAD CONSTABLE MINISTERIAL|BSF"] = RB(Calc::WordPen).wpm(35, 30).penalty(10).half(1).freePct(0.05).chip(hcm)
            .note("The Dec-2024 LDCE notice mentions 10% instead of 5%; 5% is used here.");
        m["HEAD CONSTABLE MINISTERIAL|SSB"] = RB(Calc::WordPen).wpm(35, 30).penalty(10).half(1).freePct(0.05).chip(hcm);
        m["HEAD CONSTABLE MINISTERIAL|ITBP"] = RB(Calc::WordPen).wpm(35, 30).penalty(10).half(1).freePct(0.05).chip(hcm);
        m["HEAD CONSTABLE MINISTERIAL|Delhi Police"] = RB(Calc::WordPen).wpm(30, 25).penalty(10).half(1).marks(25)
            .slabsEn({{30, 10}, {31, 12}, {36, 15}, {41, 18}, {46, 21}, {51, 25}})
            .slabsHi({{25, 10}, {26, 12}, {31, 15}, {36, 18}, {41, 21}, {46, 25}})
            .chip("Each mistake = -1 WPM (10 words) from the tentative speed")
            .note("Speed slabs use whole WPM (fraction dropped) - the notice does not say how fractions are handled. Formatting test is separate.");

        // ---- CBSE ----
        m["CBSE|Junior Assistant"] = RB(Calc::CorrectWords).wpm(35, 30)
            .chip("Wrong words are left out of Net WPM (no separate -10 penalty)")
            .note("Test duration is not specified in the notice.");

        // ---- SSC ----
        m["SSC|CGL (DEST)"] = RB(Calc::ErrorPct).gross(2000).half(0.5).capEn(20, 25, 30)
            .tiers({"UR", "OBC / EWS", "SC / ST"})
            .chip("Weighted mistakes (half = 0.5) must stay within the category error cap")
            .note("Error % is taken on words typed - the notice does not name the denominator. Higher standards apply for some posts.");
        m["SSC|CHSL (LDC/JSA)"] = RB(Calc::ErrorPct).gross(1750, 1500).half(0.5).capEn(7, 10).capHi(7, 10)
            .tiers({"UR", "OBC / EWS / Others"})
            .chip("Full mistake = 1, half mistake = 0.5; error must stay within 7% (UR) / 10% (others)")
            .note("Error % is taken on words typed (denominator not named in the notice) and rounded to 2 decimals.");

        // ---- CSIR ----
        m["CSIR|JSA"] = RB(Calc::WordPen).wpm(35, 30).penalty(10).half(1).freePct(0.05, 0.07)
            .tiers({"UR / EWS / OBC / SC / OH / VH", "ST / HH / Ex-SM"})
            .chip("5% (7% for ST / HH / Ex-SM) of mistakes ignored; every extra mistake = -1 WPM");

        // ---- DDA ----
        m["DDA|JSA"] = RB(Calc::WordPen).wpm(35, 30).penalty(10).half(1)
            .chip("No free errors - every incorrect word costs 10 words");
        m["DDA|ASO"] = RB(Calc::WordPen).wpm(35).penalty(10).half(1)
            .chip("No free errors - every incorrect word costs 10 words");

        // ---- DSSSB ----
        m["DSSSB|JJA (Courts)"] = RB(Calc::CorrectWords).wpm(40)
            .chip("Judged on accuracy - no penalty formula is published")
            .note("DSSSB 802/24 publishes no penalty formula; net speed is taken as correct words / time.");
        m["DSSSB|Junior Asst / LDC"] = RB(Calc::WordPen).wpm(35, 30).penalty(2).half(1)
            .chip("-2 words (10 strokes) for every error");

        // ---- KVS / NVS ----
        m["KVS/NVS|KVS JSA"] = RB(Calc::CorrectWords).wpm(35, 30)
            .chip("Wrong words are left out of the net speed")
            .note("No error-penalty formula is published; duration and passage are not specified in the notice.");
        m["KVS/NVS|NVS JSA"] = RB(Calc::CorrectWords).wpm(30, 25)
            .chip("Wrong words are left out of the net speed")
            .note("No error-penalty formula is published; duration and passage are not specified in the notice.");

        // ---- RRB ----
        m["RRB|NTPC"] = RB(Calc::WordPen).wpm(30, 25).typed(300, 250).penalty(10).half(0.5).freePct(0.05)
            .chip("5% of words typed ignored, then -10 words per mistake (half = 0.5)");

        // ---- Madhya Pradesh ----
        m["Madhya Pradesh|Police ASI/LDC"] = RB(Calc::ErrorPct).half(0.5).passage().noQualify()
            .chip("Error % = weighted mistakes x 100 / passage words")
            .note("Marks conversion is not published (min 30/100 over two passages), so only the error % is calculated. Simulator uses words typed as passage words.");
        m["Madhya Pradesh|CPCT"] = RB(Calc::CorrectWords).wpm(30, 20).marks(100).percent()
            .slabsEn({{30, 50}, {41, 60}, {51, 70}, {61, 80}, {71, 90}, {81, 100}})
            .slabsHi({{20, 50}, {26, 60}, {31, 70}, {36, 80}, {41, 90}, {51, 100}})
            .chip("No full / half error rule - only correct words (NWPM) count")
            .note("Scaled score uses whole NWPM (fraction dropped); the 75-question MCQ paper is separate.");

        // ---- Maharashtra ----
        m["Maharashtra (MPSC)|Clerk / Tax Asst"] = RB(Calc::ErrorPct).typed(400).half(1).capEn(7, 10)
            .tiers({"UR", "Reserved / EWS"})
            .chip("One mistake = one error (capital letters count); 7% (UR) / 10% (reserved) cap")
            .note("Legacy 2023 rule - the 2026 typing test was cancelled. Error % is taken on words typed.");

        // ---- Rajasthan RSSB ----
        m["Rajasthan RSSB|LDC/JA"] = RB(Calc::MarksPerWord).marks(25).perWord(0.05, 0.0625).minMarks(9)
            .chip("No negative marks - only correct words score")
            .note("SC/ST 5% relaxation on the 9/25 minimum is not applied (exact method not stated).");
        m["Rajasthan RSSB|IA (Suchna Sahayak)"] = RB(Calc::CorrectWords).wpm(20, 20)
            .chip("Only correct words count; 20 WPM needed in each language");
        m["Rajasthan RSSB|NHM (DEO/Asst)"] = RB(Calc::MarksPerWord).marks(25).perWord(0.02, 0.02).minMarks(10.5)
            .chip("Only correct words score: 0.02 marks per correct word");

        // ---- Uttarakhand ----
        m["Uttarakhand|RO (UKPSC)"] = RB(Calc::NetKdph).kdph(8000, 4000).gross(1333, 667).penalty(5).freePct(0.05).freeAfterGross()
            .chip("5% wrong keys ignored only after the minimum keys; then -5 keystrokes per extra wrong key");
        m["Uttarakhand|ARO (UKPSC)"] = RB(Calc::NetKdph).kdph(9000, 4000).gross(1500, 667).penalty(5).freePct(0.05).freeAfterGross()
            .chip("5% wrong keys ignored only after the minimum keys; then -5 keystrokes per extra wrong key");
        m["Uttarakhand|APS (UKPSC)"] = RB(Calc::NetKdph).kdph(9000, 8000).gross(1500, 1333).penalty(1).marks(15)
            .slabsEn({{9000, 10}, {10500, 11}, {12000, 12}, {13500, 13}, {15000, 14}, {16500, 15}})
            .slabsHi({{8000, 10}, {9000, 11}, {10500, 12}, {12000, 13}, {13500, 14}, {15000, 15}})
            .chip("No relaxation: net KDPH = correct keystrokes only")
            .note("Net KDPH is taken as correct keystrokes (wrong keys not counted) - the 2024 notice gives no explicit formula.");
        m["Uttarakhand|UKSSSC (JA/Clerk)"] = RB(Calc::NetKdph).kdph(5000, 4000).gross(833, 667).penalty(5).freePct(0.05).freeAfterGross()
            .chip("5% wrong keys ignored only after the minimum keys; then -5 keystrokes per extra wrong key")
            .note("Reported rules - not confirmed from an official notice.");

        // ---- Uttar Pradesh ----
        m["Uttar Pradesh UPSSSC|Junior Assistant"] = RB(Calc::WordPen).wpm(30, 25).penalty(5).half(0.5).freeCount(5)
            .chip("First 5 errors free, then -5 words per error (half error = 0.5)");
        m["Uttar Pradesh UPSSSC|Computer Assistant"] = RB(Calc::CorrectWords).wpm(25)
            .chip("Error formula not published - correct words used")
            .note("Reported Hindi-only test (UPPSC Advt A-4/E-1/2025); exact error formula is not published, net speed taken as correct words / time.");
        m["Uttar Pradesh UPSSSC|RO/ARO (UPPSC ARO)"] = RB(Calc::WordPen).wpm(25).typed(125).penalty(5).half(1).freePct(0.05).freeAfterTyped(125)
            .chip("5% relaxation only if 125+ words typed; each excess error = -5 words")
            .note("Reported rule - official duration and formula are not published.");

        // ---- Bihar ----
        m["Bihar|BSSC Inter Level"] = RB(Calc::ErrorPct).wpm(35, 30).half(1).capEn(7).capHi(1.5)
            .chip("Error cap 7% (English) / 1.5% (Hindi); beyond it you are disqualified")
            .note("Reported practice standard - the formula is not published.");
        m["Bihar|BPSSC"] = RB(Calc::ErrorPct).wpm(30, 30).half(1).capEn(10).capHi(5).noQualify()
            .chip("5% (Hindi) / 10% (English) errors allowed")
            .note("25 marks per language (min 10/25); the error-to-marks formula is not published, so marks are not calculated.");
        m["Bihar|Beltron DEO"] = RB(Calc::CorrectWords).wpm(30, 25).relax(0, 0.10, 0.15)
            .tiers({"General", "Women / SC / ST", "PwD"})
            .chip("Only correct words count; speed relaxed 10% (women / SC / ST) and 15% (PwD)")
            .note("No error formula is published.");
        m["Bihar|Vidhan Parishad"] = RB(Calc::ErrorPct).wpm(30, 30).half(1).capEn(1.5).capHi(1.5)
            .chip("Maximum 1.5% error; disqualified beyond the limit")
            .note("DEO posts also need 8,000 KDPH. Exact formula is not published.");
        m["Bihar|Jeevika"] = RB(Calc::ErrorPct).wpm(40, 30).half(1).capEn(1.5).capHi(1.5).noQualify()
            .chip("Max 1.5% inaccuracy; marks cut proportionally per mistake")
            .note("5 marks per language; the proportional-deduction formula is not published, so marks are not calculated.");

        // ---- Allahabad High Court ----
        m["Allahabad High Court|RO/ARO"] = RB(Calc::MarksPerMistake).wpm(25).half(1).marks(50).perMistake(0.1).minMarks(25)
            .chip("-0.1 mark per full mistake; extra words are ignored");
        m["Allahabad High Court|Junior Assistant"] = RB(Calc::MarksPerMistake).half(1).marks(25).perMistake(0.0833, 0.1).minMarks(10)
            .chip("-0.0833 mark per mistake (English) / -0.1 (Hindi); min 10/25 each");

        // ---- Courts ----
        m["Courts|Patna HC"] = RB(Calc::ErrorPct).wpm(40, 30).half(1).capEn(10).capHi(15)
            .chip("Error limit 10% (English) / 15% (Hindi); disqualified beyond it")
            .note("100 marks per language count in merit, but the marks formula is not published.");
        m["Courts|Delhi HC (JJA)"] = RB(Calc::ErrorPct).wpm(35).half(1).capEn(3)
            .chip("Maximum 3% mistakes; disqualified beyond 3%")
            .note("The penalty formula is not published.");
        m["Courts|Uttarakhand HC"] = RB(Calc::MarksPerMistake).half(1).marks(60).perMistake(0.2, 0.24).noQualify()
            .chip("-0.2 mark per English mistake / -0.240 per Hindi mistake (out of 60)")
            .note("English test is qualifying, Hindi marks count in merit; no pass mark is stated.");
        m["Courts|Bombay HC"] = RB(Calc::MarksPerMistake).half(1).marks(20).perMistake(0.25).minMarks(10)
            .chip("-0.25 mark per mistake (1 mark per 4 mistakes); min 10/20")
            .note("Reported rule - official notice not located.");
        m["Courts|Rajasthan HC"] = RB(Calc::MarksPerKdph).marks(25).perKdph(20.0 / 8000.0).minMarks(22.5, 20)
            .tiers({"UR", "SC / ST / PwD"})
            .chip("No negative marks: marks = 20/8000 x net KDPH (max 25)");
        m["Courts|Telangana HC"] = RB(Calc::MarksPerMistake).half(1).marks(100).perMistake(1).minMarks(40, 35, 30)
            .tiers({"OC / EWS", "BC", "SC / ST / PH"})
            .chip("-1 mark per full mistake (out of 100)")
            .note("Reported rule - the official error limit / formula is not published.");
        m["Courts|Andhra Pradesh HC"] = RB(Calc::CorrectWords).noQualify()
            .tiers({"OC / EWS", "BC", "SC / ST / PH"})
            .chip("No marks-per-error formula; NWPM = correct words / minute")
            .note("50-mark test; qualifying marks are 40% (OC/EWS), 35% (BC), 30% (SC/ST/PH) but the speed-to-marks conversion is not published, so marks are not calculated.");
        m["Courts|Supreme Court (JCA)"] = RB(Calc::MarksPerMistake).half(1).marks(50).perMistake(25.0 / 11.0).minMarks(25).cutoff(43.18)
            .chip("-2.273 marks (25/11) per full mistake; max 3% mistakes (about 11 words)");

        return m;
    }();
    return T;
}

ScoreRule fallbackRule() {
    ScoreRule r;
    r.calc = Calc::CorrectWords;
    r.qualifyKnown = false;
    r.note = "No scoring rule is stored for this exam.";
    return r;
}

Result runRule(const ScoreRule& R, const Attempt& A, int lang, int tier, double minutes) {
    Result o;
    o.ok = true;
    const int L = lang ? 1 : 0;
    const int nT = std::max<int>(1, (int)R.tiers.size());
    const int T = std::clamp(tier, 0, nT - 1);
    const double mins = std::max(0.01, minutes);
    const double eps = 1e-9;

    const double gross = std::max(0.0, A.grossKeystrokes);
    const double typed = A.typedWords > 0 ? A.typedWords : gross / 5.0;
    const double wrongCnt = A.wrongWords > 0 ? A.wrongWords : (A.fullMistakes + A.halfMistakes);
    double full = A.fullMistakes, half = A.halfMistakes;
    if (full <= 0 && half <= 0) full = wrongCnt;
    const double M = full + R.halfW * half;  // weighted mistakes
    const double correct = A.correctWords >= 0 ? A.correctWords : std::max(0.0, typed - wrongCnt);
    const double wk = std::max(0.0, A.wrongKeystrokes);

    o.accuracy = typed > 0 ? 100.0 * correct / typed : 0.0;
    o.grossWpm = typed / mins;
    o.netWpm = correct / mins;
    o.netKdph = o.netWpm * 300.0;

    bool allOk = true;
    auto chk = [&](const std::string& t, bool ok) { o.checks.push_back({t, ok}); if (!ok) allOk = false; };
    auto row = [&](const std::string& a, const std::string& b) { o.rows.push_back({a, b}); };

    auto grossCheck = [&]() {
        if (R.minGross[L] > 0)
            chk("Keystrokes " + num(gross) + " (min " + num(R.minGross[L]) + ")", gross + eps >= R.minGross[L]);
    };
    auto typedCheck = [&]() {
        if (R.minTyped[L] > 0)
            chk("Words typed " + num(typed) + " (min " + num(R.minTyped[L]) + ")", typed + eps >= R.minTyped[L]);
    };
    auto speedCheck = [&](double wpm, double kdph) {
        if (R.minKdph[L] > 0) {
            // The notices give both a KDPH figure and a rounded keystroke count (8000 KDPH = 1333 keys in 10 min,
            // 4000 KDPH = 667 keys). The keystroke equivalent is the pass line, so 1333 clean keys qualifies.
            const double needKeys = std::round(R.minKdph[L] * mins / 60.0);
            const double haveKeys = kdph * mins / 60.0;
            chk("Net speed " + num(std::floor(kdph + eps)) + " KDPH (min " + num(R.minKdph[L]) + " = " + num(needKeys) +
                " keys in " + num(mins) + " min)", haveKeys + 1e-6 >= needKeys);
        } else if (R.minWpm[L] > 0) {
            const double thr = R.minWpm[L] * (1.0 - R.relax[T]);
            chk("Net speed " + f2(wpm) + " WPM (min " + num(thr) + ")", wpm + eps >= thr);
        }
    };
    auto applySlabs = [&](double basis) {
        if (R.slabs[L].empty()) return;
        const double v = std::floor(basis + eps);
        double m = 0;
        for (const Slab& s : R.slabs[L]) if (v + eps >= s.from) m = s.val;
        o.hasMarks = true;
        o.marks = m;
        o.maxMarks = R.maxMarks;
        if (R.slabsPercent) row("Scaled score", num(m) + "%");
        else row("Marks", num(m) + " / " + num(R.maxMarks));
    };
    auto minMarksCheck = [&]() {
        const double mm = R.minMarks[T];
        if (mm > 0) chk("Marks " + num(o.marks) + " (min " + num(mm) + ")", o.marks + eps >= mm);
    };

    switch (R.calc) {
        case Calc::KeystrokePen: {
            const double net = std::max(0.0, gross - R.pen * M);
            o.grossWpm = gross / (5.0 * mins);
            o.netWpm = net / (5.0 * mins);
            o.netKdph = net / mins * 60.0;
            row("Gross keystrokes", num(gross));
            row("Weighted mistakes (T)", num(M));
            row("Net keystrokes", num(net));
            row("Net speed", f2(o.netWpm) + " WPM");
            grossCheck();
            speedCheck(o.netWpm, o.netKdph);
            o.breakdown = "Net = " + num(gross) + " - " + num(R.pen) + " x " + num(M) + " = " + num(net) +
                          " keystrokes; Net WPM = " + num(net) + " / (5 x " + num(mins) + " min) = " + f2(o.netWpm);
            break;
        }
        case Calc::WordPen: {
            double allow = R.freeCnt;
            if (R.freePct[T] > 0 && typed + eps >= R.freeNeedsTyped) allow += R.freePct[T] * typed;
            const double excess = std::max(0.0, M - allow);
            const double netWords = std::max(0.0, typed - R.pen * excess);
            o.netWpm = netWords / mins;
            o.netKdph = o.netWpm * 300.0;
            o.grossWpm = typed / mins;
            row("Words typed", num(typed));
            row("Mistakes (weighted)", num(M) + (allow > 0 ? "  (free: " + num(allow) + ")" : ""));
            row("Net words", num(netWords));
            row("Net speed", f2(o.netWpm) + " WPM");
            typedCheck();
            speedCheck(o.netWpm, o.netKdph);
            applySlabs(o.netWpm);
            o.breakdown = "Net words = " + num(typed) + " - " + num(R.pen) + " x max(0, " + num(M) + " - " + num(allow) +
                          ") = " + num(netWords) + "; Net WPM = " + num(netWords) + " / " + num(mins) + " = " + f2(o.netWpm);
            break;
        }
        case Calc::CorrectWords: {
            row("Gross speed", f2(o.grossWpm) + " WPM");
            row("Net speed", f2(o.netWpm) + " WPM");
            row("Accuracy", f2(o.accuracy) + "%");
            typedCheck();
            speedCheck(o.netWpm, o.netKdph);
            if (R.minAcc > 0) chk("Accuracy " + f2(o.accuracy) + "% (min " + num(R.minAcc) + "%)", o.accuracy + eps >= R.minAcc);
            applySlabs(o.netWpm);
            o.breakdown = "Net WPM = correct words / minutes = " + num(correct) + " / " + num(mins) + " = " + f2(o.netWpm) +
                          "; Accuracy = Net x 100 / Gross = " + f2(o.accuracy) + "%";
            break;
        }
        case Calc::ErrorPct: {
            const double denom = (R.denomPassage && A.passageWords > 0) ? A.passageWords : typed;
            o.errorPct = denom > 0 ? 100.0 * M / denom : 0.0;
            const double capv = R.cap[L][T];
            row("Words typed", num(typed));
            row("Mistakes (weighted)", num(M));
            row("Error", f2(o.errorPct) + "%" + (capv > 0 ? "  (limit " + num(capv) + "%)" : ""));
            if (R.minWpm[L] > 0) row("Net speed", f2(o.netWpm) + " WPM");
            grossCheck();
            typedCheck();
            if (R.minWpm[L] > 0) speedCheck(o.netWpm, o.netKdph);
            if (capv > 0) chk("Error " + f2(o.errorPct) + "% (limit " + num(capv) + "%)", round2(o.errorPct) <= capv + eps);
            o.breakdown = "Error % = weighted mistakes x 100 / " + std::string(R.denomPassage && A.passageWords > 0 ? "passage" : "typed") +
                          " words = " + num(M) + " x 100 / " + num(denom) + " = " + f2(o.errorPct) + "%";
            break;
        }
        case Calc::MarksPerMistake: {
            o.hasMarks = true;
            o.maxMarks = R.maxMarks;
            o.marks = std::max(0.0, R.maxMarks - R.perMistake[L] * M);
            row("Mistakes (weighted)", num(M));
            row("Marks", num(o.marks) + " / " + num(R.maxMarks));
            if (R.minWpm[L] > 0) row("Net speed", f2(o.netWpm) + " WPM");
            minMarksCheck();
            speedCheck(o.netWpm, o.netKdph);
            if (R.cutoff > 0) row("Next-stage cut-off " + num(R.cutoff), o.marks + 1e-6 >= R.cutoff ? "Met" : "Not met");
            o.breakdown = "Marks = " + num(R.maxMarks) + " - " + num(R.perMistake[L], 4) + " x " + num(M) + " = " + num(o.marks);
            break;
        }
        case Calc::MarksPerWord: {
            o.hasMarks = true;
            o.maxMarks = R.maxMarks;
            o.marks = std::min(R.maxMarks, correct * R.perWord[L]);
            row("Correct words", num(correct));
            row("Marks", num(o.marks) + " / " + num(R.maxMarks));
            minMarksCheck();
            o.breakdown = "Marks = correct words x " + num(R.perWord[L], 4) + " = " + num(correct) + " x " + num(R.perWord[L], 4) +
                          " = " + num(o.marks) + " (max " + num(R.maxMarks) + ")";
            break;
        }
        case Calc::MarksPerKdph: {
            const double net = std::max(0.0, gross - wk);
            o.netKdph = net / mins * 60.0;
            o.netWpm = net / (5.0 * mins);
            o.hasMarks = true;
            o.maxMarks = R.maxMarks;
            o.marks = std::min(R.maxMarks, o.netKdph * R.perKdph);
            row("Wrong keystrokes", num(wk));
            row("Net KDPH", num(std::floor(o.netKdph + eps)));
            row("Marks", num(o.marks) + " / " + num(R.maxMarks));
            minMarksCheck();
            o.breakdown = "Net KDPH = (" + num(gross) + " - " + num(wk) + ") / " + num(mins) + " x 60 = " + num(o.netKdph) +
                          "; Marks = 20/8000 x " + num(o.netKdph) + " = " + num(o.marks);
            break;
        }
        case Calc::NetKdph: {
            double allow = 0;
            if (R.freePct[T] > 0 && (!R.freeNeedsGross || gross + eps >= R.minGross[L])) allow = R.freePct[T] * gross;
            const double excess = std::max(0.0, wk - allow);
            const double net = std::max(0.0, gross - R.pen * excess);
            o.netKdph = net / mins * 60.0;
            o.netWpm = net / (5.0 * mins);
            row("Wrong keystrokes", num(wk) + (allow > 0 ? "  (free: " + num(allow) + ")" : ""));
            row("Net keystrokes", num(net));
            row("Net KDPH", num(std::floor(o.netKdph + eps)));
            speedCheck(o.netWpm, o.netKdph);
            applySlabs(o.netKdph);
            o.breakdown = "Net = " + num(gross) + " - " + num(R.pen) + " x max(0, " + num(wk) + " - " + num(allow) + ") = " +
                          num(net) + "; Net KDPH = " + num(net) + " / " + num(mins) + " x 60 = " + num(o.netKdph);
            break;
        }
    }

    o.qualifyKnown = R.qualifyKnown && !o.checks.empty();
    o.qualified = o.qualifyKnown && allOk;
    o.verdict = !o.qualifyKnown ? "SCORE ONLY" : (o.qualified ? "QUALIFIED" : "NOT QUALIFIED");
    o.note = R.note;

    const bool kdphPrimary = R.minKdph[L] > 0 || R.calc == Calc::NetKdph || R.calc == Calc::MarksPerKdph;
    if (o.hasMarks) {
        o.primaryLabel = R.slabsPercent ? "Scaled score" : "Marks";
        o.primary = R.slabsPercent ? num(o.marks) + "%" : num(o.marks) + " / " + num(o.maxMarks);
    } else if (kdphPrimary) {
        o.primaryLabel = "Net speed";
        o.primary = num(std::floor(o.netKdph + eps)) + " KDPH";
    } else if (R.calc == Calc::ErrorPct && R.minWpm[L] <= 0) {
        o.primaryLabel = "Error";
        o.primary = f2(o.errorPct) + "%";
    } else {
        o.primaryLabel = "Net speed";
        o.primary = f1(o.netWpm) + " WPM";
    }
    return o;
}
// Plain-language penalty explanation, generated from the same numbers the evaluator uses,
// so the text on screen can never drift from the rule that is actually applied.
struct PenaltyText { std::vector<std::string> formula; std::string simple; };

std::string joinTiers(const ScoreRule& R, const double* v, const char* suffix) {
    std::string s;
    const int n = std::max<int>(1, (int)R.tiers.size());
    bool same = true;
    for (int i = 1; i < n; i++) if (v[i] != v[0]) same = false;
    if (same || R.tiers.empty()) return num(v[0]) + suffix;
    for (int i = 0; i < n; i++) {
        if (i) s += ", ";
        s += num(v[i]) + suffix + " (" + R.tiers[i] + ")";
    }
    return s;
}

PenaltyText penaltyText(const ScoreRule& R, int lang) {
    const int L = lang ? 1 : 0;
    PenaltyText p;
    const std::string halfNote = R.halfW == 0.5 ? " A half mistake counts as 0.5." : "";
    switch (R.calc) {
        case Calc::KeystrokePen:
            p.formula = {"Net keystrokes = Gross keystrokes - " + num(R.pen) + " x T",
                         "Net WPM = Net keystrokes / (5 x minutes)",
                         "T = full mistakes + " + num(R.halfW) + " x half mistakes"};
            p.simple = "Every full mistake removes " + num(R.pen) + " keystrokes (" + num(R.pen / 5.0) + " words) from what you typed, and a half mistake removes " +
                       num(R.pen * R.halfW) + ". What is left is divided by the time to get your net speed.";
            break;
        case Calc::WordPen: {
            std::string free;  // a full sentence, e.g. "The first 5 mistakes are ignored."
            if (R.freePct[0] > 0) {
                const int n = std::max<int>(1, (int)R.tiers.size());
                bool same = true;
                for (int i = 1; i < n; i++) if (R.freePct[i] != R.freePct[0]) same = false;
                std::string pct;
                if (same || R.tiers.empty()) pct = num(R.freePct[0] * 100.0) + "% of typed words";
                else { for (int i = 0; i < n; i++) pct += (i ? ", " : "") + num(R.freePct[i] * 100.0) + "% (" + R.tiers[i] + ")"; pct += " of typed words"; }
                free = "Mistakes up to " + pct + " are ignored";
                if (R.freeNeedsTyped > 0) free += " (only once " + num(R.freeNeedsTyped) + " words are typed)";
                free += ".";
            } else if (R.freeCnt > 0) {
                free = "The first " + num(R.freeCnt) + " mistakes are ignored.";
            }
            if (!free.empty()) {
                p.formula = {"Net words = Typed words - " + num(R.pen) + " x (Mistakes - Free)",
                             "Net WPM = Net words / minutes"};
                p.simple = free + " Each extra mistake removes " + num(R.pen) +
                           " words from your typed words, and the rest is divided by the time." + halfNote;
            } else {
                p.formula = {"Net words = Typed words - " + num(R.pen) + " x Mistakes",
                             "Net WPM = Net words / minutes"};
                p.simple = "There are no free mistakes: each one removes " + num(R.pen) +
                           " words from your typed words, and the rest is divided by the time." + halfNote;
            }
            break;
        }
        case Calc::CorrectWords:
            p.formula = {"Net WPM = Correct words / minutes"};
            if (R.minAcc > 0) p.formula.push_back("Accuracy = Correct words x 100 / Typed words");
            p.simple = "Wrong words are simply not counted and nothing extra is subtracted, so your speed is the number of correct words per minute.";
            break;
        case Calc::ErrorPct: {
            p.formula = {std::string("Error % = Mistakes x 100 / ") + (R.denomPassage ? "Passage words" : "Words typed")};
            if (R.halfW == 0.5) p.formula.push_back("Mistakes = full + 0.5 x half");
            if (R.minWpm[L] > 0) p.formula.push_back("Net WPM = Correct words / minutes");
            std::string cap = joinTiers(R, R.cap[L], "%");
            const bool noCap = R.cap[L][0] <= 0;
            if (noCap) p.simple = "No error limit is published, so only your error % is shown; mistakes are not subtracted from speed.";
            else p.simple = "Mistakes are not subtracted from your speed. Instead the share of mistakes must stay within the limit: " + cap + ".";
            break;
        }
        case Calc::MarksPerMistake: {
            p.formula = {"Marks = " + num(R.maxMarks) + " - " + num(R.perMistake[L], 4) + " x Mistakes"};
            p.simple = "You start with " + num(R.maxMarks) + " marks and lose " + num(R.perMistake[L], 4) + " for every mistake.";
            if (R.halfW == 1) p.simple += " All mistakes count as full.";
            if (R.minMarks[0] > 0) p.simple += " Minimum marks needed: " + joinTiers(R, R.minMarks, "") + ".";
            else if (!R.qualifyKnown) p.simple += " No pass mark is stated.";
            if (R.cutoff > 0) p.simple += " Next-stage cut-off: " + num(R.cutoff) + ".";
            break;
        }
        case Calc::MarksPerWord:
            p.formula = {"Marks = Correct words x " + num(R.perWord[L], 4) + "  (max " + num(R.maxMarks) + ")"};
            p.simple = "Marks are not cut for mistakes: each correct word earns " + num(R.perWord[L], 4) + " marks and wrong words earn nothing. Minimum marks needed: " +
                       num(R.minMarks[0]) + ".";
            break;
        case Calc::MarksPerKdph:
            p.formula = {"Net KDPH = (Gross keystrokes - Wrong keystrokes) / minutes x 60",
                         "Marks = Net KDPH x 20/8000  (max " + num(R.maxMarks) + ")"};
            p.simple = "No negative marking: wrong keystrokes are just not counted, and marks grow with your net keystrokes per hour. Minimum marks needed: " +
                       joinTiers(R, R.minMarks, "") + ".";
            break;
        case Calc::NetKdph:
            if (R.pen == 1 && R.freePct[0] <= 0) {
                p.formula = {"Net keystrokes = Gross keystrokes - Wrong keystrokes",
                             "Net KDPH = Net keystrokes / minutes x 60"};
                p.simple = "There is no relaxation: wrong keystrokes are not counted, and the rest decides your net KDPH.";
            } else {
                p.formula = {"Net keystrokes = Gross keystrokes - " + num(R.pen) + " x (Wrong keys - Free)",
                             "Net KDPH = Net keystrokes / minutes x 60"};
                p.simple = "Wrong keys up to " + num(R.freePct[0] * 100.0) + "% of your keystrokes are ignored, but only once you have typed the minimum keys. Each extra wrong key removes " +
                           num(R.pen) + " keystrokes.";
            }
            break;
    }
    return p;
}
// END SCORING

struct ExamRule {
    int  durationMin = 10;
    bool backspaceAllowed = true;
    bool backspaceWordLock = false;
    bool highlightCurrentWord = false;
};
struct SubExam {
    std::string name;
    std::string description;
    ExamRule    rule;
    ScoreRule   score;
};
struct Exam {
    std::string name;
    SDL_Color   color{};
    SDL_Color   accentColor{};
    std::vector<SubExam> subExams;
};

std::vector<Exam> g_exams;
bool g_dataLoaded = false;

std::string lowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

ExamRule parseExamRule(const std::string& desc) {
    static const auto F = std::regex::ECMAScript | std::regex::icase;
    static const std::regex reDur(R"(in\s*(\d+)\s*min)", F);
    static const std::regex reBack(R"(Backspace\s*::\s*(\w+))", F);
    static const std::regex reHigh(R"(Highlighting\s*::\s*(\w+))", F);
    ExamRule r;
    std::smatch m;
    r.durationMin = std::regex_search(desc, m, reDur) ? std::stoi(m[1].str()) : 10;
    if (std::regex_search(desc, m, reBack)) {
        std::string b = lowerStr(m[1].str());
        if (b == "restricted") {
            r.backspaceAllowed = true;
            r.backspaceWordLock = true;
        } else if (b == "allowed") {
            r.backspaceAllowed = true;
            r.backspaceWordLock = false;
        } else {
            r.backspaceAllowed = false;
            r.backspaceWordLock = false;
        }
    }
    r.highlightCurrentWord = std::regex_search(desc, m, reHigh) ? lowerStr(m[1].str()) == "enable" : false;
    return r;
}

SDL_Color accentFor(const std::string& color) {
    static const std::map<std::string, std::string> T = {
        {"#e3f2fd", "#90CAF9"}, {"#e8f5e9", "#A5D6A7"}, {"#fff3e0", "#FFCC80"}, {"#f3e5f5", "#CE93D8"},
        {"#fce4ec", "#F48FB1"}, {"#e0f2f1", "#80CBC4"}, {"#fff9c4", "#FFF59D"}, {"#fbe9e7", "#FFAB91"},
        {"#e8eaf6", "#9FA8DA"}, {"#efebe9", "#BCAAA4"}, {"#e1f5fe", "#81D4FA"}, {"#f1f8e9", "#C5E1A5"},
        {"#fff8e1", "#FFE082"}, {"#e0f7fa", "#80DEEA"}, {"#f1f1f1", "#E0E0E0"}, {"#f9fbe7", "#E6EE9C"}};
    auto it = T.find(lowerStr(color));
    if (it != T.end()) return hex(it->second);
    return lerpColor(hex(color), BLACK, 0.15f);
}

void addExam(const std::string& name, const std::string& color,
             const std::vector<std::pair<std::string, std::string>>& subs) {
    Exam e;
    e.name = name;
    e.color = hex(color);
    e.accentColor = accentFor(color);
    for (auto& sd : subs) e.subExams.push_back({sd.first, sd.second, parseExamRule(sd.second), ScoreRule{}});
    g_exams.push_back(std::move(e));
}

void ensureExamData() {
    if (g_dataLoaded) return;
    g_dataLoaded = true;
    addExam("AIIMS", "#e3f2fd", {
        {"CRE",
         "English/Hindi :: 2625/2250 Keystroke in 15 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net speed qualifying (no fixed % cap)\nError/Penalty :: No free buffer; weighted mistakes T = full + 0.5 x half; -50 keystrokes per T\nScoring :: Gross = total keystrokes; Net = Gross - 50 x T; Net WPM = Net / (5 x 15 min); min 2625 strokes (EN) / 2250 strokes (HI) gross or Insufficient Attempt\nBackspace :: Allowed\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (min 2625/2250 strokes gross)"},
        {"DEO Gr A",
         "English :: 2000 Keystroke in 15 min.\nSpeed/Acc :: 27wpm (8000 KDPH) with Net speed qualifying (no fixed % cap)\nError/Penalty :: No free buffer; weighted mistakes T = full + 0.5 x half; -50 keystrokes per T\nScoring :: Gross min 2000 keystrokes in 15 min (8,000 KDPH approx); Net = Gross - 50 x T; English only (DEO Gr A)\nBackspace :: Allowed\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (DEO Gr A; English only)"},
    });
    addExam("BHU", "#e8f5e9", {
        {"Junior Clerk",
         "English/Hindi :: 2250/1875 Keystroke in 15 min.\nSpeed/Acc :: 30/25wpm (450/375 words) with 85%Acc. minimum (Net WPM used)\nError/Penalty :: No additional penalty; only correct words count in Net WPM\nScoring :: Gross WPM = (correct + incorrect) / 15; Net WPM = correct / 15; Accuracy = Net x 100 / Gross; result = Net WPM\nBackspace :: Allowed\nHighlighting :: Enable (current yellow, correct green, error red)\nNature :: Qualifying Skill Test (min 450/375 words typed)"},
    });
    addExam("HEAD CONSTABLE MINISTERIAL", "#fff3e0", {
        {"CRPF/CISF",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net speed qualifying (no fixed % cap)\nError/Penalty :: Mistakes up to 5% of typed words ignored; -10 words per extra mistake\nScoring :: Net WPM = [typed words - 10 x max(0, mistakes - 5% of typed words)] / 10 min; min 35 wpm (EN) / 30 wpm (HI)\nBackspace :: Disable (not specified)\nHighlighting :: Disable (not specified; paper-to-screen practice)\nNature :: Qualifying Skill Test (no merit marks)"},
        {"BSF",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net speed qualifying (no fixed % cap)\nError/Penalty :: Mistakes up to 5% of typed words ignored (10% in Dec-2024 LDCE notice); -10 words per extra mistake\nScoring :: Net WPM = [typed words - 10 x max(0, mistakes - 5% of typed words)] / 10 min; min 35 wpm (EN) / 30 wpm (HI)\nBackspace :: Disable (not specified)\nHighlighting :: Disable (not specified; paper-to-screen practice)\nNature :: Qualifying Skill Test (no merit marks)"},
        {"SSB",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net speed qualifying (no fixed % cap)\nError/Penalty :: Mistakes up to 5% of typed words ignored; -10 words per extra mistake\nScoring :: Net WPM = [typed words - 10 x max(0, mistakes - 5% of typed words)] / 10 min; min 35 wpm (EN) / 30 wpm (HI)\nBackspace :: Disable (not specified)\nHighlighting :: Disable (not specified; paper-to-screen practice)\nNature :: Qualifying Skill Test (no merit marks)"},
        {"ITBP",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net speed qualifying (no fixed % cap)\nError/Penalty :: Mistakes up to 5% of typed words ignored; -10 words per extra mistake\nScoring :: Net WPM = [typed words - 10 x max(0, mistakes - 5% of typed words)] / 10 min; min 35 wpm (EN) / 30 wpm (HI)\nBackspace :: Restricted (not specified; current word only)\nHighlighting :: Disable (not specified; paper-to-screen practice)\nNature :: Qualifying Skill Test (no merit marks)"},
        {"Delhi Police",
         "English/Hindi :: 2000/1750 Keystroke in 10 min.\nSpeed/Acc :: 30/25wpm (2000/1750 strokes) with 10-25 merit marks by speed slab\nError/Penalty :: Each mistake deducts 1 wpm (10 words) from tentative speed\nScoring :: <EN>Tentative WPM = (gross strokes / 5) / 10; marks 10/12/15/18/21/25 for 30/31-35/36-40/41-45/46-50/>50 wpm</EN><HI>Tentative WPM = (gross strokes / 5) / 10; marks 10/12/15/18/21/25 for 25/26-30/31-35/36-40/41-45/>45 wpm</HI>; formatting test separate qualifying\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: Merit Skill Test (25 speed marks + separate formatting test)"},
    });
    addExam("CBSE", "#f3e5f5", {
        {"Junior Assistant",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net WPM qualifying (no fixed % cap)\nError/Penalty :: No free buffer; wrong words excluded from Net WPM (no separate -10 penalty)\nScoring :: Gross WPM = (correct + incorrect) / 10; Net WPM = correct / 10; result = Net WPM; qualifying only\nBackspace :: Allowed (unrestricted edit mode)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (no marks; duration not specified)"},
    });
    addExam("SSC", "#fce4ec", {
        {"CGL (DEST)",
         "English :: 2000 Keystroke in 15 min.\nSpeed/Acc :: 27wpm (8000 KDPH) with Category error cap 20% (UR) / 25% (OBC-EWS) / 30% (SC-ST)\nError/Penalty :: Weighted mistakes = full + 0.5 x half; normal cap 20% (UR) / 25% (OBC-EWS) / 30% (SC-ST); higher standard for some posts\nScoring :: Qualifying only (no merit marks); 2000 key depressions in 15 min (~8,000 KDPH / 27 wpm); higher standard fixed by SSC for DEST/CPT posts\nBackspace :: Allowed (revision allowed)\nHighlighting :: Disable (not specified)\nNature :: Qualifying DEST Module (mandatory)"},
        {"CHSL (LDC/JSA)",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Error cap 7% (UR) / 10% (OBC-EWS-others)\nError/Penalty :: Full mistake = omission/substitution/addition/spelling/repetition; half = spacing/punctuation/transposition; UR <=7%, others <=10% error\nScoring :: Qualifying only; errors counted to 2 decimals; correction/revision allowed, passage need not be repeated; Tab at paragraph starts\nBackspace :: Allowed (via revision/correction)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (LDC/JSA)"},
    });
    addExam("CSIR", "#e0f2f1", {
        {"JSA",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Error allowance 5% (UR-EWS-OBC-SC-OH-VH) / 7% (ST-HH-Ex-SM)\nError/Penalty :: Mistakes up to 5% (UR/EWS/OBC/SC/OH/VH) or 7% (ST/HH/Ex-SM) ignored; net WPM = words/10 - excess mistakes\nScoring :: Net WPM = (typed words / 10) - excess mistakes; e.g. 320 words, 19 mistakes at 5% = 16 ignored -> 29 wpm; qualifying only\nBackspace :: Disable (BS/Delete off)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test"},
    });
    addExam("DDA", "#fff9c4", {
        {"JSA",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net speed qualifying (no fixed % cap)\nError/Penalty :: No free errors; every incorrect word costs 10 words in speed calculation\nScoring :: Net WPM = [(gross strokes / 5) - (incorrect words x 10)] / 10; e.g. 1850 strokes, 5 wrong = 32 wpm; qualifying only\nBackspace :: Allowed (BS/arrows allowed)\nHighlighting :: Enable (current word; wrong red; corrected green)\nNature :: Qualifying Skill Test (out-of-order typing counts wrong)"},
        {"ASO",
         "English :: 2625 Keystroke in 15 min.\nSpeed/Acc :: 35wpm (10500 KDPH) with Net speed qualifying (no fixed % cap)\nError/Penalty :: English only; no free errors; every incorrect word costs 10 words in speed\nScoring :: Net WPM = [(gross strokes / 5) - (incorrect words x 10)] / 15; min 35 wpm; qualifying only\nBackspace :: Allowed (BS/arrows allowed)\nHighlighting :: Enable (current word; wrong red; corrected green)\nNature :: Qualifying Skill Test (ASO; English only)"},
    });
    addExam("DSSSB", "#fbe9e7", {
        {"JJA (Courts)",
         "English :: 2000 Keystroke in 10 min.\nSpeed/Acc :: 40wpm (12000 KDPH) with Net speed qualifying (accuracy-based; no fixed % cap)\nError/Penalty :: No published penalty formula; speed judged on accuracy in DSSSB 802/24\nScoring :: English only (graduate); 2000 strokes / 10 min = 40 wpm; qualifying Tier-III for Tier-IV; may restart if finished early; final merit Tier-II + interview\nBackspace :: Allowed (not specified in 802/24)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (Tier-III; final merit Tier-II + interview)"},
        {"Junior Asst / LDC",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net WPM qualifying (no fixed % cap)\nError/Penalty :: No free buffer; -2 words (10 strokes) per error (DSSSB post 02/17 formula)\nScoring :: Net WPM = (strokes / 5 - errors x 2) / 10 min; e.g. 1978 strokes, 27 errors = 34.16 wpm (fails 35); qualifying only\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (screen-to-screen)"},
    });
    addExam("KVS/NVS", "#e8eaf6", {
        {"KVS JSA",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with Net typing speed qualifying (no fixed % cap)\nError/Penalty :: No published error penalty formula; wrong words excluded from net speed\nScoring :: KVS JSA: net typing speed as above; CPT 100 marks (min 40%); merit from Tier-2 subject to skill test; duration/passage not specified in notice\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (KVS JSA; CPT min 40%)"},
        {"NVS JSA",
         "English/Hindi :: 1500/1250 Keystroke in 10 min.\nSpeed/Acc :: 30/25wpm (9000/7500 KDPH) with Net typing speed qualifying (no fixed % cap)\nError/Penalty :: No published error penalty formula; wrong words excluded from net speed\nScoring :: NVS JSA: net typing speed as above; merit from Tier-2 subject to skill test; duration/passage not specified in notice\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (NVS JSA)"},
    });
    addExam("RRB", "#efebe9", {
        {"NTPC",
         "English/Hindi :: 1500/1250 Keystroke in 10 min.\nSpeed/Acc :: 30/25wpm (300/250 min words) with Net speed qualifying (no fixed % cap)\nError/Penalty :: Total = full + 0.5 x half mistakes; final mistakes = total - 5% of words typed; each final mistake -10 words\nScoring :: Speed = [words typed - (final mistakes x 10)] / 10 min; >=300 words (EN) / 250 words (HI) mandatory; may retype once from start; 1-min practice included\nBackspace :: Disable (no editing tools)\nHighlighting :: Disable (not specified)\nNature :: Qualifying CBTST (some 2026 cycles dispensed with CBTST)"},
    });
    addExam("Madhya Pradesh", "#e1f5fe", {
        {"Police ASI/LDC",
         "Hindi :: 3000 Keystroke in 30 min.\nSpeed/Acc :: 20wpm (600 words approx) with Error% = weighted mistakes / total words x 100 (no fixed % cap)\nError/Penalty :: Error% = (full + 0.5 x half mistakes) x 100 / total passage words; multiple errors in one word count once\nScoring :: Two 600-word passages, 30 min each, 50 marks each (100 total); min 30/100; marks added to final merit; conversion formula not published; 2026 rulebook lists ASI (Ministerial) only, no LDC\nBackspace :: Restricted (not published; current word only)\nHighlighting :: Disable (not published)\nNature :: Qualifying Practical (min 30/100; ASI Ministerial)"},
        {"CPCT",
         "English/Hindi :: 2250/1500 Keystroke in 15 min.\nSpeed/Acc :: 30/20wpm (2250/1500 target) with Accuracy = NWPM x 100 / GWPM (no % cutoff)\nError/Penalty :: No full/half error rule; only NWPM is printed; erased chars excluded from KSC\nScoring :: <EN>Scaled score: 30-40=50%, 41-50=60%, 51-60=70%, 61-70=80%, 71-80=90%, 81+=100%</EN><HI>Scaled score: 20-25=50%, 26-30=60%, 31-35=70%, 36-40=80%, 41-50=90%, 51+=100%</HI>; NWPM = correct words / 15 min; GWPM = (correct + incorrect) / 15 min\nBackspace :: Allowed (unrestricted; erased chars excluded from KSC)\nHighlighting :: Disable (not specified)\nNature :: Scorecard Certification (75 MCQ pass 38 + both typing tests)"},
    });
    addExam("Maharashtra (MPSC)", "#e3f2fd", {
        {"Clerk / Tax Asst",
         "English :: 2000 Keystroke in 10 min.\nSpeed/Acc :: 40wpm (400 words) with Error cap 7% (UR) / 10% (reserved-EWS)\nError/Penalty :: One mistake = one error (English capitalisation counts); UR <=7%, reserved/EWS <=10%; 236 typed = 219 (UR) / 212 (others) net\nScoring :: Legacy 2023 test: first 2,000 English keys / 10 min (Marathi 1,500 / 30 wpm legacy); 2026 typing test cancelled (merit from Mains; certificate check: Tax Asst Marathi 30 + English 40 wpm; Clerk Marathi 30 or English 40)\nBackspace :: Allowed (legacy; arrows/navigation banned)\nHighlighting :: Enable (legacy green/red; notices conflict)\nNature :: Typing test cancelled for 2026 Group C (merit from Mains)"},
    });
    addExam("Rajasthan RSSB", "#f1f8e9", {
        {"LDC/JA",
         "English/Hindi :: 2500/2000 Keystroke in 10 min.\nSpeed/Acc :: 18-50/14.4-40wpm (min 9/25 marks) with 0.05 (EN) / 0.0625 (HI) per correct word\nError/Penalty :: No negative marks; only correct words score; SC/ST 5% relaxation on min 9/25\nScoring :: <EN>25 marks = correct words x 0.05 (max 500 words)</EN><HI>25 marks = correct words x 0.0625 (max 400 words)</HI>; four 10-min papers (both language typing + Word/Excel efficiency), min 9/25 each; 100 added to Phase I 200 merit\nBackspace :: Restricted (current word only until Space/Enter)\nHighlighting :: Disable (not stated)\nNature :: Merit Skill Test (Phase II 100 added to merit; min 9/25 each paper)"},
        {"IA (Suchna Sahayak)",
         "English/Hindi :: 1500/1500 Keystroke in 15 min.\nSpeed/Acc :: 20/20wpm (300/300 words) with net correct speed >= 20wpm in both\nError/Penalty :: Only correct words count; net correct speed >= 20wpm mandatory in each language\nScoring :: 15 min per language with 5-min gap; 300-word passage; correct words / 15 min >= 20; qualifying only (no merit marks)\nBackspace :: Restricted (until Space; reported)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (both language papers compulsory; no merit marks)"},
        {"NHM (DEO/Asst)",
         "English/Hindi :: 2625/2625 Keystroke in 15 min.\nSpeed/Acc :: 35/35wpm (525/525 words approx) with 35 CWPM minimum in both\nError/Penalty :: Only correct words score; retyping/extra words not counted; no edit after confirmation\nScoring :: 25 marks per language (50 total) = 0.02 x correct words; min 35 CWPM (525 correct words = 10.5 marks) each; passage 1,250 words; added to 450 written = 500 merit; DEO post only\nBackspace :: Restricted (until Space)\nHighlighting :: Disable (not specified)\nNature :: Merit Skill Test (DEO only; typing marks added to written merit)"},
    });
    addExam("Uttarakhand", "#fff8e1", {
        {"RO (UKPSC)",
         "English/Hindi :: 1333/667 Keystroke in 10 min.\nSpeed/Acc :: 27/14wpm (8000/4000 KDPH) with 5% error relaxation after min keys (net KDPH)\nError/Penalty :: 5% errors ignored only after min keys typed; -5 correct keystrokes per extra wrong stroke; net KDPH\nScoring :: <EN>RO English: min 8,000 KDPH (1,333 keys); Net KDPH = [gross - 5 x extra wrong keys] / time x 60; Hindi mandatory, English preferential</EN><HI>RO Hindi: min 4,000 KDPH (667 keys); Net KDPH = [gross - 5 x extra wrong keys] / time x 60; Hindi mandatory</HI>\nBackspace :: Allowed\nHighlighting :: Disable (not specified); <HI>wrong key shows 0</HI><EN>wrong key shows x</EN>\nNature :: Qualifying Skill Test (Hindi mandatory; English preferential)"},
        {"ARO (UKPSC)",
         "English/Hindi :: 1500/667 Keystroke in 10 min.\nSpeed/Acc :: 30/14wpm (9000/4000 KDPH) with 5% error relaxation after min keys (net KDPH)\nError/Penalty :: 5% errors ignored only after min keys typed; -5 correct keystrokes per extra wrong stroke; net KDPH\nScoring :: <EN>ARO English: min 9,000 KDPH (1,500 keys); Net KDPH = [gross - 5 x extra wrong keys] / time x 60; English preferential</EN><HI>ARO Hindi: min 4,000 KDPH (667 keys); Net KDPH = [gross - 5 x extra wrong keys] / time x 60; Hindi mandatory</HI>\nBackspace :: Allowed\nHighlighting :: Disable (not specified); <HI>wrong key shows 0</HI><EN>wrong key shows x</EN>\nNature :: Qualifying Skill Test (Hindi mandatory; English preferential)"},
        {"APS (UKPSC)",
         "English/Hindi :: 1500/1333 Keystroke in 10 min.\nSpeed/Acc :: 30/27wpm (9000/8000 KDPH) with Min net KDPH mandatory (no 5% relaxation in 2024 rules)\nError/Penalty :: No 5% relaxation or -5 keystroke rule in 2024 instructions; below minimum KDPH is ineligible\nScoring :: <EN>15 marks: English 9000-10499=10, 10500-11999=11, 12000-13499=12, 13500-14999=13, 15000-16499=14, 16500+=15; below 9000 ineligible; Phase-1 merit</EN><HI>15 marks: Hindi 8000-8999=10, 9000-10499=11, 10500-11999=12, 12000-13499=13, 13500-14999=14, 15000+=15; below 8000 ineligible; Phase-1 merit</HI>\nBackspace :: Allowed\nHighlighting :: Disable (not specified); <HI>wrong key shows 0</HI><EN>wrong key shows x</EN>\nNature :: Merit Skill Test (Phase-1 marks by net KDPH slab)"},
        {"UKSSSC (JA/Clerk)",
         "English/Hindi :: 833/667 Keystroke in 10 min.\nSpeed/Acc :: 17/14wpm (5000/4000 KDPH) with 5% error relaxation after min keys\nError/Penalty :: 5% errors ignored only after min keys typed; -5 correct keystrokes per extra wrong stroke; net KDPH\nScoring :: <EN>English: min 5,000 KDPH (833 keys, preferential); Net KDPH = gross - 5 x extra wrong keys; reported rules</EN><HI>Hindi: min 4,000 KDPH (667 keys, mandatory); Net KDPH = gross - 5 x extra wrong keys; reported rules</HI>\nBackspace :: Allowed\nHighlighting :: Enable (word highlight; wrong key X; reported)\nNature :: Qualifying Skill Test (Hindi mandatory; English preferential)"},
    });
    addExam("Uttar Pradesh UPSSSC", "#f3e5f5", {
        {"Junior Assistant",
         "English/Hindi :: 750/625 Keystroke in 5 min.\nSpeed/Acc :: 30/25wpm (750/625 keys) with Net speed qualifying (no fixed % cap)\nError/Penalty :: Full=1, half=0.5 error; first 5 errors free; penalty = (errors - 5) x 5 words from gross\nScoring :: Gross words = keys / 5; Net WPM = [gross words - (errors - 5) x 5] / 5 min; min 30 wpm (EN) / 25 wpm (HI); passage not repeated\nBackspace :: Restricted (current + previous word; 2-word lock)\nHighlighting :: Enable (live word/error red-green; auto-scroll)\nNature :: Qualifying Skill Test (both language papers compulsory; no merit marks)"},
        {"Computer Assistant",
         "Hindi :: 625 Keystroke in 5 min.\nSpeed/Acc :: 25wpm (625 keys target) with Net speed qualifying (no fixed % cap)\nError/Penalty :: Reported Hindi-only typing test; exact error formula not published\nScoring :: Hindi typing 25 wpm for 5 min (625 keys); qualifying only; UPPSC Advt A-4/E-1/2025 (reported; not fully verified)\nBackspace :: Restricted (not specified)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (Hindi only; reported)"},
        {"RO/ARO (UPPSC ARO)",
         "Hindi :: 625 Keystroke in 5 min.\nSpeed/Acc :: 25wpm (min 125 words) with 5% error relaxation if >=125 words typed\nError/Penalty :: 5% error relaxation only if >=125 words typed; excess errors x 5 words deducted (reported)\nScoring :: Net WPM = (total words - excess errors x 5) / 5 min; 25wpm / min 125 words required (reported; official duration/formula unpublished); no merit marks\nBackspace :: Restricted (current word until Space)\nHighlighting :: Enable (error markers; reported)\nNature :: Qualifying Skill Test (ARO only; RO exempt; no merit marks)"},
    });
    addExam("Bihar", "#e0f7fa", {
        {"BSSC Inter Level",
         "English/Hindi :: 1750/1500 Keystroke in 10 min.\nSpeed/Acc :: 35/30wpm (10500/9000 KDPH) with 98.5%Acc. (HI) / 93% (EN) Approx\nError/Penalty :: 1.5% (Hindi) / 7% (English) error cap; disqualification beyond limit (reported)\nScoring :: <EN>Qualifying only; net speed = correct words / 10 min (min 35 wpm); error cap reported 7%; formula not published</EN><HI>Qualifying only; net speed = correct words / 10 min (min 30 wpm); error cap reported 1.5%; formula not published</HI>\nBackspace :: Allowed (not published)\nHighlighting :: Disable (not published)\nNature :: Qualifying Skill Test (not published; reported practice standard)"},
        {"BPSSC",
         "English/Hindi :: 1500/1500 Keystroke in 10 min.\nSpeed/Acc :: 30/30wpm with 95%Acc. (HI) / 90% (EN) Approx\nError/Penalty :: 5% error (Hindi) / 10% (English) allowed (reported)\nScoring :: 25 marks per language (50 total); min 10 of 25 in each; 50 marks added to merit; exact error-to-marks formula not published\nBackspace :: Allowed\nHighlighting :: Disable (not specified)\nNature :: Merit Skill Test (Steno/Clerk; 25 + 25 marks)"},
        {"Beltron DEO",
         "English/Hindi :: 1500/1250 Keystroke in 10 min.\nSpeed/Acc :: 30/25wpm (1500/1250 keys) with Net correct-word speed (no fixed % cap)\nError/Penalty :: Only correct words count; no published error formula; speed relaxation 10% (women/SC/ST), 15% (PwD)\nScoring :: Net correct-word speed min 30 wpm (EN) / 25 wpm (HI); typing after MCQ; no published marks formula\nBackspace :: Allowed (not published)\nHighlighting :: Disable (not published)\nNature :: Qualifying / Panel Skill Test (no published marks)"},
        {"Vidhan Parishad",
         "English/Hindi :: 1500/1500 Keystroke in 10 min.\nSpeed/Acc :: 30/30wpm (1500/1500 keys) with Max 1.5% error (98.5%Acc.)\nError/Penalty :: Max 1.5% error relaxation; disqualified beyond limit; exact formula not published\nScoring :: 30 wpm each in English and Hindi; DEO also min 8,000 KDPH; reported: 50 marks per language + 100-mark MS Office test; formula not published\nBackspace :: Restricted (current word / after space; reported)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test (DEO: 8,000 KDPH also)"},
        {"Jeevika",
         "English/Hindi :: 1000/750 Keystroke in 5 min.\nSpeed/Acc :: 40/30wpm (1000/750 keys) with 98.5%Acc. (1.5% inaccuracy) Approx\nError/Penalty :: Max 1.5% inaccuracy allowed; marks deducted proportionally per mistake (formula not published)\nScoring :: <EN>English: 200 words / 5 min, 5 marks</EN><HI>Hindi: 150 words / 5 min, 5 marks</HI>; total 10 marks; proportional deduction (formula not published)\nBackspace :: Allowed (not published)\nHighlighting :: Disable (not published)\nNature :: Merit Skill Test (10 marks total; reported)"},
    });
    addExam("Allahabad High Court", "#f1f1f1", {
        {"RO/ARO",
         "English :: 2500 Keystroke in 20 min.\nSpeed/Acc :: 25wpm (500 words) with 50% Score (min 25/50) Approx\nError/Penalty :: -0.1 mark per full mistake; omission/spelling/punctuation = full mistake; extra words ignored\nScoring :: Score = 50 - 0.1 x mistakes; min 25/50 and 25wpm net; 50 marks added to final merit (Stage-II+III)\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: 50 Merit Marks (added to final merit; Stage-II+III)"},
        {"Junior Assistant",
         "English/Hindi :: 1500/1250 Keystroke in 10 min.\nSpeed/Acc :: 30/25wpm (300/250 words) with 40% Score (min 10/25) Approx\nError/Penalty :: -0.0833 mark per mistake (EN) / -0.1 mark per mistake (HI) (min 10/25 each); full mistakes = omission/spelling/punctuation; extra words ignored\nScoring :: 25 marks per language: 25 - penalty x full mistakes; net speed = correct words / time; total 50 merit marks (25 per language)\nBackspace :: Allowed (corrections allowed)\nHighlighting :: Disable (not specified)\nNature :: 50 Merit Marks (25 per language; added to merit)"},
    });
    addExam("Courts", "#f9fbe7", {
        {"Patna HC",
         "English/Hindi :: 2000/1500 Keystroke in 10 min.\nSpeed/Acc :: 40/30wpm (400/300 words) with 90%Acc. (EN) / 85% (HI) Approx\nError/Penalty :: 10% (EN) / 15% (HI) error limit; disqualification beyond limit; no per-error marks formula published\nScoring :: 100 marks per language included in merit (with other parts/interview); net speed = correct words / 10 min; accuracy requirement as per Speed row\nBackspace :: Allowed (fully enabled)\nHighlighting :: Disable (not specified)\nNature :: Merit Skill Test (100 marks per language in merit)"},
        {"Delhi HC (JJA)",
         "English :: 1750 Keystroke in 10 min.\nSpeed/Acc :: 35wpm (350 words) with 97%Acc. (max 3% mistakes) Approx\nError/Penalty :: Max 3% mistakes allowed; disqualified beyond 3%; penalty formula not published\nScoring :: Qualifying only; 35wpm (~1,750 key depressions / 350 words) in 10 min; no marks in merit\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: Qualifying Skill Test"},
        {"Uttarakhand HC",
         "English/Hindi :: 1500/1250 Keystroke in 10 min.\nSpeed/Acc :: 30/25wpm (300/250 words) with <EN>English qualifying (NTA 2024)</EN><HI>Hindi merit (NTA 2024)</HI>\nError/Penalty :: <EN>-0.2 mark per English mistake; English test qualifying</EN><HI>-0.240 mark per Hindi mistake; Hindi marks count in merit</HI>\nScoring :: <EN>60 marks: Score = 60 - 0.2 x English mistakes; English test is qualifying</EN><HI>60 marks: Score = 60 - 0.240 x Hindi mistakes; Hindi marks count in merit</HI>\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: English Qualifying / Hindi Merit (60 marks)"},
        {"Bombay HC",
         "English :: 2000 Keystroke in 10 min.\nSpeed/Acc :: 40wpm (400 words) with 50% Score (min 10/20) Approx\nError/Penalty :: -0.25 mark per mistake (-1 per 4 mistakes); min 10/20\nScoring :: Score = 20 - 0.25 x mistakes; min 10/20; 20 merit marks added to selection; test details reported (official notice not located)\nBackspace :: Disable (reported)\nHighlighting :: Disable (not specified)\nNature :: 20 Merit Marks (added to selection)"},
        {"Rajasthan HC",
         "English/Hindi :: 667/667 Keystroke in 5 min.\nSpeed/Acc :: 27/27wpm (8000 KDPH) with No fixed % cap (score = 20/8000 x net KDPH)\nError/Penalty :: No negative marks; speed score = (20/8000) x net KDPH (max 25); min 22.5/25 each paper UR (20/25 SC-ST-PwD)\nScoring :: Speed: 25 marks per language (50 total); efficiency: 50 marks (20 min Word/Excel); 100 marks in final merit; UR min 22.5/25 each speed paper + 22.5/50 efficiency (SC-ST-PwD 20)\nBackspace :: Restricted (current word only; 2017 notice disabled)\nHighlighting :: Disable (not specified)\nNature :: 100 Merit Marks (50 Speed + 50 Efficiency)"},
        {"Telangana HC",
         "English :: 2250 Keystroke in 10 min.\nSpeed/Acc :: 45wpm (450 words) with Qualifying 40% (OC-EWS) / 35% (BC) / 30% (SC-ST-PH)\nError/Penalty :: 1 mark deducted per full mistake (reported); official error limit/formula not published\nScoring :: 100 marks total; qualifying 40% (OC-EWS) / 35% (BC) / 30% (SC-ST-PH); merit role not specified\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: Merit / Qualifying Skill Test (100 marks)"},
        {"Andhra Pradesh HC",
         "English :: 2250 Keystroke in 10 min.\nSpeed/Acc :: 45wpm (450 words) with Qualifying 40% (OC-EWS) / 35% (BC) / 30% (SC-ST-PH)\nError/Penalty :: No marks-per-error formula; NWPM = correct words / min; accuracy = NWPM x 100 / GWPM\nScoring :: 50-mark typing skill test; final merit solely from typing marks; qualifying 40% (OC-EWS) / 35% (BC) / 30% (SC-ST-PH)\nBackspace :: Allowed (Aug-2023 notice; Apr-2023 said disabled)\nHighlighting :: Disable (not specified)\nNature :: 50 Merit Marks (typing marks form final merit)"},
        {"Supreme Court (JCA)",
         "English :: 1750 Keystroke in 10 min.\nSpeed/Acc :: 35wpm (350 words) with 97%Acc. (max 3% mistakes) Approx\nError/Penalty :: -2.273 marks (25/11) per full mistake; max 3% mistakes (~11 words); min 25/50\nScoring :: Score = 50 - (25/11) x mistakes (0-11 mistakes: 50 down to 25); 3 mistakes = 43.18 cut-off for next stage; min 25/50\nBackspace :: Allowed (not specified)\nHighlighting :: Disable (not specified)\nNature :: Qualifying + Merit (50 marks; min 25/50; 43.18 cut-off next stage)"},
    });

    const auto& tbl = scoreTable();
    for (auto& e : g_exams) {
        for (auto& se : e.subExams) {
            auto it = tbl.find(e.name + "|" + se.name);
            if (it != tbl.end()) se.score = it->second;
            else {
                se.score = fallbackRule();
                SDL_Log("ExamConfig: no scoring rule for %s | %s", e.name.c_str(), se.name.c_str());
            }
        }
    }
}
int findExam(const std::string& name) {
    for (size_t i = 0; i < g_exams.size(); i++) if (g_exams[i].name == name) return (int)i;
    return -1;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
std::vector<std::string> splitStr(const std::string& s, const std::string& d) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (true) {
        size_t f = s.find(d, pos);
        if (f == std::string::npos) { out.push_back(s.substr(pos)); break; }
        out.push_back(s.substr(pos, f - pos));
        pos = f + d.size();
    }
    return out;
}
int toInt(std::string s) {
    s.erase(std::remove(s.begin(), s.end(), ','), s.end());
    try { return std::stoi(s); } catch (...) { return 0; }
}

std::optional<int> parseKeystrokesFromDescription(const std::string& description, const std::string& language) {
    static const std::regex splitRe(R"(^([\d,]+)\s*/\s*([\d,]+))");
    static const std::regex singleRe(R"(([\d,]+))");
    for (auto& line : splitStr(description, "\n")) {
        auto parts = splitStr(line, "::");
        if (parts.size() == 2) {
            std::string value = trim(parts[1]);
            std::smatch m;
            if (std::regex_search(value, m, splitRe)) {
                int left = toInt(m[1].str()), right = toInt(m[2].str());
                return language == "en" ? left : right;
            }
            if (std::regex_search(value, m, singleRe)) {
                if (language == "en") return toInt(m[1].str());
                return toInt(m[1].str());
            }
        }
    }
    return std::nullopt;
}

bool descriptionHasHindi(const std::string& description) {
    static const std::regex re(R"(^[\d,]+\s*/\s*[\d,]+)");
    for (auto& line : splitStr(description, "\n")) {
        auto parts = splitStr(line, "::");
        if (parts.size() == 2) {
            std::string kl = lowerStr(trim(parts[0]));
            std::smatch m;
            std::string v = trim(parts[1]);
            if (kl == "hindi") return true;
            if ((kl == "english/hindi" || kl == "hindi/english") && std::regex_search(v, m, re)) return true;
        }
    }
    return false;
}

bool descriptionHasEnglish(const std::string& description) {
    auto lines = splitStr(description, "\n");
    if (!lines.empty()) {
        auto parts = splitStr(lines[0], "::");
        if (!parts.empty() && lowerStr(trim(parts[0])) == "hindi") return false;
    }
    return true;
}

struct DescFields {
    std::string keystrokesLabel, keystrokes, speed, accuracy, time, penalty, score, backspace, highlight, nature;
};

DescFields parseDescriptionFields(const std::string& description) {
    DescFields f;
    static const std::regex reTime(R"(in\s+(\d+\s*min(?:ute)?s?))", std::regex::icase);
    static const std::regex reInTime(R"(\s*in\s+\d+\s*min.*$)", std::regex::icase);
    static const std::regex reAcc(R"(with\s+([^\n]+))", std::regex::icase);
    static const std::regex reWithAcc(R"(\s*with\s+.*$)", std::regex::icase);
    for (auto& line : splitStr(description, "\n")) {
        auto parts = splitStr(line, "::");
        if (parts.size() != 2) continue;
        std::string k = trim(parts[0]), kl = lowerStr(k), v = trim(parts[1]);
        std::smatch m;
        if (kl == "english/hindi" || kl == "english" || kl == "hindi") {
            f.keystrokesLabel = (kl == "english/hindi") ? "Keystrokes" : ("Keystrokes (" + k + ")");
            if (std::regex_search(v, m, reTime)) f.time = m[1].str();
            f.keystrokes = trim(std::regex_replace(v, reInTime, ""));
        } else if (kl.find("speed") != std::string::npos) {
            if (std::regex_search(v, m, reAcc)) f.accuracy = trim(m[1].str());
            f.speed = trim(std::regex_replace(v, reWithAcc, ""));
        } else if (kl.find("error") != std::string::npos || kl.find("penalty") != std::string::npos) {
            f.penalty = v;
        } else if (kl.find("scor") != std::string::npos) {
            f.score = v;
        } else if (kl.find("backspace") != std::string::npos) {
            f.backspace = v;
        } else if (kl.find("highlight") != std::string::npos) {
            f.highlight = v;
        } else if (kl == "nature" || kl == "type") {
            f.nature = v;
        }
    }
    return f;
}

// -----------------------------------------------------------------------------
// Per-Language Description Localization
// Takes a combined English/Hindi description and returns only the selected
// language's values. Only true EN/HI pairs are split; category splits like
// "(UR) / (OBC-EWS) / (SC-ST)", "full / half", "min 9/25 marks" and
// "(OC 40% / BC 35%)" are preserved verbatim.
// -----------------------------------------------------------------------------
std::string langCode(const std::string& tag) {
    std::string t = lowerStr(trim(tag));
    if (t == "en" || t == "eng" || t == "english") return "en";
    if (t == "hi" || t == "hin" || t == "hindi") return "hi";
    return "";
}

std::string cleanSpaces(const std::string& in) {
    std::string out;
    bool prevSpace = true;
    for (char c : in) {
        if (std::isspace((unsigned char)c)) {
            if (!out.empty() && !prevSpace) out.push_back(' ');
            prevSpace = true;
        } else {
            out.push_back(c);
            prevSpace = false;
        }
    }
    out = trim(out);
    std::string res;
    res.reserve(out.size());
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == ' ' && i + 1 < out.size() &&
            (out[i + 1] == ',' || out[i + 1] == '.' || out[i + 1] == ';' || out[i + 1] == ':' || out[i + 1] == ')'))
            continue;
        res.push_back(out[i]);
    }
    return res;
}

std::string localizeKeystrokeValue(const std::string& v, const std::string& lang) {
    static const std::regex re(R"(^\s*([\d,]+)\s*/\s*([\d,]+)(.*)$)");
    std::smatch m;
    if (std::regex_search(v, m, re)) {
        return (lang == "hi" ? m[2].str() : m[1].str()) + m[3].str();
    }
    return v;
}

std::string localizeSpeedPart(const std::string& s, const std::string& lang) {
    static const std::regex reWpm(
        R"(([0-9]+(?:\.[0-9]+)?(?:-[0-9]+(?:\.[0-9]+)?)?)\s*/\s*([0-9]+(?:\.[0-9]+)?(?:-[0-9]+(?:\.[0-9]+)?)?)(?=\s*wpm))",
        std::regex::icase);
    static const std::regex reParen(
        R"(\(\s*([0-9][0-9.,]*(?:-[0-9][0-9.,]*)?)\s*/\s*([0-9][0-9.,]*(?:-[0-9][0-9.,]*)?)([^)]*)\))");
    std::string out = s;
    std::smatch m;
    if (std::regex_search(out, m, reWpm)) {
        std::string chosen = (lang == "hi" ? m[2].str() : m[1].str());
        out = m.prefix().str() + chosen + m.suffix().str();
    }
    std::string res;
    size_t last = 0;
    for (auto it = std::sregex_iterator(out.begin(), out.end(), reParen); it != std::sregex_iterator(); ++it) {
        const std::smatch& pm = *it;
        res.append(out.substr(last, (size_t)(pm.position() - last)));
        std::string chosen = (lang == "hi" ? pm[2].str() : pm[1].str());
        res += "(" + chosen + pm[3].str() + ")";
        last = (size_t)(pm.position() + pm.length());
    }
    res.append(out.substr(last));
    return res;
}

std::string localizeAccPart(const std::string& s, const std::string& lang) {
    static const std::regex re(
        R"(^\s*([0-9.]+%)\s*(?:Acc\.)?\s*\((EN|HI|English|Hindi)\)\s*/\s*([0-9.]+%)\s*(?:Acc\.)?\s*\((EN|HI|English|Hindi)\)(.*)$)",
        std::regex::icase);
    std::smatch m;
    if (std::regex_search(s, m, re)) {
        std::string t1 = langCode(m[2].str()), t2 = langCode(m[4].str());
        std::string pct = m[1].str();
        if (t1 == lang) pct = m[1].str();
        else if (t2 == lang) pct = m[3].str();
        return cleanSpaces(pct + "Acc." + m[5].str());
    }
    return s;
}

std::string localizeExplicitLang(const std::string& v, const std::string& lang);

std::string localizeSpeedAccValue(const std::string& v, const std::string& lang) {
    static const std::regex reWith(R"(\s+with\s+)", std::regex::icase);
    std::smatch m;
    if (std::regex_search(v, m, reWith)) {
        std::string acc = localizeAccPart(m.suffix().str(), lang);
        acc = localizeExplicitLang(acc, lang);
        return localizeSpeedPart(m.prefix().str(), lang) + " with " + acc;
    }
    return localizeSpeedPart(v, lang);
}

std::string localizeExplicitLang(const std::string& v, const std::string& lang) {
    static const std::regex re(
        R"(^(.*?)\((EN|HI|English|Hindi)\)\s*/\s*(.*?)\((EN|HI|English|Hindi)\)(.*)$)",
        std::regex::icase);
    static const std::regex reNum(R"(([+\-]?[0-9][0-9.,]*\s*%?))");
    std::smatch m;
    if (std::regex_search(v, m, re)) {
        std::string t1 = langCode(m[2].str()), t2 = langCode(m[4].str());
        std::string pre1 = m[1].str(), mid2 = m[3].str(), suffix = m[5].str();
        if (t1 == lang) return cleanSpaces(pre1 + suffix);
        if (t2 == lang) {
            // Keep any shared preamble before the first language's value
            // (e.g. "No negative marks; +0.05 (EN) / +0.0625 (HI) per correct word")
            // and any unit immediately following the first value (e.g. "% error").
            std::string sharedPrefix, unit;
            size_t lastPos = std::string::npos, lastLen = 0;
            for (auto it = std::sregex_iterator(pre1.begin(), pre1.end(), reNum);
                 it != std::sregex_iterator(); ++it) {
                lastPos = (size_t)(*it).position();
                lastLen = (size_t)(*it).length();
            }
            if (lastPos != std::string::npos) {
                sharedPrefix = pre1.substr(0, lastPos);
                unit = trim(pre1.substr(lastPos + lastLen));
            }
            std::string chosen = trim(mid2);
            if (!unit.empty() && lowerStr(chosen).find(lowerStr(unit)) == std::string::npos)
                chosen += " " + unit;
            return cleanSpaces(sharedPrefix + chosen + suffix);
        }
    }
    return v;
}

std::string localizeNatureValue(const std::string& v, const std::string& lang) {
    static const std::regex re(R"(([0-9][0-9,]*)\s*/\s*([0-9][0-9,]*)(\s+(?:strokes|words)))", std::regex::icase);
    std::smatch m;
    if (std::regex_search(v, m, re)) {
        std::string chosen = lang == "hi" ? m[2].str() : m[1].str();
        return m.prefix().str() + chosen + m[3].str() + m.suffix().str();
    }
    return v;
}

std::string localizeTaggedBlocks(const std::string& s, const std::string& lang) {
    static const std::regex re(R"(<(EN|HI)>([^<]*)</(EN|HI)>)", std::regex::icase);
    std::string out;
    size_t last = 0;
    bool any = false;
    for (auto it = std::sregex_iterator(s.begin(), s.end(), re); it != std::sregex_iterator(); ++it) {
        any = true;
        const std::smatch& m = *it;
        out.append(s.substr(last, (size_t)(m.position() - last)));
        if (langCode(m[1].str()) == lang) out += m[2].str();
        last = (size_t)(m.position() + m.length());
    }
    if (!any) return s;
    out.append(s.substr(last));
    return out;
}

std::string localizeDescription(const std::string& desc, const std::string& lang) {
    std::string expanded = localizeTaggedBlocks(desc, lang);
    std::string out;
    auto lines = splitStr(expanded, "\n");
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        auto parts = splitStr(line, "::");
        std::string nl = line;
        if (parts.size() == 2) {
            std::string k = trim(parts[0]), kl = lowerStr(k), v = trim(parts[1]);
            if (kl == "english/hindi") v = localizeKeystrokeValue(v, lang);
            else if (kl.find("speed") != std::string::npos) v = localizeSpeedAccValue(v, lang);
            else if (kl.find("error") != std::string::npos || kl.find("penalt") != std::string::npos ||
                     kl.find("scor") != std::string::npos) v = localizeExplicitLang(v, lang);
            else if (kl == "nature" || kl == "type") v = localizeNatureValue(v, lang);
            nl = k + " :: " + v;
        }
        if (i) out += "\n";
        out += nl;
    }
    return out;
}

// -----------------------------------------------------------------------------
// Config Memory & State
// -----------------------------------------------------------------------------
struct ConfigMemory {
    bool set = false;
    int examIdx = 0, subIdx = 0, duration = 10;
    std::string language = "en", difficulty = "advanced";
    bool useBackspace = true, highlightRunning = true, highlightWrong = true, colorHighlight = true;
    int category = 0;
    bool settingsExpanded = false;
} g_mem;

struct InternalState {
    int examIdx = 0, subIdx = 0;
    std::string language = "en", difficulty = "advanced";
    int duration = 10;
    bool useBackspace = true, highlightRunning = true, highlightWrong = true, colorHighlight = true;
    bool settingsExpanded = false, modalVisible = false;
    float scrollY = 0.f, modalScroll = 0.f;
    int category = 0;
} st;

ExamConfig::State g_pubState;
const std::vector<int> TIME_OPTIONS = {2, 5, 10, 15, 20, 25, 30, 60};
bool g_suppressPrefsSave = false;

void syncPublicAndParagraph() {
    ensureExamData();
    if (g_exams.empty()) return;
    st.examIdx = std::clamp(st.examIdx, 0, (int)g_exams.size() - 1);
    const Exam& ex = g_exams[st.examIdx];
    st.subIdx = std::clamp(st.subIdx, 0, (int)ex.subExams.size() - 1);
    const SubExam& sub = ex.subExams[st.subIdx];

    if (!descriptionHasHindi(sub.description) && st.language == "hi") st.language = "en";
    if (!descriptionHasEnglish(sub.description) && st.language == "en") st.language = "hi";

    std::string locDesc = localizeDescription(sub.description, st.language);
    auto ks = parseKeystrokesFromDescription(locDesc, st.language);
    DescFields df = parseDescriptionFields(locDesc);

    g_pubState.examIdx = st.examIdx;
    g_pubState.subIdx = st.subIdx;
    g_pubState.examName = ex.name;
    g_pubState.subExamName = sub.name;
    g_pubState.language = st.language;
    g_pubState.difficulty = st.difficulty;
    g_pubState.durationMin = st.duration;
    g_pubState.useBackspace = st.useBackspace;
    g_pubState.backspaceWordLock = (st.useBackspace && sub.rule.backspaceWordLock);
    g_pubState.highlightRunning = st.highlightRunning;
    g_pubState.highlightWrong = st.highlightWrong;
    g_pubState.colorCorrect = st.colorHighlight;
    g_pubState.colorWrong = st.colorHighlight;
    g_pubState.keystrokeTarget = ks.value_or(0);
    g_pubState.speedNote = df.speed;
    g_pubState.backspaceNote = df.backspace;
    const int nTiers = (int)sub.score.tiers.size();
    st.category = nTiers > 0 ? std::clamp(st.category, 0, nTiers - 1) : 0;
    g_pubState.category = st.category;
    g_pubState.categoryLabel = nTiers > 0 ? sub.score.tiers[st.category] : "";
    g_pubState.officialDurationMin = sub.rule.durationMin;
    g_pubState.officialBackspace = sub.rule.backspaceAllowed;
    g_pubState.penaltySummary = sub.score.chip;

    g_mem = {true, st.examIdx, st.subIdx, st.duration, st.language, st.difficulty,
             st.useBackspace, st.highlightRunning, st.highlightWrong, st.colorHighlight, st.category, st.settingsExpanded};
    if (!g_suppressPrefsSave) {
        AppPrefs::update([&](AppPrefs::State& p) {
            p.examSaved = true;
            p.examName = ex.name;
            p.subExamName = sub.name;
            p.examIdx = st.examIdx;
            p.subIdx = st.subIdx;
            p.examLanguage = st.language;
            p.examDifficulty = st.difficulty;
            p.examDuration = st.duration;
            p.examUseBackspace = st.useBackspace;
            p.examHighlightRunning = st.highlightRunning;
            p.examHighlightWrong = st.highlightWrong;
            p.examColorHighlight = st.colorHighlight;
            p.examCategory = st.category;
            p.examSettingsExpanded = st.settingsExpanded;
        });
    }

    TypingTestSetup::setExamSync(ex.name, sub.name, st.language, st.difficulty,
                                 st.duration, st.useBackspace, st.highlightRunning,
                                 st.highlightWrong, st.colorHighlight, st.colorHighlight,
                                 g_pubState.keystrokeTarget, df.speed, df.backspace);
}

void initState() {
    ensureExamData();
    const auto& pr = AppPrefs::get();
    if (g_mem.set) {
        st.examIdx = g_mem.examIdx;
        st.subIdx = g_mem.subIdx;
        st.duration = g_mem.duration;
        st.language = g_mem.language;
        st.difficulty = g_mem.difficulty;
        st.useBackspace = g_mem.useBackspace;
        st.highlightRunning = g_mem.highlightRunning;
        st.highlightWrong = g_mem.highlightWrong;
        st.colorHighlight = g_mem.colorHighlight;
        st.category = g_mem.category;
        st.settingsExpanded = g_mem.settingsExpanded;
    } else if (pr.examSaved && !g_exams.empty()) {
        int ei = pr.examName.empty() ? -1 : findExam(pr.examName);
        if (ei < 0) ei = std::clamp(pr.examIdx, 0, (int)g_exams.size() - 1);
        st.examIdx = ei;
        const auto& subs = g_exams[ei].subExams;
        int si = -1;
        if (!pr.subExamName.empty()) {
            for (int i = 0; i < (int)subs.size(); ++i) {
                if (subs[i].name == pr.subExamName) { si = i; break; }
            }
        }
        if (si < 0) si = std::clamp(pr.subIdx, 0, std::max(0, (int)subs.size() - 1));
        st.subIdx = si;
        st.duration = std::clamp(pr.examDuration, 1, 180);
        st.language = (pr.examLanguage == "hi") ? "hi" : "en";
        st.difficulty = (pr.examDifficulty == "ar") ? "ar" : (pr.examDifficulty == "standard" ? "standard" : "advanced");
        st.useBackspace = pr.examUseBackspace;
        st.highlightRunning = pr.examHighlightRunning;
        st.highlightWrong = pr.examHighlightWrong;
        st.colorHighlight = pr.examColorHighlight;
        st.category = std::max(0, pr.examCategory);
        st.settingsExpanded = pr.examSettingsExpanded;
    } else {
        int idx = findExam("SSC");
        st.examIdx = idx >= 0 ? idx : 0;
        st.subIdx = 0;
        const ExamRule& r = g_exams[st.examIdx].subExams[0].rule;
        st.duration = r.durationMin;
        st.useBackspace = r.backspaceAllowed;
        st.highlightRunning = r.highlightCurrentWord;
        st.highlightWrong = r.highlightCurrentWord;
        st.colorHighlight = r.highlightCurrentWord;
        st.language = "en";
        st.difficulty = "advanced";
        st.settingsExpanded = false;
    }
    if (st.settingsExpanded) g_anim["expand"] = 1.f;
    if (st.difficulty == "ar") ArTypingBank::refreshIfNeeded();
    st.modalVisible = false;
    g_suppressPrefsSave = !g_mem.set && !pr.examSaved;
    syncPublicAndParagraph();
    g_suppressPrefsSave = false;
}

void selectSub(int ei, int si) {
    st.examIdx = ei;
    st.subIdx = si;
    const SubExam& sub = g_exams[ei].subExams[si];
    st.duration = sub.rule.durationMin;
    st.useBackspace = sub.rule.backspaceAllowed;
    st.highlightRunning = sub.rule.highlightCurrentWord;
    st.highlightWrong = sub.rule.highlightCurrentWord;
    st.colorHighlight = sub.rule.highlightCurrentWord;
    st.category = 0;
    if (!descriptionHasHindi(sub.description) && st.language == "hi") st.language = "en";
    if (!descriptionHasEnglish(sub.description) && st.language == "en") st.language = "hi";
    syncPublicAndParagraph();
}

void handleSelectExam(int ei) {
    selectSub(ei, 0);
    st.modalVisible = false;
}

void handleSelectSub(int si) {
    selectSub(st.examIdx, si);
}

// -----------------------------------------------------------------------------
// Widgets
// -----------------------------------------------------------------------------
constexpr float TRACK_W = 48.f, TRACK_H = 28.f, THUMB = 24.f;

const ToggleWrapCache& getToggleWrap(const std::string& label, const std::string& sub, float gw) {
    FontStore& fs = fstore();
    auto& e = fs.toggleCache[label];
    if (std::fabs(e.gw - gw) > 0.5f || std::fabs(e.dens - g_dens) > 0.001f || e.sub != sub || e.label != label) {
        e.gw = gw;
        e.dens = g_dens;
        e.label = label;
        e.sub = sub;
        wrapTextLines(label, 13.5f, gw, 4, WT_MED, e.lLines);
        e.lh = (float)std::max(1, (int)e.lLines.size()) * 18.f;
        if (sub.empty()) {
            e.sLines.clear();
            e.sh = 0.f;
        } else {
            wrapTextLines(sub, 11.f, gw, 99, WT_REG, e.sLines);
            e.sh = (float)std::max(1, (int)e.sLines.size()) * 15.f;
        }
    }
    return e;
}

float toggleRowH(float w, const std::string& label, const std::string& sub, bool isLast) {
    float gw = w - TRACK_W - 14.f;
    const auto& tw = getToggleWrap(label, sub, gw);
    float gh = tw.lh + (sub.empty() ? 0.f : 3.f + tw.sh);
    return 22.f + std::max(gh, TRACK_H) + (isLast ? 0.f : 1.f);
}

float toggleRow(float x, float y, float w, const std::string& label, const std::string& sub, bool& value,
                bool isLast) {
    float gw = w - TRACK_W - 14.f;
    const auto& tw = getToggleWrap(label, sub, gw);
    float gh = tw.lh + (sub.empty() ? 0.f : 3.f + tw.sh);
    float rh = 22.f + std::max(gh, TRACK_H);

    float gy = y + 11.f + (rh - 22.f - gh) * 0.5f;
    {
        float th = textH(13.5f, false);
        SDL_Color lc = hex("#162B3D");
        for (size_t k = 0; k < tw.lLines.size(); ++k) {
            drawTextWt(tw.lLines[k], x, gy + (float)k * 18.f + (18.f - th) * 0.5f, 13.5f, lc, WT_MED);
        }
    }
    if (!tw.sLines.empty()) {
        float th = textH(11.f, false);
        float sy0 = gy + tw.lh + 3.f;
        for (size_t k = 0; k < tw.sLines.size(); ++k) {
            drawTextWt(tw.sLines[k], x, sy0 + (float)k * 15.f + (15.f - th) * 0.5f, 11.f, MUTED, WT_REG);
        }
    }

    float tx = x + w - TRACK_W, ty = y + (rh - TRACK_H) * 0.5f;
    float t = animTo("tg:" + label, value ? 1.f : 0.f, 16.f);
    SDL_Color on = hex("#30C262"), off = hex("#D5DBE3");
    fillRRectG(tx, ty, TRACK_W, TRACK_H, TRACK_H * 0.5f,
               vgrad(lerpColor(off, on, t), lerpColor(hex("#C9D0D9"), hex("#26A852"), t), ty, ty + TRACK_H));
    float thx = tx + 2.f + (TRACK_W - THUMB - 4.f) * t, thy = ty + (TRACK_H - THUMB) * 0.5f;
    softShadow(thx, thy, THUMB, THUMB, THUMB * 0.5f, 4.5f, 0.16f, 1.5f);
    fillRRect(thx, thy, THUMB, THUMB, THUMB * 0.5f, WHITE);
    if (tapped(x + w - TRACK_W - 14.f, y, TRACK_W + 14.f, std::max(44.f, rh))) {
        value = !value;
        syncPublicAndParagraph();
    }

    if (!isLast) {
        fillRect(x, y + rh, w, 1.f, rgba(18, 50, 74, 0.08f));
        return rh + 1.f;
    }
    return rh;
}

void cardLabel(float x, float y, int icon, const std::string& text) {
    drawIcon(icon, x, y + 1.5f, 14.f);
    drawTextSp(text, x + 21.f, y + (18.f - textH(11.4f, true)) * 0.5f, 11.4f, hex("#5A6E82"), true, 0.85f);
}

void drawArEmblem(float cx, float cy, float s, SDL_Color fg, bool active) {
    float bx = cx - s * 0.5f, by = cy - s * 0.5f;
    SDL_Color bg = hex("#18181B");
    SDL_Color rim = active ? rgba(255, 255, 255, 0.65f) : rgba(255, 255, 255, 0.25f);
    fillRRect(bx, by, s, s, s * 0.22f, bg);
    ringRRect(bx, by, s, s, s * 0.22f, 1.0f, rim);
    (void)fg;
    float fs = s * 0.54f;
    drawTextCxWt("AR", cx, cy - textH(fs, true) * 0.5f, fs, WHITE, WT_BOLD);
}

int segmentedN(float x, float y, float w, const std::vector<const char*>& labels, int sel,
               const std::vector<bool>& disabled, int arIdx, const std::string& key, float h = 44.f) {
    int count = (int)labels.size();
    if (count <= 0) return -1;
    const float pad = (h < 40.f) ? 3.f : 4.f;
    const float tw = (w - 2.f * pad) / (float)count, th = h - 2.f * pad;
    const float rO = std::min(14.f, h * 0.32f);
    const float rI = std::min(11.f, th * 0.34f);
    fillRRect(x, y, w, h, rO, hex("#E9EFF6"));
    ringRRect(x, y, w, h, rO, 1.25f, rgba(15, 41, 66, 0.16f));
    float t = animTo(key, (float)std::clamp(sel, 0, count - 1), 16.f);
    float tx = x + pad + t * tw;
    softShadow(tx, y + pad, tw, th, rI, 7.f, 0.16f, 2.f);
    fillRRectG(tx, y + pad, tw, th, rI, vgrad(BTN1, BTN2, y + pad, y + pad + th));
    ringRRect(tx, y + pad, tw, th, rI, 1.f, rgba(255, 255, 255, 0.20f));

    const float fs = (h < 40.f) ? 12.5f : 13.f;
    int hit = -1;
    for (int i = 0; i < count; i++) {
        float sx = x + pad + i * tw;
        float wgt = clampf(1.f - std::fabs(t - (float)i), 0.f, 1.f);
        bool dis = (i < (int)disabled.size()) ? disabled[i] : false;
        SDL_Color tc = withA(lerpColor(hex("#1E293B"), WHITE, wgt), dis ? 0.48f : 1.f);
        if (i == arIdx) {
            float icoS = 15.f, gapI = 6.f;
            float lw = textW(labels[i], fs, WT_SEMI);
            float lx0 = sx + (tw - (icoS + gapI + lw)) * 0.5f;
            drawArEmblem(lx0 + icoS * 0.5f, y + h * 0.5f, icoS, tc, wgt > 0.55f);
            drawTextWt(labels[i], lx0 + icoS + gapI, y + (h - textH(fs, true)) * 0.5f, fs, tc, WT_SEMI);
        } else {
            drawTextCxWt(labels[i], sx + tw * 0.5f, y + (h - textH(fs, true)) * 0.5f, fs, tc, WT_SEMI);
        }
        if (tapped(sx, y + pad, tw, th) && !dis) hit = i;
    }
    return hit;
}

int segmented(float x, float y, float w, const char* l0, const char* l1, int sel, bool dis0, bool dis1,
              const std::string& key, float h = 44.f) {
    return segmentedN(x, y, w, {l0, l1}, sel, {dis0, dis1}, -1, key, h);
}

// -----------------------------------------------------------------------------
// Layout helpers for the refined exam screen
// -----------------------------------------------------------------------------
std::string fitText(const std::string& s, float sz, float maxW, int wt) {
    if (maxW <= 0.f) return "";
    if (textW(s, sz, wt) <= maxW) return s;
    std::string t = s;
    while (!t.empty() && textW(t + "...", sz, wt) > maxW) {
        while (!t.empty() && ((unsigned char)t.back() & 0xC0) == 0x80) t.pop_back();
        if (!t.empty()) t.pop_back();
    }
    return t + "...";
}

// Split "a; b (c; d); e" into clauses, ignoring ';' inside brackets.
std::vector<std::string> splitClauses(const std::string& v) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0;
    auto flush = [&]() {
        std::string t = trim(cur);
        if (!t.empty()) out.push_back(t);
        cur.clear();
    };
    for (char c : v) {
        if (c == '(') depth++;
        else if (c == ')') depth = std::max(0, depth - 1);
        if (c == ';' && depth == 0) { flush(); continue; }
        cur.push_back(c);
    }
    flush();
    return out;
}

float bulletList(const std::vector<std::string>& items, float x, float y, float w, SDL_Color col, bool draw,
                 float fs = 12.5f, float lh = 17.f) {
    if (items.empty()) return 0.f;
    const bool plain = items.size() == 1;
    const float ind = plain ? 0.f : 12.f;
    float cy = y;
    for (const auto& it : items) {
        float h = textWrapped(it, x + ind, cy, fs, col, w - ind, lh, 16, WT_MED, draw);
        if (draw && !plain) fillCircle(x + 3.f, cy + lh * 0.5f, 1.9f, withA(col, 0.55f));
        cy += h + 4.f;
    }
    return cy - y - 4.f;
}

struct ChipLayout { std::vector<SDL_FRect> r; float totalH = 0.f; };

// Flow layout: chips are as wide as their text, wrap to new rows, and each row is stretched to full width.
ChipLayout layoutChips(const std::vector<std::string>& names, float maxW, float h, float gap, float fs, int wt) {
    ChipLayout L;
    L.r.resize(names.size());
    std::vector<float> w(names.size());
    for (size_t i = 0; i < names.size(); i++) w[i] = std::min(maxW, std::max(64.f, textW(names[i], fs, wt) + 28.f));
    size_t i = 0;
    float y = 0.f;
    while (i < names.size()) {
        float rowW = 0.f;
        size_t j = i;
        while (j < names.size()) {
            float add = w[j] + (j > i ? gap : 0.f);
            if (j > i && rowW + add > maxW) break;
            rowW += add;
            j++;
        }
        float extra = (maxW - rowW) / (float)(j - i);
        float x = 0.f;
        for (size_t k = i; k < j; k++) {
            float ww = w[k] + extra;
            L.r[k] = SDL_FRect{x, y, ww, h};
            x += ww + gap;
        }
        y += h + gap;
        i = j;
    }
    L.totalH = names.empty() ? 0.f : y - gap;
    return L;
}

struct SpeedTile { std::string big, unit, sub; };
SpeedTile parseSpeedTile(const std::string& speed) {
    static const std::regex re(R"(^\s*([0-9][0-9.,\-]*)\s*wpm\s*(?:\(([^)]*)\))?)", std::regex::icase);
    SpeedTile t;
    std::smatch m;
    if (std::regex_search(speed, m, re)) {
        t.big = m[1].str();
        t.unit = "WPM";
        if (m[2].matched) t.sub = trim(m[2].str());
    } else {
        t.big = "-";
    }
    return t;
}

std::string leadingNumber(const std::string& s) {
    static const std::regex re(R"(([0-9][0-9,.]*))");
    std::smatch m;
    return std::regex_search(s, m, re) ? m[1].str() : std::string();
}

struct NaturePill { std::string text; SDL_Color bg, fg; };
NaturePill naturePill(const std::string& nature) {
    const std::string n = lowerStr(nature);
    const bool merit = n.find("merit") != std::string::npos;
    const bool qual = n.find("qualif") != std::string::npos;
    if (n.find("cancel") != std::string::npos) return {"CANCELLED", hex("#E5E7EB"), hex("#4B5563")};
    if (n.find("scorecard") != std::string::npos || n.find("certif") != std::string::npos) return {"CERTIFICATION", hex("#EDE9FE"), hex("#5B3FA6")};
    if (merit && qual) return {"QUALIFYING + MERIT", hex("#E7F0DA"), hex("#3F6B1B")};
    if (merit) return {"MERIT MARKS", hex("#FFE9B8"), hex("#8A5A00")};
    if (qual) return {"QUALIFYING", hex("#DCEBFA"), hex("#1B5E92")};
    return {"SKILL TEST", hex("#E5E7EB"), hex("#4B5563")};
}

bool descriptionNeedsCaution(const std::string& desc) {
    const std::string d = lowerStr(desc);
    static const char* keys[] = {"reported", "not published", "no published", "unpublished", "not located",
                                 "not fully verified", "conflict", "formula not"};
    for (const char* k : keys) if (d.find(k) != std::string::npos) return true;
    return false;
}

void renderFrame() {
    ensureExamData();
    Exam& ex = g_exams[st.examIdx];
    const SubExam& sub = ex.subExams[st.subIdx];
    const bool modalWasOpen = st.modalVisible;
    const bool enAvail = descriptionHasEnglish(sub.description);
    const bool hiAvail = descriptionHasHindi(sub.description);
    if (!hiAvail && st.language == "hi") st.language = "en";
    if (!enAvail && st.language == "en") st.language = "hi";

    const float CX = 15.f, CW = g_W - 30.f;
    const float PADC = 14.f, IW = CW - 2.f * PADC;
    const float GAPC = 11.f;
    const float navH = 48.f;
    const bool singleCol = TypingTestSetup::isSingleColumnMode();
    const float footH = singleCol ? 68.f : 0.f;

    // Green layered gradient backdrop matching Customize Your Typing Test
    {
        fillRectG(0.f, 0.f, g_W, g_H, vgrad(hex("#0D8247"), hex("#063E21"), 0.f, g_H));
        radialGlow(g_W * 0.90f, 55.f, 180.f, rgba(255, 255, 255, 0.08f));
        radialGlow(g_W * 0.10f, g_H * 0.65f, 200.f, rgba(63, 203, 126, 0.10f));
    }

    auto card = [&](float sy, float h) {
        softShadow(CX, sy, CW, h, 20.f, 12.f, 0.20f, 5.f);
        fillRRect(CX, sy, CW, h, 20.f, WHITE);
        ringRRect(CX, sy, CW, h, 20.f, 1.3f, hex("#9EC3AE"));
    };

    // Scrolling content (NO bottom Start button footer — Start lives in Select Paragraph!)
    // Note: SDL_SetRenderScale(g_dens, g_dens) is active, and SDL3's SDL_SetRenderClipRect
    // already scales rect coordinates by renderScale — pass unscaled dp coordinates here.
    SDL_Rect clip{0, (int)std::floor(navH), (int)std::ceil(g_W), (int)std::ceil(std::max(40.f, g_H - navH - footH))};
    SDL_SetRenderClipRect(g_ren, &clip);
    setInput(!modalWasOpen, navH, g_H - footH);

    auto S = [&](float cy) { return navH + cy - st.scrollY; };
    float y = 6.f;

    const ScoreRule& SR = sub.score;
    const int Lx = (st.language == "hi") ? 1 : 0;
    const int nTier = (int)SR.tiers.size();
    st.category = nTier > 0 ? std::clamp(st.category, 0, nTier - 1) : 0;

    // ---- 1. Exam & Sub-Exam Selector Card ----
    {
        const float selH = 52.f, gap = 8.f, optH = 38.f;
        std::vector<std::string> names;
        for (const auto& s : ex.subExams) names.push_back(s.name);
        const ChipLayout cl = layoutChips(names, IW, optH, gap, 12.5f, WT_SEMI);
        const float cardH = PADC + selH + 12.f + cl.totalH + PADC;

        float sy = S(y);
        card(sy, cardH);
        float x0 = CX + PADC, y0 = sy + PADC;

        float selY = y0;
        {
            bool pr = pressedIn(x0, selY, IW, selH);
            SDL_Color g0 = pr ? lerpColor(ex.color, BLACK, 0.06f) : ex.color;
            SDL_Color g1 = lerpColor(ex.color, ex.accentColor, 0.58f);
            if (pr) g1 = lerpColor(g1, BLACK, 0.06f);
            fillRRectG(x0, selY, IW, selH, 14.f, hgrad(g0, g1, x0, x0 + IW));
            ringRRect(x0, selY, IW, selH, 14.f, 1.f, rgba(18, 50, 74, 0.10f));
            float scx = x0 + 12.f + 17.f, scy = selY + selH * 0.5f;
            softShadow(scx - 17.f, scy - 17.f, 34.f, 34.f, 17.f, 5.f, 0.12f, 1.5f);
            fillCircle(scx, scy, 17.f, WHITE);
            if (!ExamLogos::draw(g_ren, st.examIdx, scx, scy, 17.f, g_alpha)) {
                fillCircle(scx, scy, 14.5f, ex.accentColor);
                std::string ini(1, (char)std::toupper((unsigned char)ex.name[0]));
                drawTextCxWt(ini, scx, scy - textH(14.f, true) * 0.5f, 14.f, INK, WT_BOLD);
            }
            ringCircle(scx, scy, 17.f, 0.8f, rgba(18, 50, 74, 0.14f));
            const float tx0 = x0 + 12.f + 34.f + 12.f;
            const float availW = IW - (tx0 - x0) - 12.f - 26.f - 10.f;
            const float nh = textH(14.5f, true), sh = textH(10.5f, false);
            const float ty0 = scy - (nh + 1.f + sh) * 0.5f;
            drawTextWt(fitText(ex.name, 14.5f, availW, WT_BOLD), tx0, ty0, 14.5f, INK, WT_BOLD);
            const int n = (int)ex.subExams.size();
            drawTextWt(std::to_string(n) + (n == 1 ? " test" : " tests") + "  -  tap to change exam", tx0, ty0 + nh + 1.f, 10.5f,
                       withA(INK, 0.66f), WT_MED);
            float ccx = x0 + IW - 12.f - 13.f;
            fillCircle(ccx, scy, 13.f, rgba(18, 50, 74, 0.09f));
            chevron(ccx, scy - 0.5f, 4.2f, 2.1f, INK, 1);
            if (tapped(x0, selY, IW, selH)) st.modalVisible = true;
        }

        float gy = selY + selH + 12.f;
        for (size_t i = 0; i < names.size(); i++) {
            const SDL_FRect& rc = cl.r[i];
            float ix = x0 + rc.x, iy = gy + rc.y, iw = rc.w;
            float t = animTo("sub:" + ex.name + ":" + std::to_string(i), (int)i == st.subIdx ? 1.f : 0.f, 15.f);
            bool pr = pressedIn(ix, iy, iw, optH);
            if (t > 0.02f) softShadow(ix, iy, iw, optH, 12.f, 8.f, 0.11f * t, 2.5f);
            SDL_Color base = lerpColor(hex("#E9EFF6"), ex.accentColor, t);
            if (pr) base = lerpColor(base, BLACK, 0.05f);
            fillRRectG(ix, iy, iw, optH, 12.f,
                       vgrad(lerpColor(base, WHITE, 0.16f * t), lerpColor(base, BLACK, 0.04f * t), iy, iy + optH));
            ringRRect(ix, iy, iw, optH, 12.f, 1.25f, lerpColor(hex("#B8C7D9"), lerpColor(ex.accentColor, BLACK, 0.22f), t));
            drawTextCxWt(fitText(names[i], 12.5f, iw - 14.f, WT_SEMI), ix + iw * 0.5f, iy + (optH - textH(12.5f, true)) * 0.5f, 12.5f,
                         lerpColor(hex("#1E293B"), INK, t), (int)i == st.subIdx ? WT_BOLD : WT_SEMI);
            if (tapped(ix, iy, iw, optH)) handleSelectSub((int)i);
        }
        y += cardH;
    }

    // ---- 2. Language & Difficulty ----
    {
        y += GAPC;
        const float padC = 10.f, lblH = 15.f, gapL = 5.f, segH = 38.f, subGap = 8.f;
        const float subH = lblH + gapL + segH;
        const float cardH = padC + subH + subGap + subH + padC;
        float sy = S(y), x0 = CX + PADC, y0 = sy + padC;
        card(sy, cardH);
        cardLabel(x0, y0, IC_GLOBE, "LANGUAGE");
        int h = segmented(x0, y0 + lblH + gapL, IW,
                          enAvail ? "English" : "English (N/A)",
                          hiAvail ? "Hindi" : "Hindi (N/A)",
                          st.language == "en" ? 0 : 1, !enAvail, !hiAvail, "seg:lang", segH);
        if (h == 0 && enAvail && st.language != "en") { st.language = "en"; syncPublicAndParagraph(); }
        else if (h == 1 && hiAvail && st.language != "hi") { st.language = "hi"; syncPublicAndParagraph(); }

        float y1 = y0 + subH + subGap;
        cardLabel(x0, y1, IC_CHART, "DIFFICULTY");
        int curSel = (st.difficulty == "standard") ? 0 : (st.difficulty == "advanced" ? 1 : 2);
        int dh = segmentedN(x0, y1 + lblH + gapL, IW, {"Standard", "Advanced", "AR Typing"}, curSel,
                            {false, false, false}, 2, "seg:diff", segH);
        if (dh == 0 && st.difficulty != "standard") { st.difficulty = "standard"; syncPublicAndParagraph(); }
        else if (dh == 1 && st.difficulty != "advanced") { st.difficulty = "advanced"; syncPublicAndParagraph(); }
        else if (dh == 2 && st.difficulty != "ar") {
            st.difficulty = "ar";
            ArTypingBank::refreshIfNeeded();
            syncPublicAndParagraph();
        }
        y += cardH;
    }

    // ---- 3. Exam Details Card (stat tiles + penalty callout + rule sections) ----
    {
        y += GAPC;
        struct Tile {
            std::string label, big, unit, sub;
            SDL_Color tint;
            float lfs = 9.8f;
            std::string labelFit, bigFit, subL1, subL2;
            float bigW = 0.f, unitW = 0.f;
            bool subTwoLines = false, subOneSmall = false;
        };
        struct Sec { int icon; std::string label; std::vector<std::string> items; SDL_Color bg; float h = 0.f; };
        struct ParsedDetailsCache {
            int exIdx = -1, subIdx = -1;
            std::string lang;
            float iw = -1.f;
            float dens = -1.f;
            DescFields f;
            NaturePill np;
            std::vector<Tile> tiles;
            std::vector<Sec> secs;
            float secsH = 0.f;
            bool caution = false;
            float footH = 0.f;
        };
        static ParsedDetailsCache dcache;
        const std::string footTxt = "Items marked reported / not published could not be confirmed from an official notice. Check the latest official advertisement before the exam.";
        if (dcache.exIdx != st.examIdx || dcache.subIdx != st.subIdx || dcache.lang != st.language ||
            std::fabs(dcache.iw - IW) > 0.5f || std::fabs(dcache.dens - g_dens) > 0.001f) {
            dcache.exIdx = st.examIdx; dcache.subIdx = st.subIdx; dcache.lang = st.language; dcache.iw = IW; dcache.dens = g_dens;
            dcache.f = parseDescriptionFields(localizeDescription(sub.description, st.language));
            const DescFields& f = dcache.f;
            dcache.np = naturePill(f.nature);
            dcache.tiles.clear();
            {
                SpeedTile sp = parseSpeedTile(f.speed);
                dcache.tiles.push_back({"MIN SPEED", sp.big, sp.unit, sp.sub, hex("#FEF3C7")});
                std::string kn = leadingNumber(f.keystrokes);
                dcache.tiles.push_back({"KEYSTROKES", kn.empty() ? "-" : kn, "", "", hex("#EEF2F7")});
                std::string tn = leadingNumber(f.time);
                dcache.tiles.push_back({"TIME", tn.empty() ? "-" : tn, tn.empty() ? "" : "MIN", "", hex("#E0EDF7")});
                std::string bsBig = !sub.rule.backspaceAllowed ? "Off" : (sub.rule.backspaceWordLock ? "Limited" : "On");
                std::string bsSub;
                {
                    static const std::regex re(R"(\(([^)]*)\))");
                    std::smatch m;
                    if (std::regex_search(f.backspace, m, re)) bsSub = trim(m[1].str());
                }
                dcache.tiles.push_back({"BACKSPACE", bsBig, "", bsSub, hex("#ECF1F6")});
                std::string hlSub;
                {
                    static const std::regex re(R"(\(([^)]*)\))");
                    std::smatch m;
                    if (std::regex_search(f.highlight, m, re)) hlSub = trim(m[1].str());
                }
                dcache.tiles.push_back({"HIGHLIGHT", sub.rule.highlightCurrentWord ? "On" : "Off", "", hlSub, hex("#E9F5EC")});
                const float tileGap0 = 5.f;
                const float tileW0 = (IW - 4.f * tileGap0) / 5.f;
                const float subMax0 = tileW0 - 6.f;
                for (auto& tl : dcache.tiles) {
                    tl.lfs = 9.8f;
                    while (tl.lfs > 7.4f && textW(tl.label, tl.lfs, WT_SEMI) > tileW0 - 4.f) tl.lfs -= 0.3f;
                    tl.labelFit = fitText(tl.label, tl.lfs, tileW0 - 4.f, WT_SEMI);
                    tl.bigFit = fitText(tl.big, 16.f, tileW0 - 8.f, WT_BOLD);
                    tl.bigW = textW(tl.bigFit, 16.f, WT_BOLD);
                    tl.unitW = tl.unit.empty() ? 0.f : textW(tl.unit, 9.8f, WT_SEMI);
                    if (tl.bigW + (tl.unitW > 0.f ? 3.f + tl.unitW : 0.f) > tileW0 - 6.f) tl.unitW = 0.f;
                    if (!tl.sub.empty()) {
                        if (textW(tl.sub, 10.f, WT_MED) <= subMax0) {
                            tl.subL1 = tl.sub;
                            tl.subTwoLines = false;
                            tl.subOneSmall = false;
                        } else {
                            const float fs2 = 9.2f;
                            std::vector<std::string> words;
                            std::string cur;
                            for (char c : tl.sub) {
                                if (c == ' ') { if (!cur.empty()) { words.push_back(cur); cur.clear(); } }
                                else cur.push_back(c);
                            }
                            if (!cur.empty()) words.push_back(cur);
                            std::string l1, l2;
                            for (const auto& w : words) {
                                std::string cand = l1.empty() ? w : l1 + " " + w;
                                if (l2.empty() && (l1.empty() || textW(cand, fs2, WT_MED) <= subMax0)) l1 = cand;
                                else l2 = l2.empty() ? w : l2 + " " + w;
                            }
                            tl.subOneSmall = true;
                            tl.subTwoLines = !l2.empty();
                            tl.subL1 = l1.empty() ? std::string() : fitText(l1, fs2, subMax0, WT_MED);
                            tl.subL2 = l2.empty() ? std::string() : fitText(l2, fs2, subMax0, WT_MED);
                        }
                    }
                }
            }
            dcache.secs.clear();
            auto addSec = [&](int ic, const std::string& lbl, std::vector<std::string> items, const char* bg) {
                if (!items.empty()) dcache.secs.push_back({ic, lbl, std::move(items), hex(bg)});
            };
            if (!f.accuracy.empty()) addSec(IC_TARGET, "ACCURACY / ERROR LIMIT", splitClauses(f.accuracy), "#F5F8FB");
            {
                std::vector<std::string> pen;
                if (!SR.chip.empty()) pen.push_back("What happens: " + SR.chip);
                const PenaltyText pt = penaltyText(SR, Lx);
                for (size_t i = 0; i < pt.formula.size(); i++) pen.push_back(i == 0 ? "Formula: " + pt.formula[i] : pt.formula[i]);
                if (!pt.simple.empty()) pen.push_back("In simple words: " + pt.simple);
                for (const auto& c : splitClauses(f.penalty)) pen.push_back(c);
                addSec(IC_WARNING, "PENALTY", pen, "#FFF7E6");
            }
            if (!f.score.empty())    addSec(IC_SCORE, "HOW YOU ARE SCORED", splitClauses(f.score), "#F3F0FF");
            {
                std::vector<std::string> scr;
                if (!f.backspace.empty()) scr.push_back("Backspace: " + f.backspace);
                if (!f.highlight.empty()) {
                    auto hs = splitClauses(f.highlight);
                    for (size_t i = 0; i < hs.size(); i++) scr.push_back(i == 0 ? "Highlighting: " + hs[i] : hs[i]);
                }
                addSec(IC_KEYBOARD, "TEST SCREEN RULES", scr, "#F5F8FB");
            }
            if (!f.nature.empty()) addSec(IC_CHART, "EXAM TYPE", {f.nature}, "#EAF4FC");

            const float secPad = 11.f, secHdr = 16.f, secGap = 8.f;
            dcache.secsH = 0.f;
            for (auto& s : dcache.secs) {
                s.h = secPad + secHdr + 7.f + bulletList(s.items, 0.f, 0.f, IW - 2.f * secPad, VALC, false) + secPad;
                dcache.secsH += s.h + secGap;
            }
            dcache.caution = descriptionNeedsCaution(sub.description);
            dcache.footH = dcache.caution ? textWrapped(footTxt, 0.f, 0.f, 10.5f, WHITE, IW - 22.f, 14.5f, 6, WT_REG, false) : 0.f;
        }
        const NaturePill& np = dcache.np;
        const auto& tiles = dcache.tiles;
        const auto& secs = dcache.secs;
        const float secPad = 11.f, secHdr = 16.f, secGap = 8.f;
        const float secsH = dcache.secsH;
        const bool caution = dcache.caution;
        const float footH = dcache.footH;
        const float cautionH = caution ? 10.f + footH + 10.f : 0.f;

        const float hH = 10.f + textH(11.f, true) + 2.f + textH(16.5f, true) + 10.f;
        const float tileH = 74.f, tileGap = 5.f;
        const int tileCount = (int)tiles.size();
        const int tileCols = 5;   // keep all 5 detail tiles in one row on every screen size
        const float tileW = (IW - (tileCols - 1) * tileGap) / tileCols;
        const int tileRows = (tileCount + tileCols - 1) / tileCols;
        const float tilesH = tileRows * tileH + (tileRows - 1) * tileGap;

        const float cardH = hH + 12.f + tilesH + 10.f + secsH + (caution ? cautionH + 2.f : 0.f) + 4.f;

        float sy = S(y);
        card(sy, cardH);
        fillRRectG(CX, sy, CW, hH, R4(20.f, 20.f, 0.f, 0.f),
                   hgrad(ex.accentColor, lerpColor(ex.accentColor, WHITE, 0.55f), CX, CX + CW));
        fillRect(CX, sy + hH - 1.f, CW, 1.f, rgba(18, 50, 74, 0.08f));

        // Nature pill (right) + titles (left)
        const float pillFs = 9.5f, pillH = 20.f;
        const float pillW = std::min(IW * 0.52f, textW(np.text, pillFs, WT_BOLD) + 20.f);
        const float pillX = CX + CW - PADC - pillW, pillY = sy + (hH - pillH) * 0.5f;
        fillRRect(pillX, pillY, pillW, pillH, pillH * 0.5f, np.bg);
        drawTextCxWt(fitText(np.text, pillFs, pillW - 12.f, WT_BOLD), pillX + pillW * 0.5f, pillY + (pillH - textH(pillFs, true)) * 0.5f,
                     pillFs, np.fg, WT_BOLD);
        const float titleW = pillX - (CX + PADC) - 8.f;
        drawTextSp(fitText(ex.name, 11.f, titleW, WT_SEMI), CX + PADC, sy + 8.f, 11.f, withA(INK, 0.68f), true, 0.9f);
        drawTextWt(fitText(sub.name, 16.5f, titleW, WT_BOLD), CX + PADC, sy + 8.f + textH(11.f, true) + 2.f, 16.5f, INK, WT_BOLD);

        float cy = sy + hH + 12.f;
        const float tx0 = CX + PADC;

        // stat tiles in a single 5-column row (uses pre-wrapped/fitted strings from dcache)
        for (int i = 0; i < tileCount; i++) {
            const Tile& tl = tiles[i];
            const int row = i / tileCols;
            const int rowCount = std::min(tileCols, tileCount - row * tileCols);
            const float rowOff = (tileCols - rowCount) * (tileW + tileGap) * 0.5f;
            float tx = tx0 + rowOff + (i % tileCols) * (tileW + tileGap);
            float ty = cy + row * (tileH + tileGap);
            fillRRect(tx, ty, tileW, tileH, 12.f, tl.tint);
            ringRRect(tx, ty, tileW, tileH, 12.f, 1.f, rgba(18, 50, 74, 0.07f));
            float cxm = tx + tileW * 0.5f;
            drawTextCxWt(tl.labelFit, cxm, ty + 6.f, tl.lfs, INK2, WT_SEMI);
            float total = tl.bigW + (tl.unitW > 0.f ? 3.f + tl.unitW : 0.f);
            float bx = cxm - total * 0.5f, by = ty + 6.f + textH(9.8f, true) + 2.f;
            drawTextWt(tl.bigFit, bx, by, 16.f, INK, WT_BOLD);
            if (tl.unitW > 0.f) drawTextWt(tl.unit, bx + tl.bigW + 3.f, by + textH(16.f, true) - textH(9.8f, true) - 2.f, 9.8f, INK2, WT_SEMI);
            if (!tl.sub.empty()) {
                if (!tl.subOneSmall) {
                    drawTextCxWt(tl.subL1, cxm, ty + tileH - 7.f - textH(10.f, false), 10.f, withA(INK2, 0.9f), WT_MED);
                } else {
                    const float fs2 = 9.2f;
                    const float lh2 = textH(fs2, false);
                    const float y2 = ty + tileH - 5.f - lh2;
                    if (!tl.subTwoLines) {
                        if (!tl.subL1.empty()) drawTextCxWt(tl.subL1, cxm, y2, fs2, withA(INK2, 0.9f), WT_MED);
                    } else {
                        if (!tl.subL1.empty()) drawTextCxWt(tl.subL1, cxm, y2 - lh2 - 1.f, fs2, withA(INK2, 0.9f), WT_MED);
                        drawTextCxWt(tl.subL2, cxm, y2, fs2, withA(INK2, 0.9f), WT_MED);
                    }
                }
            }
        }
        cy += tilesH + 10.f;

        // rule sections
        for (const auto& s : secs) {
            fillRRect(tx0, cy, IW, s.h, 14.f, s.bg);
            ringRRect(tx0, cy, IW, s.h, 14.f, 1.f, rgba(18, 50, 74, 0.06f));
            drawIcon(s.icon, tx0 + secPad, cy + secPad + 1.f, 14.f);
            drawTextSp(s.label, tx0 + secPad + 21.f, cy + secPad + (secHdr - textH(10.5f, true)) * 0.5f, 10.5f, hex("#334155"), true, 0.85f);
            bulletList(s.items, tx0 + secPad, cy + secPad + secHdr + 7.f, IW - 2.f * secPad, VALC, true);
            cy += s.h + secGap;
        }

        if (caution) {
            cy += 2.f;
            fillRRect(tx0, cy, IW, cautionH, 12.f, hex("#F1F4F8"));
            textWrapped(footTxt, tx0 + 11.f, cy + 10.f, 10.5f, INK2, IW - 22.f, 14.5f, 6, WT_REG, true);
        }
        y += cardH;
    }

    // ---- 4. "Manage Settings" pill: shown only until the settings are opened; once opened they stay open ----
    if (!st.settingsExpanded) {
        y += GAPC;
        const float h = 44.f;
        float sy = S(y);
        const std::string t = "Manage Settings";
        float tw = textW(t, 13.5f, WT_SEMI);
        float total = 16.f + 9.f + tw + 10.f + 20.f;
        float bw = std::min(CW * 0.64f, std::max(200.f, total + 38.f));
        float bx = CX + (CW - bw) * 0.5f;
        bool pr = pressedIn(bx, sy, bw, h);
        fillRRect(bx, sy, bw, h, h * 0.5f, rgba(255, 255, 255, pr ? 0.22f : 0.14f));
        ringRRect(bx, sy, bw, h, h * 0.5f, 1.f, rgba(255, 255, 255, 0.30f));
        float tx = bx + (bw - total) * 0.5f, cy = sy + h * 0.5f;
        drawIcon(IC_GEAR, tx, cy - 8.f, 16.f);
        drawTextWt(t, tx + 25.f, cy - textH(13.5f, true) * 0.5f, 13.5f, WHITE, WT_SEMI);
        float ccx = tx + 25.f + tw + 10.f + 10.f;
        fillCircle(ccx, cy, 10.f, rgba(255, 255, 255, 0.18f));
        chevron(ccx, cy - 0.5f, 3.6f, 1.9f, WHITE, 1);
        if (tapped(bx, sy, bw, h)) {
            st.settingsExpanded = true;
            g_mem.settingsExpanded = true;  // survives navigating to another page and back
            g_anim["expand"] = 0.f;
            syncPublicAndParagraph();
        }
        y += h;
    }

    // ---- 5. Expanded Settings Cards ----
    if (st.settingsExpanded) {
        float et = animTo("expand", 1.f, 10.f);
        g_alpha = et;
        const float slide = (1.f - et) * 14.f;
        const float x0 = CX + PADC;

        // Time Duration (official duration is marked; custom time shows a reset note)
        {
            y += GAPC;
            const int offMin = sub.rule.durationMin;
            const bool custom = st.duration != offMin;
            const float gap = 8.f, chipH = 52.f;
            const int n = (int)TIME_OPTIONS.size(), perRow = 4;
            const int rows = (n + perRow - 1) / perRow;
            const float cw = (IW - gap * (perRow - 1)) / perRow;
            const float gridH = rows * chipH + (rows - 1) * gap;
            const std::string noteMsg = "Custom time. Speed limits in the rule above are written for " + std::to_string(offMin) + " min.";
            const float rbW = 64.f, rbH = 30.f;
            const float noteTxtH = custom ? textWrapped(noteMsg, 0.f, 0.f, 10.5f, INK, IW - 24.f - rbW - 8.f, 15.f, 4, WT_MED, false) : 0.f;
            const float noteH = custom ? std::max(38.f, noteTxtH + 10.f) : 0.f;
            const float cardH = PADC + 18.f + 10.f + gridH + (custom ? 10.f + noteH : 0.f) + PADC;
            float sy = S(y) + slide, y0 = sy + PADC;
            card(sy, cardH);
            cardLabel(x0, y0, IC_TIMER, "TIME DURATION");
            const std::string offTxt = "Official: " + std::to_string(offMin) + " min";
            float offMax = std::max(60.f, IW - textW("TIME DURATION", 10.5f, WT_BOLD, 0.85f) - 34.f);
            std::string offShown = fitText(offTxt, 10.5f, offMax, WT_SEMI);
            drawTextWt(offShown, x0 + IW - textW(offShown, 10.5f, WT_SEMI), y0 + (18.f - textH(10.5f, true)) * 0.5f, 10.5f, hex("#22A559"), WT_SEMI);
            float gy = y0 + 18.f + 10.f;
            for (int i = 0; i < n; i++) {
                int r = i / perRow, c = i % perRow;
                float px = x0 + c * (cw + gap), py = gy + r * (chipH + gap);
                float t = animTo("time:" + std::to_string(TIME_OPTIONS[i]), st.duration == TIME_OPTIONS[i] ? 1.f : 0.f, 15.f);
                bool pr = pressedIn(px, py, cw, chipH);
                if (t > 0.02f) softShadow(px, py, cw, chipH, 13.f, 8.f, 0.14f * t, 2.5f);
                SDL_Color topC = lerpColor(hex("#E9EFF6"), BTN1, t);
                SDL_Color botC = lerpColor(hex("#E4ECF4"), BTN2, t);
                if (pr) { topC = lerpColor(topC, BLACK, 0.06f); botC = lerpColor(botC, BLACK, 0.06f); }
                fillRRectG(px, py, cw, chipH, 13.f, vgrad(topC, botC, py, py + chipH));
                ringRRect(px, py, cw, chipH, 13.f, 1.25f, lerpColor(hex("#B8C7D9"), rgba(255, 255, 255, 0.28f), t));
                std::string lbl = std::to_string(TIME_OPTIONS[i]);
                float blockH = textH(16.f, true) + 1.f + textH(10.f);
                float by = py + (chipH - blockH) * 0.5f;
                drawTextCxWt(lbl, px + cw * 0.5f, by, 16.f, lerpColor(INK, WHITE, t), WT_BOLD);
                drawTextCxWt("min", px + cw * 0.5f, by + textH(16.f, true) + 1.f, 10.f, lerpColor(MUTED, rgba(255, 255, 255, 0.80f), t), WT_MED);
                if (TIME_OPTIONS[i] == offMin) fillCircle(px + cw - 10.f, py + 10.f, 3.4f, hex("#2ED573"));
                if (tapped(px, py, cw, chipH)) { st.duration = TIME_OPTIONS[i]; syncPublicAndParagraph(); }
            }
            if (custom) {
                float ny = gy + gridH + 10.f;
                fillRRect(x0, ny, IW, noteH, 12.f, hex("#FFF4DB"));
                const float rbX = x0 + IW - rbW - 8.f, rbY = ny + (noteH - rbH) * 0.5f;
                textWrapped(noteMsg, x0 + 10.f, ny + (noteH - noteTxtH) * 0.5f, 10.5f, hex("#7A5200"), IW - 24.f - rbW - 8.f, 15.f, 4, WT_MED, true);
                bool pr = pressedIn(rbX - 4.f, rbY - 6.f, rbW + 8.f, std::max(42.f, rbH + 12.f));
                fillRRect(rbX, rbY, rbW, rbH, rbH * 0.5f, pr ? BTN2 : BTN1);
                drawTextCxWt("Reset", rbX + rbW * 0.5f, rbY + (rbH - textH(11.f, true)) * 0.5f, 11.f, WHITE, WT_SEMI);
                if (tapped(rbX - 4.f, rbY - 6.f, rbW + 8.f, std::max(42.f, rbH + 12.f))) { st.duration = offMin; syncPublicAndParagraph(); }
            }
            y += cardH;
        }

        // Backspace
        {
            y += GAPC;
            std::string bsSub = !sub.rule.backspaceAllowed ? "Official test: Backspace is not allowed"
                              : (sub.rule.backspaceWordLock ? "Official test: only the current word can be edited"
                                                            : "Official test: Backspace is allowed");
            if (st.useBackspace != sub.rule.backspaceAllowed) bsSub += " (you changed this)";
            const float rowH = toggleRowH(IW, "Use Backspace", bsSub, true);
            const float cardH = PADC + 18.f + 4.f + rowH + 4.f;
            float sy = S(y) + slide, y0 = sy + PADC;
            card(sy, cardH);
            cardLabel(x0, y0, IC_BACKSPACE, "BACKSPACE");
            toggleRow(x0, y0 + 18.f + 4.f, IW, "Use Backspace", bsSub, st.useBackspace, true);
            y += cardH;
        }

        // Word Highlight
        {
            y += GAPC;
            const std::string s1 = std::string("Marks the word you are typing. Official test: ") +
                                   (sub.rule.highlightCurrentWord ? "highlighting on" : "no highlighting");
            const std::string s2 = "Turns the word red as soon as a letter is wrong";
            const std::string s3 = "Shows green / red on words after you finish them";
            const float rowsH = toggleRowH(IW, "Highlight current word", s1, false) +
                                toggleRowH(IW, "Highlight wrong word (while typing)", s2, false) +
                                toggleRowH(IW, "Highlight correct/wrong word (typed)", s3, true);
            const float cardH = PADC + 18.f + 4.f + rowsH + 4.f;
            float sy = S(y) + slide, y0 = sy + PADC;
            card(sy, cardH);
            cardLabel(x0, y0, IC_SPARKLES, "WORD HIGHLIGHT");
            float ty = y0 + 18.f + 4.f;
            ty += toggleRow(x0, ty, IW, "Highlight current word", s1, st.highlightRunning, false);
            ty += toggleRow(x0, ty, IW, "Highlight wrong word (while typing)", s2, st.highlightWrong, false);
            toggleRow(x0, ty, IW, "Highlight correct/wrong word (typed)", s3, st.colorHighlight, true);
            y += cardH;
        }
        g_alpha = 1.f;
    }

    // Scroll clamp + subtle pill scrollbar
    {
        float contentH = y + 20.f;
        float viewH = std::max(60.f, g_H - navH - footH);
        float maxScroll = std::max(0.f, contentH - viewH);
        float before = st.scrollY;
        st.scrollY = clampf(st.scrollY, 0.f, maxScroll);
        if (st.scrollY != before) g_scrollVel = 0.f;

        if (std::fabs(st.scrollY - g_prevScroll) > 0.01f) g_scrollActivity = 1.f;
        g_prevScroll = st.scrollY;
        g_scrollActivity = std::max(0.f, g_scrollActivity - g_dt * 1.1f);
        if (maxScroll > 0.f && g_scrollActivity > 0.f) {
            float th = std::max(32.f, viewH * viewH / contentH);
            float ty = navH + (viewH - th - 8.f) * (st.scrollY / maxScroll) + 4.f;
            fillRRect(g_W - 6.f, ty, 3.2f, th, 1.6f, rgba(255, 255, 255, 0.45f * std::min(1.f, g_scrollActivity * 2.f)));
        }
    }
    SDL_SetRenderClipRect(g_ren, nullptr);

    // ---- Top Nav Bar (aligned cleanly with Select Paragraph header) ----
    {
        setInput(!modalWasOpen, 0.f, g_H);
        const float d = 32.f, bx = 16.f, by = 9.f, bcx = bx + d * 0.5f, bcy = by + d * 0.5f;
        bool pr = pressedIn(bx - 6.f, by - 6.f, d + 12.f, d + 12.f);
        fillCircle(bcx, bcy, d * 0.5f, rgba(255, 255, 255, pr ? 0.28f : 0.16f));
        ringCircle(bcx, bcy, d * 0.5f, 1.f, rgba(255, 255, 255, 0.22f));
        chevron(bcx - 0.5f, bcy, 5.2f, 2.2f, WHITE, 0);
        drawTextCxWt("Practice for Exam", g_W * 0.5f, bcy - textH(16.f, true) * 0.5f, 16.f, WHITE, WT_BOLD);
        if (tapped(bx - 6.f, by - 6.f, d + 12.f, d + 12.f)) {
            ExamConfig::Embed::close();
            TypingTestSetup::close();
        }
    }

    if (singleCol) {
        float fy = g_H - footH;
        setInput(!modalWasOpen, fy, g_H);
        fillRectG(0.f, fy, g_W, footH, vgrad(rgba(20, 92, 52, 0.94f), rgba(14, 72, 40, 0.98f), fy, g_H));
        fillRect(0.f, fy, g_W, 1.f, rgba(255, 255, 255, 0.16f));
        float bh = footH - 20.f, bx = CX, by = fy + 10.f, bw = CW;
        bool pr = pressedIn(bx, by, bw, bh);
        float dx = pr ? bx + bw * 0.01f : bx, dy = pr ? by + bh * 0.01f : by;
        float dw = pr ? bw * 0.98f : bw, dh = pr ? bh * 0.98f : bh;
        softShadow(dx, dy, dw, dh, 14.f, 10.f, pr ? 0.16f : 0.24f, 3.f);
        fillRRect(dx, dy, dw, dh, 14.f, pr ? hex("#EAB308") : hex("#FACC15"));
        ringRRect(dx, dy, dw, dh, 14.f, 1.25f, hex("#FEF08A"));
        std::string lbl = "Select Paragraph";
        float tw = textW(lbl, 14.5f, WT_BOLD), aw = 13.f, gap2 = 8.f;
        float sx = dx + (dw - (tw + gap2 + aw)) * 0.5f;
        float cy = dy + dh * 0.5f;
        SDL_Color fg = hex("#1A1A1A");
        drawTextWt(lbl, sx, cy - textH(14.5f, true) * 0.5f, 14.5f, fg, WT_BOLD);
        float ax0 = sx + tw + gap2, ax1 = ax0 + aw;
        thickLine(ax0, cy, ax1, cy, 2.1f, fg);
        thickLine(ax1 - 5.f, cy - 4.5f, ax1, cy, 2.1f, fg);
        thickLine(ax1 - 5.f, cy + 4.5f, ax1, cy, 2.1f, fg);
        if (tapped(bx, by, bw, bh)) {
            TypingTestSetup::openParagraphPanel();
        }
    }

    // ---- Exam Picker Modal ----
    float mt = animTo("modal", st.modalVisible ? 1.f : 0.f, 16.f);
    if (mt > 0.01f) {
        g_alpha = mt;
        fillRect(0.f, 0.f, g_W, g_H, rgba(6, 18, 12, 0.72f));

        const float itemH = 50.f, headerH = 54.f, closeH = 52.f;
        const float total = itemH * (float)g_exams.size();
        const float mw = std::min(0.90f * g_W, 380.f);
        const float listH = std::min(total, 0.68f * g_H - headerH - closeH);
        const float mh = headerH + listH + closeH;
        const float mx0 = (g_W - mw) * 0.5f, my0 = (g_H - mh) * 0.5f + (1.f - mt) * 14.f;

        st.modalScroll = clampf(st.modalScroll, 0.f, std::max(0.f, total - listH));

        softShadow(mx0, my0, mw, mh, 22.f, 28.f, 0.44f, 12.f);
        fillRRect(mx0, my0, mw, mh, 22.f, WHITE);

        drawTextWt("Select Exam", mx0 + 20.f, my0 + (headerH - textH(17.f, true)) * 0.5f, 17.f, INK, WT_BOLD);
        fillRect(mx0, my0 + headerH - 1.f, mw, 1.f, rgba(18, 50, 74, 0.08f));

        float ly = my0 + headerH;
        int lx0 = (int)std::floor(mx0), ly0 = (int)std::floor(ly);
        SDL_Rect lc{lx0, ly0, std::max(0, (int)std::ceil(mx0 + mw) - lx0), std::max(0, (int)std::ceil(ly + listH) - ly0)};
        SDL_SetRenderClipRect(g_ren, &lc);
        setInput(modalWasOpen, ly, ly + listH);
        for (size_t i = 0; i < g_exams.size(); i++) {
            float iy = ly + (float)i * itemH - st.modalScroll;
            if (iy > ly + listH || iy + itemH < ly) continue;
            bool sel = (int)i == st.examIdx;
            bool pr = pressedIn(mx0, iy, mw, itemH);
            if (sel) fillRect(mx0, iy, mw, itemH, withA(g_exams[i].color, pr ? 0.80f : 0.65f));
            else if (pr) fillRect(mx0, iy, mw, itemH, rgba(18, 50, 74, 0.05f));
            float scy = iy + itemH * 0.5f;
            float lcx = mx0 + 20.f + 15.f;
            fillCircle(lcx, scy, 15.f, WHITE);
            if (!ExamLogos::draw(g_ren, (int)i, lcx, scy, 15.f, g_alpha)) {
                fillCircle(lcx, scy, 14.f, g_exams[i].accentColor);
                fillCircle(lcx, scy, 11.f, g_exams[i].color);
                std::string ini(1, (char)std::toupper((unsigned char)g_exams[i].name[0]));
                drawTextCxWt(ini, lcx, scy - textH(12.f, true) * 0.5f, 12.f, INK, WT_BOLD);
            }
            ringCircle(lcx, scy, 15.f, 0.75f, rgba(18, 50, 74, 0.14f));
            {
                const float nx = mx0 + 20.f + 30.f + 12.f;
                const float nh = textH(14.f, sel), sh = textH(10.5f, false);
                const float ty0 = scy - (nh + 1.f + sh) * 0.5f;
                const int cnt = (int)g_exams[i].subExams.size();
                drawTextWt(fitText(g_exams[i].name, 14.f, mw - (nx - mx0) - 46.f, sel ? WT_BOLD : WT_MED), nx, ty0, 14.f, INK, sel ? WT_BOLD : WT_MED);
                drawTextWt(std::to_string(cnt) + (cnt == 1 ? " test" : " tests"), nx, ty0 + nh + 1.f, 10.5f, MUTED, WT_MED);
            }
            if (sel) {
                float kx = mx0 + mw - 28.f, ky = scy;
                thickLine(kx - 5.f, ky, kx - 1.5f, ky + 4.f, 2.3f, BTN1);
                thickLine(kx - 1.5f, ky + 4.f, kx + 6.f, ky - 4.5f, 2.3f, BTN1);
            }
            if (i + 1 < g_exams.size()) {
                fillRect(mx0 + 20.f + 30.f + 12.f, iy + itemH - 1.f, mw - 20.f - 30.f - 12.f, 1.f, rgba(18, 50, 74, 0.07f));
            }
            if (tapped(mx0, iy, mw, itemH)) handleSelectExam((int)i);
        }
        SDL_SetRenderClipRect(g_ren, nullptr);

        float cy = my0 + headerH + listH;
        fillRect(mx0, cy, mw, 1.f, rgba(18, 50, 74, 0.09f));
        setInput(modalWasOpen, 0.f, g_H);
        bool pr = pressedIn(mx0, cy, mw, closeH);
        if (pr) fillRRect(mx0, cy, mw, closeH, R4(0.f, 0.f, 22.f, 22.f), rgba(18, 50, 74, 0.06f));
        drawTextCxWt("Close", mx0 + mw * 0.5f, cy + (closeH - textH(15.f, true)) * 0.5f, 15.f, BTN1, WT_BOLD);
        if (tapped(mx0, cy, mw, closeH)) st.modalVisible = false;
        g_alpha = 1.f;
    }
}

}  // namespace

Result evaluate(const Attempt& a) {
    ensureExamData();
    if (g_exams.empty()) return Result();
    const int ei = std::clamp(st.examIdx, 0, (int)g_exams.size() - 1);
    const Exam& ex = g_exams[ei];
    const int si = std::clamp(st.subIdx, 0, (int)ex.subExams.size() - 1);
    const std::string lang = a.language.empty() ? st.language : a.language;
    const int cat = a.category >= 0 ? a.category : st.category;
    const double mins = a.minutes > 0 ? a.minutes : (double)st.duration;
    return runRule(ex.subExams[si].score, a, lang == "hi" ? 1 : 0, cat, mins);
}

namespace Embed {

static float computeExamDens(int pw, int ph) {
    float d = std::clamp((float)pw / 430.f, 0.88f, 3.6f);
    if (pw > ph) {
        d = std::clamp(std::min((float)pw / 430.f, (float)ph / 450.f), 0.88f, 3.4f);
    }
    return std::round(d * 20.f) / 20.f;
}
static SDL_FingerID g_examFingerId = 0;
static bool g_examTouchActive = false;

void open(SDL_Window* win, SDL_Renderer* ren, int pw, int ph, const std::string& playerName) {
    g_win = win;
    g_ren = ren;
    if (!playerName.empty()) g_playerName = playerName;
    if (pw > 0 && ph > 0) {
        g_dens = computeExamDens(pw, ph);
        g_W = (float)pw / g_dens;
        g_H = (float)ph / g_dens;
    }
    g_open = true;
    g_mouseDown = false;
    g_dragging = false;
    g_click = false;
    g_examTouchActive = false;
    g_scrollVel = 0.f;
    g_scrollActivity = 0.f;
    g_prevScroll = 0.f;
    st.scrollY = 0.f;
    st.modalScroll = 0.f;
    initState();
    TypingTestSetup::openParagraphForExam(g_playerName, g_pubState.language, g_pubState.difficulty);
    syncPublicAndParagraph();
}

void close() {
    g_open = false;
    st.modalVisible = false;
    g_mouseDown = false;
    g_dragging = false;
    g_click = false;
    g_examTouchActive = false;
    trimTexCacheOnly();
    if (TypingTestSetup::isOpen() && TypingTestSetup::state().source == "exam") {
        TypingTestSetup::close();
    }
}

bool isOpen() { return g_open; }

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph) {
    if (!g_open) return;
    if (pw > 0 && ph > 0) {
        g_dens = computeExamDens(pw, ph);
        g_W = (float)pw / g_dens;
        g_H = (float)ph / g_dens;
    }
    if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_MOTION || e.type == SDL_EVENT_FINGER_CANCELED) {
        g_seenFinger = true;
    }
    if (g_seenFinger &&
        ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
         ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID))) {
        return;
    }
    float px = lx / g_dens;
    float py = ly / g_dens;

    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) {
                if (st.modalVisible) st.modalVisible = false;
                else { close(); TypingTestSetup::close(); }
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT && inside && !g_examTouchActive) {
                g_mouseDown = true; g_dragging = false; g_scrollVel = 0.f; g_dragDY = 0.f;
                g_mx = g_downX = px; g_my = g_downY = py;
            }
            break;
        case SDL_EVENT_FINGER_DOWN:
            if (inside && !g_examTouchActive) {
                g_examTouchActive = true; g_examFingerId = e.tfinger.fingerID;
                g_mouseDown = true; g_dragging = false; g_scrollVel = 0.f; g_dragDY = 0.f;
                g_mx = g_downX = px; g_my = g_downY = py;
            }
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT && !g_examTouchActive) {
                g_mx = px; g_my = py;
                if (g_mouseDown && !g_dragging && inside) {
                    g_click = true; g_clickX = px; g_clickY = py;
                }
                g_mouseDown = false; g_dragging = false;
            }
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            if (!g_examTouchActive || e.tfinger.fingerID != g_examFingerId) break;
            g_examTouchActive = false;
            g_mx = px; g_my = py;
            if (e.type == SDL_EVENT_FINGER_UP && g_mouseDown && !g_dragging && inside) {
                g_click = true; g_clickX = px; g_clickY = py;
            }
            g_mx = -1e4f; g_my = -1e4f;
            g_mouseDown = false; g_dragging = false;
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            if (g_examTouchActive) break;
            float prevY = g_my;
            g_mx = px; g_my = py;
            if (g_mouseDown) {
                if (!g_dragging && std::hypot(px - g_downX, py - g_downY) > 7.f) g_dragging = true;
                if (g_dragging) {
                    float dy = py - prevY;
                    (st.modalVisible ? st.modalScroll : st.scrollY) -= dy;
                    g_dragDY += dy;
                }
            }
            break;
        }
        case SDL_EVENT_FINGER_MOTION: {
            if (!g_examTouchActive || e.tfinger.fingerID != g_examFingerId) break;
            float prevY = g_my;
            g_mx = px; g_my = py;
            if (g_mouseDown) {
                if (!g_dragging && std::hypot(px - g_downX, py - g_downY) > 7.f) g_dragging = true;
                if (g_dragging) {
                    float dy = py - prevY;
                    (st.modalVisible ? st.modalScroll : st.scrollY) -= dy;
                    g_dragDY += dy;
                }
            }
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
            if (inside) {
                float wy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f);
                (st.modalVisible ? st.modalScroll : st.scrollY) -= wy * 44.f;
                g_scrollVel = 0.f;
            }
            break;
        default: break;
    }
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int pw, int ph) {
    if (!g_open || !ren) return false;
    g_ren = ren;
    g_dt = std::clamp(dt, 0.0005f, 0.05f);
    fstore().frame++;

    if (pw > 0 && ph > 0) {
        g_dens = computeExamDens(pw, ph);
        g_W = (float)pw / g_dens;
        g_H = (float)ph / g_dens;
    }

    float& target = st.modalVisible ? st.modalScroll : st.scrollY;
    if (g_mouseDown && g_dragging) {
        float v = -g_dragDY / std::max(g_dt, 0.004f);
        g_scrollVel = g_scrollVel * 0.6f + v * 0.4f;
        g_dragDY = 0.f;
    } else if (!g_mouseDown) {
        target += g_scrollVel * g_dt;
        g_scrollVel *= std::exp(-4.5f * g_dt);
        if (std::fabs(g_scrollVel) < 6.f) g_scrollVel = 0.f;
    }

    float prevScaleX = 1.f, prevScaleY = 1.f;
    SDL_GetRenderScale(g_ren, &prevScaleX, &prevScaleY);
    const bool hadClip = SDL_RenderClipEnabled(g_ren);
    SDL_Rect prevClip{};
    if (hadClip) SDL_GetRenderClipRect(g_ren, &prevClip);
    SDL_SetRenderScale(g_ren, g_dens, g_dens);
    renderFrame();
    SDL_SetRenderScale(g_ren, prevScaleX, prevScaleY);
    SDL_SetRenderClipRect(g_ren, hadClip ? &prevClip : nullptr);

    g_click = false;
    return g_open;
}

void resetAssets() {
    dropAllAssets();
}

const State& state() { return g_pubState; }
void setUserName(const std::string& name) {
    if (!name.empty()) g_playerName = name;
}
void setArModeForTest(bool expandSettings, const std::string& lang) {
    g_suppressPrefsSave = true;
    if (lang == "hi") {
        ensureExamData();
        bool picked = false;
        for (int ei = 0; ei < (int)g_exams.size() && !picked; ++ei) {
            for (int si = 0; si < (int)g_exams[ei].subExams.size(); ++si) {
                if (descriptionHasHindi(g_exams[ei].subExams[si].description)) {
                    selectSub(ei, si);
                    picked = true;
                    break;
                }
            }
        }
        st.language = "hi";
    } else if (lang == "en") {
        st.language = "en";
    }
    st.difficulty = "ar";
    if (expandSettings) {
        st.settingsExpanded = true;
        g_anim["expand"] = 1.f;
        st.scrollY = 640.f;
    }
    ArTypingBank::refreshIfNeeded();
    syncPublicAndParagraph();
    g_suppressPrefsSave = false;
}

}  // namespace Embed
}  // namespace ExamConfig
