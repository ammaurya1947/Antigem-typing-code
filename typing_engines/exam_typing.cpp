#include "exam_typing.hpp"
#include "app_prefs.hpp"
#include "typing_backend.hpp"
#include "review_page.hpp"
#include "hindi_keymap.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"
#include "tts_utils.hpp"

#include <SDL3/SDL.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#if __has_include(<harfbuzz/hb.h>)
#include <harfbuzz/hb.h>
#include <harfbuzz/hb-ot.h>
#else
#include <hb.h>
#include <hb-ot.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ExamTyping {
namespace {

// -----------------------------------------------------------------------------
//  FreeType + HarfBuzz Font Engine
// -----------------------------------------------------------------------------
namespace fthb {

using Bytes = std::vector<unsigned char>;
FT_Library g_lib = nullptr;

bool init() { return g_lib != nullptr || FT_Init_FreeType(&g_lib) == 0; }

struct Font {
    const Bytes* bytes = nullptr;
    FT_Face ft = nullptr;
    hb_blob_t* blob = nullptr;
    hb_face_t* hbFace = nullptr;
    hb_font_t* hbFont = nullptr;
    int px = 0, asc = 0, desc = 0;
    bool bold = false, light = false, deva = false;
    int id = 0;
};

struct GlyphTex {
    SDL_Texture* tex = nullptr;
    int left = 0, top = 0, w = 0, h = 0;
    std::list<uint64_t>::iterator lruIt;
};

static constexpr size_t kMaxGlyphCache = 1024;
std::unordered_map<uint64_t, GlyphTex> g_glyphCache;
std::list<uint64_t> g_glyphLru;
hb_buffer_t* g_hbBuf = nullptr;

hb_buffer_t* ensureHbBuf() {
    if (!g_hbBuf) g_hbBuf = hb_buffer_create();
    return g_hbBuf;
}

void invalidateGlyphCache() {
    for (auto& kv : g_glyphCache) {
        if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    }
    g_glyphCache.clear();
    g_glyphLru.clear();
}

void dropGlyphsOf(int fontId) {
    for (auto it = g_glyphCache.begin(); it != g_glyphCache.end();) {
        if ((int)(it->first >> 40) == fontId) {
            if (it->second.tex) SDL_DestroyTexture(it->second.tex);
            g_glyphLru.erase(it->second.lruIt);
            it = g_glyphCache.erase(it);
        } else {
            ++it;
        }
    }
}

Font* openMem(int fbIdx, int px, bool deva) {
    if (!init() || px < 1) return nullptr;
    const Bytes& bytes = TTF_ScriptText::fb64Bytes(fbIdx);
    if (bytes.empty()) return nullptr;

    Font* f = new Font;
    f->bytes = &bytes;
    f->deva = deva;
    if (FT_New_Memory_Face(g_lib, bytes.data(), (FT_Long)bytes.size(), 0, &f->ft) != 0) {
        delete f;
        return nullptr;
    }
    if (FT_Set_Pixel_Sizes(f->ft, 0, (FT_UInt)px) != 0) {
        FT_Done_Face(f->ft);
        delete f;
        return nullptr;
    }
    f->blob = hb_blob_create((const char*)bytes.data(), (unsigned)bytes.size(),
                             HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    f->hbFace = hb_face_create(f->blob, 0);
    f->hbFont = hb_font_create(f->hbFace);
    hb_ot_font_set_funcs(f->hbFont);
    hb_font_set_scale(f->hbFont, px * 64, px * 64);

    static int nextId = 1;
    f->id = nextId++;
    f->px = px;
    f->asc = (int)((f->ft->size->metrics.ascender + 63) >> 6);
    f->desc = (int)((-f->ft->size->metrics.descender + 63) >> 6);
    return f;
}

void close(Font* f) {
    if (!f) return;
    dropGlyphsOf(f->id);
    if (f->hbFont) hb_font_destroy(f->hbFont);
    if (f->hbFace) hb_face_destroy(f->hbFace);
    if (f->blob) hb_blob_destroy(f->blob);
    if (f->ft) FT_Done_Face(f->ft);
    delete f;
}

int height(const Font* f) { return f ? (f->asc + f->desc) : 16; }

long boldStrength(const Font* f) {
    return FT_MulFix(f->ft->units_per_EM, f->ft->size->metrics.y_scale) / 14;
}

bool shapeChar(Font* f, uint32_t ch, uint32_t& gid, int& adv26) {
    hb_buffer_t* buf = ensureHbBuf();
    if (!buf) return false;
    hb_buffer_reset(buf);
    hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
    hb_buffer_set_script(buf, HB_SCRIPT_LATIN);
    hb_buffer_set_language(buf, hb_language_from_string("en", -1));
    hb_buffer_add_utf32(buf, &ch, 1, 0, 1);
    hb_shape(f->hbFont, buf, nullptr, 0);

    unsigned n = 0;
    hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(buf, &n);
    hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(buf, &n);
    bool ok = n > 0;
    if (ok) {
        gid = gi[0].codepoint;
        adv26 = gp[0].x_advance + (f->bold ? (int)boldStrength(f) : 0);
    }
    return ok;
}

int glyphAdvPx(Font* f, uint32_t ch) {
    uint32_t gid = 0;
    int adv26 = 0;
    if (!shapeChar(f, ch, gid, adv26)) return 0;
    return (adv26 + 32) >> 6;
}

SDL_Surface* renderGlyph(Font* f, uint32_t ch, SDL_Color /*fg*/) {
    uint32_t gid = 0;
    int adv26 = 0;
    if (!shapeChar(f, ch, gid, adv26)) return nullptr;

    FT_Int32 flags = FT_LOAD_NO_BITMAP | (f->light ? FT_LOAD_TARGET_LIGHT : FT_LOAD_DEFAULT);
    if (FT_Load_Glyph(f->ft, gid, flags) != 0) return nullptr;
    FT_GlyphSlot slot = f->ft->glyph;
    if (f->bold && slot->format == FT_GLYPH_FORMAT_OUTLINE) FT_Outline_Embolden(&slot->outline, boldStrength(f));
    if (slot->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0) return nullptr;

    const FT_Bitmap& bm = slot->bitmap;
    const int left = slot->bitmap_left, top = slot->bitmap_top;
    const int adv = (adv26 + 32) >> 6;
    const int cellW = std::max(1, std::max(adv, left + (int)bm.width));
    const int cellH = std::max(1, height(f));

    SDL_Surface* sf = SDL_CreateSurface(cellW, cellH, SDL_PIXELFORMAT_RGBA32);
    if (!sf) return nullptr;
    for (int y = 0; y < cellH; ++y) std::memset((Uint8*)sf->pixels + (size_t)y * sf->pitch, 0, (size_t)cellW * 4);

    for (int y = 0; y < (int)bm.rows; ++y) {
        const int dy = f->asc - top + y;
        if (dy < 0 || dy >= cellH) continue;
        Uint8* d = (Uint8*)sf->pixels + (size_t)dy * sf->pitch;
        const unsigned char* row = bm.buffer + (ptrdiff_t)y * bm.pitch;
        for (int x = 0; x < (int)bm.width; ++x) {
            const int dx = left + x;
            if (dx < 0 || dx >= cellW) continue;
            Uint8 a = 0;
            if (bm.pixel_mode == FT_PIXEL_MODE_GRAY) a = row[x];
            else if (bm.pixel_mode == FT_PIXEL_MODE_MONO) a = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
            d[dx * 4 + 0] = d[dx * 4 + 1] = d[dx * 4 + 2] = 255;
            d[dx * 4 + 3] = a;
        }
    }
    return sf;
}

struct ShapedGlyph {
    uint32_t gid = 0;
    int x = 0, y = 0, penX = 0, adv = 0;
};
struct Shaped {
    std::vector<ShapedGlyph> g;
    int width = 0;
};

Shaped shape(Font* f, const std::u32string& u, bool deva) {
    Shaped out;
    if (!f || u.empty()) return out;

    hb_buffer_t* buf = ensureHbBuf();
    if (!buf) return out;
    hb_buffer_reset(buf);
    hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
    hb_buffer_set_script(buf, deva ? HB_SCRIPT_DEVANAGARI : HB_SCRIPT_LATIN);
    hb_buffer_set_language(buf, hb_language_from_string(deva ? "hi" : "en", -1));
    hb_buffer_add_utf32(buf, (const uint32_t*)u.data(), (int)u.size(), 0, (int)u.size());
    hb_shape(f->hbFont, buf, nullptr, 0);

    unsigned n = 0;
    hb_glyph_info_t* gi = hb_buffer_get_glyph_infos(buf, &n);
    hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(buf, &n);
    const int extra = f->bold ? (int)boldStrength(f) : 0;
    int pen = 0;
    out.g.reserve(n);
    for (unsigned i = 0; i < n; ++i) {
        ShapedGlyph s;
        s.gid = gi[i].codepoint;
        s.x = pen + gp[i].x_offset;
        s.y = gp[i].y_offset;
        s.penX = pen;
        s.adv = gp[i].x_advance + extra;
        out.g.push_back(s);
        pen += s.adv;
    }
    out.width = (pen + 32) >> 6;
    return out;
}

GlyphTex& glyphTex(SDL_Renderer* rd, Font* f, uint32_t gid) {
    const uint64_t key = ((uint64_t)(uint32_t)f->id << 40) | gid;
    auto it = g_glyphCache.find(key);
    if (it != g_glyphCache.end()) {
        g_glyphLru.splice(g_glyphLru.begin(), g_glyphLru, it->second.lruIt);
        return it->second;
    }

    if (g_glyphCache.size() >= kMaxGlyphCache && !g_glyphLru.empty()) {
        uint64_t oldKey = g_glyphLru.back();
        g_glyphLru.pop_back();
        auto oit = g_glyphCache.find(oldKey);
        if (oit != g_glyphCache.end()) {
            if (oit->second.tex) SDL_DestroyTexture(oit->second.tex);
            g_glyphCache.erase(oit);
        }
    }

    g_glyphLru.push_front(key);
    GlyphTex& e = g_glyphCache[key];
    e.lruIt = g_glyphLru.begin();
    FT_Int32 flags = FT_LOAD_NO_BITMAP | (f->light ? FT_LOAD_TARGET_LIGHT : FT_LOAD_DEFAULT);
    if (FT_Load_Glyph(f->ft, gid, flags) != 0) return e;
    FT_GlyphSlot slot = f->ft->glyph;
    if (f->bold && slot->format == FT_GLYPH_FORMAT_OUTLINE) FT_Outline_Embolden(&slot->outline, boldStrength(f));
    if (slot->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0) return e;

    const FT_Bitmap& bm = slot->bitmap;
    e.left = slot->bitmap_left;
    e.top = slot->bitmap_top;
    e.w = (int)bm.width;
    e.h = (int)bm.rows;
    if (e.w == 0 || e.h == 0) return e;

    SDL_Surface* sf = SDL_CreateSurface(e.w, e.h, SDL_PIXELFORMAT_RGBA32);
    if (!sf) return e;
    for (int y = 0; y < e.h; ++y) {
        Uint8* d = (Uint8*)sf->pixels + (size_t)y * sf->pitch;
        const unsigned char* row = bm.buffer + (ptrdiff_t)y * bm.pitch;
        for (int x = 0; x < e.w; ++x) {
            Uint8 a = 0;
            if (bm.pixel_mode == FT_PIXEL_MODE_GRAY) a = row[x];
            else if (bm.pixel_mode == FT_PIXEL_MODE_MONO) a = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
            d[x * 4 + 0] = d[x * 4 + 1] = d[x * 4 + 2] = 255;
            d[x * 4 + 3] = a;
        }
    }
    e.tex = SDL_CreateTextureFromSurface(rd, sf);
    SDL_DestroySurface(sf);
    if (e.tex) {
        SDL_SetTextureBlendMode(e.tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(e.tex, SDL_SCALEMODE_NEAREST);
    }
    return e;
}

void draw(SDL_Renderer* rd, Font* f, const Shaped& s, float x, float baselineY, SDL_Color c) {
    if (!f || !rd) return;
    for (const ShapedGlyph& g : s.g) {
        GlyphTex& e = glyphTex(rd, f, g.gid);
        if (!e.tex) continue;
        SDL_SetTextureColorMod(e.tex, c.r, c.g, c.b);
        SDL_SetTextureAlphaMod(e.tex, c.a);
        const SDL_FRect d{x + (float)((g.x + 32) >> 6) + (float)e.left,
                          baselineY - (float)((g.y + 32) >> 6) - (float)e.top,
                          (float)e.w, (float)e.h};
        SDL_RenderTexture(rd, e.tex, nullptr, &d);
    }
}

}  // namespace fthb

// -----------------------------------------------------------------------------
//  Settings & Colors
// -----------------------------------------------------------------------------
constexpr bool  USE_TEXT_INPUT = false;
constexpr float REF_H          = 720.0f;
constexpr float LINE_FILL      = 0.80f;
constexpr float FONT_CAP_DP    = 56.0f;
constexpr float FONT_FLOOR_DP  = 12.0f;
constexpr int   FONT_STEPS     = 13;
constexpr float START_FONT_DP  = 29.0f;
constexpr int   MAX_OVERFLOW   = 128;

struct Col { Uint8 r, g, b, a; };
Col rgba(int r, int g, int b, int a = 255) { return Col{(Uint8)r, (Uint8)g, (Uint8)b, (Uint8)a}; }

const Col WHITE      = rgba(255, 255, 255);
const Col BLACK      = rgba(15, 23, 42);
const Col BLUE       = rgba(37, 99, 235);     // Crisp cobalt exam accent
const Col SKY_BLUE   = rgba(74, 144, 217);
const Col RED        = rgba(220, 38, 38);
const Col GREEN      = rgba(22, 163, 74);
const Col AMBER      = rgba(217, 119, 6);
const Col INK        = rgba(15, 23, 42);
const Col INK_SOFT   = rgba(64, 78, 98);
const Col LINE_DDD   = rgba(203, 213, 225);
const Col LINE_CCC   = rgba(148, 163, 184);
const Col LINE_E0    = rgba(186, 200, 218);
const Col INPUT_BG   = rgba(244, 248, 255);
const Col INPUT_EDGE = rgba(148, 163, 184);
const Col STAT_BG    = rgba(42, 49, 61);

float sat(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }
int   clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
Uint8 lerp8(Uint8 a, Uint8 b, float t) { return (Uint8)std::lround(a + (b - a) * t); }
Col mixCol(Col a, Col b, float t) {
    t = sat(t);
    return Col{lerp8(a.r, b.r, t), lerp8(a.g, b.g, t), lerp8(a.b, b.b, t), lerp8(a.a, b.a, t)};
}
Col scaleAlpha(Col c, float k) { c.a = (Uint8)std::lround(c.a * sat(k)); return c; }
float easeTo(float cur, float target, float rate, float dt) { return cur + (target - cur) * (1.f - std::exp(-rate * dt)); }
bool inRect(const SDL_Rect& r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }

struct Spring { float x = 0.f, v = 0.f; };
void springStep(Spring& s, float target, float w, float dt) {
    float d = s.x - target, e = std::exp(-w * dt), tmp = (s.v + w * d) * dt;
    s.x = target + (d + tmp) * e;
    s.v = (s.v - w * tmp) * e;
}
void springSnap(Spring& s, float val) { s.x = val; s.v = 0.f; }

// -----------------------------------------------------------------------------
//  Software Icon Rasterizer (AA SDF sprites + Win7 scrollbar)
// -----------------------------------------------------------------------------
struct V2 { float x, y; };
V2 operator-(V2 a, V2 b) { return V2{a.x - b.x, a.y - b.y}; }
float dot(V2 a, V2 b) { return a.x * b.x + a.y * b.y; }

struct Img {
    int w, h;
    std::vector<Uint8> d;
    Img(int W, int H) : w(W), h(H), d((size_t)W * H * 4, 0) {}
};

float sdSeg(V2 p, V2 a, V2 b) {
    V2 pa = p - a, ba = b - a;
    float h = sat(dot(pa, ba) / std::max(1e-6f, dot(ba, ba)));
    V2 d{pa.x - ba.x * h, pa.y - ba.y * h};
    return std::sqrt(dot(d, d));
}
float sdTri(V2 p, V2 a, V2 b, V2 c) {
    V2 e0 = b - a, e1 = c - b, e2 = a - c;
    V2 v0 = p - a, v1 = p - b, v2 = p - c;
    V2 q0{v0.x - e0.x * sat(dot(v0, e0) / dot(e0, e0)), v0.y - e0.y * sat(dot(v0, e0) / dot(e0, e0))};
    V2 q1{v1.x - e1.x * sat(dot(v1, e1) / dot(e1, e1)), v1.y - e1.y * sat(dot(v1, e1) / dot(e1, e1))};
    V2 q2{v2.x - e2.x * sat(dot(v2, e2) / dot(e2, e2)), v2.y - e2.y * sat(dot(v2, e2) / dot(e2, e2))};
    float s = (e0.x * e2.y - e0.y * e2.x) < 0.f ? -1.f : 1.f;
    float dm = std::min(dot(q0, q0), std::min(dot(q1, q1), dot(q2, q2)));
    float cm = std::min(s * (v0.x * e0.y - v0.y * e0.x),
               std::min(s * (v1.x * e1.y - v1.y * e1.x), s * (v2.x * e2.y - v2.y * e2.x)));
    return (cm >= 0.f ? -1.f : 1.f) * std::sqrt(dm);
}
float sdPoly(V2 p, const V2* v, int n) {
    float d = dot(p - v[0], p - v[0]), s = 1.f;
    for (int i = 0, j = n - 1; i < n; j = i, ++i) {
        V2 e = v[j] - v[i], w = p - v[i];
        float t = sat(dot(w, e) / dot(e, e));
        V2 b{w.x - e.x * t, w.y - e.y * t};
        d = std::min(d, dot(b, b));
        bool c1 = p.y >= v[i].y, c2 = p.y < v[j].y, c3 = e.x * w.y > e.y * w.x;
        if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) s = -s;
    }
    return s * std::sqrt(d);
}
float sdRoundBox(V2 p, V2 c, V2 half, float r) {
    float qx = std::fabs(p.x - c.x) - (half.x - r), qy = std::fabs(p.y - c.y) - (half.y - r);
    float ox = std::max(qx, 0.f), oy = std::max(qy, 0.f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.f) - r;
}
float coverage(float sd) { return sat(0.5f - sd); }

void putPx(Img& im, int x, int y, Col c, float cov) {
    if (cov <= 0.f) return;
    Uint8* p = &im.d[((size_t)y * im.w + x) * 4];
    float sa = cov * c.a / 255.f, da = p[3] / 255.f, oa = sa + da * (1.f - sa);
    if (oa <= 0.f) return;
    const float sc[3] = {(float)c.r, (float)c.g, (float)c.b};
    for (int k = 0; k < 3; ++k) {
        p[k] = (Uint8)std::lround(clampf((sc[k] * sa + p[k] * da * (1.f - sa)) / oa, 0.f, 255.f));
    }
    p[3] = (Uint8)std::lround(clampf(oa * 255.f, 0.f, 255.f));
}

SDL_FRect FR(const SDL_Rect& r) { return SDL_FRect{(float)r.x, (float)r.y, (float)r.w, (float)r.h}; }
void blitI(SDL_Renderer* rd, SDL_Texture* t, const SDL_Rect* src, const SDL_Rect* dst) {
    SDL_FRect d = FR(*dst);
    if (src) { SDL_FRect s = FR(*src); SDL_RenderTexture(rd, t, &s, &d); }
    else SDL_RenderTexture(rd, t, nullptr, &d);
}
void blitFlip(SDL_Renderer* rd, SDL_Texture* t, const SDL_Rect& dst, bool flipV) {
    SDL_FRect d = FR(dst);
    SDL_RenderTextureRotated(rd, t, nullptr, &d, 0.0, nullptr, flipV ? SDL_FLIP_VERTICAL : SDL_FLIP_NONE);
}

class Gfx {
public:
    SDL_Renderer* rd = nullptr;
    SDL_Texture* fade_ = nullptr;

