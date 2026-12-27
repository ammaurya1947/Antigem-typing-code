// =============================================================================
//  TYPING MAESTRO - single-file C++17 typing test
//  SDL3 (window / renderer / input)  +  FreeType 2 (rasterizer)  +  HarfBuzz (shaper)
//  NO SDL_ttf anywhere.
//
//  Linker flags : -lSDL3 -lharfbuzz -lfreetype
//  Linux build  : g++ -std=c++17 -O2 typing_test.cpp -o typing_test
//                   $(pkg-config --cflags freetype2 harfbuzz) -lSDL3 -lharfbuzz -lfreetype
//  Windows/MSVC : compile with /utf-8 /std:c++17 (the Hindi word bank is UTF-8 source text)
//  Android      : build as part of the SDL3 Android project (entry point is SDL_main).
//
//  Fonts: Roboto-Regular.ttf / NotoSansDevanagari-Regular.ttf next to the executable
//  (or in the Android assets folder). Android /system/fonts/ is checked first.
//  If the Devanagari font is missing, Hindi is disabled gracefully (no crash).
// =============================================================================

#include <SDL3/SDL.h>
#include "app_prefs.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H

#if __has_include(<harfbuzz/hb.h>)
#include <harfbuzz/hb.h>
#include <harfbuzz/hb-ot.h>
#else
#include <hb.h>
#include <hb-ot.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <random>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "instant_sprint.hpp"
#include "typing_backend.hpp"
#include "review_page.hpp"
#include "english_words.hpp"
#include "hindi_words.hpp"
#include "hindi_keymap.hpp"

namespace InstantSprint {

// =============================================================================
// 1. UTF-8 <-> UTF-32 (all typing logic works on whole Unicode code points)
// =============================================================================
std::u32string toU32(const std::string& s) {
    std::u32string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp = 0;
        size_t n = 1;
        if (c < 0x80)              { cp = c;        n = 1; }
        else if ((c >> 5) == 0x06) { cp = c & 0x1F; n = 2; }
        else if ((c >> 4) == 0x0E) { cp = c & 0x0F; n = 3; }
        else if ((c >> 3) == 0x1E) { cp = c & 0x07; n = 4; }
        else { out.push_back(0xFFFD); ++i; continue; }
        if (i + n > s.size()) { out.push_back(0xFFFD); break; }
        bool ok = true;
        for (size_t k = 1; k < n; ++k) {
            unsigned char cc = (unsigned char)s[i + k];
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) { out.push_back(0xFFFD); ++i; continue; }
        out.push_back((char32_t)cp);
        i += n;
    }
    return out;
}

std::string toU8(const std::u32string& u) {
    std::string o;
    for (char32_t c : u) {
        if (c < 0x80) o.push_back((char)c);
        else if (c < 0x800) { o.push_back((char)(0xC0 | (c >> 6))); o.push_back((char)(0x80 | (c & 0x3F))); }
        else if (c < 0x10000) {
            o.push_back((char)(0xE0 | (c >> 12)));
            o.push_back((char)(0x80 | ((c >> 6) & 0x3F)));
            o.push_back((char)(0x80 | (c & 0x3F)));
        } else {
            o.push_back((char)(0xF0 | (c >> 18)));
            o.push_back((char)(0x80 | ((c >> 12) & 0x3F)));
            o.push_back((char)(0x80 | ((c >> 6) & 0x3F)));
            o.push_back((char)(0x80 | (c & 0x3F)));
        }
    }
    return o;
}

// =============================================================================
// 2. Globals, palette, small math helpers
// =============================================================================
SDL_Window*   gWin = nullptr;
SDL_Renderer* gRen = nullptr;
FT_Library    gFT  = nullptr;

int   gOutW = 1280, gOutH = 720;   // render output size in pixels (what we draw in)
int   gWinW = 1280, gWinH = 720;   // window size in window units (what events use)
float gS = 1.f;                    // UI scale factor
float gDt = 0.016f;                // last frame delta (seconds)
float gTime = 0.f;                 // accumulated time (animations)
std::string gUserName = "Maestro";      // active profile user name

const SDL_Color C_BG1{20, 23, 38, 255},   C_BG2{9, 11, 19, 255};
const SDL_Color C_PANEL{29, 33, 52, 255}, C_PANEL2{22, 25, 41, 255};
const SDL_Color C_TILE{38, 43, 67, 255},  C_BORDER{58, 65, 95, 255};
const SDL_Color C_TEXT{232, 235, 247, 255}, C_DIM{128, 136, 166, 255};
const SDL_Color C_UNTYPED{158, 165, 192, 255};
const SDL_Color C_GREEN{96, 214, 132, 255}, C_RED{255, 99, 112, 255};
const SDL_Color C_PINK{255, 150, 205, 255}, C_YELLOW{255, 208, 64, 255};
const SDL_Color C_BLUE{98, 150, 255, 255},  C_DARK{18, 20, 30, 255};
const SDL_Color C_BTN{48, 54, 80, 255},     C_DANGER{196, 68, 84, 255};
const SDL_Color C_WHITE{255, 255, 255, 255}, C_BLACK{0, 0, 0, 255};

inline float approach(float cur, float target, float rate, float dt) {
    return cur + (target - cur) * (1.f - std::exp(-rate * dt));
}
inline SDL_Color mixC(SDL_Color a, SDL_Color b, float t) {
    auto m = [&](Uint8 x, Uint8 y) { return (Uint8)std::lround(x + (y - x) * t); };
    return SDL_Color{m(a.r, b.r), m(a.g, b.g), m(a.b, b.b), 255};
}
inline double nowSec() { return (double)SDL_GetTicksNS() / 1e9; }

struct Rect { float x = 0, y = 0, w = 0, h = 0; };
inline bool inRect(const Rect& r, float px, float py) {
    return px >= r.x && px <= r.x + r.w && py >= r.y && py <= r.y + r.h;
}

// ---- fluency-style helpers: integer UI scale, colours with alpha ----
inline int S(int v) { return (int)std::lround(v * gS); }
inline SDL_Color rgb(Uint8 r, Uint8 g, Uint8 b, Uint8 a = 255) { return SDL_Color{r, g, b, a}; }
inline SDL_Color scaleA(SDL_Color c, float k) {
    c.a = (Uint8)std::lround(c.a * std::clamp(k, 0.f, 1.f));
    return c;
}
const SDL_Color U_ACCENT{245, 193, 66, 255}, U_GREEN{46, 204, 113, 255};
const SDL_Color U_RED{239, 76, 76, 255},     U_PINK{241, 126, 177, 255};

// =============================================================================
// 3. FontFace: ONE memory buffer feeds BOTH FreeType and HarfBuzz
// =============================================================================
struct FontFace {
    std::vector<unsigned char> bytes;
    FT_Face     ft     = nullptr;
    hb_blob_t*  blob   = nullptr;
    hb_face_t*  hbFace = nullptr;
    hb_font_t*  hbFont = nullptr;
    int  px = 0, asc = 0, desc = 0;
    bool ok = false;

    bool init(FT_Library lib, std::vector<unsigned char>&& data) {
        destroy();
        bytes = std::move(data);
        if (bytes.empty()) return false;
        if (FT_New_Memory_Face(lib, bytes.data(), (FT_Long)bytes.size(), 0, &ft) != 0) { ft = nullptr; destroy(); return false; }
        blob   = hb_blob_create((const char*)bytes.data(), (unsigned)bytes.size(), HB_MEMORY_MODE_READONLY, nullptr, nullptr);
        hbFace = hb_face_create(blob, 0);
        hbFont = hb_font_create(hbFace);
        hb_ot_font_set_funcs(hbFont);
        ok = true;
        return true;
    }
    // Strict pixel-size sync: FreeType pixels  <->  HarfBuzz 26.6 scale.
    void setSize(int p) {
        if (!ok || p == px) return;
        px = p;
        FT_Set_Pixel_Sizes(ft, 0, (FT_UInt)p);
        hb_font_set_scale(hbFont, p * 64, p * 64);
        asc  = (int)((ft->size->metrics.ascender + 63) >> 6);
        desc = (int)((-ft->size->metrics.descender + 63) >> 6);
    }
    void destroy() {
        if (hbFont) hb_font_destroy(hbFont);
        if (hbFace) hb_face_destroy(hbFace);
        if (blob)   hb_blob_destroy(blob);
        if (ft)     FT_Done_Face(ft);
        hbFont = nullptr; hbFace = nullptr; blob = nullptr; ft = nullptr;
        ok = false; px = 0;
    }
    FontFace() = default;
    FontFace(const FontFace&) = delete;
    FontFace& operator=(const FontFace&) = delete;
    ~FontFace() { destroy(); }
};

enum { FACE_LATIN = 0, FACE_DEVA = 1, FACE_COUNT };
FontFace gFace[FACE_COUNT];

std::vector<unsigned char> loadFileBytes(const std::string& path) {
    size_t n = 0;
    void* d = SDL_LoadFile(path.c_str(), &n);   // also resolves Android assets for relative names
    std::vector<unsigned char> v;
    if (d) { v.assign((unsigned char*)d, (unsigned char*)d + n); SDL_free(d); }
    return v;
}

bool loadFirstFont(FontFace& f, const std::vector<std::string>& candidates) {
    for (const auto& c : candidates) {
        auto b = loadFileBytes(c);
        if (b.size() > 1024 && f.init(gFT, std::move(b))) return true;
    }
    return false;
}

std::vector<std::string> fontCandidates(bool deva) {
    const char* base = SDL_GetBasePath();
    std::string bp = base ? base : "";
    std::vector<std::string> v;
    if (deva) {
        v = {"/system/fonts/NotoSansDevanagari-Regular.ttf", "/system/fonts/NotoSansDevanagariUI-Regular.ttf",
             "/system/fonts/NotoSansDevanagari-VF.ttf",
             bp + "NotoSansDevanagari-Regular.ttf", "NotoSansDevanagari-Regular.ttf",
             "/usr/share/fonts/truetype/noto/NotoSansDevanagari-Regular.ttf",
             "/usr/share/fonts/noto/NotoSansDevanagari-Regular.ttf",
             "C:/Windows/Fonts/Nirmala.ttf", "C:/Windows/Fonts/mangal.ttf"};
    } else {
        v = {"/system/fonts/Roboto-Regular.ttf", "/system/fonts/NotoSans-Regular.ttf", "/system/fonts/DroidSans.ttf",
             bp + "Roboto-Regular.ttf", "Roboto-Regular.ttf",
             "/usr/share/fonts/truetype/roboto/unhinted/RobotoTTF/Roboto-Regular.ttf",
             "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
             "C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf"};
    }
    return v;
}

