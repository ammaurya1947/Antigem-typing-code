#pragma once

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace TTS {
namespace Utils {

inline bool hasNonAscii(const std::string& s) {
    for (unsigned char c : s) {
        if (c >= 0x80) return true;
    }
    return false;
}

inline std::u32string utf8ToU32(const std::string& u8) {
    std::u32string out;
    out.reserve(u8.size());
    const size_t n = u8.size();
    for (size_t i = 0; i < n;) {
        const unsigned char c = static_cast<unsigned char>(u8[i]);
        uint32_t cp = 0xFFFDu;
        size_t len = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < n &&
                   (static_cast<unsigned char>(u8[i + 1]) & 0xC0) == 0x80) {
            uint32_t cand = ((uint32_t)(c & 0x1Fu) << 6) |
                            (uint32_t)(static_cast<unsigned char>(u8[i + 1]) & 0x3Fu);
            if (cand >= 0x80) { cp = cand; len = 2; }
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n &&
                   (static_cast<unsigned char>(u8[i + 1]) & 0xC0) == 0x80 &&
                   (static_cast<unsigned char>(u8[i + 2]) & 0xC0) == 0x80) {
            uint32_t cand = ((uint32_t)(c & 0x0Fu) << 12) |
                            ((uint32_t)(static_cast<unsigned char>(u8[i + 1]) & 0x3Fu) << 6) |
                            (uint32_t)(static_cast<unsigned char>(u8[i + 2]) & 0x3Fu);
            if (cand >= 0x800 && !(cand >= 0xD800 && cand <= 0xDFFF)) { cp = cand; len = 3; }
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n &&
                   (static_cast<unsigned char>(u8[i + 1]) & 0xC0) == 0x80 &&
                   (static_cast<unsigned char>(u8[i + 2]) & 0xC0) == 0x80 &&
                   (static_cast<unsigned char>(u8[i + 3]) & 0xC0) == 0x80) {
            uint32_t cand = ((uint32_t)(c & 0x07u) << 18) |
                            ((uint32_t)(static_cast<unsigned char>(u8[i + 1]) & 0x3Fu) << 12) |
                            ((uint32_t)(static_cast<unsigned char>(u8[i + 2]) & 0x3Fu) << 6) |
                            (uint32_t)(static_cast<unsigned char>(u8[i + 3]) & 0x3Fu);
            if (cand >= 0x10000 && cand <= 0x10FFFF) { cp = cand; len = 4; }
        }
        out.push_back(static_cast<char32_t>(cp));
        i += len;
    }
    return out;
}

inline void popLastUtf8(std::string& s) {
    if (s.empty()) return;
    size_t pos = s.size() - 1;
    while (pos > 0 && ((static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80)) {
        --pos;
    }
    s.resize(pos);
}

inline size_t countUtf8Codepoints(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

inline bool isDevaCp(uint32_t cp) {
    return (cp >= 0x0900 && cp <= 0x097F) || cp == 0x200C || cp == 0x200D;
}

template <typename Fn>
inline void dispatchTextInputTokens(const char* utf8, Fn&& fn) {
    if (!utf8 || !*utf8) return;
    std::string chunk;
    auto pushCp = [&](char32_t cp) {
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFDu;
        if (cp < 0x80) chunk.push_back((char)cp);
        else if (cp < 0x800) {
            chunk.push_back((char)(0xC0 | (cp >> 6)));
            chunk.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            chunk.push_back((char)(0xE0 | (cp >> 12)));
            chunk.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            chunk.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            chunk.push_back((char)(0xF0 | (cp >> 18)));
            chunk.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            chunk.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            chunk.push_back((char)(0x80 | (cp & 0x3F)));
        }
    };
    for (char32_t cp : utf8ToU32(utf8)) {
        if (cp == U' ') {
            if (!chunk.empty()) { fn(chunk); chunk.clear(); }
            fn(std::string(" "));
        } else if (cp >= 32 && cp != 127) {
            pushCp(cp);
        }
    }
    if (!chunk.empty()) fn(chunk);
}

struct ScriptSeg {
    std::u32string text;
    int cpOffset = 0;
    bool deva = false;
};

inline void splitScriptSegs(const std::u32string& u, std::vector<ScriptSeg>& out) {
    out.clear();
    if (u.empty()) return;
    int i = 0;
    int n = static_cast<int>(u.size());
    while (i < n) {
        bool d = isDevaCp(static_cast<uint32_t>(u[i]));
        int j = i + 1;
        while (j < n && isDevaCp(static_cast<uint32_t>(u[j])) == d) ++j;
        out.push_back(ScriptSeg{u.substr(static_cast<size_t>(i), static_cast<size_t>(j - i)), i, d});
        i = j;
    }
}

struct GeomPt {
    float x, y, nx, ny;
};

inline void buildRoundedContour(float x, float y, float w, float h, float rad, std::vector<GeomPt>& out) {
    out.clear();
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
        !std::isfinite(rad) || w <= 0.f || h <= 0.f) return;
    rad = std::clamp(rad, 0.f, std::min(w, h) * 0.5f);
    if (rad < 0.75f) {
        out.push_back({x, y, -0.7071f, -0.7071f});
        out.push_back({x + w, y, 0.7071f, -0.7071f});
        out.push_back({x + w, y + h, 0.7071f, 0.7071f});
        out.push_back({x, y + h, -0.7071f, 0.7071f});
        return;
    }
    constexpr float kPi = 3.14159265358979323846f;
    int seg = std::clamp(static_cast<int>(std::ceil(rad * 0.65f)), 5, 16);
    float cx[4] = {x + w - rad, x + w - rad, x + rad, x + rad};
    float cy[4] = {y + rad, y + h - rad, y + h - rad, y + rad};
    float a0[4] = {-kPi * 0.5f, 0.f, kPi * 0.5f, kPi};
    out.reserve(static_cast<size_t>(seg + 1) * 4);
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i <= seg; ++i) {
            float a = a0[k] + (kPi * 0.5f) * (static_cast<float>(i) / static_cast<float>(seg));
            float nx = std::cos(a), ny = std::sin(a);
            out.push_back({cx[k] + rad * nx, cy[k] + rad * ny, nx, ny});
        }
    }
}