    void reset() {
        if (fade_) SDL_DestroyTexture(fade_);
        fade_ = nullptr;
    }

    void fadeBand(const SDL_Rect& r, Col c, bool flipped) {
        if (r.w <= 0 || r.h <= 0) return;
        if (!fade_) {
            Img im(2, 64);
            for (int y = 0; y < 64; ++y) {
                float t = 1.f - y / 63.f, a = t * t * (3.f - 2.f * t);
                for (int x = 0; x < 2; ++x) putPx(im, x, y, WHITE, a);
            }
            fade_ = upload(im);
            if (!fade_) return;
        }
        SDL_SetTextureColorMod(fade_, c.r, c.g, c.b);
        SDL_SetTextureAlphaMod(fade_, c.a);
        blitFlip(rd, fade_, r, flipped);
    }

    SDL_Texture* upload(Img& im) const {
        SDL_Surface* s = SDL_CreateSurfaceFrom(im.w, im.h, SDL_PIXELFORMAT_RGBA32, im.d.data(), im.w * 4);
        if (!s) return nullptr;
        SDL_Texture* t = SDL_CreateTextureFromSurface(rd, s);
        SDL_DestroySurface(s);
        if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        return t;
    }

    void fill(const SDL_Rect& r, Col c) const {
        if (c.a == 0 || r.w <= 0 || r.h <= 0 || !rd) return;
        SDL_SetRenderDrawColor(rd, c.r, c.g, c.b, c.a);
        SDL_FRect fr = FR(r);
        SDL_RenderFillRect(rd, &fr);
    }

    void clear(Col c) const {
        if (!rd) return;
        SDL_SetRenderDrawColor(rd, c.r, c.g, c.b, 255);
        SDL_RenderClear(rd);
    }

    // Strict card-rendering-rules compliant AA rounded fill + separate AA border stroke (no overlapping overdraw)
    void rounded(float x, float y, float w, float h, float rad, Col c) const {
        TTS::Utils::fillRoundedPx(rd, x, y, w, h, rad, c.r, c.g, c.b, c.a);
    }
    void rounded(const SDL_Rect& r, int rad, Col c) const {
        rounded((float)r.x, (float)r.y, (float)r.w, (float)r.h, (float)rad, c);
    }
    void card(const SDL_Rect& r, float rad, Col fillC, Col borderC, float bw) const {
        TTS::Utils::fillRoundedPx(rd, (float)r.x, (float)r.y, (float)r.w, (float)r.h, rad,
                                  fillC.r, fillC.g, fillC.b, fillC.a);
        if (borderC.a > 0 && bw > 0.f) {
            TTS::Utils::strokeRoundedPx(rd, (float)r.x, (float)r.y, (float)r.w, (float)r.h, rad, bw,
                                        borderC.r, borderC.g, borderC.b, borderC.a);
        }
    }
    void shadowHollow(float x, float y, float w, float h, float rad, float offY, float spread, float alpha) const {
        TTS::Utils::outerHaloRoundedPx(rd, x, y, w, h, rad, offY, spread, 15, 23, 42, alpha, true);
    }
};

// -----------------------------------------------------------------------------
//  Multi-Script Fonts (Inter ASCII Fast Atlas + HarfBuzz UTF-8 / Devanagari)
// -----------------------------------------------------------------------------
struct Atlas {
    SDL_Texture* tex = nullptr;
    int cw = 1, ch = 1, cols = 16;
    int gw[95] = {}, adv[95] = {};
    int height = 0, asc = 0;
};

struct ShapedSeg {
    std::u32string text;
    bool deva = false;
    fthb::Shaped shaped;
    int pxOff = 0;
};
struct ShapedWord {
    int totalW = 0;
    std::vector<ShapedSeg> segs;
};

enum UiFont { UF_SMALL, UF_LABEL, UF_TIMER, UF_TITLE, UF_BUTTON, UF_VALUE, UF_BIG, UF_COUNT };
struct FontStep { int px, atlasIdx, lines; float lh; };

class Fonts {
public:
    SDL_Renderer* rd = nullptr;

    void destroy() {
        for (Atlas& a : ui_) { if (a.tex) SDL_DestroyTexture(a.tex); a = Atlas(); }
        for (Atlas& a : main_) { if (a.tex) SDL_DestroyTexture(a.tex); }
        main_.clear();
        for (fthb::Font* f : uiLatin_) fthb::close(f);
        for (fthb::Font* f : uiDeva_) fthb::close(f);
        for (fthb::Font* f : latin_) fthb::close(f);
        for (fthb::Font* f : deva_) fthb::close(f);
        uiLatin_.clear(); uiDeva_.clear();
        latin_.clear(); deva_.clear();
        steps_.clear();
        shapeCache_.clear();
    }

    bool build(float S, int passageVpH) {
        destroy();
        if (!fthb::init()) return false;
        auto Upx = [S](float dp) { return std::max(9, (int)std::lround(dp * S)); };

        struct Spec { float dp; int fbIdx; bool bold; } specs[UF_COUNT] = {
            {13.0f, 2, false}, // UF_SMALL
            {14.5f, 1, false}, // UF_LABEL
            {17.5f, 3, true }, // UF_TIMER
            {19.0f, 3, true }, // UF_TITLE
            {14.5f, 2, true }, // UF_BUTTON
            {21.0f, 3, true }, // UF_VALUE
            {36.0f, 3, true }, // UF_BIG
        };
        uiLatin_.resize(UF_COUNT, nullptr);
        uiDeva_.resize(UF_COUNT, nullptr);
        for (int i = 0; i < UF_COUNT; ++i) {
            int px = Upx(specs[i].dp);
            fthb::Font* f = fthb::openMem(specs[i].fbIdx, px, false);
            if (!f) return false;
            f->light = true;
            bakeAtlas(f, ui_[i]);
            uiLatin_[i] = f;
            fthb::Font* df = fthb::openMem(9, px, true);
            if (df) df->light = true;
            uiDeva_[i] = df;
        }

        const int floorPx = std::max(10, (int)std::lround(FONT_FLOOR_DP * S));
        const int capPx   = std::max(floorPx + 2, (int)std::lround(FONT_CAP_DP * S));
        const double ratio = std::pow((double)capPx / floorPx, 1.0 / (FONT_STEPS - 1));
        int prevPx = 0;
        for (int i = 0; i < FONT_STEPS; ++i) {
            int px = (int)std::lround(floorPx * std::pow(ratio, i));
            if (px <= prevPx) px = prevPx + 1;
            prevPx = px;
            fthb::Font* lf = fthb::openMem(0, px, false);
            if (!lf) return false;
            lf->light = true;
            float lh = fthb::height(lf) / LINE_FILL;
            int lines = (int)std::floor(passageVpH / lh + 0.0001f);
            if (lines < 1) { fthb::close(lf); break; }
            Atlas a;
            bakeAtlas(lf, a);
            int idx = (int)main_.size();
            main_.push_back(a);
            latin_.push_back(lf);
            fthb::Font* df = fthb::openMem(9, px, true);
            if (df) df->light = true;
            deva_.push_back(df);
            steps_.push_back(FontStep{px, idx, lines, lh});
        }
        return !steps_.empty();
    }

    const Atlas& ui(UiFont f) const { return ui_[f]; }
    int stepCount() const { return (int)steps_.size(); }
    const FontStep& step(int i) const { return steps_[(size_t)clampi(i, 0, stepCount() - 1)]; }
    const Atlas& mainAt(int stepIdx) const { return main_[(size_t)step(stepIdx).atlasIdx]; }
    const Atlas& atlasAt(int idx) const { return main_[(size_t)idx]; }

    int nearestDp(float dp, float S) const {
        int best = 0; float bestD = 1e9f;
        for (int i = 0; i < stepCount(); ++i) {
            float d = std::fabs(steps_[(size_t)i].px / S - dp);
            if (d < bestD) { bestD = d; best = i; }
        }
        return best;
    }

    int width(const Atlas& a, int mainAtlasIdx, const std::string& s) {
        if (!TTS::Utils::hasNonAscii(s)) return asciiWidth(a, s);
        fthb::Font* lf = (mainAtlasIdx >= 0 && mainAtlasIdx < (int)latin_.size()) ? latin_[mainAtlasIdx] : uiLatin_[UF_LABEL];
        fthb::Font* df = (mainAtlasIdx >= 0 && mainAtlasIdx < (int)deva_.size()) ? deva_[mainAtlasIdx] : uiDeva_[UF_LABEL];
        return shapedWord(lf, df, mainAtlasIdx, s).totalW;
    }

    int uiWidth(UiFont f, const std::string& s) {
        if (!TTS::Utils::hasNonAscii(s)) return asciiWidth(ui_[f], s);
        return shapedWord(uiLatin_[f], uiDeva_[f], -(int)f - 1, s).totalW;
    }

    void drawMain(int mainAtlasIdx, const std::string& s, float x, float topY, Col c) {
        if (c.a == 0 || s.empty() || mainAtlasIdx < 0 || mainAtlasIdx >= (int)main_.size()) return;
        const Atlas& a = main_[(size_t)mainAtlasIdx];
        if (!TTS::Utils::hasNonAscii(s)) {
            drawAscii(a, s.data(), s.size(), (int)std::lround(x), topY, c);
            return;
        }
        fthb::Font* lf = latin_[(size_t)mainAtlasIdx];
        fthb::Font* df = deva_[(size_t)mainAtlasIdx];
        const ShapedWord& sw = shapedWord(lf, df, mainAtlasIdx, s);
        SDL_Color sc{c.r, c.g, c.b, c.a};
        float baseline = topY + (float)a.asc;
        for (const ShapedSeg& seg : sw.segs) {
            fthb::Font* useF = (seg.deva && df) ? df : lf;
            fthb::draw(rd, useF, seg.shaped, x + (float)seg.pxOff, baseline, sc);
        }
    }

    void drawUi(UiFont f, const std::string& s, float x, float topY, Col c) {
        if (c.a == 0 || s.empty()) return;
        const Atlas& a = ui_[f];
        if (!TTS::Utils::hasNonAscii(s)) {
            drawAscii(a, s.data(), s.size(), (int)std::lround(x), topY, c);
            return;
        }
        const ShapedWord& sw = shapedWord(uiLatin_[f], uiDeva_[f], -(int)f - 1, s);
        SDL_Color sc{c.r, c.g, c.b, c.a};
        float baseline = topY + (float)a.asc;
        for (const ShapedSeg& seg : sw.segs) {
            fthb::Font* useF = (seg.deva && uiDeva_[f]) ? uiDeva_[f] : uiLatin_[f];
            fthb::draw(rd, useF, seg.shaped, x + (float)seg.pxOff, baseline, sc);
        }
    }

    void drawUiCentered(UiFont f, const std::string& s, const SDL_Rect& box, Col c) {
        int tw = uiWidth(f, s);
        drawUi(f, s, (float)box.x + ((float)box.w - tw) * 0.5f, (float)box.y + ((float)box.h - ui_[f].height) * 0.5f, c);
    }

    std::string ellipsizeUi(UiFont f, std::string s, float maxW) {
        if (uiWidth(f, s) <= maxW) return s;
        while (!s.empty() && uiWidth(f, s + "...") > maxW) TTS::Utils::popLastUtf8(s);
        return s + "...";
    }

    static int asciiWidth(const Atlas& a, const std::string& s) {
        int w = 0;
        for (unsigned char ch : s) if (ch >= 32 && ch <= 126) w += a.adv[ch - 32];
        return w;
    }