// =============================================================================
// 4. Glyph rasterization (FreeType, by glyph ID) + GPU cache (SDL3)
// =============================================================================
struct GlyphEntry { SDL_Texture* tex = nullptr; int w = 0, h = 0, left = 0, top = 0; uint64_t lastUse = 0; };

std::unordered_map<uint64_t, GlyphEntry> gGlyph;     // glyphTex: (face, px, gid) -> texture
uint64_t                                 gGlyphTick = 0;
std::unordered_map<int, SDL_Texture*>    gCircle;    // anti-aliased circle per radius
std::unordered_map<uint64_t, SDL_Texture*> gRing;    // anti-aliased border ring per (radius, bw)

void evictOldGlyphsIfFull() {
    if (gGlyph.size() < 4096) return;
    std::vector<std::pair<uint64_t, uint64_t>> ages;
    ages.reserve(gGlyph.size());
    for (const auto& kv : gGlyph) ages.emplace_back(kv.second.lastUse, kv.first);
    size_t kill = std::min<size_t>(512, ages.size() / 4);
    std::nth_element(ages.begin(), ages.begin() + (ptrdiff_t)kill, ages.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < kill; ++i) {
        auto it = gGlyph.find(ages[i].second);
        if (it != gGlyph.end()) {
            if (it->second.tex) SDL_DestroyTexture(it->second.tex);
            gGlyph.erase(it);
        }
    }
}

GlyphEntry& getGlyph(int faceId, int px, uint32_t gid) {
    uint64_t key = ((uint64_t)faceId << 56) | ((uint64_t)(uint32_t)px << 32) | gid;
    auto it = gGlyph.find(key);
    if (it != gGlyph.end()) {
        it->second.lastUse = ++gGlyphTick;
        return it->second;
    }

    evictOldGlyphsIfFull();

    FontFace& f = gFace[faceId];
    GlyphEntry e;
    e.lastUse = ++gGlyphTick;
    if (f.ok) {
        f.setSize(px);
        // Always rasterize by glyph ID coming from HarfBuzz, never by character code.
        if (FT_Load_Glyph(f.ft, gid, FT_LOAD_RENDER | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) == 0) {
            FT_GlyphSlot slot = f.ft->glyph;
            FT_Bitmap& bm = slot->bitmap;
            e.left = slot->bitmap_left; e.top = slot->bitmap_top;
            e.w = (int)bm.width;        e.h = (int)bm.rows;
            if (e.w > 0 && e.h > 0) {
                SDL_Surface* sf = SDL_CreateSurface(e.w, e.h, SDL_PIXELFORMAT_RGBA32);
                if (sf) {
                    for (int y = 0; y < e.h; ++y) {
                        Uint8* d = (Uint8*)sf->pixels + (size_t)y * sf->pitch;
                        const Uint8* row = bm.buffer + (ptrdiff_t)y * bm.pitch;
                        for (int x = 0; x < e.w; ++x) {
                            Uint8 a = 0;
                            if (bm.pixel_mode == FT_PIXEL_MODE_GRAY)      a = row[x];
                            else if (bm.pixel_mode == FT_PIXEL_MODE_MONO) a = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
                            d[x * 4 + 0] = 255; d[x * 4 + 1] = 255; d[x * 4 + 2] = 255; d[x * 4 + 3] = a;
                        }
                    }
                    e.tex = SDL_CreateTextureFromSurface(gRen, sf);
                    if (e.tex) {
                        SDL_SetTextureBlendMode(e.tex, SDL_BLENDMODE_BLEND);
                        SDL_SetTextureScaleMode(e.tex, SDL_SCALEMODE_NEAREST);
                    }
                    SDL_DestroySurface(sf);
                }
            }
        }
    }
    return gGlyph[key] = e;
}

SDL_Texture* circleTex(int r) {
    r = std::clamp(r, 1, 256);
    auto it = gCircle.find(r);
    if (it != gCircle.end()) return it->second;
    if (gCircle.size() >= 128) {
        for (auto& kv : gCircle) if (kv.second) SDL_DestroyTexture(kv.second);
        gCircle.clear();
    }
    int d = 2 * r;
    SDL_Surface* sf = SDL_CreateSurface(d, d, SDL_PIXELFORMAT_RGBA32);
    if (!sf) return nullptr;
    for (int y = 0; y < d; ++y) {
        Uint8* p = (Uint8*)sf->pixels + (size_t)y * sf->pitch;
        for (int x = 0; x < d; ++x) {
            float dx = x + 0.5f - r, dy = y + 0.5f - r;
            float cov = std::clamp((float)r - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.f, 1.f);
            p[x * 4 + 0] = 255; p[x * 4 + 1] = 255; p[x * 4 + 2] = 255; p[x * 4 + 3] = (Uint8)std::lround(cov * 255.f);
        }
    }
    SDL_Texture* t = SDL_CreateTextureFromSurface(gRen, sf);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_DestroySurface(sf);
    gCircle[r] = t;
    return t;
}

// Called on SDL_EVENT_RENDER_DEVICE_RESET: GPU textures are gone, CPU-side shaping data stays valid.
void invalidateTextures() {
    for (auto& kv : gGlyph) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    gGlyph.clear();
    for (auto& kv : gCircle) if (kv.second) SDL_DestroyTexture(kv.second);
    gCircle.clear();
    for (auto& kv : gRing) if (kv.second) SDL_DestroyTexture(kv.second);
    gRing.clear();
}

SDL_Texture* ringTex(int r, int bw) {
    r = std::clamp(r, 1, 256);
    bw = std::clamp(bw, 1, r);
    uint64_t key = ((uint64_t)(uint32_t)r << 16) | (uint32_t)bw;
    auto it = gRing.find(key);
    if (it != gRing.end()) return it->second;
    if (gRing.size() >= 128) {
        for (auto& kv : gRing) if (kv.second) SDL_DestroyTexture(kv.second);
        gRing.clear();
    }
    int d = 2 * r;
    SDL_Surface* sf = SDL_CreateSurface(d, d, SDL_PIXELFORMAT_RGBA32);
    if (!sf) return nullptr;
    for (int y = 0; y < d; ++y) {
        Uint8* p = (Uint8*)sf->pixels + (size_t)y * sf->pitch;
        for (int x = 0; x < d; ++x) {
            float dx = x + 0.5f - r, dy = y + 0.5f - r;
            float dist = (float)r - std::sqrt(dx * dx + dy * dy);
            float outerCov = std::clamp(dist + 0.5f, 0.f, 1.f);
            float innerCov = (r > bw) ? std::clamp((dist - (float)bw) + 0.5f, 0.f, 1.f) : 0.f;
            float cov = std::max(0.f, outerCov - innerCov);
            p[x * 4 + 0] = 255; p[x * 4 + 1] = 255; p[x * 4 + 2] = 255; p[x * 4 + 3] = (Uint8)std::lround(cov * 255.f);
        }
    }
    SDL_Texture* t = SDL_CreateTextureFromSurface(gRen, sf);
    if (t) SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_DestroySurface(sf);
    gRing[key] = t;
    return t;
}

// =============================================================================
// 5. HarfBuzz shaping (whole word -> positioned glyphs mapped back to code points)
// =============================================================================
struct ShapedGlyph {
    uint32_t gid = 0;
    int x = 0, y = 0;        // pen + offset, 26.6 (y positive = up)
    int penX = 0;            // pen position before offset, 26.6
    int adv = 0;             // x_advance, 26.6
    int cpA = 0, cpB = 0;    // inclusive code point range (word-local) this glyph represents
    int left = 0, top = 0, w = 0, h = 0;  // bitmap metrics
};
struct Shaped { std::vector<ShapedGlyph> g; int width = 0; int n = 0; uint64_t lastUse = 0; };

void appendIntKey(std::string& out, int v) {
    char buf[24];
    int n = std::snprintf(buf, sizeof(buf), "%d", v);
    if (n > 0) out.append(buf, (size_t)n);
}