inline SDL_FColor makeFC(Uint8 r, Uint8 g, Uint8 b, float alpha01) {
    float a = std::clamp(alpha01, 0.f, 1.f);
    return SDL_FColor{r / 255.f, g / 255.f, b / 255.f, a};
}

inline void emitContourStrip(SDL_Renderer* rd, const std::vector<GeomPt>& pts,
                             const float* offs, const float* alphas, int m,
                             Uint8 r, Uint8 g, Uint8 b, float baseA) {
    int n = static_cast<int>(pts.size());
    if (n < 3 || m < 2 || !offs || !alphas || !rd) return;
    static std::vector<SDL_Vertex> vtx;
    static std::vector<int> idx;
    vtx.clear();
    idx.clear();
    vtx.reserve(static_cast<size_t>(n) * m);
    idx.reserve(static_cast<size_t>(n) * (m - 1) * 6);
    for (int i = 0; i < n; ++i) {
        for (int k = 0; k < m; ++k) {
            SDL_Vertex v{};
            v.position = {pts[i].x + pts[i].nx * offs[k], pts[i].y + pts[i].ny * offs[k]};
            v.color = makeFC(r, g, b, baseA * alphas[k]);
            vtx.push_back(v);
        }
    }
    for (int s = 0; s < n; ++s) {
        int i = s, j = (s + 1) % n;
        for (int k = 0; k < m - 1; ++k) {
            int a = i * m + k, b2 = i * m + k + 1, c = j * m + k + 1, d = j * m + k;
            idx.push_back(a); idx.push_back(b2); idx.push_back(c);
            idx.push_back(a); idx.push_back(c); idx.push_back(d);
        }
    }
    SDL_RenderGeometry(rd, nullptr, vtx.data(), static_cast<int>(vtx.size()), idx.data(), static_cast<int>(idx.size()));
}

