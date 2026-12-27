#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// =====================================================================
//  FreeType + HarfBuzz TEXT BACKEND  (replaces SDL_ttf)
//
//  * ONE memory buffer per font file feeds BOTH FreeType and HarfBuzz
//    (loaded with SDL_LoadFile, so Android assets work too).
//  * HarfBuzz shapes each character -> glyph ID + advance (26.6).
//  * FreeType rasterizes by GLYPH ID (never by character code).
//  * Bold is synthesized with FT_Outline_Embolden (stroke = em/12).
//  Link: -lSDL3 -lfreetype -lharfbuzz   (pkg-config freetype2 harfbuzz sdl3)
// =====================================================================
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

#include "app_prefs.hpp"
#include "hindi_keymap.hpp"
#include "typing_backend.hpp"
#include "review_page.hpp"
#include "tts_utils.hpp"

#include <cstdint>
#include <cstring>
#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace TTS {
void requestSwitchMode();

namespace Custom {

namespace fthb {

static const int STYLE_BOLD = 1;

typedef std::vector<unsigned char> Bytes;
static FT_Library   g_lib   = nullptr;
static hb_buffer_t* g_hbBuf = nullptr;

static bool init() { return g_lib != nullptr || FT_Init_FreeType(&g_lib) == 0; }
static void quit() {
    if (g_hbBuf) { hb_buffer_destroy(g_hbBuf); g_hbBuf = nullptr; }
    if (g_lib) { FT_Done_FreeType(g_lib); g_lib = nullptr; }
}
static hb_buffer_t* getHbBuf() {
    if (!g_hbBuf) g_hbBuf = hb_buffer_create();
    else hb_buffer_reset(g_hbBuf);
    return g_hbBuf;
}

// file bytes are cached per path: every size/style of a font shares one buffer
static std::shared_ptr<Bytes> loadBytes(const char* path) {
    static std::unordered_map<std::string, std::shared_ptr<Bytes>> cache;
    auto it = cache.find(path);
    if (it != cache.end()) return it->second;

    std::shared_ptr<Bytes> out;
    auto tryLoad = [&](const std::string& p) {
        size_t n = 0;
        void* d = SDL_LoadFile(p.c_str(), &n);
        if (!d) return;
        if (n > 1024) out = std::make_shared<Bytes>(static_cast<unsigned char*>(d), static_cast<unsigned char*>(d) + n);
        SDL_free(d);
    };

    tryLoad(path);
    const bool absolute = path[0] == '/' || (path[0] && path[1] == ':');
    if (!out && !absolute) {
        if (const char* base = SDL_GetBasePath()) tryLoad(std::string(base) + path);
    }
    cache[path] = out;
    return out;
}

struct Font {
    std::shared_ptr<Bytes> bytes;
    FT_Face     ft     = nullptr;
    hb_blob_t*  blob   = nullptr;
    hb_face_t*  hbFace = nullptr;
    hb_font_t*  hbFont = nullptr;
    int  px = 0, asc = 0, desc = 0;
    bool bold = false, light = false, deva = false;
    int  id = 0;                       // unique per open font (glyph-cache key)
};

static Font* open(const char* path, int px) {
    if (!g_lib || px < 1) return nullptr;
    std::shared_ptr<Bytes> bytes = loadBytes(path);
    if (!bytes) return nullptr;

    Font* f = new Font;
    f->bytes = bytes;
    if (FT_New_Memory_Face(g_lib, bytes->data(), static_cast<FT_Long>(bytes->size()), 0, &f->ft) != 0) {
        delete f;
        return nullptr;
    }
    // strict pixel-size sync: FreeType pixels <-> HarfBuzz 26.6 scale
    if (FT_Set_Pixel_Sizes(f->ft, 0, static_cast<FT_UInt>(px)) != 0) {
        FT_Done_Face(f->ft);
        delete f;
        return nullptr;
    }
    f->blob   = hb_blob_create(reinterpret_cast<const char*>(bytes->data()), static_cast<unsigned>(bytes->size()),
                               HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    f->hbFace = hb_face_create(f->blob, 0);
    f->hbFont = hb_font_create(f->hbFace);
    hb_ot_font_set_funcs(f->hbFont);
    hb_font_set_scale(f->hbFont, px * 64, px * 64);

    static int nextId = 1;
    f->id   = nextId++;
    f->px   = px;
    f->asc  = static_cast<int>((f->ft->size->metrics.ascender + 63) >> 6);
    f->desc = static_cast<int>((-f->ft->size->metrics.descender + 63) >> 6);
    return f;
}

static void dropGlyphsOf(int fontId);

static void close(Font* f) {
    if (!f) return;
    dropGlyphsOf(f->id);
    if (f->hbFont) hb_font_destroy(f->hbFont);
    if (f->hbFace) hb_face_destroy(f->hbFace);
    if (f->blob)   hb_blob_destroy(f->blob);
    if (f->ft)     FT_Done_Face(f->ft);
    delete f;
}

static void setStyle(Font* f, int style) { f->bold = (style & STYLE_BOLD) != 0; }
static void setLightHinting(Font* f, bool on) { f->light = on; }
static int  height(const Font* f) { return f->asc + f->desc; }

// synthetic bold stroke (26.6) = em/12; it is also added to the pen advance
static long boldStrength(const Font* f) {
    return FT_MulFix(f->ft->units_per_EM, f->ft->size->metrics.y_scale) / 12;
}

// HarfBuzz: one code point -> glyph ID + x advance (26.6)
static bool shapeChar(Font* f, uint32_t ch, uint32_t& gid, int& adv26) {
    hb_buffer_t* buf = getHbBuf();
    hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
    hb_buffer_set_script(buf, HB_SCRIPT_LATIN);
    hb_buffer_set_language(buf, hb_language_from_string("en", -1));
    hb_buffer_add_utf32(buf, &ch, 1, 0, 1);
    hb_shape(f->hbFont, buf, nullptr, 0);

    unsigned n = 0;
    hb_glyph_info_t*     gi = hb_buffer_get_glyph_infos(buf, &n);
    hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(buf, &n);
    bool ok = n > 0;
    if (ok) {
        gid   = gi[0].codepoint;
        adv26 = gp[0].x_advance + (f->bold ? static_cast<int>(boldStrength(f)) : 0);
    }
    return ok;
}

// pen advance in whole pixels (only the advance is needed by the atlas builders)
static bool glyphMetrics(Font* f, uint32_t ch, int* minx, int* maxx, int* miny, int* maxy, int* advance) {
    uint32_t gid = 0;
    int adv26 = 0;
    if (!shapeChar(f, ch, gid, adv26)) return false;
    if (minx) *minx = 0;
    if (maxx) *maxx = 0;
    if (miny) *miny = 0;
    if (maxy) *maxy = 0;
    if (advance) *advance = (adv26 + 32) >> 6;
    return true;
}

// One glyph in a (advance x line-height) cell, origin = pen position on the baseline.
// White pixels + straight alpha, same layout the atlas builders expect.
static SDL_Surface* renderGlyph(Font* f, uint32_t ch, SDL_Color /*unused: tinted at draw time*/) {
    uint32_t gid = 0;
    int adv26 = 0;
    if (!shapeChar(f, ch, gid, adv26)) return nullptr;

    const FT_Int32 flags = FT_LOAD_NO_BITMAP | (f->light ? FT_LOAD_TARGET_LIGHT : FT_LOAD_NO_HINTING);
    if (FT_Load_Glyph(f->ft, gid, flags) != 0) return nullptr;      // by glyph ID, never by char code

    FT_GlyphSlot slot = f->ft->glyph;
    if (f->bold && slot->format == FT_GLYPH_FORMAT_OUTLINE) FT_Outline_Embolden(&slot->outline, boldStrength(f));
    if (slot->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0) return nullptr;

    const FT_Bitmap& bm = slot->bitmap;
    const int left = slot->bitmap_left, top = slot->bitmap_top;
    const int adv  = (adv26 + 32) >> 6;
    const int cellW = std::max(1, std::max(adv, left + static_cast<int>(bm.width)));
    const int cellH = std::max(1, height(f));

    SDL_Surface* sf = SDL_CreateSurface(cellW, cellH, SDL_PIXELFORMAT_RGBA32);
    if (!sf) return nullptr;
    for (int y = 0; y < cellH; ++y) std::memset(static_cast<Uint8*>(sf->pixels) + static_cast<size_t>(y) * sf->pitch, 0, static_cast<size_t>(cellW) * 4);

    for (int y = 0; y < static_cast<int>(bm.rows); ++y) {
        const int dy = f->asc - top + y;
        if (dy < 0 || dy >= cellH) continue;
        Uint8* d = static_cast<Uint8*>(sf->pixels) + static_cast<size_t>(dy) * sf->pitch;
        const unsigned char* row = bm.buffer + static_cast<ptrdiff_t>(y) * bm.pitch;
        for (int x = 0; x < static_cast<int>(bm.width); ++x) {
            const int dx = left + x;
            if (dx < 0 || dx >= cellW) continue;
            Uint8 a = 0;
            if (bm.pixel_mode == FT_PIXEL_MODE_GRAY)      a = row[x];
            else if (bm.pixel_mode == FT_PIXEL_MODE_MONO) a = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
            d[dx * 4 + 0] = d[dx * 4 + 1] = d[dx * 4 + 2] = 255;
            d[dx * 4 + 3] = a;
        }
    }
    return sf;
}

// ---------------------------------------------------------------------
//  HINDI / COMPLEX-SCRIPT READY (not used by the current ASCII UI)
//
//  When Hindi text is added later nothing else has to change:
//    fthb::Font* deva = fthb::openDevanagari(px);          // null if no font -> Hindi off, no crash
//    fthb::Shaped s   = fthb::shape(deva, fthb::toU32(utf8));
//    fthb::draw(renderer, deva, s, x, baselineY, color);   // glyph-ID cache, no per-frame rasterizing
//    int caret = fthb::caretX(s, typedCodePoints);         // caret for a partly typed word
//  Call fthb::invalidateGlyphCache() on SDL_EVENT_RENDER_DEVICE_RESET.
// ---------------------------------------------------------------------

static std::u32string toU32(const std::string& u8) {
    std::u32string out;
    for (size_t i = 0; i < u8.size();) {
        const unsigned char c = static_cast<unsigned char>(u8[i]);
        uint32_t cp = 0xFFFD;
        size_t len = 1;
        if (c < 0x80)                    { cp = c; }
        else if ((c >> 5) == 0x6 && i + 1 < u8.size())  { cp = ((c & 0x1Fu) << 6)  | (u8[i + 1] & 0x3Fu); len = 2; }
        else if ((c >> 4) == 0xE && i + 2 < u8.size())  { cp = ((c & 0x0Fu) << 12) | ((u8[i + 1] & 0x3Fu) << 6) | (u8[i + 2] & 0x3Fu); len = 3; }
        else if ((c >> 3) == 0x1E && i + 3 < u8.size()) { cp = ((c & 0x07u) << 18) | ((u8[i + 1] & 0x3Fu) << 12) | ((u8[i + 2] & 0x3Fu) << 6) | (u8[i + 3] & 0x3Fu); len = 4; }
        out.push_back(static_cast<char32_t>(cp));
        i += len;
    }
    return out;
}

static std::vector<std::string> devanagariCandidates() {
    std::vector<std::string> v = {
        "/system/fonts/NotoSansDevanagari-Regular.ttf", "/system/fonts/NotoSansDevanagariUI-Regular.ttf",
        "/system/fonts/NotoSansDevanagari-VF.ttf",
        "NotoSansDevanagari-Regular.ttf", "font-hindi.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansDevanagari-Regular.ttf",
        "/usr/share/fonts/noto/NotoSansDevanagari-Regular.ttf",
        "/usr/share/fonts/truetype/lohit-devanagari/Lohit-Devanagari.ttf",
        "/Library/Fonts/Devanagari Sangam MN.ttc",
        "C:/Windows/Fonts/Nirmala.ttf", "C:/Windows/Fonts/mangal.ttf"};
    return v;
}

static Font* openFirst(const std::vector<std::string>& candidates, int px) {
    for (const std::string& c : candidates)
        if (Font* f = open(c.c_str(), px)) return f;
    return nullptr;
}

// null when no Devanagari font is installed: callers just skip Hindi
static Font* openDevanagari(int px) {
    Font* f = openFirst(devanagariCandidates(), px);
    if (f) f->deva = true;
    return f;
}

struct ShapedGlyph {
    uint32_t gid = 0;
    int x = 0, y = 0;      // pen + offset, 26.6 (y positive = up)
    int penX = 0;          // pen before offset, 26.6
    int adv = 0;           // x advance, 26.6
    int cpA = 0, cpB = 0;  // inclusive code-point range this glyph stands for (conjuncts = several)
};
struct Shaped {
    std::vector<ShapedGlyph> g;
    int width = 0;         // pixels
    int n = 0;             // code points
};

// whole string -> positioned glyphs (matras reorder, conjuncts form, marks attach)
static Shaped shape(Font* f, const std::u32string& u) {
    Shaped out;
    out.n = static_cast<int>(u.size());
    if (!f || u.empty()) return out;

    hb_buffer_t* buf = getHbBuf();
    hb_buffer_set_cluster_level(buf, HB_BUFFER_CLUSTER_LEVEL_CHARACTERS);
    hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
    hb_buffer_set_script(buf, f->deva ? HB_SCRIPT_DEVANAGARI : HB_SCRIPT_LATIN);
    hb_buffer_set_language(buf, hb_language_from_string(f->deva ? "hi" : "en", -1));
    static std::vector<uint32_t> textBuf;
    textBuf.assign(u.begin(), u.end());
    hb_buffer_add_utf32(buf, textBuf.data(), static_cast<int>(textBuf.size()), 0, static_cast<int>(textBuf.size()));
    hb_shape(f->hbFont, buf, nullptr, 0);

    unsigned n = 0;
    hb_glyph_info_t*     gi = hb_buffer_get_glyph_infos(buf, &n);
    hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(buf, &n);

    static std::vector<uint32_t> clusters;
    clusters.clear();
    clusters.reserve(n);
    for (unsigned i = 0; i < n; ++i) clusters.push_back(gi[i].cluster);
    std::sort(clusters.begin(), clusters.end());
    clusters.erase(std::unique(clusters.begin(), clusters.end()), clusters.end());

    const int boldExtra = f->bold ? static_cast<int>(boldStrength(f)) : 0;
    int pen = 0;
    out.g.reserve(n);
    for (unsigned i = 0; i < n; ++i) {
        ShapedGlyph g;
        g.gid  = gi[i].codepoint;
        g.penX = pen;
        g.x    = pen + gp[i].x_offset;
        g.y    = gp[i].y_offset;
        g.adv  = gp[i].x_advance + boldExtra;
        auto nx = std::upper_bound(clusters.begin(), clusters.end(), gi[i].cluster);
        g.cpA = static_cast<int>(gi[i].cluster);
        g.cpB = (nx == clusters.end()) ? out.n - 1 : static_cast<int>(*nx) - 1;
        if (g.cpB < g.cpA) g.cpB = g.cpA;
        pen += g.adv;
        out.g.push_back(g);
    }
    out.width = (pen + 32) >> 6;
    return out;
}

// pixel x where the code point at `cpIndex` starts (cpIndex == n -> end of the word)
static int caretX(const Shaped& s, int cpIndex) {
    if (cpIndex <= 0 || s.g.empty()) return 0;
    if (cpIndex >= s.n) return s.width;
    for (const ShapedGlyph& g : s.g) {
        if (cpIndex >= g.cpA && cpIndex <= g.cpB) {
            const int span = g.cpB - g.cpA + 1;     // a conjunct glyph is split evenly
            return (g.penX + g.adv * (cpIndex - g.cpA) / span + 32) >> 6;
        }
    }
    return s.width;
}

// ---- glyph-ID texture cache (CPU shaping data survives a GPU reset, textures do not) ----
struct GlyphTex { SDL_Texture* tex = nullptr; int w = 0, h = 0, left = 0, top = 0; uint64_t lastUse = 0; };
static std::unordered_map<uint64_t, GlyphTex> g_glyphCache;
static uint64_t g_glyphTick = 0;

static void evictOldGlyphsIfFull() {
    if (g_glyphCache.size() < 4096) return;
    std::vector<std::pair<uint64_t, uint64_t>> ages;
    ages.reserve(g_glyphCache.size());
    for (const auto& kv : g_glyphCache) ages.emplace_back(kv.second.lastUse, kv.first);
    size_t kill = std::min<size_t>(512, ages.size() / 4);
    std::nth_element(ages.begin(), ages.begin() + static_cast<ptrdiff_t>(kill), ages.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < kill; ++i) {
        auto it = g_glyphCache.find(ages[i].second);
        if (it != g_glyphCache.end()) {
            if (it->second.tex) SDL_DestroyTexture(it->second.tex);
            g_glyphCache.erase(it);
        }
    }
}

static GlyphTex& glyphTex(SDL_Renderer* rd, Font* f, uint32_t gid) {
    const uint64_t key = (static_cast<uint64_t>(f->id) << 40) | (static_cast<uint64_t>(f->bold) << 39) |
                         (static_cast<uint64_t>(static_cast<uint32_t>(f->px) & 0x7FFF) << 24) | (gid & 0xFFFFFFu);
    auto it = g_glyphCache.find(key);
    if (it != g_glyphCache.end()) {
        it->second.lastUse = ++g_glyphTick;
        return it->second;
    }

    evictOldGlyphsIfFull();

    GlyphTex e;
    e.lastUse = ++g_glyphTick;
    const FT_Int32 flags = FT_LOAD_NO_BITMAP | (f->light ? FT_LOAD_TARGET_LIGHT : FT_LOAD_NO_HINTING);
    if (FT_Load_Glyph(f->ft, gid, flags) == 0) {
        FT_GlyphSlot slot = f->ft->glyph;
        if (f->bold && slot->format == FT_GLYPH_FORMAT_OUTLINE) FT_Outline_Embolden(&slot->outline, boldStrength(f));
        if (slot->format == FT_GLYPH_FORMAT_BITMAP || FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) == 0) {
            const FT_Bitmap& bm = slot->bitmap;
            e.left = slot->bitmap_left; e.top = slot->bitmap_top;
            e.w = static_cast<int>(bm.width); e.h = static_cast<int>(bm.rows);
            if (e.w > 0 && e.h > 0) {
                if (SDL_Surface* sf = SDL_CreateSurface(e.w, e.h, SDL_PIXELFORMAT_RGBA32)) {
                    for (int y = 0; y < e.h; ++y) {
                        Uint8* d = static_cast<Uint8*>(sf->pixels) + static_cast<size_t>(y) * sf->pitch;
                        const unsigned char* row = bm.buffer + static_cast<ptrdiff_t>(y) * bm.pitch;
                        for (int x = 0; x < e.w; ++x) {
                            Uint8 a = 0;
                            if (bm.pixel_mode == FT_PIXEL_MODE_GRAY)      a = row[x];
                            else if (bm.pixel_mode == FT_PIXEL_MODE_MONO) a = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
                            d[x * 4 + 0] = d[x * 4 + 1] = d[x * 4 + 2] = 255;
                            d[x * 4 + 3] = a;
                        }
                    }
                    e.tex = SDL_CreateTextureFromSurface(rd, sf);
                    if (e.tex) {
                        SDL_SetTextureBlendMode(e.tex, SDL_BLENDMODE_BLEND);
                        SDL_SetTextureScaleMode(e.tex, SDL_SCALEMODE_NEAREST);
                    }
                    SDL_DestroySurface(sf);
                }
            }
        }
    }
    return g_glyphCache[key] = e;
}

static void invalidateGlyphCache() {
    for (auto& kv : g_glyphCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    g_glyphCache.clear();
}

// draw a shaped run; (x, baselineY) = pen origin on the baseline, in render pixels
static void draw(SDL_Renderer* rd, Font* f, const Shaped& s, float x, float baselineY, SDL_Color c) {
    if (!f) return;
    for (const ShapedGlyph& g : s.g) {
        GlyphTex& e = glyphTex(rd, f, g.gid);
        if (!e.tex) continue;
        SDL_SetTextureColorMod(e.tex, c.r, c.g, c.b);
        SDL_SetTextureAlphaMod(e.tex, c.a);
        const SDL_FRect d{x + static_cast<float>((g.x + 32) >> 6) + static_cast<float>(e.left),
                          baselineY - static_cast<float>((g.y + 32) >> 6) - static_cast<float>(e.top),
                          static_cast<float>(e.w), static_cast<float>(e.h)};
        SDL_RenderTexture(rd, e.tex, nullptr, &d);
    }
}

static void dropGlyphsOf(int fontId) {
    for (auto it = g_glyphCache.begin(); it != g_glyphCache.end();) {
        if (static_cast<int>(it->first >> 40) == fontId) {
            if (it->second.tex) SDL_DestroyTexture(it->second.tex);
            it = g_glyphCache.erase(it);
        } else ++it;
    }
}

} // namespace fthb


// =====================================================================
//  CUSTOM TYPING TEST  v2  -  C++ / SDL3
//
//  * 5 visible lines: 2 previous, 1 current, 2 next (current line always
//    sits in the middle once there are enough lines).
//  * Everything moves with critically-damped springs (camera, focus,
//    underline, highlight, caret) so there are no jumps or restarts.
//  * SPACE always moves to the next word - even if nothing was typed
//    (the skipped word is counted as wrong).
//  * Animated UI: rolling timer digits, counting WPM/ACC, progress bars,
//    glowing swap icon pill + font size control, press animations, intro slide,
//    animated result screen.
//
//  Landscape + fullscreen. Physical keyboard only (no soft keyboard).
// =====================================================================

// ---------------------------------------------------------------------
//  SETTINGS  (these replace the router params of the original screen)
// ---------------------------------------------------------------------

static int  CFG_DURATION_MIN  = 2;      // injected from HUD config
static bool CFG_HL_RUNNING    = true;   // injected from HUD config
static bool CFG_HL_WRONG      = true;   // injected from HUD config
static bool CFG_CL_CORRECT    = true;   // injected from HUD config
static bool CFG_CL_WRONG      = true;   // injected from HUD config
static bool CFG_USE_BACKSPACE = true;   // injected from HUD config
static bool CFG_HINDI         = false;  // injected from HUD config ("hi")
static std::string CFG_TOPIC;           // injected paragraph topic
static std::string CFG_PLAYER_NAME;     // injected player name
static std::string CFG_INJECT_TEXT;     // injected paragraph text (no hard-coded paragraph)

// true  -> characters come from SDL text-input events (any keyboard layout, but on
//          Android this may pop up the soft keyboard).
// false -> characters are built from key presses (US layout), never shows the soft keyboard.
static const bool USE_TEXT_INPUT_EVENTS = false;

// ---------------------------------------------------------------------
//  CONSTANTS (dp)
// ---------------------------------------------------------------------

static const float REF_H          = 412.0f;   // screen height in dp
static const float LH             = 1.8f;
static const int   DEFAULT_FS     = 28;
static const float DASHBOARD_H    = 56.0f;
static const int   LINES_VISIBLE  = 5;        // 2 previous + current + 2 next
static const int   FOCUS_ROW      = 2;        // the current line sits in the 3rd row
static const float VP_PAD         = 8.0f;     // top/bottom padding inside the viewport

struct Color { Uint8 r, g, b, a; };
static Color rgb(Uint8 r, Uint8 g, Uint8 b, Uint8 a = 255) { return {r, g, b, a}; }

static const Color BLUE  = {0, 162, 255, 255};     // #00a2ff
static const Color RED   = {255, 77, 77, 255};     // #ff4d4d
static const Color GREEN = {46, 204, 113, 255};    // #2ecc71
static const Color INK   = {20, 23, 28, 255};      // main text color
static const Color WHITE = {255, 255, 255, 255};
static const Color AMBER = {255, 176, 46, 255};

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ---------------- Devanagari + UTF-8 helpers (HarfBuzz shaped) ----------------
static size_t codepointCount(const std::string& s) {
    return TTS::Utils::countUtf8Codepoints(s);
}

struct ShapedSeg {
    std::u32string text;
    int cpOffset = 0;
    bool deva = false;
    fthb::Shaped shaped;
    int pxOffset = 0;
};

struct ShapedRunWord {
    int totalW = 0;
    uint64_t lastUse = 0;
    std::vector<ShapedSeg> segs;
};

static fthb::Font* g_wordLatin = nullptr;
static fthb::Font* g_wordDeva  = nullptr;
static fthb::Font* g_smallLatin = nullptr;
static fthb::Font* g_smallDeva  = nullptr;
static std::unordered_map<std::string, ShapedRunWord> g_wordShapeCache;
static uint64_t g_wordShapeTick = 0;
static SDL_Renderer* g_boundRd = nullptr;

static void appendIntKey(std::string& out, int v) {
    char buf[24];
    int n = std::snprintf(buf, sizeof(buf), "%d", v);
    if (n > 0) out.append(buf, static_cast<size_t>(n));
}

static void evictOldWordShapesIfFull() {
    if (g_wordShapeCache.size() < 6000) return;
    std::vector<std::pair<uint64_t, const std::string*>> ages;
    ages.reserve(g_wordShapeCache.size());
    for (const auto& kv : g_wordShapeCache) ages.emplace_back(kv.second.lastUse, &kv.first);
    size_t kill = ages.size() / 2;
    std::nth_element(ages.begin(), ages.begin() + static_cast<ptrdiff_t>(kill), ages.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::string> doomed;
    doomed.reserve(kill);
    for (size_t i = 0; i < kill; ++i) doomed.push_back(*ages[i].second);
    for (const auto& k : doomed) g_wordShapeCache.erase(k);
}

static float clamp01(float v) { return clampf(v, 0.0f, 1.0f); }

static Color mix(Color a, Color b, float t) {
    t = clamp01(t);
    auto l = [t](Uint8 x, Uint8 y) { return static_cast<Uint8>(std::lround(x + (y - x) * t)); };
    return {l(a.r, b.r), l(a.g, b.g), l(a.b, b.b), l(a.a, b.a)};
}
static Color withAlpha(Color c, float a01) { c.a = static_cast<Uint8>(std::lround(clamp01(a01) * 255.0f)); return c; }
static Color scaleAlpha(Color c, float k) { c.a = static_cast<Uint8>(std::lround(c.a * clamp01(k))); return c; }

static bool inside(int x, int y, const SDL_Rect& r) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static float easeOutCubic(float t) { t = clamp01(t); return 1.0f - std::pow(1.0f - t, 3.0f); }

static const char* fmt(const char* f, ...) {
    static char pool[24][128];
    static int idx = 0;
    char* out = pool[idx++ % 24];

    va_list ap;
    va_start(ap, f);
    std::vsnprintf(out, 128, f, ap);
    va_end(ap);
    return out;
}

// Exponential approach (frame-rate independent)
static float approach(float cur, float target, float rate, float dt) {
    return cur + (target - cur) * (1.0f - std::exp(-rate * dt));
}

// Critically damped spring (exact solution -> stable for any dt)
struct Spring {
    float x = 0.0f, v = 0.0f;
};

static void springStep(Spring& s, float target, float w, float dt) {
    float d = s.x - target;
    float e = std::exp(-w * dt);
    float tmp = (s.v + w * d) * dt;
    s.x = target + (d + tmp) * e;
    s.v = (s.v - w * tmp) * e;
}

// =====================================================================
//  2D PRIMITIVES
// =====================================================================

static SDL_Renderer* g_rd = nullptr;

// SDL3 draws with float rects. Layout stays pixel-snapped (int SDL_Rect), so these
// thin wrappers convert at the draw boundary - visuals are identical, zero overhead.
static inline SDL_FRect FR(const SDL_Rect& r) {
    return SDL_FRect{static_cast<float>(r.x), static_cast<float>(r.y),
                     static_cast<float>(r.w), static_cast<float>(r.h)};
}

static inline void blit(SDL_Texture* t, const SDL_Rect* src, const SDL_Rect* dst) {
    SDL_FRect d = FR(*dst);
    if (src) {
        SDL_FRect s = FR(*src);
        SDL_RenderTexture(g_rd, t, &s, &d);
    } else {
        SDL_RenderTexture(g_rd, t, nullptr, &d);
    }
}

static void fill(const SDL_Rect& r, Color c) {
    if (c.a == 0 || r.w <= 0 || r.h <= 0) return;
    SDL_SetRenderDrawColor(g_rd, c.r, c.g, c.b, c.a);
    const SDL_FRect fr = FR(r);
    SDL_RenderFillRect(g_rd, &fr);
}

static void fillGradientV(const SDL_Rect& rc, Color top, Color bottom) {
    if (rc.w <= 0 || rc.h <= 0 || !g_rd) return;
    SDL_FColor cTop{top.r / 255.f, top.g / 255.f, top.b / 255.f, top.a / 255.f};
    SDL_FColor cBot{bottom.r / 255.f, bottom.g / 255.f, bottom.b / 255.f, bottom.a / 255.f};
    float x0 = static_cast<float>(rc.x), y0 = static_cast<float>(rc.y);
    float x1 = static_cast<float>(rc.x + rc.w), y1 = static_cast<float>(rc.y + rc.h);
    SDL_Vertex v[4] = {
        {{x0, y0}, cTop, {0, 0}}, {{x1, y0}, cTop, {0, 0}},
        {{x1, y1}, cBot, {0, 0}}, {{x0, y1}, cBot, {0, 0}}
    };
    int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(g_rd, nullptr, v, 4, idx, 6);
}

static void fillRound(const SDL_Rect& rc, int radius, Color c) {
    if (c.a == 0 || rc.w <= 0 || rc.h <= 0) return;
    float r = static_cast<float>(std::min(radius, std::min(rc.w, rc.h) / 2));
    TTS::Utils::fillRoundedPx(g_rd, static_cast<float>(rc.x), static_cast<float>(rc.y),
                              static_cast<float>(rc.w), static_cast<float>(rc.h),
                              r, c.r, c.g, c.b, c.a);
}

static void panel(const SDL_Rect& rc, int radius, Color fillC, Color borderC, int bw) {
    if (rc.w <= 0 || rc.h <= 0) return;
    float x = static_cast<float>(rc.x), y = static_cast<float>(rc.y);
    float w = static_cast<float>(rc.w), h = static_cast<float>(rc.h);
    float r = static_cast<float>(std::min(radius, std::min(rc.w, rc.h) / 2));
    float bwf = static_cast<float>(std::max(1, bw));
    if (fillC.a > 0) TTS::Utils::fillRoundedPx(g_rd, x, y, w, h, r, fillC.r, fillC.g, fillC.b, fillC.a);
    if (borderC.a > 0) TTS::Utils::strokeRoundedPx(g_rd, x, y, w, h, r, bwf, borderC.r, borderC.g, borderC.b, borderC.a);
}

// =====================================================================
//  VECTOR ICONS (baked once)
// =====================================================================

enum SpriteId { SP_CLOCK, SP_BOLT, SP_TARGET, SP_SWAP, SP_COUNT };

struct Prim {
    int kind = 0;   // 0 rrect, 1 tri, 2 capsule, 3 ellipse
    float v[6] = {0, 0, 0, 0, 0, 0};
    float thick = 0.0f;
};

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

static float sdEllipse(float px, float py, float rx, float ry) {
    float k0 = std::hypot(px / rx, py / ry);
    float k1 = std::hypot(px / (rx * rx), py / (ry * ry));
    if (k1 < 1e-6f) return -std::min(rx, ry);
    return k0 * (k0 - 1.0f) / k1;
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

static std::vector<Prim> buildSprite(int id) {
    std::vector<Prim> v;

    auto rr = [&](float x, float y, float w, float h, float r) {
        Prim p; p.kind = 0; p.v[0] = x; p.v[1] = y; p.v[2] = w; p.v[3] = h; p.v[4] = r; v.push_back(p);
    };
    auto tri = [&](float a, float b, float c, float d, float e, float f) {
        Prim p; p.kind = 1; p.v[0] = a; p.v[1] = b; p.v[2] = c; p.v[3] = d; p.v[4] = e; p.v[5] = f; v.push_back(p);
    };
    auto cap = [&](float x1, float y1, float x2, float y2, float half) {
        Prim p; p.kind = 2; p.v[0] = x1; p.v[1] = y1; p.v[2] = x2; p.v[3] = y2; p.v[4] = half; v.push_back(p);
    };
    auto ell = [&](float cx, float cy, float rx, float ry, float thick) {
        Prim p; p.kind = 3; p.v[0] = cx; p.v[1] = cy; p.v[2] = rx; p.v[3] = ry; p.thick = thick; v.push_back(p);
    };

    switch (id) {
    case SP_CLOCK:
        ell(0.5f, 0.54f, 0.40f, 0.40f, 0.10f);
        cap(0.5f, 0.54f, 0.5f, 0.32f, 0.045f);
        cap(0.5f, 0.54f, 0.66f, 0.62f, 0.045f);
        rr(0.40f, 0.04f, 0.20f, 0.09f, 0.03f);
        break;

    case SP_BOLT:
        tri(0.64f, 0.04f, 0.20f, 0.56f, 0.54f, 0.56f);
        tri(0.46f, 0.44f, 0.80f, 0.44f, 0.36f, 0.96f);
        tri(0.36f, 0.44f, 0.64f, 0.44f, 0.50f, 0.58f);
        break;

    case SP_TARGET:
        ell(0.5f, 0.5f, 0.42f, 0.42f, 0.09f);
        ell(0.5f, 0.5f, 0.25f, 0.25f, 0.08f);
        ell(0.5f, 0.5f, 0.08f, 0.08f, 0.0f);
        break;

    case SP_SWAP:
        cap(0.16f, 0.32f, 0.82f, 0.32f, 0.075f);
        cap(0.64f, 0.16f, 0.84f, 0.32f, 0.075f);
        cap(0.64f, 0.48f, 0.84f, 0.32f, 0.075f);
        cap(0.18f, 0.68f, 0.84f, 0.68f, 0.075f);
        cap(0.16f, 0.68f, 0.36f, 0.52f, 0.075f);
        cap(0.16f, 0.68f, 0.36f, 0.84f, 0.075f);
        break;
    }

    return v;
}

static SDL_Texture* rasterize(const std::vector<Prim>& prims, int size) {
    if (size < 2) return nullptr;

    SDL_Surface* surf = SDL_CreateSurface(size, size, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return nullptr;

    for (int py = 0; py < size; ++py) {
        Uint8* row = static_cast<Uint8*>(surf->pixels) + py * surf->pitch;

        for (int px = 0; px < size; ++px) {
            float x = (px + 0.5f) / size;
            float y = (py + 0.5f) / size;
            float A = 0.0f;

            for (const Prim& p : prims) {
                float d;
                if (p.kind == 0)      d = sdRRect(x, y, p.v[0] + p.v[2] * 0.5f, p.v[1] + p.v[3] * 0.5f, p.v[2] * 0.5f, p.v[3] * 0.5f, p.v[4]);
                else if (p.kind == 1) d = sdTri(x, y, p.v);
                else if (p.kind == 2) d = sdSegment(x, y, p.v[0], p.v[1], p.v[2], p.v[3]) - p.v[4];
                else {
                    d = sdEllipse(x - p.v[0], y - p.v[1], p.v[2], p.v[3]);
                    if (p.thick > 0.0f) d = std::fabs(d + p.thick * 0.5f) - p.thick * 0.5f;
                }

                float cov = clamp01(0.5f - d * size);
                A = cov + A * (1.0f - cov);
            }

            Uint8* o = row + px * 4;
            o[0] = o[1] = o[2] = 255;
            o[3] = static_cast<Uint8>(std::lround(clamp01(A) * 255.0f));
        }
    }

    SDL_Texture* tex = SDL_CreateTextureFromSurface(g_rd, surf);
    SDL_DestroySurface(surf);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}

static SDL_Texture* g_sprite[SP_COUNT] = {};

static void bakeSprites() {
    for (int i = 0; i < SP_COUNT; ++i) {
        if (g_sprite[i]) SDL_DestroyTexture(g_sprite[i]);
        g_sprite[i] = rasterize(buildSprite(i), 96);
    }
}

// =====================================================================
//  VIEW  (dp -> pixels)
// =====================================================================

struct View {
    float S = 1.0f;       // pixels per dp
    int W = 0, H = 0;     // pixels
    float wdp = 800.0f;   // width in dp
    float hdp = REF_H;    // height in dp
};

static View V;

static int PX(float dp) { return static_cast<int>(std::lround(dp * V.S)); }

static SDL_Rect RectDp(float x, float y, float w, float h) {
    int x0 = PX(x), y0 = PX(y);
    return SDL_Rect{x0, y0, PX(x + w) - x0, PX(y + h) - y0};
}

static void drawSprite(int id, float xdp, float ydp, float sizeDp, Color tint) {
    SDL_Texture* t = g_sprite[id];
    if (!t) return;

    SDL_SetTextureColorMod(t, tint.r, tint.g, tint.b);
    SDL_SetTextureAlphaMod(t, tint.a);

    SDL_Rect dst = RectDp(xdp, ydp, sizeDp, sizeDp);
    blit(t, nullptr, &dst);
}

// =====================================================================
//  TEXT  (glyph atlas per font -> no per-frame texture creation)
// =====================================================================

enum FontSlot {
    F_WORD,        // typing text (monospace, size = current font size)
    F_PILL_VAL,    // 16 bold mono
    F_PILL_LBL,    // 7
    F_BTN,         // 11 bold
    F_FONTBTN,     // 16 bold
    F_FONTVAL,     // 12 mono
    F_HINT,        // 12
    F_COUNT
};

struct FontDef {
    float sizeDp;
    int style;
    bool mono;
};

static const FontDef FONT_DEFS[F_COUNT] = {
    {28.0f, 0,               true},    // F_WORD (size replaced at runtime)
    {16.0f, fthb::STYLE_BOLD,  true},    // F_PILL_VAL
    {8.4f,  0,               false},   // F_PILL_LBL
    {11.0f, fthb::STYLE_BOLD,  false},   // F_BTN
    {16.0f, fthb::STYLE_BOLD,  false},   // F_FONTBTN
    {12.0f, 0,               true},    // F_FONTVAL
    {12.0f, 0,               false}    // F_HINT
};

static fthb::Font* loadFont(int px, bool mono) {
    static const char* monoPaths[] = {
        "/system/fonts/DroidSansMono.ttf",
        "/system/fonts/RobotoMono-Regular.ttf",
        "/system/fonts/CutiveMono.ttf",
        "DroidSansMono.ttf",
        "RobotoMono-Regular.ttf",
        "mono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"
    };

    static const char* sansPaths[] = {
        "/system/fonts/Roboto-Regular.ttf",
        "/system/fonts/NotoSans-Regular.ttf",
        "/system/fonts/DroidSans.ttf",
        "Roboto-Regular.ttf",
        "NotoSans-Regular.ttf",
        "font.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
    };

    if (mono) {
        for (const char* p : monoPaths) {
            fthb::Font* f = fthb::open(p, px);
            if (f) return f;
        }
    }

    for (const char* p : sansPaths) {
        fthb::Font* f = fthb::open(p, px);
        if (f) return f;
    }

    return nullptr;
}

static void clearUnicodeWordFonts() {
    g_wordShapeCache.clear();
    if (g_wordLatin)  { fthb::close(g_wordLatin);  g_wordLatin = nullptr; }
    if (g_wordDeva)   { fthb::close(g_wordDeva);   g_wordDeva = nullptr; }
    if (g_smallLatin) { fthb::close(g_smallLatin); g_smallLatin = nullptr; }
    if (g_smallDeva)  { fthb::close(g_smallDeva);  g_smallDeva = nullptr; }
}

static void rebuildUnicodeWordFonts(float scale, int wordFsDp) {
    g_wordShapeCache.clear();
    if (g_wordLatin) { fthb::close(g_wordLatin); g_wordLatin = nullptr; }
    if (g_wordDeva)  { fthb::close(g_wordDeva);  g_wordDeva = nullptr; }
    int wordPx = std::max(6, static_cast<int>(std::lround(wordFsDp * scale)));
    g_wordLatin = loadFont(wordPx, !CFG_HINDI);
    g_wordDeva  = fthb::openDevanagari(wordPx);

    if (!g_smallLatin) {
        int smallPx = std::max(6, static_cast<int>(std::lround(13.0f * scale)));
        g_smallLatin = loadFont(smallPx, false);
        g_smallDeva  = fthb::openDevanagari(smallPx);
    }
}

static void rebuildUnicodeSmallFonts(float scale) {
    g_wordShapeCache.clear();
    if (g_smallLatin) { fthb::close(g_smallLatin); g_smallLatin = nullptr; }
    if (g_smallDeva)  { fthb::close(g_smallDeva);  g_smallDeva = nullptr; }
    int smallPx = std::max(6, static_cast<int>(std::lround(13.0f * scale)));
    g_smallLatin = loadFont(smallPx, false);
    g_smallDeva  = fthb::openDevanagari(smallPx);
}

static const ShapedRunWord& getShapedRunWord(fthb::Font* latinF, fthb::Font* devaF, const std::string& utf8) {
    static const ShapedRunWord kEmpty;
    if (utf8.empty() || (!latinF && !devaF)) return kEmpty;
    thread_local std::string key;
    key.clear();
    key.reserve(utf8.size() + 28);
    appendIntKey(key, latinF ? latinF->id : 0);
    key.push_back(':');
    appendIntKey(key, devaF ? devaF->id : 0);
    key.push_back(':');
    key.append(utf8);
    auto it = g_wordShapeCache.find(key);
    if (it != g_wordShapeCache.end()) {
        it->second.lastUse = ++g_wordShapeTick;
        return it->second;
    }
    evictOldWordShapesIfFull();

    ShapedRunWord out;
    out.lastUse = ++g_wordShapeTick;
    std::u32string u32 = TTS::Utils::utf8ToU32(utf8);
    std::vector<TTS::Utils::ScriptSeg> segs;
    TTS::Utils::splitScriptSegs(u32, segs);
    int x = 0;
    for (const auto& s : segs) {
        fthb::Font* f = (s.deva && devaF) ? devaF : (latinF ? latinF : devaF);
        if (!f) continue;
        ShapedSeg ss;
        ss.text = s.text;
        ss.cpOffset = s.cpOffset;
        ss.deva = s.deva;
        ss.shaped = fthb::shape(f, s.text);
        ss.pxOffset = x;
        x += ss.shaped.width;
        out.segs.push_back(std::move(ss));
    }
    out.totalW = x;
    std::string storedKey = key;
    return g_wordShapeCache.emplace(std::move(storedKey), std::move(out)).first->second;
}

static int wordBaselineOffsetPx(fthb::Font* latinF, fthb::Font* devaF, int lineHPx) {
    int asc = 0, desc = 0;
    if (latinF) { asc = std::max(asc, latinF->asc); desc = std::max(desc, latinF->desc); }
    if (devaF)  { asc = std::max(asc, devaF->asc);  desc = std::max(desc, devaF->desc); }
    int h = std::max(1, asc + desc);
    return (lineHPx - h) / 2 + asc;
}

static void drawShapedRunWord(fthb::Font* latinF, fthb::Font* devaF, const std::string& utf8,
                              float xPx, float baselineYPx, Color c) {
    if (c.a == 0 || utf8.empty()) return;
    const ShapedRunWord& sw = getShapedRunWord(latinF, devaF, utf8);
    SDL_Color sc{c.r, c.g, c.b, c.a};
    for (const ShapedSeg& seg : sw.segs) {
        fthb::Font* f = (seg.deva && devaF) ? devaF : (latinF ? latinF : devaF);
        if (f) fthb::draw(g_rd, f, seg.shaped, xPx + static_cast<float>(seg.pxOffset), baselineYPx, sc);
    }
}

static void drawShapedActiveTarget(fthb::Font* latinF, fthb::Font* devaF,
                                   const std::string& targetU8, const std::string& curU8,
                                   float xPx, float baselineYPx, float rowAlpha) {
    const ShapedRunWord& sw = getShapedRunWord(latinF, devaF, targetU8);
    std::u32string uTarget = TTS::Utils::utf8ToU32(targetU8);
    std::u32string uCur = TTS::Utils::utf8ToU32(curU8);
    for (const ShapedSeg& seg : sw.segs) {
        fthb::Font* f = (seg.deva && devaF) ? devaF : (latinF ? latinF : devaF);
        if (!f) continue;
        float sx = xPx + static_cast<float>(seg.pxOffset);
        for (const fthb::ShapedGlyph& g : seg.shaped.g) {
            fthb::GlyphTex& e = fthb::glyphTex(g_rd, f, g.gid);
            if (!e.tex) continue;
            int gA = seg.cpOffset + g.cpA;
            int gB = seg.cpOffset + g.cpB;
            Color col = INK;
            if (gA < static_cast<int>(uCur.size())) {
                bool anyWrong = false;
                int lim = std::min(gB, static_cast<int>(uCur.size()) - 1);
                for (int cp = gA; cp <= lim; ++cp) {
                    if (cp >= static_cast<int>(uTarget.size()) || uCur[cp] != uTarget[cp]) {
                        anyWrong = true;
                        break;
                    }
                }
                col = anyWrong ? RED : mix(BLUE, INK, 0.25f);
            }
            col = scaleAlpha(col, rowAlpha);
            SDL_SetTextureColorMod(e.tex, col.r, col.g, col.b);
            SDL_SetTextureAlphaMod(e.tex, col.a);
            const SDL_FRect d{sx + static_cast<float>((g.x + 32) >> 6) + static_cast<float>(e.left),
                              baselineYPx - static_cast<float>((g.y + 32) >> 6) - static_cast<float>(e.top),
                              static_cast<float>(e.w), static_cast<float>(e.h)};
            SDL_RenderTexture(g_rd, e.tex, nullptr, &d);
        }
    }
}

static void drawShapedTypedInput(fthb::Font* latinF, fthb::Font* devaF,
                                 const std::string& typedU8, const std::string& targetU8,
                                 float xPx, float baselineYPx, float alpha) {
    const ShapedRunWord& sw = getShapedRunWord(latinF, devaF, typedU8);
    std::u32string uTarget = TTS::Utils::utf8ToU32(targetU8);
    std::u32string uTyped = TTS::Utils::utf8ToU32(typedU8);
    for (const ShapedSeg& seg : sw.segs) {
        fthb::Font* f = (seg.deva && devaF) ? devaF : (latinF ? latinF : devaF);
        if (!f) continue;
        float sx = xPx + static_cast<float>(seg.pxOffset);
        for (const fthb::ShapedGlyph& g : seg.shaped.g) {
            fthb::GlyphTex& e = fthb::glyphTex(g_rd, f, g.gid);
            if (!e.tex) continue;
            int gA = seg.cpOffset + g.cpA;
            int gB = seg.cpOffset + g.cpB;
            bool ok = true;
            for (int cp = gA; cp <= gB; ++cp) {
                if (cp >= static_cast<int>(uTarget.size()) ||
                    cp >= static_cast<int>(uTyped.size()) ||
                    uTyped[cp] != uTarget[cp]) {
                    ok = false;
                    break;
                }
            }
            Color col = scaleAlpha(ok ? INK : RED, alpha);
            SDL_SetTextureColorMod(e.tex, col.r, col.g, col.b);
            SDL_SetTextureAlphaMod(e.tex, col.a);
            const SDL_FRect d{sx + static_cast<float>((g.x + 32) >> 6) + static_cast<float>(e.left),
                              baselineYPx - static_cast<float>((g.y + 32) >> 6) - static_cast<float>(e.top),
                              static_cast<float>(e.w), static_cast<float>(e.h)};
            SDL_RenderTexture(g_rd, e.tex, nullptr, &d);
        }
    }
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
    void buildAll(float scale, int wordFsDp) {
        scale_ = scale;
        for (int i = 0; i < F_COUNT; ++i) buildSlot(static_cast<FontSlot>(i), wordFsDp);
        rebuildUnicodeSmallFonts(scale_);
        rebuildUnicodeWordFonts(scale_, wordFsDp);
    }

    void buildWord(int wordFsDp) {
        buildSlot(F_WORD, wordFsDp);
        rebuildUnicodeWordFonts(scale_, wordFsDp);
    }

    void clear() {
        for (FontAtlas& a : fa_) {
            if (a.tex) SDL_DestroyTexture(a.tex);
            a = FontAtlas{};
        }
        clearUnicodeWordFonts();
    }

    float heightDp(FontSlot f) const { return fa_[f].height / scale_; }

    float widthDp(FontSlot f, const char* s, float spacingDp = 0.0f) const {
        const FontAtlas& a = fa_[f];
        float w = 0.0f;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
            if (*p >= 32 && *p <= 126) w += a.adv[*p - 32] / scale_ + spacingDp;
        return w;
    }

    float advDp(FontSlot f, char c) const {
        unsigned char u = static_cast<unsigned char>(c);
        return (u >= 32 && u <= 126) ? fa_[f].adv[u - 32] / scale_ : 0.0f;
    }

    int drawChar(FontSlot f, char ch, int x, int y, Color c) const {
        const FontAtlas& a = fa_[f];
        unsigned char u = static_cast<unsigned char>(ch);
        if (!a.tex || u < 32 || u > 126) return 0;

        int idx = u - 32;

        if (a.gw[idx] > 0 && c.a > 0) {
            SDL_Rect src{(idx % a.cols) * a.cellW, (idx / a.cols) * a.cellH, a.gw[idx], a.cellH};
            SDL_Rect dst{x, y, a.gw[idx], a.cellH};
            SDL_SetTextureColorMod(a.tex, c.r, c.g, c.b);
            SDL_SetTextureAlphaMod(a.tex, c.a);
            blit(a.tex, &src, &dst);
        }

        return a.adv[idx];
    }

    void drawPx(FontSlot f, const char* s, int x, int y, Color c, int spacingPx = 0) const {
        for (const char* p = s; *p; ++p) x += drawChar(f, *p, x, y, c) + spacingPx;
    }

private:
    FontAtlas fa_[F_COUNT];
    float scale_ = 1.0f;

    void buildSlot(FontSlot slot, int wordFsDp) {
        FontAtlas& a = fa_[slot];

        if (a.tex) SDL_DestroyTexture(a.tex);
        a = FontAtlas{};

        float dp = (slot == F_WORD) ? static_cast<float>(wordFsDp) : FONT_DEFS[slot].sizeDp;
        int px = std::max(6, static_cast<int>(std::lround(dp * scale_)));

        fthb::Font* font = loadFont(px, FONT_DEFS[slot].mono);
        if (!font) return;

        fthb::setStyle(font, FONT_DEFS[slot].style);
        a.height = fthb::height(font);

        SDL_Surface* glyphs[95] = {};
        SDL_Color white{255, 255, 255, 255};
        int cellW = 1;

        for (int c = 32; c <= 126; ++c) {
            int idx = c - 32;
            int minx, maxx, miny, maxy, adv = 0;

            if (!fthb::glyphMetrics(font, static_cast<Uint32>(c), &minx, &maxx, &miny, &maxy, &adv)) adv = 0;
            a.adv[idx] = adv;

            if (c != ' ') {
                glyphs[idx] = fthb::renderGlyph(font, static_cast<Uint32>(c), white);
                if (glyphs[idx]) {
                    a.gw[idx] = glyphs[idx]->w;
                    cellW = std::max(cellW, glyphs[idx]->w);
                }
            }
        }

        a.cellW = cellW;
        a.cellH = a.height;

        int rows = (95 + a.cols - 1) / a.cols;
        SDL_Surface* atlas = SDL_CreateSurface(a.cols * a.cellW, rows * a.cellH, SDL_PIXELFORMAT_RGBA32);

        if (atlas) {
            SDL_FillSurfaceRect(atlas, nullptr, 0);

            for (int idx = 0; idx < 95; ++idx) {
                if (!glyphs[idx]) continue;
                SDL_SetSurfaceBlendMode(glyphs[idx], SDL_BLENDMODE_NONE);
                SDL_Rect dst{(idx % a.cols) * a.cellW, (idx / a.cols) * a.cellH, 0, 0};
                SDL_BlitSurface(glyphs[idx], nullptr, atlas, &dst);
            }

            a.tex = SDL_CreateTextureFromSurface(g_rd, atlas);
            if (a.tex) {
                SDL_SetTextureBlendMode(a.tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(a.tex, SDL_SCALEMODE_NEAREST);
            }
            SDL_DestroySurface(atlas);
        }

        for (SDL_Surface* s : glyphs)
            if (s) SDL_DestroySurface(s);

        fthb::close(font);
    }
};

static TextEngine g_text;

static void drawTextTL(FontSlot f, const char* s, float xdp, float ydp, Color c, float spacingDp = 0.0f) {
    g_text.drawPx(f, s, PX(xdp), PX(ydp), c, PX(spacingDp));
}

static void drawTextC(FontSlot f, const char* s, float cxdp, float cydp, Color c, float spacingDp = 0.0f) {
    float w = g_text.widthDp(f, s, spacingDp);
    float h = g_text.heightDp(f);
    drawTextTL(f, s, cxdp - w / 2.0f, cydp - h / 2.0f, c, spacingDp);
}

// =====================================================================
//  ENGINE STATE
// =====================================================================

struct EngineView {
    std::string raw;                    // rawText mirror
    std::vector<std::string> hist;      // typedHistory mirror
    std::string cur;                    // currentTyped mirror

    bool started = false;
    bool submitted = false;
    int remainSec = CFG_DURATION_MIN * 60;

    double lastTick = 0.0;
    double lastStats = 0.0;

    int wpm = 0;
    int acc = 100;
};

static EngineView E;
static TypingBackend::Attempt g_att;
static bool sOpen = false;
static bool sQuit = false;
static bool sSubmitted = false;
static SDL_Window* gEmbedWin = nullptr;
static int gEmbedW = 1280, gEmbedH = 720;
static double g_real = 0.0;     // real time in seconds
static float g_time = 0.0f;     // animation time (seconds)
static float g_dt = 0.016f;

static std::string g_sourceText;
static std::vector<std::string> g_words;

static int g_fs = DEFAULT_FS;   // current font size (dp)

// small UI-feedback values (decay over time)
static float g_keyPulse = 0.0f;
static float g_errPulse = 0.0f;
static float g_fontFlash = 0.0f;
static float g_layoutFade = 1.0f;   // dips briefly when the layout changes
static float g_introT = 0.0f;

static size_t g_syncCursor = 0;
static size_t g_animTail = 0;
static bool g_seenFinger = false;
static bool g_fingerActive = false;
static SDL_FingerID g_fingerId = 0;
static bool g_softKbd = false;

static int curIdx() { return static_cast<int>(E.hist.size()); }

static void syncFromAttempt() {
    size_t c = g_att.curWord();
    size_t oldC = E.hist.size();
    E.hist.resize(c);
    size_t lo = static_cast<size_t>(std::max(0, std::min(static_cast<int>(std::min(oldC, g_syncCursor)), static_cast<int>(c)) - 2));
    for (size_t i = lo; i < c; ++i) E.hist[i] = g_att.enteredWord(i);
    g_syncCursor = c;
    E.cur = (c < g_words.size()) ? g_att.enteredWord(c) : std::string();
    E.started = g_att.started();
    E.submitted = g_att.finished();
    E.remainSec = g_att.remainingSec(g_real);
    E.wpm = g_att.netWpm(g_real);
    E.acc = g_att.accuracyPct();
}

// ---- text loading ------------------------------------------------------

static std::string normalizeText(const std::string& in) {
    static const struct { const char* from; const char* to; } map[] = {
        {"\xE2\x80\x9C", "\""}, {"\xE2\x80\x9D", "\""}, {"\xE2\x80\x98", "'"}, {"\xE2\x80\x99", "'"},
        {"\xE2\x80\x93", "-"},  {"\xE2\x80\x94", "-"},  {"\xE2\x80\xA6", "..."}, {"\xC2\xA0", " "}
    };

    std::string out;

    for (size_t i = 0; i < in.size();) {
        bool replaced = false;

        for (const auto& m : map) {
            size_t n = std::strlen(m.from);
            if (in.compare(i, n, m.from) == 0) {
                out += m.to;
                i += n;
                replaced = true;
                break;
            }
        }

        if (!replaced) out.push_back(in[i++]);
    }

    return out;
}

static std::string loadParagraph() {
    // Text now comes from the selected paragraph in the HUD paragraph list.
    return normalizeText(CFG_INJECT_TEXT);
}

static std::vector<std::string> splitWords(const std::string& s) {
    std::vector<std::string> out;
    std::string w;

    for (char c : s) {
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            if (!w.empty()) { out.push_back(w); w.clear(); }
        } else {
            w.push_back(c);
        }
    }

    if (!w.empty()) out.push_back(w);
    return out;
}

// ---- layout (RN flexWrap) ----------------------------------------------

struct WordPos {
    float x, y, w;
};

static std::vector<WordPos> g_pos;
static float g_trackH = 0.0f;
static int g_laidFs = -1;
static float g_laidW = -1.0f;

static float lineH() { return g_fs * LH; }
static float rowPitch() { return lineH() + 4.0f; }
static float wordGap() { return std::round(g_fs * 0.55f); }
static float viewportH() { return VP_PAD * 2.0f + LINES_VISIBLE * rowPitch(); }
static float stageAvail() { return V.hdp - DASHBOARD_H; }

static float wordWidthDpI(const std::string& w) {
    if (CFG_HINDI || TTS::Utils::hasNonAscii(w)) {
        return static_cast<float>(getShapedRunWord(g_wordLatin, g_wordDeva, w).totalW) / V.S;
    }
    float width = 0.0f;
    for (char c : w) width += g_text.advDp(F_WORD, c);
    return width;
}

static void layoutWords() {
    g_pos.assign(g_words.size(), WordPos{0, 0, 0});

    float contentW = V.wdp * 0.8f;   // viewport has 10% padding each side
    float x = 0.0f, y = 0.0f;
    float gap = wordGap();

    for (size_t i = 0; i < g_words.size(); ++i) {
        float w = wordWidthDpI(g_words[i]);

        float outer = w + gap;

        if (x > 0.0f && x + outer > contentW) {
            x = 0.0f;
            y += rowPitch();
        }

        g_pos[i] = WordPos{x, y, w};
        x += outer;
    }

    g_trackH = g_words.empty() ? 0.0f : (g_pos.back().y + rowPitch());
    g_laidFs = g_fs;
    g_laidW = V.wdp;
}

// ---- smooth followers (springs) -------------------------------------------

struct WordAnim {
    float r = INK.r, g = INK.g, b = INK.b;
    float flash = 0.0f;
    bool flashGood = true;
};

static std::vector<WordAnim> g_wa;

static Spring g_cam;                       // scroll offset (dp)
static Spring g_focusY;                    // smoothed y of the active line (for the fade)
static Spring g_hlX, g_hlY, g_hlW;         // active-word highlight / underline
static Spring g_caretX;                    // input caret
static Spring g_inScroll;                  // input strip horizontal scroll
static bool g_snapFollowers = true;

static int g_lastCur = 0;

static float camTarget() {
    if (g_pos.empty()) return 0.0f;

    int idx = std::min(curIdx(), static_cast<int>(g_pos.size()) - 1);
    float rp = rowPitch();

    // Put the active line in the 3rd row: 2 lines above, 2 lines below.
    float ideal = g_pos[idx].y - FOCUS_ROW * rp;
    float maxScroll = std::max(0.0f, g_trackH - LINES_VISIBLE * rp);

    return std::max(0.0f, std::min(maxScroll, ideal));
}

// ---- stats ---------------------------------------------------------------

static void calcStats() {
    syncFromAttempt();
}

// ---- submit (routes directly to unified TypingBackend + Slate Indigo ReviewPage) ----

static void handleSubmit(bool timedOut = false) {
    if (sSubmitted) return;
    sSubmitted = true;
    g_att.finish(g_real, timedOut);
    syncFromAttempt();

    TypingBackend::SessionResult sr = TypingBackend::commitSessionResult(g_att, g_real, timedOut);
    ReviewPage::Embed::open(gEmbedWin, g_rd, gEmbedW, gEmbedH, sr, true);
    sQuit = true;
}

// forward
static void resetAnimState();

static void typeText(const std::string& add) {
    if (E.submitted || add.empty()) return;
    bool wasStarted = g_att.started();
    if (!g_att.typeToken(add, g_real)) return;
    if (!wasStarted && g_att.started()) {
        E.lastTick = g_real;
        E.lastStats = g_real;
    }
    if (g_att.liveError()) g_errPulse = 1.0f;
    g_keyPulse = 1.0f;
    syncFromAttempt();
    if (g_att.finished()) handleSubmit(false);
}

static void typeChar(char c) {
    if (E.submitted || c < 32 || c > 126) return;
    if (CFG_HINDI) {
        if (c == ' ') { typeText(" "); return; }
        if (c == 'z' || c == 'Z') return;  // intentionally unmapped in universal Hindi INSCRIPT keymap
        typeText(HindiKeymap::mapChar(std::string(1, c), true));
        return;
    }
    typeText(std::string(1, c));
}

static void doBackspace() {
    if (E.submitted || !CFG_USE_BACKSPACE) return;
    if (!g_att.backspace(g_real)) return;
    g_keyPulse = 0.6f;
    syncFromAttempt();
}

static bool keyToChar(SDL_Keycode k, SDL_Keymod mod, char& out) {
    if (mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI)) return false;

    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    bool caps = (mod & SDL_KMOD_CAPS) != 0;

    if (k >= SDLK_A && k <= SDLK_Z) {
        char c = static_cast<char>('a' + (k - SDLK_A));
        out = (shift != caps) ? static_cast<char>(c - 32) : c;
        return true;
    }

    if (k >= SDLK_0 && k <= SDLK_9) {
        static const char shifted[] = ")!@#$%^&*(";
        out = shift ? shifted[k - SDLK_0] : static_cast<char>('0' + (k - SDLK_0));
        return true;
    }

    if (k >= SDLK_KP_1 && k <= SDLK_KP_9) { out = static_cast<char>('1' + (k - SDLK_KP_1)); return true; }

    switch (k) {
    case SDLK_SPACE:        out = ' '; return true;
    case SDLK_KP_0:         out = '0'; return true;
    case SDLK_MINUS:        out = shift ? '_' : '-'; return true;
    case SDLK_EQUALS:       out = shift ? '+' : '='; return true;
    case SDLK_LEFTBRACKET:  out = shift ? '{' : '['; return true;
    case SDLK_RIGHTBRACKET: out = shift ? '}' : ']'; return true;
    case SDLK_BACKSLASH:    out = shift ? '|' : '\\'; return true;
    case SDLK_SEMICOLON:    out = shift ? ':' : ';'; return true;
    case SDLK_APOSTROPHE:        out = shift ? '"' : '\''; return true;
    case SDLK_GRAVE:    out = shift ? '~' : '`'; return true;
    case SDLK_COMMA:        out = shift ? '<' : ','; return true;
    case SDLK_PERIOD:       out = shift ? '>' : '.'; return true;
    case SDLK_SLASH:        out = shift ? '?' : '/'; return true;
    case SDLK_KP_PERIOD:    out = '.'; return true;
    case SDLK_KP_PLUS:      out = '+'; return true;
    case SDLK_KP_MINUS:     out = '-'; return true;
    case SDLK_KP_MULTIPLY:  out = '*'; return true;
    case SDLK_KP_DIVIDE:    out = '/'; return true;
    default: return false;
    }
}

// ---- font size (port of scaleFont) -------------------------------------------

static float estimateStageNeed(int fs) {
    float lineH2 = fs * LH;
    return VP_PAD * 2.0f + LINES_VISIBLE * (lineH2 + 4.0f) + 2.0f + (lineH2 + 20.0f);
}

static void scaleFont(int delta) {
    int nfs;

    if (delta > 0) {
        nfs = std::min(40, g_fs + delta);
        if (estimateStageNeed(nfs) > stageAvail()) return;   // would touch the dashboard
    } else {
        nfs = std::max(16, g_fs + delta);
    }

    if (nfs == g_fs) return;

    g_fs = nfs;
    AppPrefs::update([](AppPrefs::State& p) { p.ttsCustomFontSize = g_fs; });
    g_text.buildWord(g_fs);
    layoutWords();

    g_fontFlash = 1.0f;
    g_layoutFade = 0.35f;   // words fade back in after the reflow
}

// =====================================================================
//  BUTTONS
// =====================================================================

enum BtnId {
    B_NONE = -1,
    B_FONT_MINUS, B_FONT_PLUS, B_SWITCH, B_QUIT, B_SUBMIT,
    B_COUNT
};

struct Btn {
    int id;
    SDL_Rect r;
};

static std::vector<Btn> g_btns;
static int g_pressed = B_NONE;
static float g_press[B_COUNT] = {};

static void addBtn(int id, SDL_Rect r) { g_btns.push_back(Btn{id, r}); }

static void addBtnMinHit(int id, SDL_Rect visual, float padXdp, float padYdp, int minHpx = 44) {
    int padY = std::max(PX(padYdp), std::max(0, (minHpx - visual.h + 1) / 2));
    int padX = std::max(0, PX(padXdp));
    addBtn(id, SDL_Rect{visual.x - padX, visual.y - padY, visual.w + 2 * padX, visual.h + 2 * padY});
}

static int hitBtn(int x, int y) {
    for (int i = static_cast<int>(g_btns.size()) - 1; i >= 0; --i)
        if (inside(x, y, g_btns[i].r)) return g_btns[i].id;
    return B_NONE;
}

static SDL_Rect expandDp(SDL_Rect r, float dp) {
    int d = PX(dp);
    return SDL_Rect{r.x - d, r.y - d, r.w + 2 * d, r.h + 2 * d};
}

// shrink a rect toward its center (press animation)
static SDL_Rect pressScale(SDL_Rect r, float p) {
    int dx = static_cast<int>(std::lround(r.w * 0.06f * p / 2.0f));
    int dy = static_cast<int>(std::lround(r.h * 0.06f * p / 2.0f));
    return SDL_Rect{r.x + dx, r.y + dy, r.w - 2 * dx, r.h - 2 * dy};
}

// =====================================================================
//  ANIMATION STATE UPDATE
// =====================================================================

// rolling timer digits
static char g_tCur[8] = "02:00";
static char g_tPrev[8] = "02:00";
static float g_tRoll[8] = {1, 1, 1, 1, 1, 1, 1, 1};

// counting numbers
static float g_dispWpm = 0.0f, g_dispAcc = 100.0f;
static float g_barTime = 1.0f, g_barWpm = 0.0f, g_barAcc = 1.0f;
static float g_topBar = 0.0f;       // words progress
static float g_timeUrgency = 0.0f;  // 0..1 when the clock is low

static void resetAnimState() {
    g_wa.assign(g_words.size(), WordAnim{});
    g_lastCur = 0;
    g_syncCursor = 0;
    g_animTail = 0;
    g_snapFollowers = true;

    std::snprintf(g_tCur, sizeof(g_tCur), "%02d:%02d", CFG_DURATION_MIN, 0);
    std::memcpy(g_tPrev, g_tCur, sizeof(g_tPrev));
    for (float& r : g_tRoll) r = 1.0f;

    g_dispWpm = 0.0f;
    g_dispAcc = 100.0f;
    g_barTime = 1.0f;
    g_barWpm = 0.0f;
    g_barAcc = 1.0f;
    g_topBar = 0.0f;
    g_timeUrgency = 0.0f;
    g_keyPulse = g_errPulse = 0.0f;
}

static bool isWordCorrect(const std::string& typed, const std::string& target) { return typed == target; }

static bool startsWith(const std::string& s, const std::string& prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

static void updateAnimations(float dt) {
    g_dt = dt;

    g_introT = std::min(1.0f, g_introT + dt / 0.8f);
    g_keyPulse = std::max(0.0f, g_keyPulse - dt * 5.0f);
    g_errPulse = std::max(0.0f, g_errPulse - dt * 3.5f);
    g_fontFlash = std::max(0.0f, g_fontFlash - dt * 2.5f);
    g_layoutFade = std::min(1.0f, g_layoutFade + dt * 4.0f);

    if (g_pos.empty() || g_wa.size() != g_words.size()) return;

    int cur = curIdx();
    int idx = std::min(cur, static_cast<int>(g_pos.size()) - 1);

    // ---- camera + focus ----
    float ct = camTarget();
    float fy = g_pos[idx].y;

    // the highlight follows the active word
    float hx = g_pos[idx].x, hw = g_pos[idx].w;

    if (g_snapFollowers) {
        g_cam = Spring{ct, 0.0f};
        g_focusY = Spring{fy, 0.0f};
        g_hlX = Spring{hx, 0.0f};
        g_hlY = Spring{fy, 0.0f};
        g_hlW = Spring{hw, 0.0f};
        g_snapFollowers = false;
    } else {
        springStep(g_cam, ct, 11.0f, dt);       // smooth line scrolling
        springStep(g_focusY, fy, 11.0f, dt);
        springStep(g_hlX, hx, 26.0f, dt);       // underline glides word to word
        springStep(g_hlW, hw, 26.0f, dt);
        springStep(g_hlY, fy, 18.0f, dt);
    }

    // ---- flash on committed words ----
    if (cur > g_lastCur) {
        for (int i = g_lastCur; i < cur && i < static_cast<int>(g_wa.size()); ++i) {
            g_wa[i].flash = 1.0f;
            g_wa[i].flashGood = isWordCorrect(E.hist[i], g_words[i]);
        }
    }
    g_lastCur = cur;

    // ---- word colors ease toward their target (bounded window) ----
    bool liveError = CFG_HL_WRONG && !E.cur.empty() && cur < static_cast<int>(g_words.size()) &&
                     !startsWith(g_words[cur], E.cur);

    if (static_cast<size_t>(std::max(0, cur - 2)) < g_animTail) g_animTail = static_cast<size_t>(std::max(0, cur - 2));
    const size_t iEnd = std::min(g_words.size(), static_cast<size_t>(cur) + 28);
    const size_t settleBound = static_cast<size_t>(std::max(0, cur - 24));
    const float k = 1.0f - std::exp(-16.0f * dt);
    for (size_t i = g_animTail; i < iEnd; ++i) {
        Color tc = INK;

        if (static_cast<int>(i) < cur) {
            bool ok = isWordCorrect(E.hist[i], g_words[i]);
            if (ok && CFG_CL_CORRECT) tc = GREEN;
            else if (!ok && CFG_CL_WRONG) tc = RED;
        } else if (static_cast<int>(i) == cur && liveError) {
            tc = RED;
        }

        WordAnim& w = g_wa[i];
        w.r += (tc.r - w.r) * k;
        w.g += (tc.g - w.g) * k;
        w.b += (tc.b - w.b) * k;
        w.flash = std::max(0.0f, w.flash - dt * 2.4f);
        if (i == g_animTail && i < settleBound && w.flash <= 0.001f &&
            std::fabs(w.r - tc.r) < 0.6f && std::fabs(w.g - tc.g) < 0.6f && std::fabs(w.b - tc.b) < 0.6f) {
            w.r = tc.r; w.g = tc.g; w.b = tc.b; w.flash = 0.0f;
            ++g_animTail;
        }
    }

    // ---- timer digits (rolling) ----
    char now[24];
    int rs = std::max(0, std::min(5999, E.remainSec));
    std::snprintf(now, sizeof(now), "%02d:%02d", rs / 60, rs % 60);

    for (int i = 0; i < 5; ++i) {
        if (now[i] != g_tCur[i]) {
            g_tPrev[i] = g_tCur[i];
            g_tCur[i] = now[i];
            g_tRoll[i] = 0.0f;
        }
        g_tRoll[i] = std::min(1.0f, g_tRoll[i] + dt / 0.30f);
    }

    // ---- counting numbers + progress bars ----
    g_dispWpm = approach(g_dispWpm, static_cast<float>(E.wpm), 9.0f, dt);
    g_dispAcc = approach(g_dispAcc, static_cast<float>(E.acc), 9.0f, dt);

    float total = std::max(1.0f, static_cast<float>(CFG_DURATION_MIN * 60));
    g_barTime = approach(g_barTime, clamp01(E.remainSec / total), 6.0f, dt);
    g_barWpm = approach(g_barWpm, clamp01(E.wpm / 100.0f), 6.0f, dt);
    g_barAcc = approach(g_barAcc, clamp01(E.acc / 100.0f), 6.0f, dt);

    float urgencyTarget = (E.started && E.remainSec <= 30) ? 1.0f : 0.0f;
    g_timeUrgency = approach(g_timeUrgency, urgencyTarget, 4.0f, dt);

    float prog = g_words.empty() ? 0.0f : clamp01(static_cast<float>(cur) / g_words.size());
    g_topBar = approach(g_topBar, prog, 7.0f, dt);
}

// =====================================================================
//  RENDERING - TYPING SCREEN
// =====================================================================

static float blinkOpacity() {
    return 0.65f + 0.35f * std::cos(6.2831853f * g_time);   // 1 -> 0.3 -> 1, 1s cycle
}

// One stat pill: icon, value, label, progress bar.
// Returns nothing; geometry is measured before by pillWidth().
static float pillWidth(int valueChars, const char* label) {
    float cell = g_text.advDp(F_PILL_VAL, '0');
    float valW = cell * valueChars;
    float lblW = g_text.widthDp(F_PILL_LBL, label, 1.0f);
    return 10.0f + 14.0f + 8.0f + std::max(valW, lblW) + 12.0f;
}

static void drawPillBase(float x, float y, float w, float h, Color accent, float glow) {
    if (glow > 0.01f) {
        TTS::Utils::outerHaloRoundedPx(g_rd, x * V.S, y * V.S, w * V.S, h * V.S, 11.0f * V.S,
                                       0.0f, 5.0f * V.S, accent.r, accent.g, accent.b, 0.26f * glow, true);
    }

    SDL_Rect r = RectDp(x, y, w, h);
    fillRound(r, PX(11), rgb(255, 255, 255, 24));
    TTS::Utils::strokeRoundedPx(g_rd, x * V.S, y * V.S, w * V.S, h * V.S, 11.0f * V.S,
                                std::max(1.0f, 1.0f * V.S), 255, 255, 255, 26);
}

static void drawPillBar(float x, float y, float w, float h, float frac, Color accent) {
    float bx = x + 10.0f, bw = w - 20.0f, by = y + h - 7.0f;

    fillRound(RectDp(bx, by, bw, 2.5f), PX(1.2f), rgb(255, 255, 255, 30));

    float fw = std::max(2.5f, bw * clamp01(frac));
    fillRound(RectDp(bx, by, fw, 2.5f), PX(1.2f), accent);
}

static void drawDashboard() {
    float intro = 1.0f - std::pow(1.0f - clamp01(g_introT * 1.3f), 3.0f);
    float slide = (1.0f - intro) * (DASHBOARD_H + 12.0f);

    float dashY = V.hdp - DASHBOARD_H + slide;

    // shadow above the bar (smooth feathered elevation)
    {
        float yTop = (dashY - 10.0f) * V.S, yBot = dashY * V.S;
        SDL_FColor c0{0.f, 0.f, 0.f, 0.f}, c1{0.f, 0.f, 0.f, 0.18f};
        SDL_Vertex v[4] = {{{0.f, yTop}, c0, {0, 0}}, {{(float)V.W, yTop}, c0, {0, 0}},
                           {{(float)V.W, yBot}, c1, {0, 0}}, {{0.f, yBot}, c1, {0, 0}}};
        int ids[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(g_rd, nullptr, v, 4, ids, 6);
    }

    fillGradientV(RectDp(0, dashY, V.wdp, DASHBOARD_H + 2.0f), rgb(30, 33, 40), rgb(9, 10, 13));
    fill(RectDp(0, dashY, V.wdp, 1.0f), rgb(255, 255, 255, 34));

    // slow moving accent light on the top edge (smooth continuous gradient)
    {
        float t = std::fmod(g_time * 0.18f, 1.0f);
        float cx = (-0.2f + 1.4f * t) * V.W;
        float hw = 0.18f * V.W;
        float y0 = dashY * V.S, y1 = (dashY + 1.5f) * V.S;
        SDL_FColor cZero{BLUE.r / 255.f, BLUE.g / 255.f, BLUE.b / 255.f, 0.f};
        SDL_FColor cPeak{BLUE.r / 255.f, BLUE.g / 255.f, BLUE.b / 255.f, 0.35f};
        SDL_Vertex v[6] = {
            {{cx - hw, y0}, cZero, {0, 0}}, {{cx, y0}, cPeak, {0, 0}}, {{cx + hw, y0}, cZero, {0, 0}},
            {{cx - hw, y1}, cZero, {0, 0}}, {{cx, y1}, cPeak, {0, 0}}, {{cx + hw, y1}, cZero, {0, 0}}
        };
        int ids[12] = {0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4};
        SDL_RenderGeometry(g_rd, nullptr, v, 6, ids, 12);
    }

    float cy = dashY + DASHBOARD_H / 2.0f;
    const float pillH = 40.0f;

    // ----- group widths -----
    float wTime = pillWidth(5, "TIME");
    float wWpm  = pillWidth(3, "WPM");
    float wAcc  = pillWidth(4, "ACC");
    float statsW = wTime + wWpm + wAcc + 12.0f;

    float switchW = 38.0f;
    float switchH = 28.0f;

    float minusW = g_text.widthDp(F_FONTBTN, "-") + 2.0f;
    float plusW = g_text.widthDp(F_FONTBTN, "+") + 2.0f;
    float valW = 22.0f;
    float fontRowW = 18.0f + minusW + 7.0f + valW + 7.0f + plusW;
    float fontRowH = 28.0f;
    float centerW = switchW + 10.0f + fontRowW;

    float actH = 28.0f;
    float quitW = g_text.widthDp(F_BTN, "QUIT", 0.5f) + 22.0f;
    float submitW = g_text.widthDp(F_BTN, "SUBMIT", 0.5f) + 22.0f;
    float actGap = 8.0f;
    float actionsW = quitW + actGap + submitW;
    float grpGap = 10.0f;
    float statGap = 6.0f;

    float minMargin = 6.0f;
    float maxContentW = std::max(120.0f, V.wdp - minMargin * 2.0f);
    float totalNeed = statsW + centerW + actionsW + 12.0f;
    if (totalNeed > maxContentW) {
        float over = totalNeed - maxContentW;
        float cutAct = std::min(over, 26.0f);
        quitW = std::max(40.0f, quitW - cutAct * 0.40f);
        submitW = std::max(48.0f, submitW - cutAct * 0.45f);
        actGap = std::max(4.0f, actGap - cutAct * 0.15f);
        actionsW = quitW + actGap + submitW;
        over = (statsW + centerW + actionsW + 8.0f) - maxContentW;
        if (over > 0.0f) {
            float cutStat = std::min(over, 24.0f);
            statGap = std::max(3.0f, statGap - cutStat * 0.25f);
            wTime = std::max(58.0f, wTime - cutStat * 0.30f);
            wWpm = std::max(50.0f, wWpm - cutStat * 0.22f);
            wAcc = std::max(54.0f, wAcc - cutStat * 0.23f);
            statsW = wTime + wWpm + wAcc + statGap * 2.0f;
            grpGap = std::max(4.0f, grpGap - 4.0f);
            switchW = std::max(30.0f, switchW - 6.0f);
            centerW = switchW + grpGap + fontRowW;
        }
    }

    float padX = clampf((V.wdp - (statsW + centerW + actionsW + 16.0f)) * 0.5f, minMargin, V.wdp * 0.04f);
    float contentW = std::max(10.0f, V.wdp - padX * 2.0f);
    float slack = contentW - statsW - centerW - actionsW;
    float gap = std::max(4.0f, slack / 2.0f);

    float x0 = padX;
    float x2 = padX + contentW - actionsW;
    float x1 = x0 + statsW + gap;
    if (x1 + centerW + 4.0f > x2) {
        float avail = std::max(0.0f, contentW - statsW - centerW - actionsW);
        float halfA = avail * 0.5f;
        x1 = x0 + statsW + halfA;
        x2 = x1 + centerW + halfA;
        if (x2 + actionsW > V.wdp - 4.0f) x2 = std::max(x1 + centerW + 2.0f, V.wdp - 4.0f - actionsW);
    }

    float cell = g_text.advDp(F_PILL_VAL, '0');
    float valH = g_text.heightDp(F_PILL_VAL);
    float lblH = g_text.heightDp(F_PILL_LBL);

    // ---------------- TIME pill ----------------
    {
        Color accent = mix(BLUE, RED, g_timeUrgency);
        float pulse = (E.started && E.remainSec <= 10) ? (0.5f + 0.5f * std::sin(g_time * 9.0f)) : 0.0f;

        float x = x0, y = cy - pillH / 2.0f;
        drawPillBase(x, y, wTime, pillH, accent, g_timeUrgency * (0.4f + 0.6f * pulse));

        drawSprite(SP_CLOCK, x + 10.0f, y + 6.0f, 14.0f, accent);

        float tx = x + 10.0f + 14.0f + 8.0f;
        float rowY = y + 13.0f;

        // rolling digits, clipped to the text row
        SDL_Rect clip = RectDp(tx - 1.0f, rowY - 10.5f, cell * 5.0f + 2.0f, 21.0f);
        SDL_SetRenderClipRect(g_rd, &clip);

        for (int i = 0; i < 5; ++i) {
            float cx = tx + i * cell;
            float t = easeOutCubic(g_tRoll[i]);
            float travel = 13.0f;

            Color c = accent;

            if (t >= 1.0f) {
                g_text.drawChar(F_PILL_VAL, g_tCur[i], PX(cx), PX(rowY - valH / 2.0f), c);
            } else {
                g_text.drawChar(F_PILL_VAL, g_tPrev[i], PX(cx), PX(rowY - valH / 2.0f - travel * t), scaleAlpha(c, 1.0f - t));
                g_text.drawChar(F_PILL_VAL, g_tCur[i], PX(cx), PX(rowY - valH / 2.0f + travel * (1.0f - t)), scaleAlpha(c, t));
            }
        }

        SDL_SetRenderClipRect(g_rd, nullptr);

        drawTextTL(F_PILL_LBL, "TIME", tx, y + 26.0f - lblH / 2.0f + 1.0f, rgb(214, 226, 244, 215), 1.0f);
        drawPillBar(x, y, wTime, pillH, g_barTime, accent);
    }

    // ---------------- WPM pill ----------------
    {
        float x = x0 + wTime + statGap, y = cy - pillH / 2.0f;
        Color accent = BLUE;

        drawPillBase(x, y, wWpm, pillH, accent, 0.0f);
        drawSprite(SP_BOLT, x + 10.0f, y + 6.0f, 14.0f, accent);

        float tx = x + 10.0f + 14.0f + 8.0f;
        drawTextTL(F_PILL_VAL, fmt("%d", static_cast<int>(std::lround(g_dispWpm))), tx, y + 13.0f - valH / 2.0f, accent);
        drawTextTL(F_PILL_LBL, "WPM", tx, y + 26.0f - lblH / 2.0f + 1.0f, rgb(214, 226, 244, 215), 1.0f);
        drawPillBar(x, y, wWpm, pillH, g_barWpm, accent);
    }

    // ---------------- ACC pill ----------------
    {
        float x = x0 + wTime + wWpm + statGap * 2.0f, y = cy - pillH / 2.0f;
        int accInt = static_cast<int>(std::lround(g_dispAcc));
        Color accent = accInt >= 95 ? GREEN : (accInt >= 80 ? BLUE : (accInt >= 60 ? AMBER : RED));

        drawPillBase(x, y, wAcc, pillH, accent, 0.0f);
        drawSprite(SP_TARGET, x + 10.0f, y + 6.0f, 14.0f, accent);

        float tx = x + 10.0f + 14.0f + 8.0f;
        drawTextTL(F_PILL_VAL, fmt("%d%%", accInt), tx, y + 13.0f - valH / 2.0f, accent);
        drawTextTL(F_PILL_LBL, "ACC", tx, y + 26.0f - lblH / 2.0f + 1.0f, rgb(214, 226, 244, 215), 1.0f);
        drawPillBar(x, y, wAcc, pillH, g_barAcc, accent);
    }

    // ---------------- mode switch icon pill (replaces ambient slot) ----------------
    {
        float sy = cy - switchH / 2.0f;
        SDL_Rect r = RectDp(x1, sy, switchW, switchH);
        addBtn(B_SWITCH, expandDp(r, 6.0f));

        float p = g_press[B_SWITCH];
        SDL_Rect d = pressScale(r, p);

        Color border = rgb(148, 178, 224, 96);
        panel(d, PX(9), mix(rgb(30, 36, 52), rgb(20, 26, 40), p), border, std::max(1, PX(1.2f)));

        if (g_sprite[SP_SWAP]) {
            int iconPx = std::max(8, PX(16.0f * (1.0f - 0.06f * p)));
            SDL_Rect dst{d.x + (d.w - iconPx) / 2, d.y + (d.h - iconPx) / 2, iconPx, iconPx};
            SDL_SetTextureColorMod(g_sprite[SP_SWAP], WHITE.r, WHITE.g, WHITE.b);
            SDL_SetTextureAlphaMod(g_sprite[SP_SWAP], static_cast<Uint8>(235));
            blit(g_sprite[SP_SWAP], nullptr, &dst);
        }
    }

    // ---------------- font row ----------------
    {
        float fx = x1 + switchW + grpGap;
        SDL_Rect row = RectDp(fx, cy - fontRowH / 2.0f, fontRowW, fontRowH);
        fillRound(row, PX(14), rgb(255, 255, 255, 24));
        fillRound(RectDp(fx + 1, cy - fontRowH / 2.0f + 1, fontRowW - 2, fontRowH * 0.5f), PX(13), rgb(255, 255, 255, 10));

        float mx = fx + 9.0f;
        SDL_Rect minusR = RectDp(mx - 4.0f, cy - 12.0f, minusW + 8.0f, 24.0f);
        float pm = g_press[B_FONT_MINUS];
        if (pm > 0.01f) fillRound(pressScale(minusR, pm), PX(10), rgb(255, 255, 255, static_cast<Uint8>(40 * pm)));
        drawTextC(F_FONTBTN, "-", mx + minusW / 2.0f, cy, WHITE);
        addBtn(B_FONT_MINUS, expandDp(minusR, 4.0f));

        float vx = mx + minusW + 7.0f;
        Color fc = mix(rgb(241, 245, 249, 240), BLUE, g_fontFlash);
        drawTextC(F_FONTVAL, fmt("%d", g_fs), vx + valW / 2.0f, cy, fc);

        float plx = vx + valW + 7.0f;
        SDL_Rect plusR = RectDp(plx - 4.0f, cy - 12.0f, plusW + 8.0f, 24.0f);
        float pp = g_press[B_FONT_PLUS];
        if (pp > 0.01f) fillRound(pressScale(plusR, pp), PX(10), rgb(255, 255, 255, static_cast<Uint8>(40 * pp)));
        drawTextC(F_FONTBTN, "+", plx + plusW / 2.0f, cy, WHITE);
        addBtn(B_FONT_PLUS, expandDp(plusR, 4.0f));
    }

    // ---------------- QUIT / SUBMIT ----------------
    auto actionButton = [&](int id, float x, float w, const char* label, Color base) {
        SDL_Rect r = RectDp(x, cy - actH / 2.0f, w, actH);
        addBtnMinHit(id, r, 2.0f, 8.0f, 44);

        float p = g_press[id];
        SDL_Rect d = pressScale(r, p);

        fillRound(d, PX(8), mix(base, rgb(0, 0, 0), 0.25f * p));
        TTS::Utils::strokeRoundedPx(g_rd, static_cast<float>(d.x), static_cast<float>(d.y),
                                    static_cast<float>(d.w), static_cast<float>(d.h),
                                    static_cast<float>(PX(8)), std::max(1.0f, V.S),
                                    255, 255, 255, 28);

        float tw = g_text.widthDp(F_BTN, label, 0.5f);
        float th = g_text.heightDp(F_BTN);
        g_text.drawPx(F_BTN, label, d.x + (d.w - PX(tw)) / 2, d.y + (d.h - PX(th)) / 2, WHITE, PX(0.5f));
    };

    actionButton(B_QUIT, x2, quitW, "QUIT", rgb(192, 57, 43));
    actionButton(B_SUBMIT, x2 + quitW + actGap, submitW, "SUBMIT", BLUE);
}

static void drawTypingScreen() {
    // background: white with a very light cool tint toward the bottom
    fillGradientV(SDL_Rect{0, 0, V.W, V.H}, rgb(255, 255, 255), rgb(247, 249, 252));

    float intro = 1.0f - std::pow(1.0f - clamp01(g_introT * 1.4f), 3.0f);
    float lh = lineH();
    float rp = rowPitch();
    float vpH = viewportH();
    float blink = blinkOpacity();

    int cur = curIdx();
    bool liveError = CFG_HL_WRONG && !E.cur.empty() && cur < static_cast<int>(g_words.size()) &&
                     !startsWith(g_words[cur], E.cur);

    float wordsAlpha = intro * g_layoutFade;
    float introShift = (1.0f - intro) * 14.0f;

    // ---------- viewport ----------
    SDL_Rect vp = RectDp(0, 0, V.wdp, vpH);
    SDL_SetRenderClipRect(g_rd, &vp);

    float padLeft = V.wdp * 0.10f;
    float glyphOff = (lh - g_text.heightDp(F_WORD)) / 2.0f;
    float underlineTop = std::round((lh - g_fs) / 2.0f + g_fs * 1.05f);

    auto screenTop = [&](float trackY) { return VP_PAD + trackY - g_cam.x + introShift; };

    // ---- active word highlight (glides between words) ----
    if (CFG_HL_RUNNING && cur < static_cast<int>(g_words.size())) {
        float top = screenTop(g_hlY.x);
        Color hc = liveError ? RED : BLUE;
        fillRound(RectDp(padLeft + g_hlX.x - 6.0f, top + 4.0f, g_hlW.x + 12.0f, lh - 8.0f), PX(9),
                  withAlpha(hc, (liveError ? 0.10f : 0.08f) * wordsAlpha));
    }

    // ---- words (binary search first visible row + break below viewport) ----
    const float minVisY = g_cam.x - VP_PAD - introShift - lh - 2.0f;
    auto itStart = std::lower_bound(g_pos.begin(), g_pos.end(), minVisY,
                                    [](const WordPos& wp, float y) { return wp.y < y; });
    size_t startIdx = static_cast<size_t>(std::distance(g_pos.begin(), itStart));
    for (size_t i = startIdx; i < g_words.size(); ++i) {
        const WordPos& p = g_pos[i];

        float top = screenTop(p.y);
        if (top > vpH) break;
        if (top + lh < 0.0f) continue;

        const WordAnim& wa = g_wa[i];

        // committed word flash
        if (wa.flash > 0.01f) {
            Color fc = wa.flashGood ? GREEN : RED;
            fillRound(RectDp(padLeft + p.x - 6.0f, top + 4.0f, p.w + 12.0f, lh - 8.0f), PX(9),
                      withAlpha(fc, 0.20f * wa.flash * wordsAlpha));
        }

        // distance (in lines) from the smoothed active line -> gentle focus emphasis without washing out text
        float dist = std::fabs(p.y - g_focusY.x) / rp;
        float rowAlpha = clampf(1.0f - 0.06f * dist, 0.78f, 1.0f) * wordsAlpha;

        bool isActive = static_cast<int>(i) == cur;

        int x = PX(padLeft + p.x);
        int y = PX(top + glyphOff);

        if (CFG_HINDI || TTS::Utils::hasNonAscii(g_words[i])) {
            int baseOff = wordBaselineOffsetPx(g_wordLatin, g_wordDeva, PX(lh));
            float baselineY = std::round(top * V.S + static_cast<float>(baseOff));
            if (isActive) {
                drawShapedActiveTarget(g_wordLatin, g_wordDeva, g_words[i], E.cur,
                                       static_cast<float>(x), baselineY, rowAlpha);
            } else {
                Color c = {static_cast<Uint8>(wa.r), static_cast<Uint8>(wa.g), static_cast<Uint8>(wa.b), 255};
                drawShapedRunWord(g_wordLatin, g_wordDeva, g_words[i],
                                  static_cast<float>(x), baselineY, scaleAlpha(c, rowAlpha));
            }
        } else if (isActive) {
            // per-letter feedback: typed correct letters blue, wrong letters red
            for (size_t j = 0; j < g_words[i].size(); ++j) {
                Color c = INK;
                if (j < E.cur.size()) c = (E.cur[j] == g_words[i][j]) ? mix(BLUE, INK, 0.25f) : RED;
                x += g_text.drawChar(F_WORD, g_words[i][j], x, y, scaleAlpha(c, rowAlpha));
            }
        } else {
            Color c = {static_cast<Uint8>(wa.r), static_cast<Uint8>(wa.g), static_cast<Uint8>(wa.b), 255};
            for (char ch : g_words[i]) x += g_text.drawChar(F_WORD, ch, x, y, scaleAlpha(c, rowAlpha));
        }
    }

    // ---- underline of the active word ----
    if (CFG_HL_RUNNING && cur < static_cast<int>(g_words.size())) {
        float top = screenTop(g_hlY.x);
        Color uc = liveError ? RED : BLUE;
        fillRound(RectDp(padLeft + g_hlX.x, top + underlineTop, g_hlW.x, 3.0f), PX(1.5f),
                  scaleAlpha(uc, (0.55f + 0.45f * blink) * wordsAlpha));
    }

    // ---- soft fade at the top and bottom edge ----
    {
        int fh = PX(16.0f);
        fillGradientV(SDL_Rect{0, 0, V.W, fh}, rgb(255, 255, 255, 255), rgb(255, 255, 255, 0));
        fillGradientV(SDL_Rect{0, PX(vpH) - fh, V.W, fh}, rgb(255, 255, 255, 0), rgb(255, 255, 255, 255));
    }

    SDL_SetRenderClipRect(g_rd, nullptr);

    // ---------- top progress bar ----------
    {
        fill(RectDp(0, 0, V.wdp, 3.0f), rgb(0, 0, 0, 10));
        float w = V.wdp * g_topBar;
        if (w > 0.5f) {
            fillRound(RectDp(0, 0, w, 3.0f), PX(1.5f), BLUE);
            fillRound(RectDp(std::max(0.0f, w - 24.0f), 0, std::min(24.0f, w), 3.0f), PX(1.5f), withAlpha(WHITE, 0.45f));
        }
    }

    // ---------- separator ----------
    fill(RectDp(0, vpH, V.wdp, 2.0f), rgb(238, 240, 244));

    // ---------- input area ----------
    float inTop = vpH + 2.0f;
    float inH = std::max(lh + 20.0f, V.hdp - DASHBOARD_H - inTop);

    fillGradientV(RectDp(0, inTop, V.wdp, inH), rgb(248, 249, 251), rgb(240, 243, 247));
    fill(RectDp(0, inTop, V.wdp, 1.0f), rgb(0, 0, 0, 8));

    float inPadX = V.wdp * 0.05f;

    // left bar: pulses on every key, flashes red on a wrong key
    {
        float barH = std::min(inH * 0.8f, lh + 14.0f);
        float barY = inTop + (inH - barH) * 0.5f;
        Color bc = mix(mix(BLUE, WHITE, 0.25f * g_keyPulse), RED, g_errPulse);
        float glow = std::max(g_keyPulse * 0.5f, g_errPulse * 0.7f);
        if (glow > 0.02f) fillRound(expandDp(RectDp(inPadX, barY, 6.0f, barH), 3.0f), PX(6.0f),
                                    withAlpha(bc, 0.25f * glow));
        fillRound(RectDp(inPadX, barY, 6.0f, barH), PX(3.0f), bc);
    }

    // text of the current line: committed words of that line + what is typed now
    struct WordChunk {
        int idx;
        bool isCur;
        Color col;
        float wDp;
    };
    static std::vector<WordChunk> chunks;
    chunks.clear();

    if (cur < static_cast<int>(g_pos.size())) {
        float curY = g_pos[cur].y;
        int first = cur;
        while (first > 0 && std::fabs(g_pos[first - 1].y - curY) <= 0.01f) --first;
        for (int i = first; i <= cur; ++i) {
            if (i == cur) {
                chunks.push_back({i, true, INK, 0.0f});
            } else {
                bool ok = isWordCorrect(E.hist[i], g_words[i]);
                Color c = ok ? mix(GREEN, INK, 0.35f) : mix(RED, INK, 0.2f);
                chunks.push_back({i, false, c, 0.0f});
            }
        }
    }

    float textX = inPadX + 6.0f + 16.0f;
    float viewW = V.wdp - inPadX * 2.0f - 6.0f - 16.0f;
    float spaceAdvDp = g_text.advDp(F_WORD, ' ');

    auto measureChunkDp = [&](const std::string& s) -> float {
        if (s.empty()) return 0.0f;
        if (CFG_HINDI || TTS::Utils::hasNonAscii(s)) {
            return static_cast<float>(getShapedRunWord(g_wordLatin, g_wordDeva, s).totalW) / V.S;
        }
        float w = 0.0f;
        for (char c : s) w += g_text.advDp(F_WORD, c);
        return w;
    };

    float textW = 0.0f;
    for (WordChunk& wc : chunks) {
        if (wc.isCur) {
            wc.wDp = measureChunkDp(E.cur);
            textW += wc.wDp;
        } else {
            wc.wDp = measureChunkDp(E.hist[wc.idx]);
            textW += wc.wDp + spaceAdvDp;
        }
    }

    float contentW = textW + 2.0f + 3.0f;
    float scrollTarget = std::max(0.0f, contentW - viewW);

    if (g_snapFollowers) {
        g_inScroll = Spring{scrollTarget, 0.0f};
        g_caretX = Spring{textW, 0.0f};
    } else {
        springStep(g_inScroll, scrollTarget, 28.0f, g_dt);
        springStep(g_caretX, textW, 34.0f, g_dt);
    }

    SDL_Rect inClip = RectDp(textX, inTop, viewW, inH);
    SDL_SetRenderClipRect(g_rd, &inClip);

    {
        float xDp = textX - g_inScroll.x;
        int yAscii = PX(inTop + (inH - lh) / 2.0f + glyphOff);
        float baselineDeva = std::round((inTop + (inH - lh) / 2.0f) * V.S +
                                        static_cast<float>(wordBaselineOffsetPx(g_wordLatin, g_wordDeva, PX(lh))));

        for (const WordChunk& wc : chunks) {
            if (wc.isCur) {
                if (CFG_HINDI || TTS::Utils::hasNonAscii(E.cur)) {
                    std::string tgt = (wc.idx < static_cast<int>(g_words.size())) ? g_words[wc.idx] : "";
                    drawShapedTypedInput(g_wordLatin, g_wordDeva, E.cur, tgt, xDp * V.S, baselineDeva, intro);
                } else {
                    int xPx = PX(xDp);
                    for (size_t j = 0; j < E.cur.size(); ++j) {
                        bool ok = j < g_words[wc.idx].size() && E.cur[j] == g_words[wc.idx][j];
                        xPx += g_text.drawChar(F_WORD, E.cur[j], xPx, yAscii, scaleAlpha(ok ? INK : RED, intro));
                    }
                }
                xDp += wc.wDp;
            } else {
                const std::string& hw = E.hist[wc.idx];
                if (!hw.empty()) {
                    if (CFG_HINDI || TTS::Utils::hasNonAscii(hw)) {
                        drawShapedRunWord(g_wordLatin, g_wordDeva, hw, xDp * V.S, baselineDeva, scaleAlpha(wc.col, intro));
                    } else {
                        int xPx = PX(xDp);
                        for (char ch : hw) xPx += g_text.drawChar(F_WORD, ch, xPx, yAscii, scaleAlpha(wc.col, intro));
                    }
                    xDp += wc.wDp;
                }
                xDp += spaceAdvDp;
            }
        }

        float curH = g_fs * 1.2f;
        float caretOp = std::min(1.0f, blink + g_keyPulse * 0.6f);
        SDL_Rect cursor = RectDp(textX - g_inScroll.x + g_caretX.x + 2.0f, inTop + (inH - curH) / 2.0f, 3.0f, curH);
        fillRound(cursor, PX(2.0f), scaleAlpha(mix(BLUE, RED, g_errPulse), caretOp * intro));

        // hint before the first key
        if (!E.started && E.hist.empty() && E.cur.empty()) {
            float pulse = 0.45f + 0.35f * std::sin(g_time * 2.6f);
            float hh = g_text.heightDp(F_HINT);
            drawTextTL(F_HINT, "Start typing to begin...", textX + 14.0f, inTop + (inH - hh) / 2.0f,
                       withAlpha(rgb(90, 100, 115), pulse * intro));
        }
    }

    SDL_SetRenderClipRect(g_rd, nullptr);

    // ---------- dashboard ----------
    drawDashboard();
}

// ================= Embed API (added for Home & Unified Backend integration) =================
static bool gFirstLayout = true;
static float gLastScale = -1.0f;

static void activate(int id) {
    switch (id) {
    case B_FONT_MINUS: scaleFont(-2); break;
    case B_FONT_PLUS:  scaleFont(2); break;
    case B_SWITCH:     TTS::requestSwitchMode(); break;
    case B_QUIT:       sQuit = true; break;
    case B_SUBMIT:     handleSubmit(false); break;
    default: break;
    }
}

void initSession(SDL_Window* win, SDL_Renderer* rd, int fw, int fh,
                 int durationMin, bool useBackspace, bool hlRunning,
                 bool hlWrong, bool clCorrect, bool clWrong,
                 const std::string& language, const std::string& topic,
                 const std::string& playerName, const std::string& text) {
    CFG_DURATION_MIN  = std::max(1, durationMin);
    CFG_USE_BACKSPACE = useBackspace;
    CFG_HL_RUNNING    = hlRunning;
    CFG_HL_WRONG      = hlWrong;
    CFG_CL_CORRECT    = clCorrect;
    CFG_CL_WRONG      = clWrong;
    CFG_HINDI         = (language == "hi");
    CFG_TOPIC         = topic;
    CFG_PLAYER_NAME   = playerName;
    CFG_INJECT_TEXT   = text;

    gEmbedWin = win;
    g_rd = rd;
    g_boundRd = rd;
    gEmbedW = std::max(64, fw);
    gEmbedH = std::max(64, fh);
    V.W = gEmbedW; V.H = gEmbedH;
    V.S = std::max(0.80f, std::min(static_cast<float>(V.H) / 380.0f, static_cast<float>(V.W) / 620.0f));
    V.wdp = V.W / V.S;
    V.hdp = V.H / V.S;
    g_fs = std::clamp(AppPrefs::get().ttsCustomFontSize, 16, 40);
    while (g_fs > 16 && estimateStageNeed(g_fs) > stageAvail()) g_fs -= 2;
    g_btns.clear();
    g_pressed = B_NONE;
    for (float& p : g_press) p = 0.0f;
    g_syncCursor = 0;
    g_animTail = 0;
    g_seenFinger = false;
    g_fingerActive = false;
    g_softKbd = false;

    SDL_SetRenderDrawBlendMode(g_rd, SDL_BLENDMODE_BLEND);
    if (win) {
        if (USE_TEXT_INPUT_EVENTS) SDL_StartTextInput(win);
        else SDL_StopTextInput(win);
    }
    if (!fthb::init()) { sOpen = false; return; }
    static Uint64 freq = SDL_GetPerformanceFrequency();
    g_real = (double)SDL_GetPerformanceCounter() / (double)freq;

    g_sourceText = loadParagraph();
    g_words = splitWords(g_sourceText);
    if (g_words.empty()) g_words.push_back("The");

    TypingBackend::AttemptConfig bcfg;
    bcfg.kind = TypingBackend::EngineKind::Custom;
    bcfg.language = language;
    bcfg.difficulty = "standard";
    bcfg.topic = topic;
    bcfg.paragraphText = text;
    bcfg.durationMin = CFG_DURATION_MIN;
    bcfg.useBackspace = useBackspace;
    bcfg.backspaceWordLock = false;
    bcfg.loopWords = false;
    bcfg.charStreamSkipMode = false;
    bcfg.finishOnExactLastWord = true;
    bcfg.highlightRunning = hlRunning;
    bcfg.highlightWrong = hlWrong;
    bcfg.colorCorrect = clCorrect;
    bcfg.colorWrong = clWrong;
    g_att.init(bcfg, g_words);

    E = EngineView();
    E.lastTick = E.lastStats = g_real;
    syncFromAttempt();
    resetAnimState();
    bakeSprites();
    gFirstLayout = true;
    gLastScale = -1.0f;
    g_introT = 0.0f;
    sQuit = false;
    sSubmitted = false;
    sOpen = true;
}

void close() {
    if (!sOpen) return;
    if (gEmbedWin && (USE_TEXT_INPUT_EVENTS || g_softKbd)) SDL_StopTextInput(gEmbedWin);
    g_softKbd = false;
    g_text.clear();
    fthb::invalidateGlyphCache();
    for (SDL_Texture*& t : g_sprite) { if (t) { SDL_DestroyTexture(t); t = nullptr; } }
    fthb::quit();
    CFG_INJECT_TEXT.clear();
    g_sourceText.clear();
    g_words.clear();
    g_pos.clear();
    g_wa.clear();
    E.hist.clear();
    E.cur.clear();
    E.raw.clear();
    g_btns.clear();
    g_boundRd = nullptr;
    g_rd = nullptr;
    sOpen = false;
}

bool isOpen() { return sOpen; }

static void toggleSoftKeyboardOnStageTap(int y) {
    // On-screen keyboard is intentionally blocked during active typing sessions.
    (void)y;
    g_softKbd = false;
}

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    if (!sOpen) return;
    gEmbedW = std::max(64, fw); gEmbedH = std::max(64, fh);
    switch (e.type) {
    case SDL_EVENT_QUIT: sQuit = true; break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
    case SDL_EVENT_RENDER_TARGETS_RESET:
        fthb::invalidateGlyphCache(); g_text.buildAll(V.S, g_fs); bakeSprites(); break;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e.key.key;
        if (k == SDLK_ESCAPE || k == SDLK_AC_BACK) sQuit = true;
        else if (k == SDLK_BACKSPACE) doBackspace();
        else if (!USE_TEXT_INPUT_EVENTS && !e.key.repeat) { char c; if (keyToChar(e.key.key, e.key.mod, c)) typeChar(c); }
        break;
    }
    case SDL_EVENT_TEXT_INPUT:
        if (e.text.text && (USE_TEXT_INPUT_EVENTS || g_softKbd || (CFG_HINDI && TTS::Utils::hasNonAscii(e.text.text)))) {
            TTS::Utils::dispatchTextInputTokens(e.text.text, [&](const std::string& tok) { typeText(tok); });
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && !g_fingerActive && (!g_seenFinger || e.button.which != SDL_TOUCH_MOUSEID))
            g_pressed = hitBtn(static_cast<int>(lx), static_cast<int>(ly));
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT && !g_fingerActive && (!g_seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            int id = hitBtn(static_cast<int>(lx), static_cast<int>(ly));
            if (id != B_NONE && id == g_pressed) activate(id);
            g_pressed = B_NONE;
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        g_seenFinger = true;
        if (!g_fingerActive) {
            g_fingerActive = true;
            g_fingerId = e.tfinger.fingerID;
            g_pressed = hitBtn(static_cast<int>(lx), static_cast<int>(ly));
            if (g_pressed == B_NONE) toggleSoftKeyboardOnStageTap(static_cast<int>(ly));
        }
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        g_seenFinger = true;
        if (g_fingerActive && e.tfinger.fingerID == g_fingerId) {
            g_fingerActive = false;
            if (e.type == SDL_EVENT_FINGER_UP) {
                int id = hitBtn(static_cast<int>(lx), static_cast<int>(ly));
                if (id != B_NONE && id == g_pressed) activate(id);
            }
            g_pressed = B_NONE;
        }
        break;
    default: break;
    }
}

bool stepAndDraw(SDL_Renderer* rd, float dt, int fw, int fh) {
    if (!sOpen) return false;
    g_rd = rd;
    static Uint64 freq = SDL_GetPerformanceFrequency();
    Uint64 frameStart = SDL_GetPerformanceCounter();
    float clamped = std::max(0.0005f, std::min(0.05f, dt));
    g_real = (double)frameStart / (double)freq;
    g_time += clamped; if (g_time > 1000.0f) g_time -= 1000.0f;

    int W = std::max(64, fw), H = std::max(64, fh);
    gEmbedW = W; gEmbedH = H;
    V.W = W; V.H = H;
    V.S = std::max(0.80f, std::min(static_cast<float>(H) / 380.0f, static_cast<float>(W) / 620.0f));
    V.wdp = W / V.S;
    V.hdp = H / V.S;

    if (rd != g_boundRd) {
        g_boundRd = rd;
        fthb::invalidateGlyphCache();
        gLastScale = V.S;
        if (gFirstLayout) {
            while (g_fs > 16 && estimateStageNeed(g_fs) > stageAvail()) g_fs--;
            gFirstLayout = false;
        }
        g_text.buildAll(V.S, g_fs); bakeSprites(); layoutWords(); g_snapFollowers = true;
    } else if (std::fabs(V.S - gLastScale) > 0.015f) {
        gLastScale = V.S;
        if (gFirstLayout) {
            while (g_fs > 16 && estimateStageNeed(g_fs) > stageAvail()) g_fs--;
            gFirstLayout = false;
        }
        g_text.buildAll(V.S, g_fs); layoutWords(); g_snapFollowers = true;
    } else if (g_laidFs != g_fs || std::fabs(g_laidW - V.wdp) > 0.01f) {
        layoutWords();
    }

    if (!E.submitted && E.started) {
        while (g_real - E.lastTick >= 1.0) {
            E.lastTick += 1.0;
            E.remainSec = g_att.remainingSec(g_real);
            if (E.remainSec <= 0) { handleSubmit(true); break; }
        }
        if (!E.submitted && g_real - E.lastStats >= 0.25) { E.lastStats = g_real; calcStats(); }
    }

    for (int i = 0; i < B_COUNT; ++i)
        g_press[i] = approach(g_press[i], g_pressed == i ? 1.0f : 0.0f, 26.0f, clamped);
    updateAnimations(clamped);

    g_btns.clear();
    SDL_SetRenderTarget(rd, nullptr);
    SDL_SetRenderDrawBlendMode(rd, SDL_BLENDMODE_BLEND);
    SDL_SetRenderClipRect(rd, nullptr);
    drawTypingScreen();

    if (sQuit) { close(); return false; }
    return true;
}

void resetAssets() {
    fthb::invalidateGlyphCache();
    if (!sOpen || !g_rd) {
        g_text.clear();
        for (SDL_Texture*& t : g_sprite) { if (t) { SDL_DestroyTexture(t); t = nullptr; } }
        g_boundRd = nullptr;
        return;
    }
    g_boundRd = g_rd;
    g_text.buildAll(V.S, g_fs);
    bakeSprites();
}

}  // namespace Custom
}  // namespace TTS