void evictOldShaped(std::unordered_map<std::string, Shaped>& map, size_t maxEntries, uint64_t maxEvictTick) {
    if (map.size() < maxEntries) return;
    std::vector<std::pair<uint64_t, const std::string*>> ages;
    ages.reserve(map.size());
    for (const auto& kv : map) {
        if (kv.second.lastUse < maxEvictTick) ages.emplace_back(kv.second.lastUse, &kv.first);
    }
    if (ages.empty()) return;
    size_t kill = std::min(ages.size(), maxEntries / 2);
    if (kill < ages.size()) {
        std::nth_element(ages.begin(), ages.begin() + (ptrdiff_t)kill, ages.end(),
                         [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    std::vector<std::string> doomed;
    doomed.reserve(kill);
    for (size_t i = 0; i < kill; ++i) doomed.push_back(*ages[i].second);
    for (const auto& k : doomed) map.erase(k);
}

hb_buffer_t* gHbBuf = nullptr;
void destroyHbBuf() {
    if (gHbBuf) { hb_buffer_destroy(gHbBuf); gHbBuf = nullptr; }
}

Shaped shapeRaw(int faceId, int px, const std::string& utf8) {
    Shaped out;
    FontFace& f = gFace[faceId];
    std::u32string u = toU32(utf8);
    out.n = (int)u.size();
    if (u.empty() || !f.ok) return out;
    f.setSize(px);

    static std::vector<uint32_t> text;
    text.assign(u.begin(), u.end());
    if (!gHbBuf) gHbBuf = hb_buffer_create();
    else hb_buffer_reset(gHbBuf);
    hb_buffer_t* buf = gHbBuf;
    hb_buffer_set_cluster_level(buf, HB_BUFFER_CLUSTER_LEVEL_CHARACTERS);
    hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
    const bool deva = (faceId == FACE_DEVA);
    hb_buffer_set_script(buf, deva ? HB_SCRIPT_DEVANAGARI : HB_SCRIPT_LATIN);
    hb_buffer_set_language(buf, hb_language_from_string(deva ? "hi" : "en", -1));
    hb_buffer_add_utf32(buf, text.data(), (int)text.size(), 0, (int)text.size());
    hb_shape(f.hbFont, buf, nullptr, 0);

    unsigned n = 0;
    hb_glyph_info_t*     gi = hb_buffer_get_glyph_infos(buf, &n);
    hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(buf, &n);

    static std::vector<uint32_t> clusters;
    clusters.clear();
    clusters.reserve(n);
    for (unsigned i = 0; i < n; ++i) clusters.push_back(gi[i].cluster);
    std::sort(clusters.begin(), clusters.end());
    clusters.erase(std::unique(clusters.begin(), clusters.end()), clusters.end());

    int pen = 0;
    out.g.reserve(n);
    for (unsigned i = 0; i < n; ++i) {
        ShapedGlyph g;
        g.gid  = gi[i].codepoint;
        g.penX = pen;
        g.x    = pen + gp[i].x_offset;
        g.y    = gp[i].y_offset;
        g.adv  = gp[i].x_advance;
        // Code point range [cpA, cpB]: from this cluster up to the next distinct cluster.
        auto nx = std::upper_bound(clusters.begin(), clusters.end(), gi[i].cluster);
        g.cpA = (int)gi[i].cluster;
        g.cpB = (nx == clusters.end()) ? (int)u.size() - 1 : (int)*nx - 1;
        if (g.cpB < g.cpA) g.cpB = g.cpA;
        const GlyphEntry& e = getGlyph(faceId, px, g.gid);
        g.left = e.left; g.top = e.top; g.w = e.w; g.h = e.h;
        pen += gp[i].x_advance;
        out.g.push_back(g);
    }
    out.width = (pen + 32) >> 6;
    return out;
}

std::unordered_map<std::string, Shaped> gShapeCache;   // shapeCache: per word
uint64_t gShapeTick = 0;
uint64_t gRelayoutFloorTick = UINT64_MAX;

const Shaped& shapeWord(int faceId, int px, const std::string& word) {
    thread_local std::string key;
    key.clear();
    key.reserve(word.size() + 20);
    appendIntKey(key, faceId);
    key.push_back(':');
    appendIntKey(key, px);
    key.push_back(':');
    key.append(word);
    auto it = gShapeCache.find(key);
    if (it != gShapeCache.end()) {
        it->second.lastUse = ++gShapeTick;
        return it->second;
    }
    evictOldShaped(gShapeCache, 8192, gRelayoutFloorTick);
    Shaped sh = shapeRaw(faceId, px, word);
    sh.lastUse = ++gShapeTick;
    std::string storedKey = key;
    return gShapeCache.emplace(std::move(storedKey), std::move(sh)).first->second;
}

// UI strings: cache[F_COUNT], each bounded at 256 entries with oldest-half eviction.
enum { F_SMALL, F_LABEL, F_VALUE, F_TITLE, F_BUTTON, F_COUNT };
const int kUiBase[F_COUNT] = {18, 16, 25, 24, 16};   // px at UI scale 1.0
std::unordered_map<std::string, Shaped> gUiCache[F_COUNT];
uint64_t gUiTick = 0;

int uiPx(int role) { return std::max(8, (int)std::lround(kUiBase[role] * gS)); }

const Shaped& shapeUI(int role, int faceId, int px, const std::string& s) {
    auto& c = gUiCache[role];
    thread_local std::string key;
    key.clear();
    key.reserve(s.size() + 20);
    appendIntKey(key, faceId);
    key.push_back(':');
    appendIntKey(key, px);
    key.push_back(':');
    key.append(s);
    auto it = c.find(key);
    if (it != c.end()) {
        it->second.lastUse = ++gUiTick;
        return it->second;
    }
    evictOldShaped(c, 256, UINT64_MAX);
    Shaped sh = shapeRaw(faceId, px, s);
    sh.lastUse = ++gUiTick;
    std::string storedKey = key;
    return c.emplace(std::move(storedKey), std::move(sh)).first->second;
}

// Draw one glyph: x = wordX + ((g.x+32)>>6) + g.left, y = baseline - ((g.y+32)>>6) - g.top
void drawGlyph(int faceId, int px, const ShapedGlyph& g, int wordX, int baseY, SDL_Color c, float a) {
    GlyphEntry& e = getGlyph(faceId, px, g.gid);
    if (!e.tex) return;
    SDL_SetTextureColorMod(e.tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(e.tex, (Uint8)std::lround(std::clamp(a, 0.f, 1.f) * 255.f));
    SDL_FRect d{(float)(wordX + ((g.x + 32) >> 6) + g.left),
                (float)(baseY - ((g.y + 32) >> 6) - g.top), (float)e.w, (float)e.h};
    SDL_RenderTexture(gRen, e.tex, nullptr, &d);
}

// =============================================================================
// 6. Custom 2D primitives
// =============================================================================
void setCol(SDL_Color c, float a) {
    SDL_SetRenderDrawColor(gRen, c.r, c.g, c.b, (Uint8)std::lround(std::clamp(a, 0.f, 1.f) * c.a));
}
void fillRect(float x, float y, float w, float h, SDL_Color c, float a = 1.f) {
    if (w <= 0 || h <= 0 || a <= 0) return;
    setCol(c, a);
    SDL_FRect r{x, y, w, h};
    SDL_RenderFillRect(gRen, &r);
}

// Anti-aliased rounded rect: 4 corner quadrants of a cached circle + 3 non-overlapping body rects.
void fillRound(float fx, float fy, float fw, float fh, float fr, SDL_Color c, float a = 1.f) {
    int X = (int)std::lround(fx), Y = (int)std::lround(fy);
    int Wd = (int)std::lround(fw), Ht = (int)std::lround(fh);
    if (Wd <= 0 || Ht <= 0 || a <= 0.f) return;
    int r = std::min((int)std::lround(fr), std::min(Wd, Ht) / 2);
    r = std::min(r, 256);
    SDL_Texture* t = (r > 0) ? circleTex(r) : nullptr;
    if (!t) { fillRect((float)X, (float)Y, (float)Wd, (float)Ht, c, a); return; }
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, (Uint8)std::lround(std::clamp(a, 0.f, 1.f) * c.a));
    const float q = (float)r;
    SDL_FRect s0{0, 0, q, q}, s1{q, 0, q, q}, s2{0, q, q, q}, s3{q, q, q, q};
    SDL_FRect d0{(float)X, (float)Y, q, q};
    SDL_FRect d1{(float)(X + Wd - r), (float)Y, q, q};
    SDL_FRect d2{(float)X, (float)(Y + Ht - r), q, q};
    SDL_FRect d3{(float)(X + Wd - r), (float)(Y + Ht - r), q, q};
    SDL_RenderTexture(gRen, t, &s0, &d0);
    SDL_RenderTexture(gRen, t, &s1, &d1);
    SDL_RenderTexture(gRen, t, &s2, &d2);
    SDL_RenderTexture(gRen, t, &s3, &d3);
    fillRect((float)(X + r), (float)Y, (float)(Wd - 2 * r), (float)Ht, c, a);                 // centre column
    fillRect((float)X, (float)(Y + r), (float)r, (float)(Ht - 2 * r), c, a);                  // left strip
    fillRect((float)(X + Wd - r), (float)(Y + r), (float)r, (float)(Ht - 2 * r), c, a);       // right strip
}

void fillGradientV(float x, float y, float w, float h, SDL_Color top, SDL_Color bot, float a = 1.f) {
    auto fc = [&](SDL_Color c) { return SDL_FColor{c.r / 255.f, c.g / 255.f, c.b / 255.f, a}; };
    SDL_Vertex v[4];
    v[0].position = {x, y};         v[0].color = fc(top); v[0].tex_coord = {0, 0};
    v[1].position = {x + w, y};     v[1].color = fc(top); v[1].tex_coord = {0, 0};
    v[2].position = {x, y + h};     v[2].color = fc(bot); v[2].tex_coord = {0, 0};
    v[3].position = {x + w, y + h}; v[3].color = fc(bot); v[3].tex_coord = {0, 0};
    const int idx[6] = {0, 1, 2, 2, 1, 3};
    SDL_RenderGeometry(gRen, nullptr, v, 4, idx, 6);
}

// 4-layer soft shadow.
void softShadow(float x, float y, float w, float h, float r, float k = 1.f) {
    for (int i = 4; i >= 1; --i) {
        float e = i * 3.f * gS;
        fillRound(x - e, y - e + 4.f * gS, w + 2 * e, h + 2 * e, r + e, C_BLACK, 0.07f * k);
    }
}

// ---- SDL_Rect based wrappers (fluency style) ----
void fillI(const SDL_Rect& r, SDL_Color c) { fillRect((float)r.x, (float)r.y, (float)r.w, (float)r.h, c, 1.f); }
void roundI(const SDL_Rect& r, int rad, SDL_Color c) {
    fillRound((float)r.x, (float)r.y, (float)r.w, (float)r.h, (float)rad, c, 1.f);
}
// Rounded fill + perimeter-only SDF border (no full-box fill under translucent border/fill).
void panelI(const SDL_Rect& r, int rad, SDL_Color fillC, SDL_Color border, int bw) {
    if (r.w <= 0 || r.h <= 0) return;
    bw = std::max(1, std::min(bw, std::min(r.w, r.h) / 2));
    int outerR = std::min(rad, std::min(r.w, r.h) / 2);
    int innerR = std::max(0, outerR - bw);
    roundI(SDL_Rect{r.x + bw, r.y + bw, std::max(0, r.w - 2 * bw), std::max(0, r.h - 2 * bw)}, innerR, fillC);
    if (border.a == 0) return;
    if (outerR <= 0) {
        fillRect((float)r.x, (float)r.y, (float)r.w, (float)bw, border);
        fillRect((float)r.x, (float)(r.y + r.h - bw), (float)r.w, (float)bw, border);
        fillRect((float)r.x, (float)(r.y + bw), (float)bw, (float)std::max(0, r.h - 2 * bw), border);
        fillRect((float)(r.x + r.w - bw), (float)(r.y + bw), (float)bw, (float)std::max(0, r.h - 2 * bw), border);
        return;
    }
    SDL_Texture* t = ringTex(outerR, bw);
    if (t) {
        SDL_SetTextureColorMod(t, border.r, border.g, border.b);
        SDL_SetTextureAlphaMod(t, border.a);
        const float q = (float)outerR;
        SDL_FRect s0{0, 0, q, q}, s1{q, 0, q, q}, s2{0, q, q, q}, s3{q, q, q, q};
        SDL_FRect d0{(float)r.x, (float)r.y, q, q};
        SDL_FRect d1{(float)(r.x + r.w - outerR), (float)r.y, q, q};
        SDL_FRect d2{(float)r.x, (float)(r.y + r.h - outerR), q, q};
        SDL_FRect d3{(float)(r.x + r.w - outerR), (float)(r.y + r.h - outerR), q, q};
        SDL_RenderTexture(gRen, t, &s0, &d0);
        SDL_RenderTexture(gRen, t, &s1, &d1);
        SDL_RenderTexture(gRen, t, &s2, &d2);
        SDL_RenderTexture(gRen, t, &s3, &d3);
    }
    fillRect((float)(r.x + outerR), (float)r.y, (float)std::max(0, r.w - 2 * outerR), (float)bw, border);
    fillRect((float)(r.x + outerR), (float)(r.y + r.h - bw), (float)std::max(0, r.w - 2 * outerR), (float)bw, border);
    fillRect((float)r.x, (float)(r.y + outerR), (float)bw, (float)std::max(0, r.h - 2 * outerR), border);
    fillRect((float)(r.x + r.w - bw), (float)(r.y + outerR), (float)bw, (float)std::max(0, r.h - 2 * outerR), border);
}
// 4-layer soft shadow.
void shadowI(const SDL_Rect& r, int rad) {
    for (int i = 4; i >= 1; --i) {
        int d = S(2) * i;
        roundI(SDL_Rect{r.x - d, r.y - d + S(6), r.w + 2 * d, r.h + 2 * d}, rad + d, rgb(0, 0, 0, 16));
    }
}

// ---- UI text (Latin UI font; x / y = top-left of the text line) ----
int textW(int slot, const std::string& s) {
    if (s.empty() || !gFace[FACE_LATIN].ok) return 0;
    return shapeUI(slot, FACE_LATIN, uiPx(slot), s).width;
}
int textH(int slot) {
    FontFace& f = gFace[FACE_LATIN];
    if (!f.ok) return uiPx(slot);
    f.setSize(uiPx(slot));
    return f.asc + f.desc;
}
void drawTextTL(int slot, const std::string& s, int x, int y, SDL_Color c) {
    FontFace& f = gFace[FACE_LATIN];
    if (s.empty() || !f.ok || c.a == 0) return;
    const int px = uiPx(slot);
    const Shaped& sh = shapeUI(slot, FACE_LATIN, px, s);
    f.setSize(px);
    const int base = y + f.asc;
    const float a = c.a / 255.f;
    for (const auto& g : sh.g) drawGlyph(FACE_LATIN, px, g, x, base, c, a);
}
void drawTextC(int slot, const std::string& s, const SDL_Rect& box, SDL_Color c) {
    drawTextTL(slot, s, box.x + (box.w - textW(slot, s)) / 2, box.y + (box.h - textH(slot)) / 2, c);
}
// Draw UI text at the largest px <= slot size that fits maxW (used for narrow dashboard cells).
void drawTextTLFit(int slot, const std::string& s, int x, int y, int maxW, SDL_Color c) {
    FontFace& f = gFace[FACE_LATIN];
    if (s.empty() || !f.ok || c.a == 0 || maxW <= 0) return;
    int px = uiPx(slot);
    const Shaped* sh = &shapeUI(slot, FACE_LATIN, px, s);
    while (sh->width > maxW && px > 6) {
        --px;
        sh = &shapeUI(slot, FACE_LATIN, px, s);
    }
    f.setSize(px);
    const int base = y + f.asc;
    const float a = c.a / 255.f;
    for (const auto& g : sh->g) drawGlyph(FACE_LATIN, px, g, x, base, c, a);
}

// =============================================================================
// 7. Word banks and passage generation
// =============================================================================
// 10,000 English words (common-word frequency list, filtered: lowercase letters only,
// no URLs/abbreviations, profanity removed) and 10,000 Hindi words (pure Devanagari).
std::vector<std::string> splitWordBank(const std::string& all) {
    std::vector<std::string> v;
    size_t i = 0, n = all.size();
    while (i < n) {
        while (i < n && all[i] == ' ') ++i;
        size_t j = i;
        while (j < n && all[j] != ' ') ++j;
        if (j > i) v.emplace_back(all.data() + i, j - i);
        i = j;
    }
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

std::mt19937& rng() {
    static std::mt19937 g((uint32_t)(std::random_device{}() ^ (uint32_t)SDL_GetPerformanceCounter()));
    return g;
}

// minutes * 200 words, shuffled; a word is never repeated until the whole bank was used.
std::vector<std::string> makePassage(int lang, int minutes) {
    static std::vector<std::string> en, hi;
    const auto& bank = (lang == 1)
        ? (hi.empty() ? (hi = splitWordBank(HindiWords::hindiWordsString())) : hi)
        : (en.empty() ? (en = splitWordBank(EnglishWords::englishWordsString())) : en);
    const size_t need = (size_t)minutes * 200;
    std::vector<int> order(bank.size());
    std::iota(order.begin(), order.end(), 0);
    std::vector<std::string> out;
    out.reserve(need);
    int last = -1;
    while (out.size() < need) {
        std::shuffle(order.begin(), order.end(), rng());
        if (order.size() > 1 && order.front() == last) std::swap(order.front(), order.back());
        for (int i : order) {
            if (out.size() >= need) break;
            out.push_back(bank[(size_t)i]);
            last = i;
        }
    }
    return out;
}

// =============================================================================
// 8. Typing engine state
// =============================================================================
struct Token {
    std::string text;
    int  cpStart = 0, cpEnd = 0;   // [cpStart, cpEnd) in gTarget
    bool space = false;
    int  line = 0, x = 0, w = 0;
    const Shaped* sh = nullptr;
};

enum Screen { S_SETUP, S_TYPING };
enum Phase  { P_READY, P_RUN, P_DONE };

Screen gScreen = S_SETUP;
Phase  gPhase  = P_READY;

int   gLang = 0;            // 0 English, 1 Hindi
int   gMinutes = 1;         // 1..15
int   gFontLogical = 30;    // 22..46
int   gTestFace = FACE_LATIN;

std::u32string        gTarget, gTyped;
std::vector<uint8_t>  gSt;                 // per typed cp: 1 correct, 2 wrong, 3 skipped
std::vector<Token>    gTokens;
std::vector<int>      gTokenOf;            // code point index -> token index
int gCorrect = 0, gWrong = 0, gSkipped = 0;   // visual state mirrors only
TypingBackend::Attempt gAtt;

double gTotalSec = 60;
bool gQuitApp = false;

// layout cache
bool gLayoutDirty = true;
int  gLayPx = 0, gLayW = 0, gAsc = 0, gDesc = 0, gTotalLines = 0;
float gScroll = 0;

// animated values
float gLiveRaw = 0, gLiveNet = 0, gLiveAcc = 100, gKnobT = 0;

void buildTokens(const std::vector<std::string>& words) {
    evictOldShaped(gShapeCache, 8192, UINT64_MAX);
    gTokens.clear(); gTarget.clear(); gTokenOf.clear();
    gTokens.reserve(words.size() * 2);
    for (size_t i = 0; i < words.size(); ++i) {
        if (i) {
            Token sp;
            sp.space = true; sp.text = " ";
            sp.cpStart = (int)gTarget.size();
            gTarget.push_back(U' ');
            sp.cpEnd = (int)gTarget.size();
            gTokenOf.push_back((int)gTokens.size());
            gTokens.push_back(std::move(sp));
        }
        Token t;
        t.text = words[i];
        std::u32string u = toU32(words[i]);
        t.cpStart = (int)gTarget.size();
        gTarget += u;
        t.cpEnd = (int)gTarget.size();
        for (size_t k = 0; k < u.size(); ++k) gTokenOf.push_back((int)gTokens.size());
        gTokens.push_back(std::move(t));
    }
}

// Wrap strictly by whole shaped-word width.
void relayout(int px, int maxW) {
    gRelayoutFloorTick = gShapeTick + 1;
    int x = 0, line = 0;
    for (auto& t : gTokens) {
        t.sh = &shapeWord(gTestFace, px, t.text);
        t.w = t.sh->width;
        if (!t.space && x > 0 && x + t.w > maxW) { ++line; x = 0; }
        t.line = line; t.x = x; x += t.w;
    }
    gRelayoutFloorTick = UINT64_MAX;
    gTotalLines = line + 1;
    FontFace& f = gFace[gTestFace];
    f.setSize(px);
    gAsc = f.asc; gDesc = f.desc;
    gLayPx = px; gLayW = maxW;
}

// O(1) counters
bool pushTyped(char32_t ch) {
    size_t pos = gTyped.size();
    if (pos >= gTarget.size()) return false;
    uint8_t st;
    if (ch == U'_')            { st = 3; ++gSkipped; ++gWrong; }
    else if (ch == gTarget[pos]) { st = 1; ++gCorrect; }
    else                       { st = 2; ++gWrong; }
    gTyped.push_back(ch);
    gSt.push_back(st);
    return true;
}
char32_t popTyped() {
    if (gTyped.empty()) return 0;
    char32_t ch = gTyped.back();
    uint8_t st = gSt.back();
    if (st == 1) --gCorrect;
    else if (st == 2) --gWrong;
    else if (st == 3) { --gWrong; --gSkipped; }
    gTyped.pop_back(); gSt.pop_back();
    return ch;
}

struct Stats { float raw, net, acc; };
Stats calcStats(double now) {
    if (!gAtt.started()) return Stats{0.f, 0.f, 100.f};
    return Stats{(float)gAtt.rawWpm(now), (float)gAtt.netWpm(now), gAtt.accuracyExact()};
}
double curElapsed() {
    return gAtt.elapsedSec(nowSec());
}

// Soft keyboards (Gboard etc.) normally "compose" the current word and rewrite it on space /
// backspace (autocorrect, predictions). That injects extra characters and extra backspaces, so the
// typed position drifts away from the highlighted word. Ask for plain input: no suggestions,
// no autocorrect, no auto-capitalisation. On Android the "visible password" input type is the
// most reliable way to make the IME commit every key immediately instead of composing.
void startTextInput() {
    if (!gWin) return;
    SDL_PropertiesID p = SDL_CreateProperties();
    if (!p) { SDL_StartTextInput(gWin); return; }
    const bool android = SDL_strcmp(SDL_GetPlatform(), "Android") == 0;
    SDL_SetNumberProperty(p, SDL_PROP_TEXTINPUT_TYPE_NUMBER,
                          android ? SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_VISIBLE : SDL_TEXTINPUT_TYPE_TEXT);
    SDL_SetNumberProperty(p, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER, SDL_CAPITALIZE_NONE);
    SDL_SetBooleanProperty(p, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, false);
    SDL_SetBooleanProperty(p, SDL_PROP_TEXTINPUT_MULTILINE_BOOLEAN, false);
    SDL_StartTextInputWithProperties(gWin, p);
    SDL_DestroyProperties(p);
}

void finishTest(bool timeout) {
    if (gPhase != P_RUN) return;
    double now = nowSec();
    gAtt.finish(now, timeout);
    gPhase = P_DONE;
    if (gWin) SDL_StopTextInput(gWin);
    TypingBackend::SessionResult sr = TypingBackend::commitSessionResult(gAtt, now, timeout);
    ReviewPage::Embed::open(gWin, gRen, gOutW, gOutH, sr, true);
    gQuitApp = true;
}

void startTest() {
    if (gLang == 1 && !gFace[FACE_DEVA].ok) gLang = 0;
    gTestFace = (gLang == 1) ? FACE_DEVA : FACE_LATIN;
    std::vector<std::string> passageWords = makePassage(gLang, gMinutes);
    buildTokens(passageWords);

    TypingBackend::AttemptConfig bcfg;
    bcfg.kind = TypingBackend::EngineKind::InstantSprint;
    bcfg.language = (gLang == 1) ? "hi" : "en";
    bcfg.difficulty = "standard";
    bcfg.topic = "Instant Sprint";
    bcfg.durationMin = gMinutes;
    bcfg.useBackspace = true;
    bcfg.backspaceWordLock = false;
    bcfg.loopWords = false;
    bcfg.charStreamSkipMode = true;
    bcfg.finishOnExactLastWord = true;
    std::string fullPara;
    for (size_t i = 0; i < passageWords.size(); ++i) {
        if (i) fullPara.push_back(' ');
        fullPara += passageWords[i];
    }
    bcfg.paragraphText = std::move(fullPara);
    gAtt.init(bcfg, passageWords);

    gTyped.clear(); gSt.clear(); gSt.reserve(gTarget.size());
    gCorrect = gWrong = gSkipped = 0;
    gTotalSec = gMinutes * 60.0;
    gPhase = P_READY; gScreen = S_TYPING;
    gScroll = 0; gLayoutDirty = true;
    gLiveRaw = gLiveNet = 0; gLiveAcc = 100;
    startTextInput();
}

void quitToSetup() {
    if (gWin) SDL_StopTextInput(gWin);
    gScreen = S_SETUP;
    gPhase = P_READY;
}

void ensureStarted() {
    if (gPhase == P_READY) { gPhase = P_RUN; }
}
void checkCompleted() {
    if (gTyped.size() >= gTarget.size() || gAtt.finished()) finishTest(false);
}

void typeChar(char32_t ch) {
    if (gPhase == P_DONE || gTyped.size() >= gTarget.size()) return;
    ensureStarted();
    double now = nowSec();
    size_t pos = gTyped.size();
    if (pos < gTarget.size() && gTarget[pos] == U' ') {
        gAtt.spaceSkipWord(now);
    } else {
        std::string chU8 = HindiKeymap::utf8Encode((uint32_t)ch);
        gAtt.typeToken(chU8, now);
    }
    pushTyped(ch);
    checkCompleted();
}

void typeSpace() {
    if (gPhase == P_DONE) return;
    size_t pos = gTyped.size();
    if (pos >= gTarget.size()) return;
    ensureStarted();
    double now = nowSec();
    gAtt.spaceSkipWord(now);
    if (gTarget[pos] == U' ') { pushTyped(U' '); checkCompleted(); return; }
    const Token& tk = gTokens[(size_t)gTokenOf[pos]];
    for (int i = (int)pos; i < tk.cpEnd; ++i) pushTyped(U'_');   // skipped characters
    pushTyped(U' ');                                  // the separator after the word
    checkCompleted();
}

void doBackspace() {
    if (gPhase == P_DONE || gTyped.empty()) return;
    gAtt.backspace(nowSec());
    char32_t removed = popTyped();
    if (removed == U' ' || removed == U'_')           // drop trailing skipped chars together with the space
        while (!gTyped.empty() && gTyped.back() == U'_') popTyped();
}

void onText(const char* utf8) {
    if (gScreen != S_TYPING || gPhase == P_DONE || !utf8) return;
    for (char32_t ch : toU32(utf8)) {
        if (ch == U' ') {
            typeSpace();
        } else if (gLang == 1 && ch >= 32 && ch < 127) {
            if (ch == U'z' || ch == U'Z') continue;  // intentionally unmapped in universal Hindi INSCRIPT keymap
            std::string raw(1, (char)ch);
            std::string mapped = HindiKeymap::mapChar(raw, true);
            for (char32_t mch : toU32(mapped)) {
                if (mch >= 32 && mch != 127) typeChar(mch);
            }
        } else if (ch >= 32 && ch != 127) {
            typeChar(ch);
        }
    }
}

// =============================================================================
// 9. Buttons, pointer handling (mouse + touch, High-DPI aware)
// =============================================================================
enum BtnId { B_EN, B_HI, B_START, B_MINUS, B_PLUS, B_RESTART, B_QUIT, B_SUBMIT, B_COUNT };
struct Btn { Rect r; Rect hit; float hov = 0, prs = 0; bool vis = false, disabled = false; };
Btn gBtn[B_COUNT];

float gPx = -1e6f, gPy = -1e6f;
bool  gPresent = false;            // pointer is hovering (mouse) / touching (finger)
int   gPressed = -1;
bool  gDragSlider = false;
Rect  gSliderTrack, gSliderHit, gArena;
bool  gFingerActive = false;
SDL_FingerID gFingerId = 0;

// Registers a button for this frame (visual rect + >=44px touch hit area + hover / press animation).
void setBtn(int id, const SDL_Rect& rc, bool disabled = false, int minHitW = 42, int minHitH = 44) {
    Btn& b = gBtn[id];
    b.r = Rect{(float)rc.x, (float)rc.y, (float)rc.w, (float)rc.h};
    float hw = std::max(b.r.w, (float)minHitW);
    float hh = std::max(b.r.h, (float)minHitH);
    b.hit = Rect{b.r.x - (hw - b.r.w) * 0.5f, b.r.y - (hh - b.r.h) * 0.5f, hw, hh};
    b.vis = true; b.disabled = disabled;
    bool blocked = (gScreen == S_TYPING && gPhase == P_DONE);   // result modal is open
    bool hov = gPresent && !disabled && !blocked && inRect(b.hit, gPx, gPy);
    bool prs = gPressed == id && !disabled && inRect(b.hit, gPx, gPy);
    b.hov = approach(b.hov, hov ? 1.f : 0.f, 16.f, gDt);
    b.prs = approach(b.prs, prs ? 1.f : 0.f, 28.f, gDt);
}

SDL_Color mixKeep(SDL_Color a, SDL_Color b, float t) {   // mix rgb, keep a's alpha
    SDL_Color c = mixC(a, b, t);
    c.a = a.a;
    return c;
}

void drawButton(int id, const std::string& label, SDL_Color bg, SDL_Color fg) {
    const Btn& b = gBtn[id];
    const float dim = b.disabled ? 0.4f : 1.f;
    SDL_Color base = mixKeep(bg, C_WHITE, b.hov * 0.10f);
    base = mixKeep(base, C_BLACK, b.prs * 0.25f);
    SDL_Color edge = mixKeep(rgb(85, 91, 101), U_ACCENT, b.hov * 0.6f);
    int inset = (int)std::lround(b.prs * 2.f);
    SDL_Rect r{(int)b.r.x + inset, (int)b.r.y + inset, (int)b.r.w - inset * 2, (int)b.r.h - inset * 2};
    panelI(r, S(10), scaleA(base, dim), scaleA(edge, dim), std::max(1, S(1)));
    drawTextC(F_BUTTON, label, r, scaleA(fg, dim));
}

void setSliderFromX(float x) {
    float t = std::clamp((x - gSliderTrack.x) / std::max(1.f, gSliderTrack.w), 0.f, 1.f);
    gMinutes = 1 + (int)std::lround(t * 14.f);
}

// ---- Line-wise font scaling -------------------------------------------------------------
// Arena font px / line height for a logical font size (22..46) at the current UI scale.
int arenaPx(int logicalSize) { return std::max(10, (int)std::lround(logicalSize * gS)); }

int activeFace() {
    if (gScreen == S_TYPING) return gTestFace;
    return (gLang == 1 && gFace[FACE_DEVA].ok) ? FACE_DEVA : FACE_LATIN;
}

// Line height = ascent + descent of the arena font + 10 (same rule as the fluency UI).
std::unordered_map<int, int> gLineHCache;
int arenaLineH(int px) {
    const int face = activeFace();
    const int key = (face * 1000 + S(10)) * 100000 + px;
    auto it = gLineHCache.find(key);
    if (it != gLineHCache.end()) return it->second;
    FontFace& f = gFace[face];
    f.setSize(px);
    int lh = f.asc + f.desc + S(10);
    if (gLineHCache.size() >= 64) gLineHCache.clear();
    gLineHCache[key] = lh;
    return lh;
}
float gViewAvailH = 0;   // height available for text lines inside the arena (set every frame)

int linesFor(int logicalSize) {
    int lh = arenaLineH(arenaPx(logicalSize));
    return lh > 0 ? (int)std::floor(gViewAvailH / (float)lh) : 0;
}

// dir > 0 ("+"): largest font where exactly one line LESS fits.
// dir < 0 ("-"): largest font where one MORE line fits. Returns the current size if impossible.
int nextFontSize(int dir) {
    const int minSize = 22, maxSize = 46;
    if (gViewAvailH <= 0) return gFontLogical;
    int target = linesFor(gFontLogical) + (dir > 0 ? -1 : 1);
    if (target < 1) return gFontLogical;
    for (int sz = maxSize; sz >= minSize; --sz) {
        if (linesFor(sz) >= target) {
            if ((dir > 0 && sz > gFontLogical) || (dir < 0 && sz < gFontLogical)) return sz;
            return gFontLogical;
        }
    }
    return gFontLogical;
}
void stepFont(int dir) {
    int n = nextFontSize(dir);
    if (n != gFontLogical) { gFontLogical = n; gLayoutDirty = true; }
}

void saveSprintPrefs() {
    AppPrefs::update([&](AppPrefs::State& s) {
        s.sprintLang = (gLang == 1) ? 1 : 0;
        s.sprintMinutes = std::clamp(gMinutes, 1, 15);
    });
}

void activate(int id) {
    switch (id) {
        case B_EN:     gLang = 0; saveSprintPrefs(); break;
        case B_HI:     if (gFace[FACE_DEVA].ok) { gLang = 1; saveSprintPrefs(); } break;
        case B_START:  saveSprintPrefs(); startTest(); break;
        case B_MINUS:  stepFont(-1); break;
        case B_PLUS:   stepFont(+1); break;
        case B_RESTART: startTest(); break;
        case B_QUIT:   gQuitApp = true; break;
        case B_SUBMIT: if (gScreen == S_TYPING && gPhase == P_RUN) finishTest(false); break;
        default: break;
    }
}

void ptrDown(float x, float y) {
    gPx = x; gPy = y; gPresent = true;
    for (int i = 0; i < B_COUNT; ++i)
        if (gBtn[i].vis && !gBtn[i].disabled && inRect(gBtn[i].hit, x, y)) { gPressed = i; return; }
    if (gScreen == S_SETUP && inRect(gSliderHit, x, y)) { gDragSlider = true; setSliderFromX(x); return; }
    // The on-screen keyboard is blocked during active typing sessions; keep
    // SDL text input active for physical keyboards without re-showing the IME.
}
void ptrMove(float x, float y) {
    gPx = x; gPy = y; gPresent = true;
    if (gDragSlider) setSliderFromX(x);
}
void ptrUp(float x, float y, bool touch) {
    gPx = x; gPy = y;
    if (gPressed >= 0) {
        int id = gPressed;
        gPressed = -1;
        if (gBtn[id].vis && !gBtn[id].disabled && inRect(gBtn[id].hit, x, y)) activate(id);
    }
    if (gDragSlider) {
        gDragSlider = false;
        saveSprintPrefs();
    }
    if (touch) { gPresent = false; gPx = gPy = -1e6f; }
}

// =============================================================================
// 10. UI (fluency layout): header, arena (setup or text), legend, dashboard, result modal
// =============================================================================
std::string formatTime(int total) {
    if (total < 0) total = 0;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02d:%02d", total / 60, total % 60);
    return buf;
}

SDL_Color accuracyColor(int acc) {
    return acc >= 95 ? U_GREEN : acc >= 85 ? U_ACCENT : U_RED;
}

// Setup block shown INSIDE the arena (language, time slider, start).
void drawSetupBlock(int arenaX, int arenaY, int arenaW, int textAreaH) {
    const float s = gS;
    const int blockW = std::min(S(520), std::max(S(240), arenaW - S(40)));
    const int blockH = S(250);
    const int bx = arenaX + (arenaW - blockW) / 2;
    const int by = arenaY + std::max(S(10), (textAreaH - blockH) / 2);
    const SDL_Color labelCol = rgb(186, 198, 218);

    // ----- language -----
    drawTextTL(F_LABEL, "LANGUAGE", bx, by, labelCol);
    const bool hindiOk = gFace[FACE_DEVA].ok;
    const int langW = (blockW - S(12)) / 2;
    const int langBtnH = std::max(34, S(40));
    setBtn(B_EN, SDL_Rect{bx, by + S(22), langW, langBtnH});
    setBtn(B_HI, SDL_Rect{bx + langW + S(12), by + S(22), langW, langBtnH}, !hindiOk);
    for (int i = 0; i < 2; ++i) {
        const bool selected = (gLang == i);
        drawButton(i == 0 ? B_EN : B_HI, i == 0 ? "ENGLISH" : "HINDI",
                   selected ? U_ACCENT : rgb(34, 44, 66),
                   selected ? rgb(15, 20, 30) : rgb(245, 248, 255));
    }
    if (!hindiOk)
        drawTextTL(F_LABEL, "Hindi font missing",
                   bx + langW + S(12), by + S(22) + langBtnH + S(4), U_PINK);

    // ----- time (slider: unchanged typing-test slider) -----
    const std::string minutesText = std::to_string(gMinutes) + (gMinutes == 1 ? " MINUTE" : " MINUTES");
    const int minTextW = textW(F_VALUE, minutesText);
    const int timeLblW = textW(F_LABEL, "TIME");
    drawTextTL(F_LABEL, "TIME", bx, by + S(96), labelCol);
    drawTextTL(F_VALUE, minutesText, std::max(bx + timeLblW + S(10), bx + blockW - minTextW), by + S(84), U_ACCENT);

    const float sx = (float)(bx + S(14)), sw = (float)(blockW - S(28));
    const float ty = (float)(by + S(134)), th = 8 * s;
    gSliderTrack = Rect{sx, ty - th / 2, sw, th};
    gSliderHit   = Rect{(float)bx, ty - 26 * s, (float)blockW, 52 * s};
    gKnobT = approach(gKnobT, (gMinutes - 1) / 14.f, 16.f, gDt);
    const float kx = sx + gKnobT * sw;
    fillRound(sx, ty - th / 2, sw, th, th / 2, C_BORDER);
    fillRound(sx, ty - th / 2, kx - sx, th, th / 2, C_YELLOW);
    for (int i = 0; i < 15; ++i) {
        float x = sx + sw * i / 14.f;
        bool major = (i == 0 || i == 4 || i == 9 || i == 14);
        fillRect(x - 1, ty + th + 8 * s, 2, (major ? 9 : 5) * s, i <= gMinutes - 1 ? C_YELLOW : C_DIM, 0.8f);
        if (major) {
            std::string t = std::to_string(i + 1);
            drawTextTL(F_LABEL, t, (int)std::lround(x) - textW(F_LABEL, t) / 2, (int)std::lround(ty + th + 24 * s), C_DIM);
        }
    }
    float kr = 14 * s * (gDragSlider ? 1.15f : 1.f);
    softShadow(kx - kr, ty - kr, 2 * kr, 2 * kr, kr, 0.8f);
    fillRound(kx - kr, ty - kr, 2 * kr, 2 * kr, kr, C_WHITE);
    fillRound(kx - kr + 4 * s, ty - kr + 4 * s, 2 * kr - 8 * s, 2 * kr - 8 * s, kr, C_YELLOW);

    // ----- start -----
    setBtn(B_START, SDL_Rect{bx + (blockW - S(220)) / 2, by + S(196), S(220), std::max(38, S(46))});
    drawButton(B_START, "START", rgb(48, 112, 76), rgb(255, 255, 255));
}

void drawUI() {
    const int W = gOutW, H = gOutH;
    const bool setup = (gScreen == S_SETUP);
    const float now = gTime;
    const bool finished = !setup && gPhase == P_DONE;
    const bool running = !setup && gPhase == P_RUN;

    // ===================== layout =====================
    const int margin = std::max(S(20), W / 45);
    const int gap = S(16);                                   // space between header / card / stats bar / screen edge
    const int headerH = S(70), dashH = S(92);
    const int arenaW = std::min(S(1320), W - margin * 2);
    int arenaH = std::min(S(600), H - headerH - dashH - gap * 3);   // text card uses all the free height
    arenaH = std::max(S(280), arenaH);
    const int arenaX = (W - arenaW) / 2, arenaY = headerH + gap;
    const int footerH = S(36);
    const int textAreaH = arenaH - footerH;
    gArena = Rect{(float)arenaX, (float)arenaY, (float)arenaW, (float)arenaH};

    const int px = arenaPx(gFontLogical);
    const int lineH = arenaLineH(px);
    const int padTop = S(20), padBottom = S(12);
    gViewAvailH = (float)std::max(0, textAreaH - padTop - padBottom);
    const int vis = std::max(1, (int)gViewAvailH / std::max(1, lineH));      // whole lines only
    const SDL_Rect viewport{arenaX + 3, arenaY + padTop, arenaW - 6, vis * lineH};
    const int lx = arenaX + S(32), lw = arenaW - S(64);

    // ===================== layout cache + scrolling (typing only) =====================
    if (!setup && !gTokens.empty()) {
        bool snap = false;
        if (gLayoutDirty || px != gLayPx || lw != gLayW) {
            relayout(px, lw);
            gLayoutDirty = false;
            snap = true;
        }
        const int pos = (int)gTyped.size();
        int activeTok = pos < (int)gTarget.size() ? gTokenOf[(size_t)pos] : (int)gTokens.size() - 1;
        int activeLine = gTokens[(size_t)activeTok].line;
        // The typing line may reach the second-last visible line, never the last one.
        int targetLine = vis >= 2 ? std::max(0, activeLine - (vis - 2)) : activeLine;
        float scrollTarget = (float)(targetLine * lineH);
        if (snap) gScroll = scrollTarget;
        else if (gScroll < scrollTarget) gScroll = scrollTarget;     // never sink below the second-last row
        else gScroll = approach(gScroll, scrollTarget, 12.f, gDt);   // smooth only when scrolling back up
    }

    // ===================== smooth stats =====================
    const double el = curElapsed();
    Stats st = calcStats(nowSec());
    if (setup || gPhase == P_READY) st = Stats{0, 0, 100};
    gLiveRaw = approach(gLiveRaw, st.raw, 9.f, gDt);
    gLiveNet = approach(gLiveNet, st.net, 9.f, gDt);
    gLiveAcc = approach(gLiveAcc, st.acc, 9.f, gDt);

    // ===================== background =====================
    fillGradientV(0, 0, (float)W, (float)H, rgb(9, 13, 24), rgb(4, 6, 12));

    // ===================== header =====================
    fillGradientV(0, 0, (float)W, (float)headerH, rgb(18, 24, 42), rgb(11, 15, 28));
    fillI(SDL_Rect{0, headerH - 1, W, 1}, rgb(56, 72, 108));
    roundI(SDL_Rect{margin, S(20), S(6), S(28)}, S(3), U_ACCENT);
    drawTextTL(F_TITLE, "TYPING TEST", margin + S(18), S(20), rgb(246, 247, 249));

    const SDL_Rect statusRect{W - margin - S(135), S(17), S(135), S(36)};
    roundI(statusRect, S(18), finished ? rgb(42, 112, 76) : running ? rgb(45, 82, 115) : rgb(58, 63, 72));
    const char* status = finished ? "COMPLETED" : running ? "TYPING" : "READY";
    const float pulseDot = running ? 0.5f + 0.5f * std::sin(now * 6.f) : 1.f;
    SDL_Color dotColor = finished ? U_GREEN
                       : running  ? mixKeep(rgb(70, 130, 190), rgb(120, 190, 255), pulseDot)
                                  : rgb(150, 156, 166);
    roundI(SDL_Rect{statusRect.x + S(16), statusRect.y + S(14), S(8), S(8)}, S(4), dotColor);
    drawTextC(F_BUTTON, status,
              SDL_Rect{statusRect.x + S(22), statusRect.y, statusRect.w - S(22), statusRect.h},
              rgb(248, 249, 250));

    // ===================== arena =====================
    const SDL_Rect arena{arenaX, arenaY, arenaW, arenaH};
    shadowI(arena, S(14));
    panelI(arena, S(14), rgb(14, 19, 32), rgb(64, 84, 122), std::max(1, S(2)));

    if (setup) {
        drawSetupBlock(arenaX, arenaY, arenaW, textAreaH);
    } else if (!gTokens.empty()) {
        SDL_Rect clip = viewport;
        SDL_SetRenderClipRect(gRen, &clip);

        const int typedN = (int)gTyped.size();
        const int ascent = gAsc, charH = gAsc + gDesc;

        // Word being typed (a word counts together with the space after it).
        int wordFirst = 0, wordEnd = 0;
        {
            int cur = std::min(typedN, (int)gTarget.size() - 1);
            int ti = gTokenOf[(size_t)cur];
            if (gTokens[(size_t)ti].space && ti > 0) --ti;
            if (!gTokens[(size_t)ti].space) {
                wordFirst = gTokens[(size_t)ti].cpStart;
                wordEnd = gTokens[(size_t)ti].cpEnd;
            }
        }

        // typed state of one code point: 0 untyped, 2 correct, 3 wrong, 4 skipped
        auto typedState = [&](int k) {
            uint8_t v = gSt[(size_t)k];
            return v == 1 ? 2 : v == 2 ? 3 : 4;
        };

        struct GInfo { SDL_Color col; };
        struct Box { int x0, y0, x1, y1; SDL_Color c; };
        static std::vector<GInfo> gi;
        static std::vector<Box> boxes, merged;

        const int scrollPx = (int)std::lround(gScroll);
        const int firstLine = (int)std::floor(gScroll / (float)lineH);
        const int lastLine = firstLine + vis + 1;
        auto it = std::lower_bound(gTokens.begin(), gTokens.end(), firstLine,
                                   [](const Token& t, int L) { return t.line < L; });
        for (; it != gTokens.end() && it->line <= lastLine; ++it) {
            const Token& tk = *it;
            if (tk.space || !tk.sh) continue;
            const int y = viewport.y + S(5) + tk.line * lineH - scrollPx;     // top of the line cell
            const int baseline = y + ascent;
            const int tx = lx + tk.x;

            // Very light blue background behind the word being typed.
            if (wordEnd > wordFirst && tk.cpStart == wordFirst)
                roundI(SDL_Rect{tx - S(4), y - S(3), tk.w + S(8), charH + S(6)}, S(6), rgb(92, 154, 255, 22));

            // Pass 1: colour per glyph + tinted ink boxes for skipped letters (wrong letters: red text only).
            gi.clear();
            boxes.clear();
            for (const auto& g : tk.sh->g) {
                const int ia = tk.cpStart + g.cpA, ib = tk.cpStart + g.cpB;
                int state = 0;                                  // worst state of the letters of this glyph
                for (int k = ia; k <= ib && k < typedN; ++k) state = std::max(state, typedState(k));
                const bool isCurrent = !finished && typedN >= ia && typedN <= ib;

                SDL_Color color = rgb(104, 111, 121);
                if (state == 4 || state == 3) {
                    color = state == 4 ? U_PINK : U_RED;
                    if (state == 4 && g.w > 0) {                  // wrong = red text only, no background
                        const int gx = tx + ((g.x + 32) >> 6) + g.left;
                        const int gy = baseline - ((g.y + 32) >> 6) - g.top;
                        boxes.push_back(Box{gx - 1, gy - 1, gx + g.w + 1, gy + g.h + 1, rgb(241, 126, 177, 26)});
                    }
                } else if (state == 2) {
                    color = U_GREEN;
                } else if (ia >= typedN && ia >= wordFirst && ia < wordEnd) {
                    color = rgb(221, 224, 228);
                }
                if (isCurrent && (state == 0 || state == 2)) color = U_ACCENT;
                gi.push_back(GInfo{color});
            }

            // Boxes: sorted, same-colour neighbours merged, others clamped -> no double-dark overlap.
            std::sort(boxes.begin(), boxes.end(), [](const Box& l, const Box& r) { return l.x0 < r.x0; });
            merged.clear();
            for (Box bx : boxes) {
                if (!merged.empty()) {
                    Box& m = merged.back();
                    if (bx.x0 <= m.x1) {
                        bool same = m.c.r == bx.c.r && m.c.g == bx.c.g && m.c.b == bx.c.b && m.c.a == bx.c.a;
                        if (same) {
                            m.x1 = std::max(m.x1, bx.x1);
                            m.y0 = std::min(m.y0, bx.y0);
                            m.y1 = std::max(m.y1, bx.y1);
                            continue;
                        }
                        bx.x0 = m.x1;
                    }
                }
                if (bx.x1 > bx.x0) merged.push_back(bx);
            }
            for (const auto& m : merged)
                roundI(SDL_Rect{m.x0, m.y0, m.x1 - m.x0, m.y1 - m.y0}, S(4), m.c);

            // Pass 2: glyphs on top of the boxes.
            for (size_t k = 0; k < gi.size(); ++k)
                drawGlyph(gTestFace, px, tk.sh->g[k], tx, baseline, gi[k].col, 1.f);
        }
        SDL_SetRenderClipRect(gRen, nullptr);
    }

    // ===================== arena footer (legend + hint) =====================
    {
        const int footerY = arenaY + textAreaH;
        fillI(SDL_Rect{arenaX + S(16), footerY, arenaW - S(32), 1}, rgb(50, 55, 63));
        const int fh = textH(F_SMALL);
        const int textY = footerY + (footerH - fh) / 2;
        const int dotY = footerY + (footerH - S(10)) / 2;

        const bool typedEmpty = gTyped.empty();
        std::string hint = setup ? "ENTER = START     ESC = QUIT"
                         : typedEmpty ? "START TYPING"
                         : "ENTER = SUBMIT     ESC = BACK";
        int hintW = textW(F_SMALL, hint);
        int itemGap = S(26);

        struct LegendItem { const char* label; SDL_Color color; };
        const LegendItem items[] = {{"CORRECT", U_GREEN}, {"WRONG", U_RED}, {"SKIPPED", U_PINK}};
        int legendNeed = 0;
        for (int idx = 0; idx < 3; ++idx)
            legendNeed += S(16) + textW(F_SMALL, items[idx].label) + (idx < 2 ? itemGap : 0);

        if (legendNeed + S(18) + hintW > arenaW - S(48)) {
            itemGap = S(12);
            hint = setup ? "ENTER START · ESC QUIT"
                 : typedEmpty ? "TYPE TO START"
                 : "ENTER SUBMIT · ESC BACK";
            hintW = textW(F_SMALL, hint);
        }

        int legendX = arenaX + S(24);
        const int maxLegendX = arenaX + arenaW - S(24) - hintW - S(12);
        for (const LegendItem& item : items) {
            const int iw = S(16) + textW(F_SMALL, item.label);
            if (legendX + iw > maxLegendX) break;
            roundI(SDL_Rect{legendX, dotY, S(10), S(10)}, S(3), item.color);
            drawTextTL(F_SMALL, item.label, legendX + S(16), textY, rgb(186, 198, 218));
            legendX += iw + itemGap;
        }

        const float hintPulse = (!setup && typedEmpty) ? 0.65f + 0.35f * std::sin(now * 3.f) : 1.f;
        drawTextTL(F_SMALL, hint, arenaX + arenaW - S(24) - hintW, textY,
                   scaleA(rgb(186, 198, 218), hintPulse));
    }

    // ===================== dashboard =====================
    {
        const int dashY = H - dashH - gap;                   // stats bar sits at the bottom of the screen
        const SDL_Rect dash{arenaX, dashY, arenaW, dashH};
        shadowI(dash, S(14));
        panelI(dash, S(14), rgb(13, 18, 31), rgb(62, 82, 120), std::max(1, S(1)));

        const int gapB = std::max(4, S(6));
        const int padX = S(16);
        const int groupGap = std::max(S(8), gapB + 2);
        int fontBW = std::max(38, S(44));
        int restartBW = std::max(S(56), textW(F_BUTTON, "RESTART") + S(22));
        int quitBW = std::max(S(68), textW(F_BUTTON, "QUIT") + S(22));
        int subBW  = std::max(S(76), textW(F_BUTTON, "SUBMIT") + S(22));

        // Compact fallbacks: shrink button paddings before letting groups collide on narrow phones.
        const int fontMin = std::max(28, S(34));
        const int restartMin = std::max(S(40), textW(F_BUTTON, "RESTART") + S(10));
        const int quitMin = std::max(S(42), textW(F_BUTTON, "QUIT") + S(10));
        const int subMin = std::max(S(46), textW(F_BUTTON, "SUBMIT") + S(10));
        const int minStatTotal = 4 * S(40);
        auto fontPairWOf = [&](int fw) { return fw * 2 + gapB; };
        auto rightWOf = [&](int rw, int qw, int sw) { return rw + qw + sw + gapB * 2; };
        {
            const int avail = dash.w - padX * 2 - S(18) - minStatTotal - groupGap * 2;
            const int need = fontPairWOf(fontBW) + rightWOf(restartBW, quitBW, subBW);
            if (need > avail && need > 0) {
                float k = (float)std::max(1, avail) / (float)need;
                fontBW = std::max(fontMin, (int)std::lround(fontBW * k));
                restartBW = std::max(restartMin, (int)std::lround(restartBW * k));
                quitBW = std::max(quitMin, (int)std::lround(quitBW * k));
                subBW = std::max(subMin, (int)std::lround(subBW * k));
            }
        }
        const int fontPairW = fontPairWOf(fontBW);
        const int rightW = rightWOf(restartBW, quitBW, subBW);
        const int statX0 = dash.x + S(18);

        const int fontX = dash.x + (dash.w - fontPairW) / 2;
        const int rightX = dash.x + dash.w - padX - rightW;
        const int statWidth = std::max(1, std::min(S(150), (fontX - groupGap - statX0) / 4));

        int statX = statX0;
        const int statMaxW = std::max(1, statWidth - S(12));
        auto stat = [&](const char* label, const std::string& value, SDL_Color valueColor, bool divider) {
            drawTextTLFit(F_LABEL, label, statX, dash.y + S(14), statMaxW, rgb(186, 198, 218));
            drawTextTLFit(F_VALUE, value, statX, dash.y + S(37), statMaxW, valueColor);
            statX += statWidth;
            if (divider) fillI(SDL_Rect{statX - S(10), dash.y + S(20), 1, dash.h - S(40)}, rgb(56, 72, 108));
        };

        const int accInt = (int)std::lround(gLiveAcc);
        const double left = setup ? gMinutes * 60.0 : std::max(0.0, gTotalSec - el);
        stat("RAW WPM", std::to_string((int)std::lround(gLiveRaw)), rgb(245, 247, 249), true);
        stat("NET WPM", std::to_string((int)std::lround(gLiveNet)), U_ACCENT, true);
        stat("ACCURACY", std::to_string(accInt) + "%", accuracyColor(accInt), true);
        stat("TIME LEFT", formatTime((int)std::ceil(left - 1e-6)), rgb(245, 247, 249), false);

        static int s_cFs = -1, s_cFace = -1;
        static float s_cAvail = -1.f, s_cScale = -1.f;
        static bool s_canMinus = true, s_canPlus = true;
        const int curFace = activeFace();
        if (s_cFs != gFontLogical || s_cFace != curFace ||
            std::fabs(s_cAvail - gViewAvailH) > 0.5f || std::fabs(s_cScale - gS) > 0.001f) {
            s_cFs = gFontLogical; s_cFace = curFace; s_cAvail = gViewAvailH; s_cScale = gS;
            s_canMinus = (nextFontSize(-1) != gFontLogical);
            s_canPlus  = (nextFontSize(+1) != gFontLogical);
        }

        const int btnH = std::max(34, std::min(dashH - S(16), S(42)));
        const int buttonY = dash.y + (dashH - btnH) / 2;
        setBtn(B_MINUS,  SDL_Rect{fontX, buttonY, fontBW, btnH}, !s_canMinus, std::max(36, fontBW), 44);
        setBtn(B_PLUS,   SDL_Rect{fontX + fontBW + gapB, buttonY, fontBW, btnH}, !s_canPlus, std::max(36, fontBW), 44);
        const int rX = rightX;
        const int qX = rX + restartBW + gapB;
        const int sX = qX + quitBW + gapB;
        setBtn(B_RESTART, SDL_Rect{rX, buttonY, restartBW, btnH}, false, restartBW, 44);
        setBtn(B_QUIT,    SDL_Rect{qX, buttonY, quitBW, btnH}, false, quitBW, 44);
        setBtn(B_SUBMIT,  SDL_Rect{sX, buttonY, subBW, btnH}, setup || gPhase != P_RUN, subBW, 44);

        drawButton(B_MINUS, "-", rgb(51, 56, 64), rgb(245, 247, 249));
        drawButton(B_PLUS, "+", rgb(51, 56, 64), rgb(245, 247, 249));
        drawButton(B_RESTART, "RESTART", rgb(51, 56, 64), rgb(245, 247, 249));
        drawButton(B_QUIT, "QUIT", rgb(104, 44, 52), rgb(255, 236, 238));
        drawButton(B_SUBMIT, "SUBMIT", rgb(48, 112, 76), rgb(255, 255, 255));
    }
}

// =============================================================================
// 11. Event handling
// =============================================================================
float mouseX(float x) { return gWinW > 0 ? x * (float)gOutW / (float)gWinW : x; }
float mouseY(float y) { return gWinH > 0 ? y * (float)gOutH / (float)gWinH : y; }

void onKey(SDL_Keycode k, bool& running) {
    switch (k) {
        case SDLK_ESCAPE:
        case SDLK_AC_BACK:
            if (gScreen == S_SETUP) running = false; else quitToSetup();
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (gScreen == S_SETUP) startTest();
            else if (gPhase == P_RUN) finishTest(false);
            break;
        case SDLK_BACKSPACE:
            if (gScreen == S_TYPING) doBackspace();
            break;
        default: break;
    }
}

void handleEvent(const SDL_Event& e, float lx, float ly, bool& running) {
    switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            running = false; break;
        case SDL_EVENT_RENDER_DEVICE_RESET:
        case SDL_EVENT_RENDER_TARGETS_RESET:
            invalidateTextures(); break;
        case SDL_EVENT_KEY_DOWN:
            onKey(e.key.key, running); break;
        case SDL_EVENT_TEXT_INPUT:
            onText(e.text.text); break;

        // Mouse (synthetic mouse events generated from touch are ignored)
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (gFingerActive || e.button.which == SDL_TOUCH_MOUSEID || e.button.button != SDL_BUTTON_LEFT) break;
            ptrDown(lx, ly); break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (gFingerActive || e.button.which == SDL_TOUCH_MOUSEID || e.button.button != SDL_BUTTON_LEFT) break;
            ptrUp(lx, ly, false); break;
        case SDL_EVENT_MOUSE_MOTION:
            if (gFingerActive || e.motion.which == SDL_TOUCH_MOUSEID) break;
            ptrMove(lx, ly); break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            if (!gFingerActive) { gPresent = false; gPx = gPy = -1e6f; } break;

        // Touch (already converted to render output pixels by HUD SDL_ConvertEventToRenderCoordinates)
        case SDL_EVENT_FINGER_DOWN:
            if (gFingerActive) break;
            gFingerActive = true; gFingerId = e.tfinger.fingerID;
            ptrDown(lx, ly); break;
        case SDL_EVENT_FINGER_MOTION:
            if (gFingerActive && e.tfinger.fingerID == gFingerId)
                ptrMove(lx, ly);
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            if (gFingerActive && e.tfinger.fingerID == gFingerId) {
                gFingerActive = false;
                ptrUp(lx, ly, true);
            }
            break;
        default: break;
    }
}

void updateGame(float dt) {
    (void)dt;
    if (gScreen != S_TYPING) return;
    if (gPhase == P_RUN && gAtt.started() && gAtt.elapsedSec(nowSec()) >= gTotalSec) finishTest(true);
}


static bool sOpen = false;
static bool sRunning = false;

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* rd, int fw, int fh, const std::string& playerName) {
    if (!playerName.empty()) gUserName = playerName;
    if (sOpen) return;
    gWin = win;
    gRen = rd;
    gOutW = std::max(64, fw);
    gOutH = std::max(64, fh);
    gWinW = gOutW;
    gWinH = gOutH;
    const float aspect = (float)gOutW / std::max(1, gOutH);
    const bool compact = (gOutH <= 820) || (aspect >= 1.88f && gOutH <= 1160);
    gS = compact
        ? std::clamp(std::min((float)gOutH / 600.f, (float)gOutW / 920.f), 0.90f, 4.f)
        : std::clamp(std::min((float)gOutH / 720.f, (float)gOutW / 1100.f), 0.5f, 4.f);
    gQuitApp = false;
    gScreen = S_SETUP;
    gPhase = P_READY;
    gLayoutDirty = true;
    gPressed = -1;
    gDragSlider = false;
    gFingerActive = false;
    gPresent = false;
    gPx = gPy = -1e6f;
    for (auto& b : gBtn) b = Btn();

    if (!gFT && FT_Init_FreeType(&gFT) != 0) {
        gFT = nullptr;
        return;
    }
    if (!loadFirstFont(gFace[FACE_LATIN], fontCandidates(false))) {
        FT_Done_FreeType(gFT);
        gFT = nullptr;
        return;
    }
    loadFirstFont(gFace[FACE_DEVA], fontCandidates(true));
    {
        const auto& pr = AppPrefs::get();
        gLang = (pr.sprintLang == 1 && gFace[FACE_DEVA].ok) ? 1 : 0;
        gMinutes = std::clamp(pr.sprintMinutes, 1, 15);
    }

    sOpen = true;
    sRunning = true;
}

void openDirect(SDL_Window* win, SDL_Renderer* rd, int fw, int fh, int lang, int durationMin) {
    open(win, rd, fw, fh);
    if (!sOpen) return;
    gLang = (lang == 1 && gFace[FACE_DEVA].ok) ? 1 : 0;
    gMinutes = std::clamp(durationMin, 1, 15);
    startTest();
}

void setUserName(const std::string& name) {
    if (!name.empty()) gUserName = name;
}

void close() {
    if (!sOpen) return;
    if (gWin) SDL_StopTextInput(gWin);
    invalidateTextures();
    gShapeCache.clear();
    for (auto& c : gUiCache) c.clear();
    gLineHCache.clear();
    gTokens.clear();
    gTarget.clear();
    gTyped.clear();
    gSt.clear();
    gTokenOf.clear();
    for (auto& f : gFace) f.destroy();
    destroyHbBuf();
    if (gFT) { FT_Done_FreeType(gFT); gFT = nullptr; }
    gQuitApp = false;
    sRunning = false;
    sOpen = false;
}

bool isOpen() { return sOpen; }

bool isActiveTyping() { return sOpen && gScreen == S_TYPING && gPhase != P_DONE; }

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    if (!sOpen) return;
    gOutW = std::max(64, fw);
    gOutH = std::max(64, fh);
    gWinW = gOutW;
    gWinH = gOutH;
    handleEvent(e, lx, ly, sRunning);
}

bool stepAndDraw(SDL_Renderer* rd, float dt, int fw, int fh) {
    if (!sOpen) return false;
    gRen = rd;
    gDt = std::min(0.1f, std::max(0.001f, dt));
    gTime += gDt;
    gOutW = std::max(64, fw);
    gOutH = std::max(64, fh);
    gWinW = gOutW;
    gWinH = gOutH;
    const float aspect = (float)gOutW / std::max(1, gOutH);
    const bool compact = (gOutH <= 820) || (aspect >= 1.88f && gOutH <= 1160);
    gS = compact
        ? std::clamp(std::min((float)gOutH / 600.f, (float)gOutW / 920.f), 0.90f, 4.f)
        : std::clamp(std::min((float)gOutH / 720.f, (float)gOutW / 1100.f), 0.5f, 4.f);

    updateGame(gDt);
    for (auto& b : gBtn) b.vis = false;
    SDL_SetRenderClipRect(gRen, nullptr);
    SDL_SetRenderDrawColor(gRen, 0, 0, 0, 255);
    SDL_RenderClear(gRen);
    drawUI();

    if (!sRunning || gQuitApp) {
        close();
        return false;
    }
    return true;
}

void resetAssets() {
    if (sOpen) invalidateTextures();
}

}  // namespace Embed
}  // namespace InstantSprint