    void drawAscii(const Atlas& a, const char* s, size_t n, int x, float y, Col c) const {
        if (c.a == 0 || n == 0 || !a.tex) return;
        SDL_SetTextureColorMod(a.tex, c.r, c.g, c.b);
        SDL_SetTextureAlphaMod(a.tex, c.a);
        for (size_t k = 0; k < n; ++k) {
            unsigned char ch = (unsigned char)s[k];
            if (ch < 32 || ch > 126) continue;
            int i = ch - 32;
            if (a.gw[i] > 0) {
                SDL_FRect src{(float)((i % a.cols) * a.cw), (float)((i / a.cols) * a.ch), (float)(a.gw[i] + 2), (float)a.ch};
                SDL_FRect dst{(float)(x - 1), y - 1.f, (float)(a.gw[i] + 2), (float)a.ch};
                SDL_RenderTexture(rd, a.tex, &src, &dst);
            }
            x += a.adv[i];
        }
    }

private:
    Atlas ui_[UF_COUNT];
    std::vector<fthb::Font*> uiLatin_, uiDeva_;
    std::vector<Atlas> main_;
    std::vector<fthb::Font*> latin_, deva_;
    std::vector<FontStep> steps_;
    std::unordered_map<std::string, ShapedWord> shapeCache_;

    const ShapedWord& shapedWord(fthb::Font* lf, fthb::Font* df, int tag, const std::string& s) {
        if (shapeCache_.size() > 3500) shapeCache_.clear();
        std::string key = std::to_string(tag) + "|" + s;
        auto it = shapeCache_.find(key);
        if (it != shapeCache_.end()) return it->second;

        ShapedWord sw;
        std::u32string u = TTS::Utils::utf8ToU32(s);
        std::vector<TTS::Utils::ScriptSeg> segs;
        TTS::Utils::splitScriptSegs(u, segs);
        int px = 0;
        for (const auto& sg : segs) {
            fthb::Font* useF = (sg.deva && df) ? df : lf;
            fthb::Shaped sh = fthb::shape(useF, sg.text, sg.deva);
            sw.segs.push_back(ShapedSeg{sg.text, sg.deva, std::move(sh), px});
            px += sw.segs.back().shaped.width;
        }
        sw.totalW = px;
        return shapeCache_.emplace(std::move(key), std::move(sw)).first->second;
    }

    void bakeAtlas(fthb::Font* font, Atlas& a) {
        if (a.tex) SDL_DestroyTexture(a.tex);
        a = Atlas();
        a.height = fthb::height(font);
        a.asc = font->asc;

        SDL_Surface* glyph[95] = {};
        const SDL_Color white{255, 255, 255, 255};
        int widest = 1;
        for (int c = 32; c <= 126; ++c) {
            int i = c - 32;
            a.adv[i] = fthb::glyphAdvPx(font, (uint32_t)c);
            if (c == ' ') continue;
            glyph[i] = fthb::renderGlyph(font, (uint32_t)c, white);
            if (glyph[i]) {
                a.gw[i] = glyph[i]->w;
                widest = std::max(widest, glyph[i]->w);
            }
        }
        a.cw = widest + 2;
        a.ch = std::max(1, a.height) + 2;
        const int rows = (95 + a.cols - 1) / a.cols;
        SDL_Surface* sheet = SDL_CreateSurface(a.cw * a.cols, a.ch * rows, SDL_PIXELFORMAT_RGBA32);
        if (sheet) {
            SDL_FillSurfaceRect(sheet, nullptr, 0);
            for (int i = 0; i < 95; ++i) {
                if (!glyph[i]) continue;
                SDL_Rect dst{(i % a.cols) * a.cw + 1, (i / a.cols) * a.ch + 1, glyph[i]->w, glyph[i]->h};
                SDL_BlitSurface(glyph[i], nullptr, sheet, &dst);
            }
            a.tex = SDL_CreateTextureFromSurface(rd, sheet);
            if (a.tex) {
                SDL_SetTextureBlendMode(a.tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(a.tex, SDL_SCALEMODE_NEAREST);
            }
            SDL_DestroySurface(sheet);
        }
        for (SDL_Surface* s : glyph) if (s) SDL_DestroySurface(s);
    }
};

// -----------------------------------------------------------------------------
//  Icons
// -----------------------------------------------------------------------------
struct SbCol { Col border, left, right, arrow; };
const SbCol SB_COLS[3] = {
    {rgba(163, 163, 163), rgba(248, 248, 248), rgba(221, 221, 221), rgba(86, 96, 110)},
    {rgba(60, 127, 177),  rgba(236, 247, 254), rgba(188, 229, 252), rgba(50, 72, 104)},
    {rgba(44, 98, 139),   rgba(198, 230, 247), rgba(140, 201, 236), rgba(24, 40, 66)},
};

class Icons {
public:
    SDL_Texture *speakerOn = nullptr, *speakerOff = nullptr, *check = nullptr, *avatar = nullptr;
    SDL_Texture *sbBtn[3] = {}, *sbThumb[3] = {}, *sbTrack = nullptr, *sbGrip = nullptr;
    int sbCap = 8, sbSrcH = 18, gripW = 0, gripH = 0;

    static int barWidth(float S) { return std::max(10, (int)std::lround(22.f * S)); }

    void destroy() {
        SDL_Texture** singles[] = {&speakerOn, &speakerOff, &check, &avatar, &sbTrack, &sbGrip};
        for (SDL_Texture** t : singles) { if (*t) SDL_DestroyTexture(*t); *t = nullptr; }
        for (int i = 0; i < 3; ++i) {
            if (sbBtn[i]) SDL_DestroyTexture(sbBtn[i]);
            if (sbThumb[i]) SDL_DestroyTexture(sbThumb[i]);
            sbBtn[i] = sbThumb[i] = nullptr;
        }
    }