inline void fillRoundedPx(SDL_Renderer* rd, float x, float y, float w, float h, float rad,
                          Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (!rd || w <= 0.f || h <= 0.f || a == 0) return;
    float ba = a / 255.f;
    static std::vector<GeomPt> pts;
    buildRoundedContour(x, y, w, h, rad, pts);
    int n = static_cast<int>(pts.size());
    if (n < 3) return;
    float inOff = std::min(0.45f, std::min(w, h) * 0.25f);
    static std::vector<SDL_Vertex> vtx;
    static std::vector<int> idx;
    vtx.clear();
    idx.clear();
    vtx.reserve(static_cast<size_t>(n) + 1);
    idx.reserve(static_cast<size_t>(n) * 3);
    SDL_FColor fc = makeFC(r, g, b, ba);
    vtx.push_back({{x + w * 0.5f, y + h * 0.5f}, fc, {0.f, 0.f}});
    for (int i = 0; i < n; ++i) {
        vtx.push_back({{pts[i].x - pts[i].nx * inOff, pts[i].y - pts[i].ny * inOff}, fc, {0.f, 0.f}});
        idx.push_back(0);
        idx.push_back(i + 1);
        idx.push_back((i + 1) % n + 1);
    }
    SDL_RenderGeometry(rd, nullptr, vtx.data(), static_cast<int>(vtx.size()), idx.data(), static_cast<int>(idx.size()));
    const float offs[2] = {-inOff, 0.55f};
    const float als[2] = {1.f, 0.f};
    emitContourStrip(rd, pts, offs, als, 2, r, g, b, ba);
}

inline void strokeRoundedPx(SDL_Renderer* rd, float x, float y, float w, float h, float rad, float bwPx,
                            Uint8 r, Uint8 g, Uint8 b, Uint8 a) {
    if (!rd || w <= 0.f || h <= 0.f || bwPx <= 0.f || a == 0) return;
    float tp = std::max(1.f, bwPx);
    float px = x + tp * 0.5f;
    float py = y + tp * 0.5f;
    float pw = w - tp;
    float ph = h - tp;
    float prad = std::max(0.5f, rad - tp * 0.5f);
    if (pw <= 0.f || ph <= 0.f) return;
    static std::vector<GeomPt> pts;
    buildRoundedContour(px, py, pw, ph, prad, pts);
    float ht = tp * 0.5f;
    float inn = std::max(0.f, ht - 0.5f);
    const float offs[4] = {-ht - 0.5f, -inn, inn, ht + 0.5f};
    const float als[4] = {0.f, 1.f, 1.f, 0.f};
    emitContourStrip(rd, pts, offs, als, 4, r, g, b, a / 255.f);
}

// Outer hollow glow / shadow around rounded card perimeter (zero interior fill for translucent surfaces)
inline void outerHaloRoundedPx(SDL_Renderer* rd, float x, float y, float w, float h, float rad,
                               float offYPx, float spreadPx, Uint8 r, Uint8 g, Uint8 b, float alpha01, bool hollow) {
    if (!rd || w <= 0.f || h <= 0.f || alpha01 <= 0.002f || spreadPx <= 0.f) return;
    static std::vector<GeomPt> pts;
    buildRoundedContour(x, y + offYPx, w, h, rad, pts);
    if (hollow) {
        const float offs[5] = {-0.2f, 0.15f * spreadPx, 0.42f * spreadPx, 0.72f * spreadPx, spreadPx};
        const float als[5] = {0.f, 0.85f, 0.48f, 0.16f, 0.f};
        emitContourStrip(rd, pts, offs, als, 5, r, g, b, alpha01);
    } else {
        const float offs[5] = {-1.0f, 0.18f * spreadPx, 0.45f * spreadPx, 0.72f * spreadPx, spreadPx};
        const float als[5] = {1.f, 0.62f, 0.28f, 0.09f, 0.f};
        emitContourStrip(rd, pts, offs, als, 5, r, g, b, alpha01);
    }
}

}  // namespace Utils
}  // namespace TTS