    void build(const Gfx& g, float S) {
        destroy();
        int btn = px(32, S), cb = px(20, S), av = px(92, S);
        speakerOn = bakeSpeaker(g, btn, true);
        speakerOff = bakeSpeaker(g, btn, false);
        check = bakeCheck(g, cb);
        avatar = bakeAvatar(g, av);
        bakeScrollbar(g, S);
    }

private:
    static int px(float v, float S) { return std::max(4, (int)std::lround(v * S)); }
    template <class F>
    static SDL_Texture* bake(const Gfx& g, int w, int h, F shade) {
        Img im(w, h);
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) shade(im, x, y, V2{x + 0.5f, y + 0.5f});
        return g.upload(im);
    }
    static SDL_Texture* bakeSpeaker(const Gfx& g, int s, bool on) {
        const float f = (float)s;
        auto P = [f](float x, float y) { return V2{x * f, y * f}; };
        const V2 body[6] = {P(0.17f, 0.40f), P(0.31f, 0.40f), P(0.51f, 0.25f),
                            P(0.51f, 0.75f), P(0.31f, 0.60f), P(0.17f, 0.60f)};
        const float round = 0.035f * f, hw = std::max(0.9f, 0.035f * f);
        return bake(g, s, s, [&](Img& im, int x, int y, V2 p) {
            float c = coverage(sdPoly(p, body, 6) - round);
            if (on) {
                for (float r : {0.17f, 0.31f}) {
                    V2 prev{};
                    for (int i = 0; i <= 12; ++i) {
                        float ang = (-44.f + 88.f * i / 12.f) * 3.14159265f / 180.f;
                        V2 cur = P(0.52f + r * std::cos(ang), 0.5f + r * std::sin(ang));
                        if (i > 0) c = std::max(c, coverage(sdSeg(p, prev, cur) - hw));
                        prev = cur;
                    }
                }
            } else {
                c = std::max(c, coverage(sdSeg(p, P(0.68f, 0.38f), P(0.88f, 0.62f)) - hw));
                c = std::max(c, coverage(sdSeg(p, P(0.88f, 0.38f), P(0.68f, 0.62f)) - hw));
            }
            putPx(im, x, y, WHITE, c);
        });
    }
    static SDL_Texture* bakeCheck(const Gfx& g, int s) {
        const float f = (float)s, hw = std::max(1.f, 0.085f * f);
        auto P = [f](float x, float y) { return V2{x * f, y * f}; };
        return bake(g, s, s, [&](Img& im, int x, int y, V2 p) {
            float c = std::max(coverage(sdSeg(p, P(0.22f, 0.53f), P(0.42f, 0.72f)) - hw),
                               coverage(sdSeg(p, P(0.42f, 0.72f), P(0.79f, 0.29f)) - hw));
            putPx(im, x, y, WHITE, c);
        });
    }
    static SDL_Texture* bakeAvatar(const Gfx& g, int s) {
        const float f = (float)s, rr = 0.18f * f, inset = std::max(2.f, 0.05f * f);
        const V2 mid{f * 0.5f, f * 0.5f}, outerHalf{f * 0.5f, f * 0.5f}, innerHalf{f * 0.5f - inset, f * 0.5f - inset};
        auto P = [f](float x, float y) { return V2{x * f, y * f}; };
        const V2 shirt[3] = {P(0.395f, 0.64f), P(0.605f, 0.64f), P(0.5f, 0.90f)};
        const V2 blade[3] = {P(0.472f, 0.735f), P(0.528f, 0.735f), P(0.5f, 0.93f)};
        const V2 lapelL[3] = {P(0.395f, 0.64f), P(0.5f, 0.90f), P(0.30f, 0.86f)};
        const V2 lapelR[3] = {P(0.605f, 0.64f), P(0.5f, 0.90f), P(0.70f, 0.86f)};
        return bake(g, s, s, [&](Img& im, int x, int y, V2 p) {
            putPx(im, x, y, rgba(168, 178, 195), coverage(sdRoundBox(p, mid, outerHalf, rr)));
            putPx(im, x, y, WHITE, coverage(sdRoundBox(p, mid, V2{outerHalf.x - 1.f, outerHalf.y - 1.f}, rr - 1.f)));
            float m = coverage(sdRoundBox(p, mid, innerHalf, std::max(1.f, rr - inset)));
            if (m <= 0.f) return;
            float t = sat((p.y - inset) / (f - 2.f * inset));
            putPx(im, x, y, mixCol(rgba(208, 230, 251), rgba(94, 146, 214), t), m);
            V2 bc = P(0.5f, 1.08f);
            float bcov = coverage(std::sqrt(dot(p - bc, p - bc)) - 0.47f * f) * m;
            putPx(im, x, y, mixCol(rgba(42, 64, 110), rgba(26, 40, 74), sat((p.y - 0.62f * f) / (0.4f * f))), bcov);
            putPx(im, x, y, rgba(216, 170, 138), coverage(sdRoundBox(p, P(0.5f, 0.60f), V2{0.065f * f, 0.085f * f}, 0.03f * f)) * m);
            putPx(im, x, y, rgba(246, 248, 251), coverage(sdTri(p, shirt[0], shirt[1], shirt[2])) * bcov);
            putPx(im, x, y, rgba(36, 54, 92), coverage(sdTri(p, lapelL[0], lapelL[1], lapelL[2])) * bcov);
            putPx(im, x, y, rgba(36, 54, 92), coverage(sdTri(p, lapelR[0], lapelR[1], lapelR[2])) * bcov);
            putPx(im, x, y, rgba(37, 99, 235), coverage(sdTri(p, blade[0], blade[1], blade[2])) * bcov);
            V2 hc = P(0.5f, 0.41f);
            float hcov = coverage(std::sqrt(dot(p - hc, p - hc)) - 0.175f * f) * m;
            putPx(im, x, y, mixCol(rgba(252, 226, 202), rgba(224, 178, 144), sat((p.y - (hc.y - 0.175f * f)) / (0.35f * f))), hcov);
            float hairD = std::sqrt(dot(p - P(0.5f, 0.355f), p - P(0.5f, 0.355f)));
            putPx(im, x, y, rgba(54, 44, 40), coverage(hairD - 0.187f * f) * sat((0.385f * f - p.y) / (0.014f * f)) * m);
        });
    }
    static void paintSbBox(Img& im, int w, int h, const SbCol& c, float S, int bw) {
        const float r = std::max(2.f, 2.f * S), bwf = (float)bw;
        const V2 mid{w * 0.5f, h * 0.5f};
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            V2 p{x + 0.5f, y + 0.5f};
            float o = coverage(sdRoundBox(p, mid, V2{w * 0.5f, h * 0.5f}, r));
            if (o <= 0.f) continue;
            putPx(im, x, y, c.border, o);
            float in1 = coverage(sdRoundBox(p, mid, V2{w * 0.5f - bwf, h * 0.5f - bwf}, std::max(0.f, r - bwf)));
            putPx(im, x, y, mixCol(c.left, c.right, sat((x + 0.5f) / w)), in1);
        }
    }
    void bakeScrollbar(const Gfx& g, float S) {
        const int w = barWidth(S), bw = std::max(1, (int)std::lround(S * 0.9f));
        sbCap = (int)std::ceil(std::max(2.f, 2.f * S)) + bw * 2 + 2;
        sbSrcH = sbCap * 2 + 2;
        for (int st = 0; st < 3; ++st) {
            Img btn(w, w);
            paintSbBox(btn, w, w, SB_COLS[st], S, bw);
            const float f = (float)w;
            const V2 a{f * 0.5f, f * 0.36f}, b{f * 0.30f, f * 0.62f}, c{f * 0.70f, f * 0.62f};
            for (int y = 0; y < w; ++y) for (int x = 0; x < w; ++x)
                putPx(btn, x, y, SB_COLS[st].arrow, coverage(sdTri(V2{x + 0.5f, y + 0.5f}, a, b, c)));
            sbBtn[st] = g.upload(btn);
            Img th(w, sbSrcH);
            paintSbBox(th, w, sbSrcH, SB_COLS[st], S, bw);
            sbThumb[st] = g.upload(th);
        }
        Img tr(w, 2);
        for (int y = 0; y < 2; ++y) for (int x = 0; x < w; ++x)
            putPx(tr, x, y, mixCol(rgba(226, 226, 226), rgba(245, 245, 245), sat((x + 0.5f) / w)), 1.f);
        sbTrack = g.upload(tr);
        const int lt = std::max(1, bw);
        gripW = std::max(6, (int)std::lround(w * 0.5f));
        gripH = 8 * lt;
        Img gr(gripW, gripH);
        for (int k = 0; k < 3; ++k) for (int i = 0; i < lt; ++i) for (int x = 0; x < gripW; ++x) {
            putPx(gr, x, k * 3 * lt + i, rgba(150, 150, 150), 1.f);
            putPx(gr, x, k * 3 * lt + lt + i, rgba(255, 255, 255, 235), 1.f);
        }
        sbGrip = g.upload(gr);
    }
};

// -----------------------------------------------------------------------------
//  Word wrapping (UTF-8 & Devanagari-safe; Typing logic via TypingBackend::Attempt)
// -----------------------------------------------------------------------------
struct Place { int line = 0, x = 0, w = 0; };
struct Wrapped { std::vector<Place> p; std::vector<int> lineFirst{0}; int lines = 1; };

void wrapWords(const std::vector<int>& widths, int boxW, int gap, bool justify, Wrapped& out) {
    const size_t n = widths.size();
    out.p.assign(n, Place{});
    out.lineFirst.assign(1, 0);
    out.lines = 1;
    if (n == 0) return;
    int line = 0, cx = 0;
    for (size_t i = 0; i < n; ++i) {
        if (cx > 0 && cx + widths[i] > boxW) {
            ++line; cx = 0;
            out.lineFirst.push_back((int)i);
        }
        out.p[i] = Place{line, cx, widths[i]};
        cx += widths[i] + gap;
    }
    out.lines = line + 1;
    if (!justify) return;
    for (int l = 0; l < line; ++l) {
        int s = out.lineFirst[(size_t)l], e = out.lineFirst[(size_t)l + 1], cnt = e - s;
        if (cnt < 2) continue;
        int end = out.p[(size_t)e - 1].x + out.p[(size_t)e - 1].w, extra = boxW - end;
        if (extra <= 0) continue;
        for (int k = 1; k < cnt; ++k)
            out.p[(size_t)(s + k)].x += (int)std::lround((double)extra * k / (cnt - 1));
    }
}

// -----------------------------------------------------------------------------
//  Physical Key -> Character / Hindi INSCRIPT Mapping
// -----------------------------------------------------------------------------
char keyToChar(SDL_Keycode k, SDL_Keymod mod) {
    if (mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return 0;
    const bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    const bool caps = (mod & SDL_KMOD_CAPS) != 0;
    if (k >= SDLK_A && k <= SDLK_Z) {
        char c = (char)('a' + (k - SDLK_A));
        return (shift != caps) ? (char)(c - 32) : c;
    }
    if (k >= SDLK_0 && k <= SDLK_9) {
        static const char shifted[] = ")!@#$%^&*(";
        return shift ? shifted[k - SDLK_0] : (char)('0' + (k - SDLK_0));
    }
    if (k >= SDLK_KP_1 && k <= SDLK_KP_9) return (char)('1' + (k - SDLK_KP_1));
    switch (k) {
        case SDLK_SPACE:        return ' ';
        case SDLK_KP_0:         return '0';
        case SDLK_MINUS:        return shift ? '_' : '-';
        case SDLK_EQUALS:       return shift ? '+' : '=';
        case SDLK_LEFTBRACKET:  return shift ? '{' : '[';
        case SDLK_RIGHTBRACKET: return shift ? '}' : ']';
        case SDLK_BACKSLASH:    return shift ? '|' : '\\';
        case SDLK_SEMICOLON:    return shift ? ':' : ';';
        case SDLK_APOSTROPHE:   return shift ? '"' : '\'';
        case SDLK_GRAVE:        return shift ? '~' : '`';
        case SDLK_COMMA:        return shift ? '<' : ',';
        case SDLK_PERIOD:       return shift ? '>' : '.';
        case SDLK_SLASH:        return shift ? '?' : '/';
        case SDLK_KP_PERIOD:    return '.';
        case SDLK_KP_PLUS:      return '+';
        case SDLK_KP_MINUS:     return '-';
        case SDLK_KP_MULTIPLY:  return '*';
        case SDLK_KP_DIVIDE:    return '/';
        default: return 0;
    }
}

// -----------------------------------------------------------------------------
//  Layout & Input Box Wrapping
// -----------------------------------------------------------------------------
enum Btn {
    B_SPEAKER, B_MINUS, B_PLUS, B_CHECK, B_UP, B_DOWN, B_QUIT, B_SWITCH, B_SUBMIT,
    B_COUNT
};

struct Layout {
    int cx = 0, cw = 0;
    SDL_Rect pill{}, rSpeaker{}, rMinus{}, rPlus{}, rCheckHit{}, rCheckBox{};
    int div1X = 0, div2X = 0, labelX = 0;
    SDL_Rect avatar{};
    int timerRight = 0, headerMidY = 0, headerLineY = 0;
    SDL_Rect blueBar{};
    SDL_Rect passBox{}, inBox{}, passVp{}, inVp{};
    int passX = 0, passW = 0, inX = 0, inW = 0;
    SDL_Rect sidebar{}, rUp{}, rDown{}, trackR{};
    int sbW = 0;
    SDL_Rect rSwitch{}, rWpm{}, rAcc{}, rQuit{}, rSubmit{};
    float passLH = 1.f, inLH = 1.f, passPad = 0.f, inPad = 0.f;
    int chromeBottom = 0;
};

struct Frag { int line, x, w; std::string text; };
struct InLayout { std::vector<Frag> frags; int lines = 1, caretLine = 0, caretX = 0; };
struct PassLayer { Wrapped wrap; int atlas = 0; float lh = 1.f, cam = 0.f, pad = 0.f; };
struct InLayer   { std::vector<Frag> frags; int atlas = 0; float lh = 1.f, cam = 0.f, pad = 0.f; };

static bool isDevaClusterContCp(char32_t cp) {
    return (cp >= 0x0900 && cp <= 0x0903) || (cp >= 0x093A && cp <= 0x094F) ||
           (cp >= 0x0951 && cp <= 0x0957) || (cp >= 0x0962 && cp <= 0x0963) ||
           cp == 0x200C || cp == 0x200D;
}

static void encodeU32Slice(std::string& out, const std::u32string& u, size_t from, size_t to) {
    out.clear();
    out.reserve((to - from) * 3);
    for (size_t i = from; i < to; ++i) {
        out.append(HindiKeymap::utf8Encode((uint32_t)u[i]));
    }
}

void buildInput(const TypingBackend::Attempt& att, Fonts& fonts, int stepIdx,
                int boxW, int gap, InLayout& out) {
    out.frags.clear();
    out.lines = 1; out.caretLine = 0; out.caretX = 0;
    const Atlas& fa = fonts.mainAt(stepIdx);
    const int atlasIdx = fonts.step(stepIdx).atlasIdx;
    int line = 0, cx = 0;
    const size_t cur = att.curWord();
    const size_t n = std::min(cur + 1, att.wordCount());
    std::string chunk;
    for (size_t i = 0; i < n; ++i) {
        const std::string& s = att.enteredWord(i);
        if (s.empty()) {
            if (i < cur) cx += gap;
            else { out.caretLine = line; out.caretX = std::min(cx, boxW); }
            continue;
        }
        int wt = fonts.width(fa, atlasIdx, s);
        if (wt <= boxW) {
            if (cx > 0 && cx + wt > boxW) { ++line; cx = 0; }
            out.frags.push_back(Frag{line, cx, wt, s});
            if (i == cur) { out.caretLine = line; out.caretX = cx + wt; }
            cx += wt + gap;
        } else {
            if (cx > 0) { ++line; cx = 0; }
            std::u32string u = TTS::Utils::utf8ToU32(s);
            std::vector<size_t> bounds;
            bounds.reserve(u.size() + 1);
            bounds.push_back(0);
            for (size_t j = 1; j < u.size(); ++j) {
                if (isDevaClusterContCp(u[j]) || u[j - 1] == 0x094D) continue;
                bounds.push_back(j);
            }
            bounds.push_back(u.size());
            size_t bi = 0;
            int lastW = 0;
            while (bi + 1 < bounds.size()) {
                size_t startCp = bounds[bi];
                size_t lo = bi + 1;
                size_t hi = bounds.size() - 1;
                size_t bestIdx = lo;
                encodeU32Slice(chunk, u, startCp, bounds[lo]);
                int bestW = fonts.width(fa, atlasIdx, chunk);
                if (bestW <= boxW && lo < hi) {
                    size_t l = lo + 1, r = hi;
                    while (l <= r) {
                        size_t mid = l + (r - l) / 2;
                        encodeU32Slice(chunk, u, startCp, bounds[mid]);
                        int mw = fonts.width(fa, atlasIdx, chunk);
                        if (mw <= boxW) {
                            bestIdx = mid;
                            bestW = mw;
                            l = mid + 1;
                        } else {
                            if (mid == 0) break;
                            r = mid - 1;
                        }
                    }
                }
                encodeU32Slice(chunk, u, startCp, bounds[bestIdx]);
                out.frags.push_back(Frag{line, 0, bestW, chunk});
                bi = bestIdx;
                lastW = bestW;
                if (bi + 1 < bounds.size()) ++line;
            }
            if (i == cur) { out.caretLine = line; out.caretX = lastW; }
            cx = lastW + gap;
        }
    }
    out.lines = line + 1;
}

std::vector<std::string> splitUtf8Words(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (char ch : text) {
        unsigned char c = (unsigned char)ch;
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else if (c >= 33) {
            cur.push_back(ch);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

float lineY(int line, float lh) { return std::floor(line * lh + 0.5f); }
float smooth01(float t) { t = sat(t); return t * t * (3.f - 2.f * t); }

// -----------------------------------------------------------------------------
//  Exam Typing Sound Player (loops exam hall sound asset while speakerOn)
// -----------------------------------------------------------------------------
struct ExamSoundPlayer {
    SDL_AudioStream* stream = nullptr;
    SDL_AudioSpec    spec{};
    Uint8*           pcmRaw = nullptr;
    const Sint16*    samples = nullptr;
    size_t           sampleCount = 0;
    size_t           cursor = 0;
    float            gain = 0.f;
    std::atomic<bool> active{false};

    static void SDLCALL callback(void* userdata, SDL_AudioStream* st, int additional, int /*total*/) {
        auto* self = static_cast<ExamSoundPlayer*>(userdata);
        if (!self || !self->samples || self->sampleCount == 0 || additional <= 0) return;

        const bool wantOn = self->active.load(std::memory_order_relaxed);
        const int ch = std::max(1, self->spec.channels);
        const size_t totalFrames = self->sampleCount / (size_t)ch;
        if (totalFrames == 0) return;
        const float step = 1.0f / std::max(1.0f, 0.025f * (float)std::max(8000, self->spec.freq));

        Sint16 buf[2048];
        int remBytes = additional;
        while (remBytes > 0) {
            int maxSamp = std::min(remBytes / (int)sizeof(Sint16), 2048);
            int maxFrames = maxSamp / ch;
            if (maxFrames <= 0) break;
            int putSamp = maxFrames * ch;

            if (!wantOn && self->gain <= 0.0001f) {
                std::memset(buf, 0, (size_t)putSamp * sizeof(Sint16));
            } else {
                for (int f = 0; f < maxFrames; ++f) {
                    if (wantOn) self->gain = std::min(1.0f, self->gain + step);
                    else        self->gain = std::max(0.0f, self->gain - step);

                    const size_t base = self->cursor * (size_t)ch;
                    for (int c = 0; c < ch; ++c) {
                        Sint16 s = self->samples[base + (size_t)c];
                        float scaled = (float)s * self->gain;
                        buf[f * ch + c] = (Sint16)std::clamp((int)std::lround(scaled), -32768, 32767);
                    }
                    if (++self->cursor >= totalFrames) self->cursor = 0;
                }
            }
            SDL_PutAudioStreamData(st, buf, putSamp * (int)sizeof(Sint16));
            remBytes -= putSamp * (int)sizeof(Sint16);
        }
    }

    static std::string findSoundPath() {
        std::vector<std::string> cands;
        if (const char* bp = SDL_GetBasePath()) {
            cands.push_back(std::string(bp) + "typing_engines/assets/exam_typing_sound.wav");
            cands.push_back(std::string(bp) + "assets/exam_typing_sound.wav");
            cands.push_back(std::string(bp) + "../assets/exam_typing_sound.wav");
        }
        cands.push_back("typing_engines/assets/exam_typing_sound.wav");
        cands.push_back("assets/exam_typing_sound.wav");
        for (const auto& p : cands) {
            if (FILE* f = std::fopen(p.c_str(), "rb")) {
                std::fclose(f);
                return p;
            }
        }
        return {};
    }

    struct CachedWav {
        bool attempted = false;
        bool ok = false;
        SDL_AudioSpec spec{};
        Uint8* pcmRaw = nullptr;
        size_t sampleCount = 0;
    };
    static CachedWav& sharedWav() {
        static CachedWav w;
        return w;
    }

    bool start(bool on) {
        shutdown();
        CachedWav& cw = sharedWav();
        if (!cw.attempted) {
            cw.attempted = true;
            std::string path = findSoundPath();
            if (!path.empty()) {
                Uint32 lenBytes = 0;
                SDL_AudioSpec wavSpec{};
                Uint8* raw = nullptr;
                if (SDL_LoadWAV(path.c_str(), &wavSpec, &raw, &lenBytes) && raw && lenBytes >= sizeof(Sint16)) {
                    if (wavSpec.format == SDL_AUDIO_S16) {
                        cw.spec = wavSpec;
                        cw.pcmRaw = raw;
                        cw.sampleCount = (size_t)lenBytes / sizeof(Sint16);
                        cw.ok = true;
                    } else {
                        SDL_free(raw);
                    }
                } else if (raw) {
                    SDL_free(raw);
                }
            }
        }
        if (!cw.ok || !cw.pcmRaw || cw.sampleCount == 0) return false;

        spec = cw.spec;
        pcmRaw = cw.pcmRaw;
        samples = reinterpret_cast<const Sint16*>(cw.pcmRaw);
        sampleCount = cw.sampleCount;
        cursor = 0;
        gain = on ? 1.0f : 0.0f;
        active.store(on, std::memory_order_relaxed);

        stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &ExamSoundPlayer::callback, this);
        if (!stream) {
            pcmRaw = nullptr;
            samples = nullptr;
            sampleCount = 0;
            return false;
        }
        if (on) SDL_ResumeAudioStreamDevice(stream);
        return true;
    }

    void setActive(bool on) {
        active.store(on, std::memory_order_relaxed);
        if (stream && on) SDL_ResumeAudioStreamDevice(stream);
    }

    void shutdown() {
        active.store(false, std::memory_order_relaxed);
        if (stream) {
            SDL_DestroyAudioStream(stream);
            stream = nullptr;
        }
        pcmRaw = nullptr;
        samples = nullptr;
        sampleCount = 0;
        cursor = 0;
        gain = 0.f;
    }

    void releaseCachedWav() {
        shutdown();
        CachedWav& cw = sharedWav();
        if (cw.pcmRaw) {
            SDL_free(cw.pcmRaw);
            cw.pcmRaw = nullptr;
        }
        cw.spec = SDL_AudioSpec{};
        cw.sampleCount = 0;
        cw.ok = false;
        cw.attempted = false;
    }
};

static ExamSoundPlayer g_examSound;
static bool g_openSpectator = false;   // set by Embed::openSpectator while it calls open()

// -----------------------------------------------------------------------------
//  Exam Session State
// -----------------------------------------------------------------------------
struct Session {
    bool open = false;
    SDL_Window* win = nullptr;
    SDL_Renderer* rd = nullptr;
    ExamTyping::Config cfg;

    int W = 1280, H = 720, builtH = -1, builtVpBucket = -1;
    float S = 1.f, builtS = -1.f;
    SDL_Renderer* builtRd = nullptr;
    int laidW = -1, laidH = -1, laidStep = -1;
    bool narrowLayout = false;
    bool seenFinger = false, hasFinger = false;
    SDL_FingerID activeFinger = 0;
    bool softKbActive = false;
    double now = 0.0;

    Gfx gfx;
    Fonts fonts;
    Icons icons;
    std::vector<std::string> words;
    int totalChars = 1;
    TypingBackend::Attempt att;
    Layout L;

    bool speakerOn = true, autoScroll = true, focus = false;
    int stepIdx = 0, lines = 4;
    float curDp = START_FONT_DP;

    int mouseX = -1, mouseY = -1, pressed = -1;
    float hover[B_COUNT] = {}, press[B_COUNT] = {}, thumbHov = 0.f, thumbPrs = 0.f;
    float sbT = 0.f, checkT = 1.f, focusT = 0.f;
    float introT = 0.f, keyPulse = 0.f, progress = 0.f, placeT = 1.f;
    double blinkT = 0.0;

    bool dragging = false, thumbDrag = false;
    int thumbGrab = 0, trackDir = 0, trackY = 0;
    float dragLastY = 0.f, dragVel = 0.f, flingV = 0.f;
    Uint64 lastMoveTs = 0;
    float holdT = 0.f, repT = 0.f;

    int passTop = 0, inTop = 0;
    float passTarget = 0.f;
    Spring cam, inCam, hlX, hlW, hlY, caretX, caretY;
    bool sidebarOn = false, snapScroll = true, snapHl = true, snapCaret = true;
    SDL_Rect thumbR{};
    int anchorWord = -1;

    Wrapped passWrap;
    InLayout in;
    int cPassW = -1, cPassAtlas = -1, cPassGap = -1;
    int cInW = -1, cInAtlas = -1, cInGap = -1;
    unsigned cVersion = ~0u;

    PassLayer oldPass;
    InLayer oldIn;
    float fadeT = 1.f, toastTimer = 0.f;
    std::string toastStr;

    std::string timerStr, wpmStr, accStr, examBarInfo;
    int lastRemain = -1, lastWpm = -1, lastAcc = -1;
    float onlineSyncT = 0.f;
    int onlineLastWpm = -1, onlineLastAcc = -1, onlineLastKeys = -1, onlineLastErr = -1;
    unsigned onlineLastVer = ~0u;
    std::string onlineLastTyped;

    // Spectator (read-only live view) state
    bool spectator = false, spectatorUserQuit = false, specInit = false;
    bool embedded = false;   // rendered inside a caller viewport instead of fullscreen
    std::string specApplied;
    int specWpm = 0, specAcc = 100;
    float specPct = 0.f;

    void applySpectatorTyped(const std::string& typed) {
        att.reset();
        std::u32string u = TTS::Utils::utf8ToU32(typed);
        for (char32_t ch : u) {
            if (ch == U' ') att.typeToken(" ", now);
            else att.typeToken(HindiKeymap::utf8Encode((uint32_t)ch), now);
        }
        specApplied = typed;
        specInit = true;
        blinkT = now;
        keyPulse = 0.6f;
    }

    int U(float v) const { return (int)std::lround(v * S); }

    void startTextInputPlain() {
        if (!win || spectator) return;
        // Active typing sessions never show the on-screen keyboard; physical
        // keyboard input stays on the KEY_DOWN path (softKbActive remains false).
        softKbActive = false;
    }

    void stopTextInputPlain() {
        softKbActive = false;
        if (win) SDL_StopTextInput(win);
    }

    int boxHeightFor(int h, float s, bool narrow) const {
        int mainTop = narrow ? (int)std::lround(112.f * s) : (int)std::lround(118.f * s);
        int bottomReserve = narrow ? (int)std::lround(60.f * s) : (int)std::lround(12.f * s);
        int mainBottom = h - bottomReserve;
        return std::max((int)std::lround(72.f * s), (mainBottom - mainTop - (int)std::lround(14.f * s)) / 2);
    }

    bool ensureAssets() {
        bool narrow = (W < (int)std::lround(640.f * std::clamp(std::min((float)W / 440.f, (float)H / 680.f), 0.72f, 2.5f)));
        const float aspect = (float)W / std::max(1, H);
        const bool compactLand = (W >= H) && ((H <= 820) || (aspect >= 1.88f && H <= 1160));
        float targetS = (W < H)
            ? std::clamp(std::min((float)W / 440.f, (float)H / 680.f), 0.85f, 3.6f)
            : (compactLand
                ? std::clamp(std::min((float)W / 860.f, (float)H / 600.f), 0.90f, 3.6f)
                : std::clamp(std::min((float)W / 1000.f, (float)H / REF_H), 0.80f, 3.2f));
        float qS = std::round(targetS * 20.f) / 20.f;
        int passVp = boxHeightFor(H, qS, narrow) - (int)std::lround(34.f * qS);
        int vpBucket = passVp / 20;
        if (builtH >= 0 && builtRd == rd && std::fabs(qS - builtS) < 0.001f && vpBucket == builtVpBucket) {
            return true;
        }
        S = qS;
        gfx.rd = rd;
        fonts.rd = rd;
        gfx.reset();
        if (!fonts.build(S, std::max(40, passVp))) return false;
        icons.build(gfx, S);
        stepIdx = fonts.nearestDp(curDp > 0.f ? curDp : START_FONT_DP, S);
        curDp = fonts.step(stepIdx).px / S;
        lines = fonts.step(stepIdx).lines;
        builtH = H;
        builtS = qS;
        builtVpBucket = vpBucket;
        builtRd = rd;
        laidW = laidH = laidStep = -1;
        cPassAtlas = cInAtlas = -1;
        cVersion = ~0u;
        fadeT = 1.f;
        snapHl = snapCaret = snapScroll = true;
        return true;
    }

    void buildLayout() {
        if (laidW == W && laidH == H && laidStep == stepIdx) return;
        laidW = W;
        laidH = H;
        laidStep = stepIdx;

        Layout& l = L;
        const FontStep& st = fonts.step(stepIdx);
        lines = st.lines;

        narrowLayout = (W < U(640));
        l.cx = U(narrowLayout ? 12 : 22);
        l.cw = std::max(U(120), W - 2 * l.cx);

        const int pillH = U(40), btn = U(narrowLayout ? 30 : 32);
        l.pill = SDL_Rect{l.cx, U(narrowLayout ? 10 : 16), 0, pillH};
        int bx = l.cx + U(narrowLayout ? 6 : 10), by = l.pill.y + (pillH - btn) / 2;
        l.rSpeaker = SDL_Rect{bx, by, btn, btn};
        l.div1X = bx + btn + U(narrowLayout ? 4 : 8);
        int fx = l.div1X + U(narrowLayout ? 5 : 9);
        l.rMinus = SDL_Rect{fx, by, btn, btn};
        l.rPlus = SDL_Rect{fx + btn + U(2), by, btn, btn};
        l.div2X = l.rPlus.x + btn + U(narrowLayout ? 4 : 8);
        int cb = U(18), cbX = l.div2X + U(narrowLayout ? 5 : 9);
        l.rCheckBox = SDL_Rect{cbX, l.pill.y + (pillH - cb) / 2, cb, cb};
        l.labelX = cbX + cb + U(6);
        const char* autoLbl = narrowLayout ? "Auto" : "Auto Scroll";
        int lw = fonts.uiWidth(UF_LABEL, autoLbl);
        l.rCheckHit = SDL_Rect{cbX - U(4), l.pill.y, cb + U(6) + lw + U(8), pillH};
        l.pill.w = std::min(l.cw - (narrowLayout ? U(52) : U(120)), l.labelX + lw + U(10) - l.pill.x);

        l.headerMidY = l.pill.y + pillH / 2;
        int av = narrowLayout ? U(44) : U(92);
        l.avatar = SDL_Rect{l.cx + l.cw - av, U(narrowLayout ? 8 : 6), av, av};
        l.timerRight = l.avatar.x - U(12);
        l.headerLineY = narrowLayout ? U(58) : U(68);
        l.blueBar = SDL_Rect{0, narrowLayout ? U(60) : U(70), W, U(36)};
        l.chromeBottom = l.blueBar.y + l.blueBar.h;

        int mainTop = l.chromeBottom + U(12);
        int bottomReserve = narrowLayout ? U(58) : U(12);
        int mainBottom = H - bottomReserve;
        int boxGap = U(14);
        int boxH = std::max(U(72), (mainBottom - mainTop - boxGap) / 2);
        l.sbW = Icons::barWidth(S);

        if (narrowLayout) {
            int leftW = l.cw;
            l.passBox = SDL_Rect{l.cx, mainTop, leftW, boxH};
            l.passVp = SDL_Rect{l.passBox.x + 2, l.passBox.y + U(14), l.passBox.w - 4, std::max(U(30), boxH - U(28))};
            l.passX = l.passBox.x + U(12);
            l.passW = std::max(U(40), l.passBox.w - U(24) - l.sbW);

            l.inBox = SDL_Rect{l.cx, mainTop + boxH + boxGap, leftW, boxH};
            l.inVp = SDL_Rect{l.inBox.x + 2, l.inBox.y + U(14), l.inBox.w - 4, std::max(U(30), boxH - U(28))};
            l.inX = l.inBox.x + U(12);
            l.inW = std::max(U(40), l.inBox.w - U(24));

            int bh = U(40), g = U(6);
            int sy = H - bh - U(9);
            int sw = U(40);
            int rem = l.cw - sw - g * 4;
            int pw = std::max(U(40), rem / 4);
            int x0 = l.cx;
            l.rSwitch = SDL_Rect{x0, sy, sw, bh}; x0 += sw + g;
            l.rWpm = SDL_Rect{x0, sy, pw, bh}; x0 += pw + g;
            l.rAcc = SDL_Rect{x0, sy, pw, bh}; x0 += pw + g;
            l.rQuit = SDL_Rect{x0, sy, pw, bh}; x0 += pw + g;
            l.rSubmit = SDL_Rect{x0, sy, l.cx + l.cw - x0, bh};
        } else {
            int rightW = U(114);
            int leftW = std::max(U(120), l.cw - rightW - U(20));

            l.passBox = SDL_Rect{l.cx, mainTop, leftW, boxH};
            l.passVp = SDL_Rect{l.passBox.x + 2, l.passBox.y + U(18), l.passBox.w - 4, std::max(U(30), boxH - U(34))};
            l.passX = l.passBox.x + U(16);
            l.passW = std::max(U(40), l.passBox.w - U(32) - l.sbW);

            l.inBox = SDL_Rect{l.cx, mainTop + boxH + boxGap, leftW, boxH};
            l.inVp = SDL_Rect{l.inBox.x + 2, l.inBox.y + U(18), l.inBox.w - 4, std::max(U(30), boxH - U(34))};
            l.inX = l.inBox.x + U(16);
            l.inW = std::max(U(40), l.inBox.w - U(32));

            int bh = U(38), gv = U(14), sw = U(44);
            int stackH = bh * 4 + sw + gv * 4;
            int sy = mainBottom - stackH;
            int sx = l.cx + leftW + U(20);
            l.rSwitch = SDL_Rect{sx + (rightW - sw) / 2, sy, sw, sw};
            l.rWpm = SDL_Rect{sx, sy + sw + gv, rightW, bh};
            l.rAcc = SDL_Rect{sx, sy + sw + gv + (bh + gv), rightW, bh};
            l.rQuit = SDL_Rect{sx, sy + sw + gv + (bh + gv) * 2, rightW, bh};
            l.rSubmit = SDL_Rect{sx, sy + sw + gv + (bh + gv) * 3, rightW, bh};
        }

        l.passLH = l.inLH = st.lh;
        l.passPad = std::max(0.f, std::floor((l.passVp.h - lines * st.lh) * 0.5f));
        l.inPad = std::max(0.f, std::floor((l.inVp.h - lines * st.lh) * 0.5f));

        l.sidebar = SDL_Rect{l.passBox.x + l.passBox.w - l.sbW - 2, l.passBox.y + 2, l.sbW, boxH - 4};
        l.rUp = SDL_Rect{l.sidebar.x, l.sidebar.y, l.sbW, l.sbW};
        l.rDown = SDL_Rect{l.sidebar.x, l.sidebar.y + l.sidebar.h - l.sbW, l.sbW, l.sbW};
        l.trackR = SDL_Rect{l.sidebar.x, l.sidebar.y + l.sbW, l.sbW, std::max(0, l.sidebar.h - 2 * l.sbW)};
    }

    const SDL_Rect* rectOf(int id) const {
        switch (id) {
            case B_SPEAKER: return &L.rSpeaker;
            case B_MINUS:   return &L.rMinus;
            case B_PLUS:    return &L.rPlus;
            case B_CHECK:   return &L.rCheckHit;
            case B_UP:      return &L.rUp;
            case B_DOWN:    return &L.rDown;
            case B_QUIT:    return &L.rQuit;
            case B_SWITCH:  return &L.rSwitch;
            case B_SUBMIT:  return &L.rSubmit;
            default:        return nullptr;
        }
    }

    int hitButton(int x, int y) const {
        for (int id = 0; id < B_COUNT; ++id) {
            if ((id == B_UP || id == B_DOWN) && !sidebarOn) continue;
            if (inRect(*rectOf(id), x, y)) return id;
        }
        return -1;
    }

    float maxScroll() const { return std::max(0.f, lineY(passWrap.lines - lines, L.passLH)); }

    void nudgeScroll(float amount) {
        flingV = 0.f;
        passTarget = std::floor(clampf(passTarget + amount, 0.f, maxScroll()) + 0.5f);
    }

    void resetAll() {
        att.reset();
        passTop = inTop = 0;
        passTarget = 0.f;
        flingV = 0.f;
        springSnap(cam, 0.f);
        springSnap(inCam, 0.f);
        snapHl = snapCaret = snapScroll = true;
        keyPulse = 0.f;
        progress = 0.f;
        fadeT = 1.f;
        cVersion = ~0u;
        lastRemain = -1;
        lastWpm = -1;
        lastAcc = -1;
        onlineSyncT = 0.f;
        onlineLastWpm = onlineLastAcc = onlineLastKeys = onlineLastErr = -1;
        onlineLastVer = ~0u;
        onlineLastTyped.clear();
    }

    void showToast(const std::string& msg) {
        toastStr = msg;
        toastTimer = 1.6f;
    }

    void openUnifiedReview(bool timedOut, const std::string& reason = "") {
        if (!open || spectator) return;
        stopTextInputPlain();
        g_examSound.shutdown();
        att.finish(now, timedOut);
        TypingBackend::SessionResult sr = TypingBackend::commitSessionResult(att, now, timedOut);
        if (cfg.onlineMode && cfg.onOnlineFinish) {
            auto cb = cfg.onOnlineFinish;
            open = false;
            cb(sr, timedOut, reason.empty() ? (timedOut ? "Time Up" : "Completed") : reason);
            return;
        }
        ReviewPage::Embed::open(win, rd, W, H, sr, true);
        open = false;
    }

    void submit() {
        if (spectator) return;
        openUnifiedReview(false, "Submitted");
    }

    void setAutoScroll(bool on) {
        if (on == autoScroll) return;
        autoScroll = on;
        if (!spectator) AppPrefs::update([&](AppPrefs::State& p) { p.examAutoScroll = autoScroll; });
        flingV = 0.f;
        trackDir = 0;
        if (on && L.passLH > 0.f)
            passTop = clampi((int)std::lround(cam.x / L.passLH), 0, std::max(0, passWrap.lines - lines));
    }

    void setStep(int i) {
        i = clampi(i, 0, fonts.stepCount() - 1);
        if (i == stepIdx) return;
        const bool layoutCurrent = passWrap.p.size() == words.size() && cPassAtlas == fonts.step(stepIdx).atlasIdx;
        if (layoutCurrent && L.passLH > 0.f) {
            int line = clampi((int)std::lround(cam.x / L.passLH), 0, passWrap.lines - 1);
            anchorWord = passWrap.lineFirst[(size_t)line];
            oldPass = PassLayer{passWrap, fonts.step(stepIdx).atlasIdx, L.passLH, cam.x, L.passPad};
            oldIn = InLayer{in.frags, fonts.step(stepIdx).atlasIdx, L.inLH, inCam.x, L.inPad};
            fadeT = 0.f;
        }
        stepIdx = i;
        curDp = fonts.step(i).px / S;
        lines = fonts.step(i).lines;
        if (!spectator) AppPrefs::update([&](AppPrefs::State& p) { p.examFontDp = curDp; });
        snapScroll = true;
        showToast("Text size " + std::to_string(i + 1) + " / " + std::to_string(fonts.stepCount()));
    }

    void activate(int id) {
        switch (id) {
            case B_SPEAKER:
                if (spectator) break;
                speakerOn = !speakerOn;
                g_examSound.setActive(speakerOn);
                AppPrefs::update([&](AppPrefs::State& p) { p.examSoundOn = speakerOn; });
                showToast(speakerOn ? "Exam sound: On" : "Exam sound: Muted");
                break;
            case B_MINUS:   setStep(stepIdx - 1); break;
            case B_PLUS:    setStep(stepIdx + 1); break;
            case B_CHECK:   setAutoScroll(!autoScroll); break;
            case B_UP:      if (!autoScroll) nudgeScroll(-L.passLH); break;
            case B_DOWN:    if (!autoScroll) nudgeScroll(+L.passLH); break;
            case B_QUIT:
                stopTextInputPlain();
                g_examSound.shutdown();
                open = false;
                spectatorUserQuit = spectator;
                if (cfg.onlineMode && cfg.onOnlineQuit) cfg.onOnlineQuit();
                break;
            case B_SWITCH:
                focus = !focus;
                if (!spectator) AppPrefs::update([&](AppPrefs::State& p) { p.examFocus = focus; });
                showToast(focus ? "Focus Mode: On" : "Focus Mode: Off");
                break;
            case B_SUBMIT:  submit(); break;
            default: break;
        }
    }

    void onToken(const std::string& tok) {
        if (spectator || att.finished()) return;
        if (att.typeToken(tok, now)) {
            blinkT = now;
            keyPulse = 1.f;
            if (att.finished()) {
                openUnifiedReview(false, "Completed");
            } else if (cfg.onlineMode && cfg.errorLimit > 0 && att.keysError() >= cfg.errorLimit) {
                openUnifiedReview(false, "Error Limit Reached");
            }
        }
    }

    void onKey(const SDL_KeyboardEvent& k) {
        SDL_Keycode sym = k.key;
        bool repeat = k.repeat != 0;
        if (sym == SDLK_ESCAPE || sym == SDLK_AC_BACK) {
            stopTextInputPlain();
            g_examSound.shutdown();
            open = false;
            spectatorUserQuit = spectator;
            if (cfg.onlineMode && cfg.onOnlineQuit) cfg.onOnlineQuit();
            return;
        }
        if (spectator) {
            // read-only: only text-size shortcuts are allowed
            if (k.mod & SDL_KMOD_CTRL) {
                if (sym == SDLK_EQUALS || sym == SDLK_PLUS || sym == SDLK_KP_PLUS) setStep(stepIdx + 1);
                else if (sym == SDLK_MINUS || sym == SDLK_KP_MINUS) setStep(stepIdx - 1);
            }
            return;
        }
        if (k.mod & SDL_KMOD_CTRL) {
            if (sym == SDLK_BACKSPACE) {
                if (!cfg.useBackspace) { showToast("Backspace disabled by exam rule"); return; }
                if (att.eraseWord(now)) { blinkT = now; keyPulse = 0.8f; }
                else if (cfg.backspaceWordLock) showToast("Previous words locked by exam rule");
                return;
            }
            if (sym == SDLK_EQUALS || sym == SDLK_PLUS || sym == SDLK_KP_PLUS) setStep(stepIdx + 1);
            else if (sym == SDLK_MINUS || sym == SDLK_KP_MINUS) setStep(stepIdx - 1);
            return;
        }
        if (!autoScroll && sidebarOn) {
            const float page = std::max(1, lines - 1) * L.passLH;
            if (sym == SDLK_PAGEUP)   { nudgeScroll(-page); return; }
            if (sym == SDLK_PAGEDOWN) { nudgeScroll(+page); return; }
            if (sym == SDLK_UP)       { nudgeScroll(-L.passLH); return; }
            if (sym == SDLK_DOWN)     { nudgeScroll(+L.passLH); return; }
            if (sym == SDLK_HOME)     { flingV = 0.f; passTarget = 0.f; return; }
            if (sym == SDLK_END)      { flingV = 0.f; passTarget = maxScroll(); return; }
        }
        if (sym == SDLK_BACKSPACE) {
            if (!cfg.useBackspace) { showToast("Backspace disabled by exam rule"); return; }
            if (att.backspace(now)) { blinkT = now; keyPulse = 0.6f; }
            else if (cfg.backspaceWordLock) showToast("Previous words locked by exam rule");
            return;
        }
        if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER) {
            if (!repeat) submit();
            return;
        }
        if (!USE_TEXT_INPUT && !softKbActive && !repeat) {
            char c = keyToChar(sym, k.mod);
            if (c) {
                if (cfg.language == "hi") {
                    if (c == ' ') onToken(" ");
                    else if (c != 'z' && c != 'Z') onToken(HindiKeymap::mapChar(std::string(1, c), true));
                } else {
                    onToken(std::string(1, c));
                }
            }
        }
    }

    void dragThumbTo(int y) {
        float span = (float)(L.trackR.h - thumbR.h);
        if (span <= 0.f) return;
        float ratio = clampf((y - thumbGrab - L.trackR.y) / span, 0.f, 1.f);
        flingV = 0.f;
        passTarget = std::floor(ratio * maxScroll() + 0.5f);
    }

    void pagePress(int y) {
        float page = std::max(1, lines - 1) * L.passLH;
        trackDir = y < thumbR.y ? -1 : 1;
        trackY = y;
        nudgeScroll(trackDir * page);
        holdT = repT = 0.f;
    }

    void pointerDown(int x, int y, bool touch) {
        if (sidebarOn && inRect(thumbR, x, y)) {
            thumbDrag = true; thumbGrab = y - thumbR.y; flingV = 0.f;
            return;
        }
        pressed = hitButton(x, y);
        if (pressed == B_UP || pressed == B_DOWN) {
            activate(pressed); holdT = repT = 0.f; return;
        }
        if (pressed >= 0) return;
        if (sidebarOn && inRect(L.trackR, x, y)) { pagePress(y); return; }
        if (touch && !autoScroll && inRect(L.passBox, x, y)) {
            dragging = true; dragLastY = (float)y; dragVel = 0.f; lastMoveTs = 0; flingV = 0.f;
        }
    }

    void pointerUp(int x, int y) {
        if (pressed >= 0 && pressed != B_UP && pressed != B_DOWN && hitButton(x, y) == pressed) {
            activate(pressed);
        } else if (pressed < 0 && !dragging && !thumbDrag && trackDir == 0 && !spectator && inRect(L.inBox, x, y)) {
            startTextInputPlain();
        }
        pressed = -1; dragging = false; thumbDrag = false; trackDir = 0;
    }

    void handleEvent(const SDL_Event& e) {
        switch (e.type) {
            case SDL_EVENT_KEY_DOWN: onKey(e.key); break;
            case SDL_EVENT_TEXT_INPUT:
                if (e.text.text && (USE_TEXT_INPUT || softKbActive || (cfg.language == "hi" && TTS::Utils::hasNonAscii(e.text.text)))) {
                    TTS::Utils::dispatchTextInputTokens(e.text.text, [&](const std::string& tok) { onToken(tok); });
                }
                break;
            case SDL_EVENT_MOUSE_MOTION:
                if (!seenFinger || e.motion.which != SDL_TOUCH_MOUSEID) {
                    mouseX = (int)e.motion.x; mouseY = (int)e.motion.y;
                    if (thumbDrag) dragThumbTo(mouseY);
                    if (trackDir != 0) trackY = mouseY;
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
                if (e.button.button == SDL_BUTTON_LEFT && (!seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
                    mouseX = (int)e.button.x; mouseY = (int)e.button.y;
                    pointerDown(mouseX, mouseY, false);
                }
                break;
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (e.button.button == SDL_BUTTON_LEFT && (!seenFinger || e.button.which != SDL_TOUCH_MOUSEID))
                    pointerUp((int)e.button.x, (int)e.button.y);
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                if (!autoScroll && inRect(L.passBox, mouseX, mouseY)) {
                    float dir = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f;
                    float notch = (float)clampi(lines / 2, 1, 3);
                    nudgeScroll(-e.wheel.y * dir * notch * L.passLH);
                }
                break;
            case SDL_EVENT_FINGER_DOWN: {
                seenFinger = true;
                if (hasFinger) break;
                hasFinger = true;
                activeFinger = e.tfinger.fingerID;
                mouseX = mouseY = -1;
                pointerDown((int)std::lround(e.tfinger.x), (int)std::lround(e.tfinger.y), true);
                break;
            }
            case SDL_EVENT_FINGER_MOTION: {
                seenFinger = true;
                if (!hasFinger || e.tfinger.fingerID != activeFinger) break;
                float fy = e.tfinger.y;
                if (thumbDrag) dragThumbTo((int)std::lround(fy));
                else if (trackDir != 0) trackY = (int)std::lround(fy);
                else if (dragging && !autoScroll) {
                    float dy = fy - dragLastY;
                    passTarget = clampf(passTarget - dy, 0.f, maxScroll());
                    Uint64 ts = e.tfinger.timestamp;
                    if (lastMoveTs != 0 && ts > lastMoveTs) {
                        float v = dy * 1.0e9f / (float)(ts - lastMoveTs);
                        dragVel = dragVel * 0.55f + v * 0.45f;
                    }
                    lastMoveTs = ts; dragLastY = fy;
                }
                break;
            }
            case SDL_EVENT_FINGER_UP:
                seenFinger = true;
                if (!hasFinger || e.tfinger.fingerID != activeFinger) break;
                hasFinger = false;
                if (dragging && !autoScroll) {
                    if (lastMoveTs != 0 && e.tfinger.timestamp > lastMoveTs &&
                        e.tfinger.timestamp - lastMoveTs > 90000000ull) {
                        dragVel = 0.f;
                    }
                    if (std::fabs(dragVel) > 220.f) flingV = -dragVel;
                }
                pointerUp((int)std::lround(e.tfinger.x), (int)std::lround(e.tfinger.y));
                break;
            case SDL_EVENT_FINGER_CANCELED:
                seenFinger = true;
                if (!hasFinger || e.tfinger.fingerID != activeFinger) break;
                hasFinger = false;
                pressed = -1; dragging = false; thumbDrag = false; trackDir = 0;
                dragVel = 0.f; flingV = 0.f;
                break;
            default: break;
        }
    }

    Col targetColor(unsigned char st, bool liveErr) const {
        if (liveErr && cfg.highlightWrong) return RED;
        if (st == 1 && cfg.colorCorrect) return GREEN;
        if (st == 2 && cfg.colorWrong) return RED;
        return INK;
    }

    bool settled(const Spring& s, float target) const { return std::fabs(s.x - target) < 0.02f && std::fabs(s.v) < 0.2f; }

    void update(float dt) {
        if (spectator && cfg.spectatorFeed) {
            SpectatorFeed f;
            if (!cfg.spectatorFeed(f)) { open = false; return; }
            specWpm = f.wpm; specAcc = f.acc; specPct = f.progressPct;
            if (!specInit || f.typed != specApplied) applySpectatorTyped(f.typed);
        }
        buildLayout();
        const FontStep& st = fonts.step(stepIdx);
        const Atlas& fa = fonts.mainAt(stepIdx);
        const int atlasIdx = st.atlasIdx;
        const int gap = std::max(U(5), (int)std::lround(fa.height * 0.44f));
        const int pad = U(5);

        bool passRebuilt = false;
        if (passWrap.p.size() != words.size() || cPassW != L.passW || cPassAtlas != atlasIdx || cPassGap != gap) {
            std::vector<int> w(words.size());
            for (size_t i = 0; i < words.size(); ++i) w[i] = fonts.width(fa, atlasIdx, words[i]);
            wrapWords(w, L.passW, gap, true, passWrap);
            cPassW = L.passW; cPassAtlas = atlasIdx; cPassGap = gap;
            passRebuilt = true;
        }

        bool inGeomChanged = (cInW != L.inW || cInAtlas != atlasIdx || cInGap != gap);
        if (att.version() != cVersion || inGeomChanged) {
            buildInput(att, fonts, stepIdx, L.inW, gap, in);
            cVersion = att.version(); cInW = L.inW; cInAtlas = atlasIdx; cInGap = gap;
        }

        if (passRebuilt || inGeomChanged) snapScroll = true;
        if (snapScroll) snapHl = snapCaret = true;

        if (anchorWord >= 0 && passRebuilt) {
            if ((size_t)anchorWord < passWrap.p.size() && !autoScroll)
                passTarget = clampf(lineY(passWrap.p[(size_t)anchorWord].line, L.passLH), 0.f, maxScroll());
            anchorWord = -1;
        }

        const int maxTop = std::max(0, passWrap.lines - lines);
        const int trigger = std::max(1, lines - 2);
        if (autoScroll) {
            size_t cur = att.curWord();
            int active = cur < passWrap.p.size() ? passWrap.p[cur].line : passWrap.lines - 1;
            while (active >= passTop + trigger && passTop < maxTop) ++passTop;
            while (active < passTop && passTop > 0) --passTop;
            passTop = clampi(passTop, 0, maxTop);
            passTarget = lineY(passTop, L.passLH);
        } else {
            passTarget = clampf(passTarget, 0.f, maxScroll());
        }

        if (!dragging && !thumbDrag && flingV != 0.f) {
            passTarget += flingV * dt;
            float mx = maxScroll();
            if (passTarget < 0.f) { passTarget = 0.f; flingV = 0.f; }
            else if (passTarget > mx) { passTarget = mx; flingV = 0.f; }
            flingV *= std::exp(-3.f * dt);
            if (std::fabs(flingV) < 30.f) { flingV = 0.f; passTarget = std::floor(passTarget + 0.5f); }
        }

        if (snapScroll || thumbDrag || dragging || flingV != 0.f) springSnap(cam, passTarget);
        else springStep(cam, passTarget, 17.f, dt);
        if (settled(cam, passTarget)) springSnap(cam, passTarget);
        sidebarOn = !autoScroll && maxScroll() > 0.5f;

        {
            float total = passWrap.lines * L.passLH;
            int minH = std::max(icons.sbCap * 2, U(24));
            int th = std::max(minH, (int)std::lround(L.trackR.h * (L.passVp.h / std::max(1.f, total))));
            th = std::min(th, L.trackR.h);
            float ratio = maxScroll() > 0.5f ? clampf(cam.x / maxScroll(), 0.f, 1.f) : 0.f;
            thumbR = SDL_Rect{L.trackR.x, L.trackR.y + (int)std::lround((L.trackR.h - th) * ratio), L.sbW, th};
        }

        {
            int maxInTop = std::max(0, in.lines - lines);
            while (in.caretLine >= inTop + trigger && inTop < maxInTop) ++inTop;
            while (in.caretLine < inTop && inTop > 0) --inTop;
            inTop = clampi(inTop, 0, maxInTop);
            float target = lineY(inTop, L.inLH);
            if (snapScroll) springSnap(inCam, target);
            else springStep(inCam, target, 17.f, dt);
            if (settled(inCam, target)) springSnap(inCam, target);
        }

        if (att.curWord() < passWrap.p.size()) {
            const Place& p = passWrap.p[att.curWord()];
            float tx = (float)(L.passX + p.x - pad), tw = (float)(p.w + 2 * pad), ty = lineY(p.line, L.passLH);
            if (snapHl) { springSnap(hlX, tx); springSnap(hlW, tw); springSnap(hlY, ty); snapHl = false; }
            else { springStep(hlX, tx, 34.f, dt); springStep(hlW, tw, 34.f, dt); springStep(hlY, ty, 28.f, dt); }
        }
        {
            float tx = (float)(in.caretX + 1), ty = lineY(in.caretLine, L.inLH);
            if (snapCaret) { springSnap(caretX, tx); springSnap(caretY, ty); snapCaret = false; }
            else { springStep(caretX, tx, 70.f, dt); springStep(caretY, ty, 38.f, dt); }
        }
        snapScroll = false;

        if (cfg.onlineMode && cfg.onlineStartEpochMs > 0 && cfg.serverNowMsFn) {
            double srvElapsed = std::max(0.0, (double)(cfg.serverNowMsFn() - cfg.onlineStartEpochMs) / 1000.0);
            if (!spectator && !att.finished() && srvElapsed >= (double)std::max(1, att.maxSeconds())) {
                openUnifiedReview(true, "Time Up");
                return;
            }
        } else if (!spectator && att.started() && !att.finished() && att.elapsedSec(now) >= att.maxSeconds()) {
            openUnifiedReview(true, "Time Up");
            return;
        }

        if ((pressed == B_UP || pressed == B_DOWN) && sidebarOn) {
            holdT += dt;
            if (holdT > 0.4f) {
                repT += dt;
                while (repT >= 0.07f) { repT -= 0.07f; activate(pressed); }
            }
        }
        if (trackDir != 0 && sidebarOn) {
            holdT += dt;
            if (holdT > 0.4f) {
                repT += dt;
                while (repT >= 0.1f) {
                    repT -= 0.1f;
                    if (trackDir < 0 ? thumbR.y <= trackY : thumbR.y + thumbR.h >= trackY) { trackDir = 0; break; }
                    nudgeScroll(trackDir * std::max(1, lines - 1) * L.passLH);
                }
            }
        }

        for (int id = 0; id < B_COUNT; ++id) {
            bool over = false;
            if (mouseX >= 0 && !dragging) {
                over = inRect(*rectOf(id), mouseX, mouseY) && !((id == B_UP || id == B_DOWN) && !sidebarOn);
            }
            hover[id] = easeTo(hover[id], over ? 1.f : 0.f, 16.f, dt);
            press[id] = easeTo(press[id], pressed == id ? 1.f : 0.f, 26.f, dt);
        }
        {
            bool overThumb = sidebarOn && mouseX >= 0 && inRect(thumbR, mouseX, mouseY);
            thumbHov = easeTo(thumbHov, (overThumb || thumbDrag) ? 1.f : 0.f, 18.f, dt);
            thumbPrs = easeTo(thumbPrs, thumbDrag ? 1.f : 0.f, 28.f, dt);
        }
        sbT = easeTo(sbT, sidebarOn ? 1.f : 0.f, 14.f, dt);
        if (sbT < 0.004f && !sidebarOn) sbT = 0.f;
        checkT = easeTo(checkT, autoScroll ? 1.f : 0.f, 12.f, dt);
        focusT = easeTo(focusT, focus ? 1.f : 0.f, 10.f, dt);
        introT = std::min(1.f, introT + dt / 0.35f);
        fadeT = std::min(1.f, fadeT + dt / 0.17f);
        toastTimer = std::max(0.f, toastTimer - dt);
        keyPulse = std::max(0.f, keyPulse - dt * 5.f);
        progress = easeTo(progress, spectator ? clampf(specPct / 100.f, 0.f, 1.f)
                                              : clampf(att.keystrokes() / (float)totalChars, 0.f, 1.f), 9.f, dt);
        bool empty = !att.started() && att.curWord() == 0 && att.enteredWord(0).empty();
        placeT = easeTo(placeT, empty ? 1.f : 0.f, 14.f, dt);

        int rem = att.remainingSec(now);
        if (cfg.onlineMode && cfg.onlineStartEpochMs > 0 && cfg.serverNowMsFn) {
            double srvElapsed = std::max(0.0, (double)(cfg.serverNowMsFn() - cfg.onlineStartEpochMs) / 1000.0);
            rem = std::max(0, std::max(1, att.maxSeconds()) - (int)std::floor(srvElapsed));
        }
        if (rem != lastRemain) {
            lastRemain = rem;
            char b[36];
            std::snprintf(b, sizeof(b), "Time Left: %02d:%02d:%02d", rem / 3600, (rem % 3600) / 60, rem % 60);
            timerStr = b;
        }
        double el = att.elapsedSec(now);
        int wpm = el < 0.8 ? 0 : att.netWpm(now);
        if (spectator) wpm = specWpm;
        if (wpm != lastWpm) { lastWpm = wpm; wpmStr = "WPM: " + std::to_string(wpm); }
        int acc = att.accuracyPct();
        if (spectator) acc = specAcc;
        if (acc != lastAcc) { lastAcc = acc; accStr = "Acc: " + std::to_string(acc) + "%"; }

        if (cfg.onlineMode && cfg.onOnlineProgress && !att.finished()) {
            onlineSyncT += dt;
            int keysT = att.keystrokes();
            int errT  = att.keysError();
            unsigned ver = att.version();
            bool metaChanged = (wpm != onlineLastWpm || acc != onlineLastAcc || keysT != onlineLastKeys ||
                                errT != onlineLastErr || ver != onlineLastVer);
            if ((onlineSyncT >= 2.0f && metaChanged) || onlineSyncT >= 5.0f) {
                std::string liveTyped;
                size_t cw = att.curWord();
                size_t nw = att.wordCount();
                liveTyped.reserve(std::min<size_t>(6000, cw * 7 + 32));
                for (size_t i = 0; i < cw && i < nw && liveTyped.size() < 6000; ++i) {
                    liveTyped += att.enteredWord(i);
                    liveTyped.push_back(' ');
                }
                if (liveTyped.size() < 6000) {
                    if (cw < nw) liveTyped += att.enteredWord(cw);
                    else if (nw > 0) liveTyped += att.enteredWord(nw - 1);
                }
                size_t cap = 6000;
                if (liveTyped.size() > cap) {
                    size_t cut = cap;
                    while (cut > 0 && ((unsigned char)liveTyped[cut] & 0xC0) == 0x80) --cut;
                    liveTyped.resize(cut);
                }
                onlineSyncT = 0.f;
                onlineLastWpm = wpm;
                onlineLastAcc = acc;
                onlineLastKeys = keysT;
                onlineLastErr = errT;
                onlineLastVer = ver;
                onlineLastTyped = liveTyped;
                float pct = clampf((float)keysT / (float)totalChars, 0.f, 1.f);
                cfg.onOnlineProgress(wpm, acc, pct, keysT, errT, att.correctWords(), liveTyped);
            }
        }
    }

    // ---------------- drawing helpers ----------------
    void button(const SDL_Rect& r, float radius, Col bg, Col fg, const std::string& label, float hov, float prs) {
        Col base = mixCol(bg, WHITE, hov * 0.12f);
        base = mixCol(base, rgba(0, 0, 0), prs * 0.18f);
        float inset = prs * (float)U(2);
        gfx.rounded((float)r.x + inset, (float)r.y + inset, (float)r.w - inset * 2.f, (float)r.h - inset * 2.f, radius, base);
        fonts.drawUiCentered(UF_BUTTON, label, r, fg);
    }

    void hoverChip(const SDL_Rect& r, int id) {
        if (hover[id] <= 0.004f) return;
        float pad = (float)U(4);
        Uint8 a = (Uint8)std::lround(26.f * hover[id] * (1.f - press[id] * 0.4f));
        gfx.rounded((float)r.x - pad, (float)r.y - pad, (float)r.w + 2.f * pad, (float)r.h + 2.f * pad,
                    ((float)r.h + 2.f * pad) * 0.5f, rgba(BLUE.r, BLUE.g, BLUE.b, a));
    }

    void drawIcon(SDL_Texture* t, const SDL_Rect& r, Col c) {
        if (!t) return;
        SDL_SetTextureColorMod(t, c.r, c.g, c.b);
        SDL_SetTextureAlphaMod(t, c.a);
        blitI(rd, t, nullptr, &r);
    }

    void drawHeader() {
        const float bw = std::max(1.f, (float)U(1));
        const Atlas& lab = fonts.ui(UF_LABEL);

        gfx.card(L.pill, (float)L.pill.h * 0.5f, WHITE, LINE_E0, bw);
        hoverChip(L.rSpeaker, B_SPEAKER);
        hoverChip(L.rMinus, B_MINUS);
        hoverChip(L.rPlus, B_PLUS);
        hoverChip(L.rCheckBox, B_CHECK);

        drawIcon(speakerOn ? icons.speakerOn : icons.speakerOff, L.rSpeaker, speakerOn ? BLUE : rgba(150, 150, 150));
        gfx.fill(SDL_Rect{L.div1X, L.pill.y + U(9), (int)bw, L.pill.h - U(18)}, LINE_DDD);
        button(L.rMinus, (float)U(6), WHITE, stepIdx > 0 ? INK : rgba(190, 190, 190), "A-", hover[B_MINUS], press[B_MINUS]);
        button(L.rPlus, (float)U(6), WHITE, stepIdx < fonts.stepCount() - 1 ? INK : rgba(190, 190, 190), "A+", hover[B_PLUS], press[B_PLUS]);
        gfx.fill(SDL_Rect{L.div2X, L.pill.y + U(9), (int)bw, L.pill.h - U(18)}, LINE_DDD);

        {
            float pop = 1.f - press[B_CHECK] * 0.12f;
            float sz = L.rCheckBox.w * pop;
            float cx = L.rCheckBox.x + (L.rCheckBox.w - sz) * 0.5f;
            float cy = L.rCheckBox.y + (L.rCheckBox.h - sz) * 0.5f;
            Col bg = mixCol(WHITE, BLUE, checkT), brd = mixCol(rgba(180, 190, 205), BLUE, checkT);
            gfx.rounded(cx, cy, sz, sz, (float)U(5), bg);
            TTS::Utils::strokeRoundedPx(rd, cx, cy, sz, sz, (float)U(5), std::max(1.5f, (float)U(1.5f)),
                                        brd.r, brd.g, brd.b, brd.a);
            drawIcon(icons.check, L.rCheckBox, scaleAlpha(WHITE, checkT * 1.5f));
        }
        fonts.drawUi(UF_LABEL, narrowLayout ? "Auto" : "Auto Scroll", (float)L.labelX, (float)(L.rCheckBox.y + (L.rCheckBox.h - lab.height) * 0.5f), INK);

        const Atlas& tm = fonts.ui(UF_TIMER);
        bool urgent = att.started() && !att.finished() && lastRemain <= 30;
        Col timerCol = urgent ? RED : INK;
        if (urgent && lastRemain <= 10) {
            float pulse = 0.5f + 0.5f * std::cos((float)(now * 6.2831853 * 1.5));
            timerCol = mixCol(RED, rgba(255, 165, 165), pulse * 0.65f);
        }
        gfx.fill(SDL_Rect{L.cx, L.headerLineY, L.cw, (int)bw}, LINE_DDD);
        gfx.fill(L.blueBar, rgba(29, 78, 216));

        if (narrowLayout) {
            std::string shortTimer = timerStr.size() > 11 ? timerStr.substr(11) : timerStr;
            int stw = fonts.uiWidth(UF_BUTTON, shortTimer);
            int rightEdge = L.cx + L.cw;
            fonts.drawUi(UF_BUTTON, shortTimer, (float)(rightEdge - stw), (float)(L.blueBar.y + (L.blueBar.h - fonts.ui(UF_BUTTON).height) * 0.5f), WHITE);
            std::string kLayout = (cfg.language == "hi") ? "Hindi INSCRIPT" : "QWERTY";
            float maxKL = (float)std::max(U(40), (rightEdge - stw - U(12)) - L.cx);
            kLayout = fonts.ellipsizeUi(UF_LABEL, kLayout, maxKL);
            fonts.drawUi(UF_LABEL, kLayout, (float)L.cx, (float)(L.blueBar.y + (L.blueBar.h - lab.height) * 0.5f), WHITE);
        } else {
            int maxTimerW = std::max(U(40), L.timerRight - (L.pill.x + L.pill.w + U(12)));
            std::string dispTimer = fonts.ellipsizeUi(UF_TIMER, timerStr, (float)maxTimerW);
            int tw = fonts.uiWidth(UF_TIMER, dispTimer);
            fonts.drawUi(UF_TIMER, dispTimer, (float)(L.timerRight - tw), (float)(L.headerMidY - tm.height * 0.5f), timerCol);

            std::string kLayout = (cfg.language == "hi") ? "Keyboard Layout: Hindi INSCRIPT" : "Keyboard Layout: QWERTY";
            float maxKL = (float)std::max(U(80), L.avatar.x - U(24) - L.cx);
            kLayout = fonts.ellipsizeUi(UF_LABEL, kLayout, maxKL);
            fonts.drawUi(UF_LABEL, kLayout, (float)L.cx, (float)(L.blueBar.y + (L.blueBar.h - lab.height) * 0.5f), WHITE);

            int kLayW = fonts.uiWidth(UF_LABEL, kLayout);
            int maxInfoW = L.avatar.x - U(24) - (L.cx + kLayW + U(16));
            if (maxInfoW > U(60)) {
                std::string shownInfo = fonts.ellipsizeUi(UF_LABEL, examBarInfo, (float)maxInfoW);
                int infoW = fonts.uiWidth(UF_LABEL, shownInfo);
                int infoX = L.avatar.x - U(24) - infoW;
                fonts.drawUi(UF_LABEL, shownInfo, (float)infoX,
                             (float)(L.blueBar.y + (L.blueBar.h - lab.height) * 0.5f), rgba(255, 255, 255, 235));
            }
        }

        {
            int ph = std::max(2, U(3)), y = L.blueBar.y + L.blueBar.h - ph;
            gfx.fill(SDL_Rect{0, y, W, ph}, rgba(255, 255, 255, 52));
            gfx.fill(SDL_Rect{0, y, (int)std::lround(W * progress), ph}, rgba(255, 255, 255, 225));
        }

        // Single hollow outer halo shadow behind avatar badge
        gfx.shadowHollow((float)L.avatar.x, (float)L.avatar.y, (float)L.avatar.w, (float)L.avatar.h,
                         (float)U(16), (float)U(3), (float)U(8), 0.18f);
        drawIcon(icons.avatar, L.avatar, WHITE);

        if (focusT > 0.004f)
            gfx.fill(SDL_Rect{0, 0, W, L.chromeBottom}, rgba(255, 255, 255, (int)std::lround(focusT * 0.55f * 255)));
    }

    void thumb3(SDL_Texture* t, Uint8 alpha) {
        if (!t || alpha == 0) return;
        const int cap = icons.sbCap, w = thumbR.w;
        SDL_SetTextureColorMod(t, 255, 255, 255);
        SDL_SetTextureAlphaMod(t, alpha);
        SDL_Rect topS{0, 0, w, cap}, topD{thumbR.x, thumbR.y, w, cap};
        SDL_Rect midS{0, cap, w, 1}, midD{thumbR.x, thumbR.y + cap, w, thumbR.h - 2 * cap};
        SDL_Rect botS{0, icons.sbSrcH - cap, w, cap}, botD{thumbR.x, thumbR.y + thumbR.h - cap, w, cap};
        blitI(rd, t, &topS, &topD);
        if (midD.h > 0) blitI(rd, t, &midS, &midD);
        blitI(rd, t, &botS, &botD);
    }

    void arrowBtn(int tex, const SDL_Rect& r, bool flip, Uint8 alpha) {
        SDL_Texture* t = icons.sbBtn[tex];
        if (!t || alpha == 0) return;
        SDL_SetTextureColorMod(t, 255, 255, 255);
        SDL_SetTextureAlphaMod(t, alpha);
        blitFlip(rd, t, r, flip);
    }

    static Uint8 a8(float v) { return (Uint8)std::lround(255.f * sat(v)); }

    void drawScrollbar() {
        const float vis = sbT;
        if (icons.sbTrack) {
            SDL_SetTextureColorMod(icons.sbTrack, 255, 255, 255);
            SDL_SetTextureAlphaMod(icons.sbTrack, a8(vis));
            blitI(rd, icons.sbTrack, nullptr, &L.trackR);
        }

        int upSt = pressed == B_UP ? 2 : (hover[B_UP] > 0.3f ? 1 : 0);
        int dnSt = pressed == B_DOWN ? 2 : (hover[B_DOWN] > 0.3f ? 1 : 0);
        arrowBtn(upSt, L.rUp, false, a8(vis));
        arrowBtn(dnSt, L.rDown, true, a8(vis));

        thumb3(icons.sbThumb[0], a8(vis * (1.f - std::max(thumbHov, thumbPrs))));
        thumb3(icons.sbThumb[1], a8(thumbHov * (1.f - thumbPrs) * vis));
        thumb3(icons.sbThumb[2], a8(thumbPrs * vis));
        if (icons.sbGrip && thumbR.h >= icons.gripH + 2 * icons.sbCap) {
            SDL_Rect gd{thumbR.x + (thumbR.w - icons.gripW) / 2, thumbR.y + (thumbR.h - icons.gripH) / 2, icons.gripW, icons.gripH};
            SDL_SetTextureAlphaMod(icons.sbGrip, a8(vis));
            blitI(rd, icons.sbGrip, nullptr, &gd);
        }
    }

    void drawPassText(const Wrapped& wrap, int atlasIdx, float lh, float camY, float padY, float alpha, bool live) {
        if (alpha <= 0.003f || wrap.p.size() != words.size()) return;
        const Atlas& fa = fonts.atlasAt(atlasIdx);
        const float vpTop = (float)L.passVp.y + padY;
        const int firstLine = clampi((int)std::floor((camY - padY) / lh) - 1, 0, wrap.lines - 1);
        const int lastLine = clampi((int)std::floor((camY - padY + L.passVp.h) / lh) + 1, 0, wrap.lines - 1);
        const int w0 = wrap.lineFirst[(size_t)firstLine];
        const int w1 = (lastLine + 1 < wrap.lines) ? wrap.lineFirst[(size_t)lastLine + 1] : (int)words.size();
        const float off = std::floor((lh - fa.height) * 0.5f + 0.5f) + vpTop;

        if (live && cfg.highlightRunning && !att.finished() && att.curWord() < wrap.p.size()) {
            gfx.rounded(hlX.x, hlY.x - camY + off - (float)U(2), hlW.x, (float)(fa.height + U(4)),
                        (float)U(6), rgba(SKY_BLUE.r, SKY_BLUE.g, SKY_BLUE.b, (int)std::lround(60.f * alpha)));
        }

        for (int i = w0; i < w1; ++i) {
            const size_t k = (size_t)i;
            const Place& p = wrap.p[k];
            float ty = lineY(p.line, lh) - camY + off;
            Col c = targetColor(att.wordState(k), k == att.curWord() && !att.finished() && att.liveError());
            c.a = (Uint8)std::lround(255.f * alpha);
            fonts.drawMain(atlasIdx, words[k], (float)(L.passX + p.x), ty, c);
        }
    }

    void edgeFade(const SDL_Rect& vp, float pad, float lh, Col bg) {
        int band = (int)std::lround(pad + 0.16f * lh);
        if (band <= 0) return;
        gfx.fadeBand(SDL_Rect{vp.x, vp.y, vp.w, band}, bg, false);
        gfx.fadeBand(SDL_Rect{vp.x, vp.y + vp.h - band, vp.w, band}, bg, true);
    }

    void drawPassage() {
        gfx.shadowHollow((float)L.passBox.x, (float)L.passBox.y, (float)L.passBox.w, (float)L.passBox.h,
                         (float)U(8), (float)U(2), (float)U(6), 0.05f);
        gfx.card(L.passBox, (float)U(8), WHITE, LINE_CCC, std::max(1.f, (float)U(1)));
        SDL_SetRenderClipRect(rd, &L.passVp);
        if (fadeT < 1.f) {
            float e = smooth01(fadeT);
            drawPassText(oldPass.wrap, oldPass.atlas, oldPass.lh, oldPass.cam, oldPass.pad, 1.f - e, false);
            drawPassText(passWrap, fonts.step(stepIdx).atlasIdx, L.passLH, cam.x, L.passPad, e, true);
        } else {
            drawPassText(passWrap, fonts.step(stepIdx).atlasIdx, L.passLH, cam.x, L.passPad, 1.f, true);
        }
        edgeFade(L.passVp, L.passPad, L.passLH, WHITE);
        SDL_SetRenderClipRect(rd, nullptr);
        if (sbT > 0.01f) drawScrollbar();
    }

    void drawInText(const std::vector<Frag>& frags, int atlasIdx, float lh, float camY, float padY, float alpha) {
        if (alpha <= 0.003f) return;
        const Atlas& fa = fonts.atlasAt(atlasIdx);
        const float off = std::floor((lh - fa.height) * 0.5f + 0.5f) + (float)L.inVp.y + padY;
        const Col c = rgba(15, 23, 42, (int)std::lround(255.f * alpha));
        for (const Frag& f : frags) {
            float ty = lineY(f.line, lh) - camY + off;
            if (ty + fa.height < L.inVp.y || ty > L.inVp.y + L.inVp.h) continue;
            fonts.drawMain(atlasIdx, f.text, (float)(L.inX + f.x), ty, c);
        }
    }

    void drawInput() {
        gfx.shadowHollow((float)L.inBox.x, (float)L.inBox.y, (float)L.inBox.w, (float)L.inBox.h,
                         (float)U(8), (float)U(2), (float)U(6), 0.04f);
        gfx.card(L.inBox, (float)U(8), INPUT_BG, INPUT_EDGE, std::max(1.f, (float)U(1)));
        SDL_SetRenderClipRect(rd, &L.inVp);

        const float lh = L.inLH, camY = inCam.x;
        const int curAtlas = fonts.step(stepIdx).atlasIdx;
        const Atlas& fa = fonts.atlasAt(curAtlas);

        if (placeT > 0.01f) {
            const Atlas& hint = fonts.ui(UF_TITLE);
            fonts.drawUi(UF_TITLE, "Start typing here...", (float)(L.inX + U(10)),
                         (float)L.inVp.y + L.inPad + (lh - hint.height) * 0.5f,
                         rgba(148, 163, 184, (int)std::lround(placeT * 255.f)));
        }

        if (fadeT < 1.f) {
            float e = smooth01(fadeT);
            drawInText(oldIn.frags, oldIn.atlas, oldIn.lh, oldIn.cam, oldIn.pad, 1.f - e);
            drawInText(in.frags, curAtlas, lh, camY, L.inPad, e);
        } else {
            drawInText(in.frags, curAtlas, lh, camY, L.inPad, 1.f);
        }
        edgeFade(L.inVp, L.inPad, lh, INPUT_BG);

        if (!att.finished()) {
            const float off = std::floor((lh - fa.height) * 0.5f + 0.5f) + (float)L.inVp.y + L.inPad;
            float blink = 0.625f + 0.375f * std::cos((float)((now - blinkT) * 6.2831853));
            float a = std::max(blink, keyPulse);
            float cw = (float)std::max(2, U(2)) + keyPulse * (float)U(1.5f);
            gfx.rounded((float)L.inX + caretX.x, caretY.x - camY + off, cw, (float)fa.height, cw * 0.5f, scaleAlpha(BLUE, a));
        }
        SDL_SetRenderClipRect(rd, nullptr);
    }

    void drawToast() {
        if (toastTimer <= 0.f || toastStr.empty()) return;
        float a = smooth01(toastTimer / 0.4f);
        const Atlas& lab = fonts.ui(UF_LABEL);
        int tw = fonts.uiWidth(UF_LABEL, toastStr);
        int w = tw + U(30), h = U(32);
        SDL_Rect r{L.passBox.x + (L.passBox.w - L.sbW - w) / 2, L.passBox.y + U(10), w, h};
        gfx.rounded(r, h / 2, rgba(22, 30, 44, (int)std::lround(215.f * a)));
        fonts.drawUi(UF_LABEL, toastStr, (float)(r.x + (w - tw) / 2), (float)(r.y + (h - lab.height) * 0.5f),
                     rgba(255, 255, 255, (int)std::lround(255.f * a)));
    }

    void drawRightPanel() {
        Col bg = focus ? BLUE : INPUT_BG;
        Col edge = focus ? BLUE : LINE_CCC;
        gfx.card(L.rSwitch, (float)L.rSwitch.w * 0.5f, mixCol(bg, WHITE, hover[B_SWITCH] * 0.1f), edge, std::max(1.f, (float)U(1)));
        int sq = U(13);
        SDL_Rect inner{L.rSwitch.x + (L.rSwitch.w - sq) / 2, L.rSwitch.y + (L.rSwitch.h - sq) / 2, sq, sq};
        gfx.rounded(inner, U(3), focus ? WHITE : rgba(100, 116, 139));

        button(L.rWpm, (float)U(8), STAT_BG, WHITE, wpmStr, 0.f, 0.f);
        button(L.rAcc, (float)U(8), STAT_BG, WHITE, accStr, 0.f, 0.f);
        button(L.rQuit, (float)U(8), rgba(71, 85, 105), WHITE, spectator ? "Back" : "Quit", hover[B_QUIT], press[B_QUIT]);
        if (!spectator)
            button(L.rSubmit, (float)U(8), BLUE, WHITE, "Submit", hover[B_SUBMIT], press[B_SUBMIT]);
    }

    void render() {
        // SDL_RenderClear ignores the viewport, so embedded previews must fill only
        // their own area or they would wipe the RoomScreen split view behind them.
        if (embedded) gfx.fill(SDL_Rect{0, 0, W, H}, WHITE);
        else gfx.clear(WHITE);
        drawHeader();
        drawPassage();
        drawInput();
        drawToast();
        drawRightPanel();
        if (introT < 1.f) {
            float e = smooth01(introT);
            gfx.fill(SDL_Rect{0, 0, W, H}, rgba(255, 255, 255, (int)std::lround((1.f - e) * 255.f)));
        }
    }
};

Session& sess() {
    static Session s;
    return s;
}

}  // namespace

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Config& cfg) {
    Session& s = sess();
    if (s.open) close();
    s.win = win;
    s.rd = ren;
    s.W = std::max(64, fw);
    s.H = std::max(64, fh);
    s.cfg = cfg;
    s.builtH = -1;
    s.builtS = -1.f;
    s.builtVpBucket = -1;
    s.builtRd = nullptr;
    s.laidW = s.laidH = s.laidStep = -1;
    s.seenFinger = false;
    s.hasFinger = false;
    s.softKbActive = false;
    s.spectator = g_openSpectator;
    s.embedded = false;
    s.spectatorUserQuit = false;
    s.specInit = false;
    s.specApplied.clear();
    s.specWpm = 0; s.specAcc = 100; s.specPct = 0.f;

    std::string body = cfg.paragraphText;
    if (body.empty()) body = "Practice text unavailable. Return to setup and choose a paragraph.";
    s.words = splitUtf8Words(body);
    if (s.words.empty()) s.words.push_back("Ready");

    s.totalChars = 0;
    for (const auto& w : s.words) s.totalChars += (int)TTS::Utils::countUtf8Codepoints(w);
    if (s.words.size() > 1) s.totalChars += (int)s.words.size() - 1;
    s.totalChars = std::max(1, s.totalChars);

    TypingBackend::AttemptConfig bcfg;
    bcfg.kind = TypingBackend::EngineKind::Exam;
    bcfg.language = cfg.language;
    bcfg.difficulty = cfg.difficulty;
    bcfg.topic = cfg.topic;
    bcfg.paragraphText = cfg.paragraphText;
    bcfg.examName = cfg.examName;
    bcfg.subExamName = cfg.subExamName;
    bcfg.keystrokeTarget = cfg.keystrokeTarget;
    bcfg.durationMin = std::clamp(cfg.durationMin, 1, 180);
    bcfg.useBackspace = cfg.useBackspace;
    bcfg.backspaceWordLock = cfg.backspaceWordLock;
    bcfg.loopWords = false;
    bcfg.charStreamSkipMode = false;
    bcfg.finishOnExactLastWord = true;
    bcfg.highlightRunning = cfg.highlightRunning;
    bcfg.highlightWrong = cfg.highlightWrong;
    bcfg.colorCorrect = cfg.colorCorrect;
    bcfg.colorWrong = cfg.colorWrong;
    s.att.init(bcfg, s.words);

    std::string ex = cfg.examName.empty() ? "Exam Practice" : cfg.examName;
    if (!cfg.subExamName.empty() && cfg.subExamName != cfg.examName) ex += " - " + cfg.subExamName;
    if (cfg.keystrokeTarget > 0) ex += "  |  Target: " + std::to_string(cfg.keystrokeTarget) + " Keystrokes";
    else if (!cfg.topic.empty()) ex += "  |  " + cfg.topic;
    if (cfg.onlineMode && cfg.errorLimit > 0) ex += "  |  Max Errors: " + std::to_string(cfg.errorLimit);
    s.examBarInfo = ex;

    if (g_openSpectator) {
        s.speakerOn = false;
        s.autoScroll = true;
        s.focus = false;
        s.curDp = START_FONT_DP;
    } else {
        const auto& pr = AppPrefs::get();
        s.speakerOn = pr.examSoundOn;
        s.autoScroll = pr.examAutoScroll;
        s.focus = pr.examFocus;
        s.curDp = std::clamp(pr.examFontDp, 12.f, 72.f);
    }
    s.introT = 0.f;
    s.toastTimer = 0.f;
    if (!cfg.initialToast.empty() && !g_openSpectator) {
        s.toastStr = cfg.initialToast;
        s.toastTimer = 4.2f;
    }
    s.focusT = s.focus ? 1.f : 0.f;
    s.sbT = 0.f;
    s.checkT = s.autoScroll ? 1.f : 0.f;
    s.pressed = -1;
    s.mouseX = s.mouseY = -1;
    for (int i = 0; i < B_COUNT; ++i) s.hover[i] = s.press[i] = 0.f;
    s.resetAll();
    if (!g_openSpectator) g_examSound.start(s.speakerOn);
    s.open = true;
}

void openSpectator(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Config& cfg) {
    Config c = cfg;
    c.onlineMode = true;          // use the server clock for the countdown
    c.errorLimit = 0;
    c.keystrokeTarget = 0;
    c.onOnlineProgress = nullptr;
    c.onOnlineFinish = nullptr;
    c.onOnlineQuit = nullptr;
    g_openSpectator = true;
    open(win, ren, fw, fh, c);
    g_openSpectator = false;
}

void openSpectatorEmbedded(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Config& cfg) {
    openSpectator(win, ren, fw, fh, cfg);
    sess().embedded = true;
}

bool isSpectator() { return sess().open && sess().spectator; }
bool isEmbedded() { return sess().open && sess().embedded; }
bool spectatorQuitByUser() { return sess().spectatorUserQuit; }
void closeSpectator() { if (sess().open && sess().spectator) close(); }

void close() {
    Session& s = sess();
    s.stopTextInputPlain();
    g_examSound.releaseCachedWav();
    s.open = false;
    s.embedded = false;
    s.fonts.destroy();
    s.icons.destroy();
    s.gfx.reset();
    fthb::invalidateGlyphCache();
    s.words.clear();
    s.onlineLastTyped.clear();
    s.specApplied.clear();
    s.oldPass = PassLayer{};
    s.oldIn = InLayer{};
    s.builtH = -1;
    s.builtS = -1.f;
    s.builtVpBucket = -1;
    s.builtRd = nullptr;
    s.laidW = s.laidH = s.laidStep = -1;
}

bool isOpen() { return sess().open; }

void onEvent(const SDL_Event& e, float /*lx*/, float /*ly*/, int fw, int fh) {
    Session& s = sess();
    if (!s.open) return;
    s.W = std::max(64, fw);
    s.H = std::max(64, fh);
    s.handleEvent(e);
}

bool stepAndDraw(SDL_Renderer* rd, float dt, int fw, int fh) {
    Session& s = sess();
    if (!s.open || !rd) return false;
    s.rd = rd;
    s.W = std::max(64, fw);
    s.H = std::max(64, fh);
    if (!s.ensureAssets()) { close(); return false; }

    static const Uint64 freq = SDL_GetPerformanceFrequency();
    s.now = (double)SDL_GetPerformanceCounter() / (double)freq;
    float clamped = std::clamp(dt, 0.0005f, 0.05f);
    s.update(clamped);
    if (!s.open) { close(); return false; }

    if (s.embedded) {
        SDL_Texture* prevTarget = SDL_GetRenderTarget(rd);
        float prevScaleX = 1.f, prevScaleY = 1.f;
        SDL_GetRenderScale(rd, &prevScaleX, &prevScaleY);
        const bool hadClip = SDL_RenderClipEnabled(rd);
        SDL_Rect prevClip{};
        if (hadClip) SDL_GetRenderClipRect(rd, &prevClip);
        SDL_SetRenderDrawBlendMode(rd, SDL_BLENDMODE_BLEND);
        s.render();
        SDL_SetRenderTarget(rd, prevTarget);
        SDL_SetRenderScale(rd, prevScaleX, prevScaleY);
        SDL_SetRenderClipRect(rd, hadClip ? &prevClip : nullptr);
    } else {
        SDL_SetRenderTarget(rd, nullptr);
        SDL_SetRenderDrawBlendMode(rd, SDL_BLENDMODE_BLEND);
        SDL_SetRenderClipRect(rd, nullptr);
        SDL_SetRenderScale(rd, 1.f, 1.f);
        s.render();
    }

    if (!s.open) { close(); return false; }
    return true;
}

void resetAssets() {
    Session& s = sess();
    g_examSound.releaseCachedWav();
    s.fonts.destroy();
    s.icons.destroy();
    s.gfx.reset();
    fthb::invalidateGlyphCache();
    s.builtH = -1;
    s.builtS = -1.f;
    s.builtVpBucket = -1;
    s.builtRd = nullptr;
    s.laidW = s.laidH = s.laidStep = -1;
}

}  // namespace Embed
}  // namespace ExamTyping
