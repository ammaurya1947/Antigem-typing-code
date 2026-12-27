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
#include <unordered_map>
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

#include <cstdint>
#include "app_prefs.hpp"
#include "hindi_keymap.hpp"
#include "typing_backend.hpp"
#include "review_page.hpp"
#include "tts_utils.hpp"

#include <cstring>
#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace TTS {
void requestSwitchMode();

namespace Raw {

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
//  TYPING TEST (rows + sidebar)  -  C++ / SDL3 port
//
//  Same UI + logic as the React Native screen:
//    * canvas: previous row (target + what you typed), current row
//      (target with the active word in blue/bold + your input line with
//      per-letter feedback and a cursor), next row
//    * right sidebar: X, TIME, WPM, ACCURACY, Submit  (pastel pills)
//    * space with nothing typed still moves to the next word (marked wrong)
//    * Backspace on an empty input goes back to the previous word
//    * text repeats endlessly, timer starts on the first key
//    * review screen with 5 stat cards
//
//  Style: liquid-glass pills (squarish, glossy, colored glow), the TIME pill is the
//  progress bar and lives in the header bar (dark, "TYPING MAESTRO" title, lap
//  progress). Quit sits right above Submit in the sidebar (WPM / ACCURACY only).
//
//  Improvements: spring-smooth row transitions, gliding highlight,
//  rolling timer digits, counting WPM / ACC, progress bars in the pills,
//  press animations, animated review screen, adaptive row width, ...
//
//  Landscape + fullscreen. Physical keyboard only (no soft keyboard).
// =====================================================================

// ---------------------------------------------------------------------
//  SETTINGS  (these replace the router params)
// ---------------------------------------------------------------------

static int  CFG_DURATION_MIN  = 2;     // injected from HUD config
static bool CFG_HL_RUNNING    = true;  // injected from HUD config
static bool CFG_HL_WRONG      = true;  // injected from HUD config
static bool CFG_CL_CORRECT    = true;  // injected from HUD config
static bool CFG_CL_WRONG      = true;  // injected from HUD config
static bool CFG_USE_BACKSPACE = true;  // injected from HUD config
static bool CFG_HINDI         = false; // injected from HUD config ("hi")
static std::string CFG_TOPIC;          // injected paragraph topic
static std::string CFG_PLAYER_NAME;    // injected player name
static std::string CFG_INJECT_TEXT;    // injected paragraph text (no hard-coded paragraph)

// true  -> characters come from SDL text-input events (any layout, but Android may show
//          the soft keyboard). false -> built from key presses (US layout), no soft keyboard.
static const bool USE_TEXT_INPUT_EVENTS = false;

static const float REF_H      = 412.0f;   // screen height in dp
static const int   FONT_SIZE_DEFAULT = 26;
static const int   FONT_SIZE_MIN = 18;
static const int   FONT_SIZE_MAX = 34;
static int g_fontSize = FONT_SIZE_DEFAULT;                 // adjustable via the sidebar +/- control
static float LINE_H() { return g_fontSize * 1.5f; }
// (no fixed characters-per-row ceiling - rows use however many words
// actually fit the available canvas width at the current font size)
static const float SIDEBAR_W  = 90.0f;      // pills are 20% smaller -> slimmer sidebar
static const float SIDEBAR_PL = 12.0f;
static const float SIDEBAR_PR = 4.0f;     // max(insets.right, 4)
static const float CANVAS_X   = 24.0f;
static const float GLASS_R    = 9.0f;      // squarish glass pills
static const float HEADER_H   = 42.0f;     // top bar - title + the TIME pill (single row, wide)

struct Color { Uint8 r, g, b, a; };
static Color rgb(Uint8 r, Uint8 g, Uint8 b, Uint8 a = 255) { return {r, g, b, a}; }

// exact colors from the original
static const Color INK     = {26, 26, 26, 255};       // #1a1a1a
static const Color C_GREEN = {40, 167, 69, 255};      // #28a745
static const Color C_RED   = {220, 53, 69, 255};      // #dc3545
static const Color C_BLUE  = {26, 115, 232, 255};     // #1a73e8
static const Color C_WPM   = {0, 102, 204, 255};      // #0066cc
static const Color C_NAVY  = {26, 82, 118, 255};      // #1A5276
static const Color C_CANCEL = {192, 57, 43, 255};     // #c0392b
static const Color C_SUBMIT = {26, 77, 161, 255};     // #1a4da1
static const Color C_LABEL = {44, 62, 80, 255};       // #2c3e50
static const Color WHITE   = {255, 255, 255, 255};

static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ---------------- Devanagari + UTF-8 helpers (HarfBuzz shaped) ----------------
static size_t codepointCount(const std::string& s) {
    return TTS::Utils::countUtf8Codepoints(s);
}

static int cellsI(const std::string& s) {
    return static_cast<int>(codepointCount(s));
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

static float approach(float cur, float target, float rate, float dt) {
    return cur + (target - cur) * (1.0f - std::exp(-rate * dt));
}

// Critically damped spring (exact solution -> stable for any dt)
struct Spring { float x = 0.0f, v = 0.0f; };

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

// =====================================================================
//  VECTOR ICONS (baked once)  - replace the emoji / symbol glyphs
// =====================================================================

enum SpriteId { SP_X, SP_CHECK, SP_CLIP, SP_EXIT, SP_CLOCK, SP_SWAP, SP_COUNT };

struct Prim {
    int kind = 0;   // 0 rrect, 2 capsule, 3 ellipse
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

static std::vector<Prim> buildSprite(int id) {
    std::vector<Prim> v;

    auto rr = [&](float x, float y, float w, float h, float r, float thick) {
        Prim p; p.kind = 0; p.v[0] = x; p.v[1] = y; p.v[2] = w; p.v[3] = h; p.v[4] = r; p.thick = thick; v.push_back(p);
    };
    auto cap = [&](float x1, float y1, float x2, float y2, float half) {
        Prim p; p.kind = 2; p.v[0] = x1; p.v[1] = y1; p.v[2] = x2; p.v[3] = y2; p.v[4] = half; v.push_back(p);
    };
    auto ell = [&](float cx, float cy, float rx, float ry, float thick) {
        Prim p; p.kind = 3; p.v[0] = cx; p.v[1] = cy; p.v[2] = rx; p.v[3] = ry; p.thick = thick; v.push_back(p);
    };

    switch (id) {
    case SP_X:
        cap(0.24f, 0.24f, 0.76f, 0.76f, 0.09f);
        cap(0.76f, 0.24f, 0.24f, 0.76f, 0.09f);
        break;

    case SP_CHECK:
        cap(0.16f, 0.54f, 0.40f, 0.78f, 0.09f);
        cap(0.40f, 0.78f, 0.84f, 0.26f, 0.09f);
        break;

    case SP_EXIT:   // "door + arrow" (log-out style)
        cap(0.22f, 0.20f, 0.22f, 0.80f, 0.075f);
        cap(0.22f, 0.20f, 0.52f, 0.20f, 0.075f);
        cap(0.22f, 0.80f, 0.52f, 0.80f, 0.075f);
        cap(0.44f, 0.50f, 0.88f, 0.50f, 0.075f);
        cap(0.70f, 0.30f, 0.88f, 0.50f, 0.075f);
        cap(0.70f, 0.70f, 0.88f, 0.50f, 0.075f);
        break;

    case SP_CLOCK:   // static face - the ticking hand is drawn separately at runtime
        ell(0.5f, 0.5f, 0.42f, 0.42f, 0.10f);
        cap(0.5f, 0.5f, 0.5f, 0.24f, 0.045f);
        cap(0.5f, 0.5f, 0.68f, 0.58f, 0.045f);
        rr(0.42f, 0.02f, 0.16f, 0.09f, 0.03f, 0.0f);
        break;

    case SP_CLIP:
        rr(0.16f, 0.14f, 0.68f, 0.80f, 0.10f, 0.09f);
        rr(0.34f, 0.05f, 0.32f, 0.17f, 0.05f, 0.0f);
        cap(0.32f, 0.44f, 0.68f, 0.44f, 0.04f);
        cap(0.32f, 0.60f, 0.68f, 0.60f, 0.04f);
        cap(0.32f, 0.76f, 0.54f, 0.76f, 0.04f);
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
                if (p.kind == 0) {
                    d = sdRRect(x, y, p.v[0] + p.v[2] * 0.5f, p.v[1] + p.v[3] * 0.5f, p.v[2] * 0.5f, p.v[3] * 0.5f, p.v[4]);
                    if (p.thick > 0.0f) d = std::fabs(d + p.thick * 0.5f) - p.thick * 0.5f;
                } else if (p.kind == 3) {
                    d = sdEllipse(x - p.v[0], y - p.v[1], p.v[2], p.v[3]);
                    if (p.thick > 0.0f) d = std::fabs(d + p.thick * 0.5f) - p.thick * 0.5f;
                } else {
                    d = sdSegment(x, y, p.v[0], p.v[1], p.v[2], p.v[3]) - p.v[4];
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

// Soft radial glow centered at (cxdp, cydp). Continuous falloff - this is
// what replaced the old concentric-ring shadow/reflection (which read as
// hard "lines" instead of a smooth glass glow).
static void drawGlowDp(float, float, float, Color, float) {}   // glow removed (perf)

// =====================================================================
//  TEXT  (glyph atlas per font -> no per-frame texture creation)
// =====================================================================

enum FontSlot {
    F_MONO,        // 26 mono regular (target + typed text - all normal weight)
    F_TIME_V,      // 15 bold mono
    F_WPM_V,       // 17 bold mono
    F_ACC_V,       // 14 bold mono
    F_PILL_LBL,    // 6.2 bold
    F_SUBMIT,      // 10.5 bold (Quit / Submit labels)
    F_FONTBTN,     // 18 bold (the +/- font-size glyphs)
    F_MONO_HALF,   // 13 mono regular - half size, used for skipped-word dashes
    F_HINT,        // 12
    F_HEAD,        // 15 bold (header title)
    F_COUNT
};

struct FontDef { float sizeDp; int style; bool mono; };

static const FontDef FONT_DEFS[F_COUNT] = {
    {26.0f, 0,               true},    // F_MONO (placeholder size - rebuilt at runtime to g_fontSize)
    {18.0f, fthb::STYLE_BOLD,  true},    // F_TIME_V (header TIME pill)
    {17.0f, fthb::STYLE_BOLD,  true},    // F_WPM_V
    {14.0f, fthb::STYLE_BOLD,  true},    // F_ACC_V
    {7.8f,  fthb::STYLE_BOLD,  false},   // F_PILL_LBL
    {11.8f, fthb::STYLE_BOLD,  false},   // F_SUBMIT
    {18.0f, fthb::STYLE_BOLD,  false},   // F_FONTBTN
    {13.0f, 0, true},  // F_MONO_HALF (placeholder size - rebuilt at runtime to g_fontSize/2)
    {13.2f, 0,               false},   // F_HINT
    {15.0f, fthb::STYLE_BOLD,  false}    // F_HEAD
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

struct FontAtlas {
    SDL_Texture* tex = nullptr;
    int cellW = 0, cellH = 0, cols = 16;
    int gw[95] = {};
    int adv[95] = {};
    int height = 0;
};

static void rebuildUnicodeWordFonts(float scale, int fsDp) {
    g_wordShapeCache.clear();
    if (g_wordLatin) { fthb::close(g_wordLatin); g_wordLatin = nullptr; }
    if (g_wordDeva)  { fthb::close(g_wordDeva);  g_wordDeva = nullptr; }
    int px = std::max(6, static_cast<int>(std::lround(fsDp * scale)));
    g_wordLatin = loadFont(px, !CFG_HINDI);
    g_wordDeva  = fthb::openDevanagari(px);
}

static void clearUnicodeWordFonts() {
    g_wordShapeCache.clear();
    if (g_wordLatin) { fthb::close(g_wordLatin); g_wordLatin = nullptr; }
    if (g_wordDeva)  { fthb::close(g_wordDeva);  g_wordDeva = nullptr; }
}

class TextEngine {
public:
    void buildAll(float scale) {
        scale_ = scale;
        for (int i = 0; i < F_COUNT; ++i) {
            if (i == F_MONO || i == F_MONO_HALF) continue;
            buildSlot(static_cast<FontSlot>(i));
        }
        buildMono(g_fontSize);   // override F_MONO / F_MONO_HALF to the current runtime size
    }

    void buildMono(int fsDp) {
        buildSlot(F_MONO, static_cast<float>(fsDp));
        buildSlot(F_MONO_HALF, static_cast<float>(fsDp) / 2.0f);
        rebuildUnicodeWordFonts(scale_, fsDp);
    }

    void clear() {
        for (FontAtlas& a : fa_) {
            if (a.tex) SDL_DestroyTexture(a.tex);
            a = FontAtlas{};
        }
        clearUnicodeWordFonts();
    }

    float heightDp(FontSlot f) const { return fa_[f].height / scale_; }
    int heightPx(FontSlot f) const { return fa_[f].height; }

    float widthDp(FontSlot f, const char* s, float spacingDp = 0.0f) const {
        const FontAtlas& a = fa_[f];
        float w = 0.0f;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
            if (*p >= 32 && *p <= 126) w += a.adv[*p - 32] / scale_ + spacingDp;
        return w;
    }

    int advPx(FontSlot f, char c) const {
        unsigned char u = static_cast<unsigned char>(c);
        return (u >= 32 && u <= 126) ? fa_[f].adv[u - 32] : 0;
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

    int glyphWidthPx(FontSlot f, char ch) const {
        unsigned char u = static_cast<unsigned char>(ch);
        return (u >= 32 && u <= 126) ? fa_[f].gw[u - 32] : 0;
    }

    int cellHeightPx(FontSlot f) const { return fa_[f].cellH; }

private:
    FontAtlas fa_[F_COUNT];
    float scale_ = 1.0f;

    void buildSlot(FontSlot slot, float sizeDpOverride = -1.0f) {
        FontAtlas& a = fa_[slot];

        if (a.tex) SDL_DestroyTexture(a.tex);
        a = FontAtlas{};

        float sizeDp = sizeDpOverride > 0.0f ? sizeDpOverride : FONT_DEFS[slot].sizeDp;
        int px = std::max(6, static_cast<int>(std::lround(sizeDp * scale_)));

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

// Monospace text on a fixed character grid (regular and bold share the same cell).
static int g_cellPx = 16;
static int g_cellHalfPx = 8;   // advance width of the half-size skip-dash font (real half cell, not cellPx/2)

static const ShapedRunWord& getShapedRunWord(const std::string& utf8) {
    static const ShapedRunWord kEmpty;
    if (utf8.empty() || (!g_wordLatin && !g_wordDeva)) return kEmpty;
    thread_local std::string key;
    key.clear();
    key.reserve(utf8.size() + 28);
    appendIntKey(key, g_wordLatin ? g_wordLatin->id : 0);
    key.push_back(':');
    appendIntKey(key, g_wordDeva ? g_wordDeva->id : 0);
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
        fthb::Font* f = (s.deva && g_wordDeva) ? g_wordDeva : (g_wordLatin ? g_wordLatin : g_wordDeva);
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

static bool useShapedText(const std::string& s) {
    return CFG_HINDI || TTS::Utils::hasNonAscii(s);
}

static float spaceGapDp() {
    if (CFG_HINDI) return std::max(7.0f, static_cast<float>(g_fontSize) * 0.40f);
    return static_cast<float>(g_cellPx) / V.S;
}

static float wordDrawWidthDp(const std::string& s) {
    if (s.empty()) return 0.0f;
    if (useShapedText(s)) return static_cast<float>(getShapedRunWord(s).totalW) / V.S;
    return static_cast<float>(cellsI(s) * g_cellPx) / V.S;
}

static int wordBaselineOffsetPx(int lineHPx) {
    if (!g_wordLatin && !g_wordDeva) return lineHPx * 3 / 4;
    int asc = 0, desc = 0;
    if (g_wordLatin) { asc = std::max(asc, g_wordLatin->asc); desc = std::max(desc, g_wordLatin->desc); }
    if (g_wordDeva)  { asc = std::max(asc, g_wordDeva->asc);  desc = std::max(desc, g_wordDeva->desc); }
    int h = std::max(1, asc + desc);
    return (lineHPx - h) / 2 + asc;
}

static void drawShapedWordPx(const std::string& utf8, float xPx, float baselineYPx, Color c) {
    if (c.a == 0 || utf8.empty()) return;
    const ShapedRunWord& sw = getShapedRunWord(utf8);
    SDL_Color sc{c.r, c.g, c.b, c.a};
    for (const ShapedSeg& seg : sw.segs) {
        fthb::Font* f = (seg.deva && g_wordDeva) ? g_wordDeva : (g_wordLatin ? g_wordLatin : g_wordDeva);
        if (f) fthb::draw(g_rd, f, seg.shaped, xPx + static_cast<float>(seg.pxOffset), baselineYPx, sc);
    }
}

static void drawShapedTypedPx(const std::string& typedU8, const std::string& targetU8,
                              float xPx, float baselineYPx, float alpha, bool highlightWrong) {
    if (typedU8.empty()) return;
    const ShapedRunWord& sw = getShapedRunWord(typedU8);
    std::u32string uTyped = TTS::Utils::utf8ToU32(typedU8);
    std::u32string uTarget = TTS::Utils::utf8ToU32(targetU8);
    for (const ShapedSeg& seg : sw.segs) {
        fthb::Font* f = (seg.deva && g_wordDeva) ? g_wordDeva : (g_wordLatin ? g_wordLatin : g_wordDeva);
        if (!f) continue;
        float sx = xPx + static_cast<float>(seg.pxOffset);
        for (const fthb::ShapedGlyph& g : seg.shaped.g) {
            fthb::GlyphTex& e = fthb::glyphTex(g_rd, f, g.gid);
            if (!e.tex) continue;
            Color c = INK;
            if (highlightWrong) {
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
                c = ok ? C_GREEN : C_RED;
            }
            Color col = scaleAlpha(c, alpha);
            SDL_SetTextureColorMod(e.tex, col.r, col.g, col.b);
            SDL_SetTextureAlphaMod(e.tex, col.a);
            const SDL_FRect d{sx + static_cast<float>((g.x + 32) >> 6) + static_cast<float>(e.left),
                              baselineYPx - static_cast<float>((g.y + 32) >> 6) - static_cast<float>(e.top),
                              static_cast<float>(e.w), static_cast<float>(e.h)};
            SDL_RenderTexture(g_rd, e.tex, nullptr, &d);
        }
    }
}

static void drawGrid(FontSlot f, const char* s, int n, int xPx, int yPx, Color c) {
    if (!s) return;
    for (int i = 0; i < n && s[i]; ++i) g_text.drawChar(f, s[i], xPx + i * g_cellPx, yPx, c);
}

// =====================================================================
//  ENGINE STATE  (port of the component state)
// =====================================================================

struct WordObj {
    std::string text;
    std::string typed;
    int state = 0;      // 0 = null, 1 = ok, 2 = err
};

static std::vector<WordObj> g_words;
static std::vector<std::string> g_orig;

static TypingBackend::Attempt g_att;
static bool sOpen = false;
static bool sQuit = false;
static SDL_Window* gEmbedWin = nullptr;
static int gEmbedW = 1280, gEmbedH = 720;
static int gLastOutW = -1, gLastOutH = -1;
static float gLastScale = -1.0f;
static size_t g_syncCursor = 0;
static size_t g_animTail = 0;
static bool g_seenFinger = false;
static bool g_fingerActive = false;
static SDL_FingerID g_fingerId = 0;
static bool g_softKbd = false;

static int g_curIdx = 0;
static std::string g_typed;
static int g_remainSec = CFG_DURATION_MIN * 60;
static bool g_started = false;
static bool g_submitted = false;
static int g_wpm = 0;
static int g_accuracy = 100;

static double g_lastTick = 0.0;
static double g_lastStats = 0.0;

static double g_real = 0.0;     // real time (s)
static float g_time = 0.0f;     // animation time (s)
static float g_dt = 0.016f;

// UI feedback values
static float g_keyPulse = 0.0f;
static float g_errPulse = 0.0f;
static float g_blockPulse = 0.0f;
static float g_introT = 0.0f;

static std::string g_sourceText;

// ---- text loading --------------------------------------------------------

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

// ---- rows (buildRows) --------------------------------------------------------

static std::vector<std::vector<int>> g_rows;
static std::vector<int> g_rowOf;
static bool g_rowsDirty = true;
static int g_maxChars = 44;   // recomputed for real by applyFontMetrics() before first use

// Split words into rows that truly fit the available canvas width
static void buildRows() {
    g_rows.clear();
    g_rowOf.assign(g_words.size(), 0);

    std::vector<int> row;
    bool hasShaped = CFG_HINDI;
    if (!hasShaped) {
        for (const auto& w : g_words) {
            if (useShapedText(w.text)) { hasShaped = true; break; }
        }
    }
    if (hasShaped) {
        float availW = std::max(80.0f, V.wdp - CANVAS_X - SIDEBAR_W - 8.0f);
        float gap = spaceGapDp();
        float rowW = 0.0f;
        for (size_t i = 0; i < g_words.size(); ++i) {
            float wDp = wordDrawWidthDp(g_words[i].text);
            float add = row.empty() ? wDp : (gap + wDp);
            if (!row.empty() && rowW + add > availW) {
                g_rows.push_back(row);
                row.assign(1, static_cast<int>(i));
                rowW = wDp;
            } else {
                row.push_back(static_cast<int>(i));
                rowW += add;
            }
            g_rowOf[i] = static_cast<int>(g_rows.size());
        }
    } else {
        int rowChars = 0;
        for (size_t i = 0; i < g_words.size(); ++i) {
            int wLen = cellsI(g_words[i].text) + 1;

            if (!row.empty() && rowChars + wLen > g_maxChars) {
                g_rows.push_back(row);
                row.assign(1, static_cast<int>(i));
                rowChars = wLen;
            } else {
                row.push_back(static_cast<int>(i));
                rowChars += wLen;
            }

            g_rowOf[i] = static_cast<int>(g_rows.size());
        }
    }

    if (!row.empty()) g_rows.push_back(row);
    g_rowsDirty = false;
}

// ---- per-word animation ------------------------------------------------------

struct WordAnim {
    float r = INK.r, g = INK.g, b = INK.b;
    float flash = 0.0f;
    bool flashGood = true;
};

static std::vector<WordAnim> g_wa;

static Spring g_rowPos;              // fractional index of the active row
static Spring g_hlX, g_hlW;          // gliding highlight of the active word (row-local dp)
static Spring g_caretX;              // input caret (dp, row-local)
static Spring g_inScroll;            // input line horizontal scroll (dp)
static float g_wrongBg = 0.0f;       // red box behind a wrong active word
static int g_lastCur = 0;
static int g_hlRow = -1;
static bool g_snap = true;

// rolling timer digits
static char g_tCur[8] = "02:00";
static char g_tPrev[8] = "02:00";
static float g_tRoll[8] = {1, 1, 1, 1, 1, 1, 1, 1};

static float g_dispWpm = 0.0f, g_dispAcc = 100.0f;
static float g_barTime = 1.0f, g_barWpm = 0.0f, g_barAcc = 1.0f;
static float g_urgency = 0.0f;
static float g_wpmBlue = 0.0f;       // 0 = red (wpm == 0), 1 = blue
static float g_topBar = 0.0f;        // header lap-progress bar (resets each pass through the paragraph)

// =====================================================================
//  LOGIC  (port of the handlers)
// =====================================================================

static void syncFromAttempt(bool full = false) {
    size_t wc = g_att.wordCount();
    if (g_words.size() < wc) {
        size_t oldN = g_words.size();
        g_words.resize(wc);
        for (size_t i = oldN; i < wc; ++i) {
            g_words[i].text = g_att.targetWord(i);
            g_words[i].typed = g_att.enteredWord(i);
            g_words[i].state = g_att.wordState(i);
        }
        g_rowsDirty = true;
    }
    g_curIdx = static_cast<int>(g_att.curWord());
    const size_t lo = full ? 0 : static_cast<size_t>(std::max(0, std::min(static_cast<int>(g_syncCursor), g_curIdx) - 2));
    const size_t hi = full ? g_words.size() : std::min(g_words.size(), static_cast<size_t>(std::max(static_cast<int>(g_syncCursor), g_curIdx) + 2));
    for (size_t i = lo; i < hi; ++i) {
        g_words[i].typed = g_att.enteredWord(i);
        g_words[i].state = g_att.wordState(i);
    }
    g_syncCursor = static_cast<size_t>(g_curIdx);
    if (g_wa.size() != g_words.size()) g_wa.resize(g_words.size());
    g_typed     = g_curIdx < static_cast<int>(g_words.size()) ? g_att.enteredWord(static_cast<size_t>(g_curIdx)) : std::string();
    g_started   = g_att.started();
    g_submitted = g_att.finished();
    g_remainSec = g_att.remainingSec(g_real);
    g_wpm       = g_att.netWpm(g_real);
    g_accuracy  = g_att.accuracyPct();
}

static void refreshStats() {
    syncFromAttempt();
}

static void doSubmit(bool timedOut = false) {
    if (g_submitted) return;
    g_att.finish(g_real, timedOut);
    syncFromAttempt();
    TypingBackend::SessionResult sr = TypingBackend::commitSessionResult(g_att, g_real, timedOut);
    ReviewPage::Embed::open(gEmbedWin, g_rd, gEmbedW, gEmbedH, sr, true);
    sQuit = true;
}

static void typeText(const std::string& add) {
    if (g_submitted || add.empty()) return;
    bool wasStarted = g_att.started();
    if (!g_att.typeToken(add, g_real)) return;
    if (!wasStarted && g_att.started()) {
        g_lastTick = g_real;
        g_lastStats = g_real;
    }
    if (g_att.liveError()) g_errPulse = 1.0f;
    g_keyPulse = 1.0f;
    syncFromAttempt();
    if (g_att.finished()) doSubmit(false);
}

static void typeChar(char c) {
    if (g_submitted || c < 32 || c > 126) return;
    if (CFG_HINDI) {
        if (c == ' ') { typeText(" "); return; }
        if (c == 'z' || c == 'Z') return;  // intentionally unmapped in universal Hindi INSCRIPT keymap
        typeText(HindiKeymap::mapChar(std::string(1, c), true));
        return;
    }
    typeText(std::string(1, c));
}

static void doBackspace() {
    if (g_submitted) return;
    if (!CFG_USE_BACKSPACE) {
        g_blockPulse = 1.0f;
        return;
    }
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

static void resetTest() {
    g_words.clear();
    for (const std::string& w : g_orig) {
        WordObj o;
        o.text = w;
        g_words.push_back(o);
    }

    g_curIdx = 0;
    g_typed.clear();
    g_remainSec = CFG_DURATION_MIN * 60;
    g_started = false;
    g_submitted = false;
    g_wpm = 0;
    g_accuracy = 100;

    g_wa.assign(g_words.size(), WordAnim{});
    g_rowsDirty = true;
    g_lastCur = 0;
    g_syncCursor = 0;
    g_animTail = 0;
    g_hlRow = -1;
    g_snap = true;

    std::snprintf(g_tCur, sizeof(g_tCur), "%02d:%02d", CFG_DURATION_MIN, 0);
    std::memcpy(g_tPrev, g_tCur, sizeof(g_tPrev));
    for (float& r : g_tRoll) r = 1.0f;

    g_dispWpm = 0.0f;
    g_dispAcc = 100.0f;
    g_barTime = 1.0f;
    g_barWpm = 0.0f;
    g_barAcc = 1.0f;
    g_urgency = 0.0f;
    g_wpmBlue = 0.0f;
    g_keyPulse = g_errPulse = g_blockPulse = 0.0f;
    g_introT = 0.0f;
}

// =====================================================================
//  BUTTONS
// =====================================================================

enum BtnId { B_NONE = -1, B_CANCEL, B_SUBMIT, B_SWITCH, B_FONT_MINUS, B_FONT_PLUS, B_COUNT };

struct Btn { int id; SDL_Rect r; };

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

static SDL_Rect pressScale(SDL_Rect r, float p) {
    int dx = static_cast<int>(std::lround(r.w * 0.05f * p / 2.0f));
    int dy = static_cast<int>(std::lround(r.h * 0.05f * p / 2.0f));
    return SDL_Rect{r.x + dx, r.y + dy, r.w - 2 * dx, r.h - 2 * dy};
}

// =====================================================================
//  ANIMATION UPDATE
// =====================================================================

static Color wordColorTarget(int i) {
    const WordObj& w = g_words[i];
    if (CFG_CL_CORRECT && w.state == 1) return C_GREEN;
    if (CFG_CL_WRONG && w.state == 2) return C_RED;
    return INK;
}

static void updateAnimations(float dt) {
    g_dt = dt;

    g_introT = std::min(1.0f, g_introT + dt / 0.8f);
    g_keyPulse = std::max(0.0f, g_keyPulse - dt * 5.0f);
    g_errPulse = std::max(0.0f, g_errPulse - dt * 3.5f);
    g_blockPulse = std::max(0.0f, g_blockPulse - dt * 3.0f);

    if (g_submitted) {
        return;
    }

    if (g_words.empty()) return;
    if (g_wa.size() != g_words.size()) g_wa.resize(g_words.size());
    if (g_rowsDirty) buildRows();
    if (g_rows.empty() || g_rowOf.size() != g_words.size()) return;

    int cur = std::clamp(g_curIdx, 0, static_cast<int>(g_words.size()) - 1);
    int activeRow = std::clamp(g_rowOf[cur], 0, static_cast<int>(g_rows.size()) - 1);

    // ---- row transition ----
    // x (dp, row-local) of the active word
    float hx = 0.0f, hw = 0.0f;
    float gap = spaceGapDp();
    for (int idx : g_rows[activeRow]) {
        float wDp = wordDrawWidthDp(g_words[idx].text);
        if (idx == cur) { hw = wDp; break; }
        hx += wDp + gap;
    }

    if (g_snap) {
        g_rowPos = Spring{static_cast<float>(activeRow), 0.0f};
        g_hlX = Spring{hx, 0.0f};
        g_hlW = Spring{hw, 0.0f};
        g_hlRow = activeRow;
        g_snap = false;
    } else {
        springStep(g_rowPos, static_cast<float>(activeRow), 34.0f, dt);     // line change / scroll - snappy (every row change drives this spring directly, unlike v2's dead-zone camera, so it needs a higher rate to read as equally fast)

        if (activeRow != g_hlRow) {           // new row: highlight snaps (the row fades in anyway)
            g_hlX = Spring{hx, 0.0f};
            g_hlW = Spring{hw, 0.0f};
            g_hlRow = activeRow;
        } else {
            springStep(g_hlX, hx, 26.0f, dt);       // highlight glides word to word (same as custom test)
            springStep(g_hlW, hw, 26.0f, dt);
        }
    }

    // ---- flash on committed words ----
    if (cur > g_lastCur) {
        for (int i = g_lastCur; i < cur && i < static_cast<int>(g_wa.size()); ++i) {
            g_wa[i].flash = 1.0f;
            g_wa[i].flashGood = (g_words[i].state == 1);
        }
    }
    g_lastCur = cur;

    // ---- word colors ease toward their target (bounded window) ----
    if (static_cast<size_t>(std::max(0, cur - 2)) < g_animTail) g_animTail = static_cast<size_t>(std::max(0, cur - 2));
    const size_t iEnd = std::min(g_words.size(), static_cast<size_t>(cur) + 24);
    const size_t settleBound = static_cast<size_t>(std::max(0, cur - 20));
    const float k = 1.0f - std::exp(-16.0f * dt);
    for (size_t i = g_animTail; i < iEnd; ++i) {
        Color tc = wordColorTarget(static_cast<int>(i));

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

    // ---- wrong-word box ----
    {
        std::u32string uTgt = TTS::Utils::utf8ToU32(g_words[cur].text);
        std::u32string uTyp = TTS::Utils::utf8ToU32(g_typed);
        bool hasWrong = uTyp.size() > uTgt.size();
        for (size_t i = 0; i < uTyp.size() && !hasWrong; ++i)
            if (i >= uTgt.size() || uTyp[i] != uTgt[i]) hasWrong = true;

        g_wrongBg = approach(g_wrongBg, (CFG_HL_WRONG && hasWrong) ? 1.0f : 0.0f, 16.0f, dt);
    }

    // ---- timer digits (rolling) ----
    char now[24];
    int rs = std::max(0, std::min(5999, g_remainSec));
    std::snprintf(now, sizeof(now), "%02d:%02d", rs / 60, rs % 60);

    for (int i = 0; i < 5; ++i) {
        if (now[i] != g_tCur[i]) {
            g_tPrev[i] = g_tCur[i];
            g_tCur[i] = now[i];
            g_tRoll[i] = 0.0f;
        }
        g_tRoll[i] = std::min(1.0f, g_tRoll[i] + dt / 0.30f);
    }

    // ---- counting numbers + bars ----
    g_dispWpm = approach(g_dispWpm, static_cast<float>(g_wpm), 9.0f, dt);
    g_dispAcc = approach(g_dispAcc, static_cast<float>(g_accuracy), 9.0f, dt);

    float total = std::max(1.0f, static_cast<float>(CFG_DURATION_MIN * 60));
    g_barTime = approach(g_barTime, clamp01(g_remainSec / total), 6.0f, dt);
    g_barWpm = approach(g_barWpm, clamp01(g_wpm / 100.0f), 6.0f, dt);
    g_barAcc = approach(g_barAcc, clamp01(g_accuracy / 100.0f), 6.0f, dt);

    g_urgency = approach(g_urgency, (g_started && g_remainSec <= 10) ? 1.0f : 0.0f, 5.0f, dt);
    g_wpmBlue = approach(g_wpmBlue, g_wpm > 0 ? 1.0f : 0.0f, 8.0f, dt);

    // header "lap" progress: how far through the current pass of the paragraph
    if (!g_orig.empty()) {
        int lap = cur % static_cast<int>(g_orig.size());
        float prog = static_cast<float>(lap) / static_cast<float>(g_orig.size());
        g_topBar = approach(g_topBar, prog, 7.0f, dt);
    }

}

// =====================================================================
//  RENDERING - CANVAS
// =====================================================================

struct Anchors { float pastTop, curTop, nextTop, div1, div2; };

// Same vertical stack as the original (column centered in the canvas).
static Anchors computeAnchors() {
    float lh = LINE_H();

    float total = -4.0f + 2.0f * lh + 2.0f + 41.5f + (4.0f + lh + 2.0f + 43.0f + 4.0f) + 41.5f + (2.0f + lh);
    float top = HEADER_H + 12.0f;
    float avail = V.hdp - top - 14.0f;
    float y = top + (avail - total) / 2.0f;

    Anchors a{};

    y += -4.0f;
    a.pastTop = y;
    y += 2.0f * lh + 2.0f;
    y += 20.0f;
    a.div1 = y;
    y += 1.5f + 20.0f + 4.0f;
    a.curTop = y;
    y += lh + 2.0f + 43.0f + 4.0f;
    y += 20.0f;
    a.div2 = y;
    y += 1.5f + 20.0f + 2.0f;
    a.nextTop = y;

    return a;
}

static float blinkOpacity() {
    // smooth blink (the original toggled hard every 530 ms)
    return 0.55f + 0.45f * std::cos(6.2831853f * g_time / 1.06f);
}

static Color wordColor(int i) {
    const WordAnim& w = g_wa[i];
    return {static_cast<Uint8>(w.r), static_cast<Uint8>(w.g), static_cast<Uint8>(w.b), 255};
}

// A word that was passed with an empty SPACE (nothing typed) is never shown
// spelled out - only its length, as small dashes, so it can't be memorised
// or mistaken for something the user actually typed.
static bool isSkippedWord(int idx) {
    const WordObj& w = g_words[idx];
    return w.typed.empty() && w.state == 2;
}

// Draws `n` real "-" characters on the monospace grid starting at (xPx,
// yTopPx), one per letter of the skipped word - at HALF the size of the
// surrounding word font, so a skipped word is clearly smaller than a typed
// one, never spelled out, but still shows how long it was.
static void drawSkipDashes(FontSlot /*f*/, int n, int xPx, int yTopPx, Color c, float alphaMul = 1.0f) {
    int cellH = g_text.cellHeightPx(F_MONO);            // keep the full line's vertical rhythm
    int halfH = g_text.cellHeightPx(F_MONO_HALF);
    int dashW = std::max(1, g_text.glyphWidthPx(F_MONO_HALF, '-'));

    int yHalf = yTopPx + (cellH - halfH) / 2;
    Color dc = scaleAlpha(withAlpha(c, 0.9f), alphaMul);

    for (int i = 0; i < n; ++i) {
        int cellX = xPx + i * g_cellHalfPx;
        int cx = cellX + (g_cellHalfPx - dashW) / 2;
        g_text.drawChar(F_MONO_HALF, '-', cx, yHalf, dc);
    }
}

static int skipWordWpx(int idx, int cellPx) {
    return std::max(g_cellHalfPx, cellsI(g_words[idx].text) * g_cellHalfPx) + cellPx;
}

// Draws a committed word: the real text/typed text, or - if it was skipped -
// a row of small dashes the same length as the target word.
static void drawWordOrSkip(FontSlot f, int idx, int xPx, int yTopPx, int yBaselinePx, float shapedBaseY, Color c, float a) {
    const WordObj& w = g_words[idx];

    if (isSkippedWord(idx)) {
        drawSkipDashes(f, std::max(1, cellsI(w.text)), xPx, yTopPx, c, a);
    } else {
        const std::string& s = w.typed.empty() ? w.text : w.typed;
        if (useShapedText(s)) {
            drawShapedWordPx(s, static_cast<float>(xPx), shapedBaseY, scaleAlpha(c, a));
        } else {
            drawGrid(f, s.c_str(), cellsI(s), xPx, yBaselinePx, scaleAlpha(c, a));
        }
    }
}

static float canvasW() { return V.wdp - CANVAS_X - SIDEBAR_W - 8.0f; }

static void applyFontMetrics() {
    g_cellPx = std::max(1, g_text.advPx(F_MONO, '0'));
    g_cellHalfPx = std::max(1, g_text.advPx(F_MONO_HALF, '0'));   // real half-size cell, not cellPx/2
    float cellDp = g_cellPx / V.S;
    g_maxChars = std::max(10, static_cast<int>(std::floor(canvasW() / cellDp)));
    g_rowsDirty = true;
}

// Estimate whether a given font size still lets 5 lines + the input row
// fit between the header and the bottom margin (mirrors computeAnchors()'s
// own budget) - keeps "+" from ever pushing the canvas into the header or
// off the bottom edge.
static float estimateCanvasNeed(int fs) {
    float lh = fs * 1.5f;
    return -4.0f + 2.0f * lh + 2.0f + 41.5f + (4.0f + lh + 2.0f + 43.0f + 4.0f) + 41.5f + (2.0f + lh);
}

static void scaleFont(int delta) {
    int nfs;

    if (delta > 0) {
        nfs = std::min(FONT_SIZE_MAX, g_fontSize + delta);
        float top = HEADER_H + 12.0f;
        float avail = V.hdp - top - 14.0f;
        if (estimateCanvasNeed(nfs) > avail) return;   // would overlap the header or dashboard - refuse
    } else {
        nfs = std::max(FONT_SIZE_MIN, g_fontSize + delta);
    }

    if (nfs == g_fontSize) return;

    g_fontSize = nfs;
    AppPrefs::update([](AppPrefs::State& p) { p.ttsRawFontSize = g_fontSize; });
    g_text.buildMono(g_fontSize);
    applyFontMetrics();
    g_snap = true;   // avoid the camera/highlight animating through the sudden layout jump
}

// y of the first line of a row at (fractional) distance d from the active row
static float rowY(const Anchors& a, float d) {
    if (d <= -1.0f) return a.pastTop + (d + 1.0f) * 60.0f;
    if (d <= 0.0f) return a.pastTop + (a.curTop - a.pastTop) * (d + 1.0f);
    if (d <= 1.0f) return a.curTop + (a.nextTop - a.curTop) * d;
    return a.nextTop + (d - 1.0f) * 60.0f;
}

static void drawRow(const Anchors& A, int r, float d, float globalA) {
    const std::vector<int>& row = g_rows[r];
    float y = rowY(A, d);

    float glyphOff = (LINE_H() - g_text.heightDp(F_MONO)) / 2.0f;
    int lineHPx = std::max(1, PX(LINE_H()));
    int shapedOffPx = wordBaselineOffsetPx(lineHPx);
    int gapPx = std::max(1, static_cast<int>(std::lround(spaceGapDp() * V.S)));
    int x0 = PX(CANVAS_X);

    auto wordPx = [&](const std::string& s) -> int {
        return std::max(0, static_cast<int>(std::lround(wordDrawWidthDp(s) * V.S)));
    };
    auto drawTargetWord = [&](const std::string& s, int xPx, float topDp, Color col) {
        if (useShapedText(s)) {
            float baseY = std::round(topDp * V.S + static_cast<float>(shapedOffPx));
            drawShapedWordPx(s, static_cast<float>(xPx), baseY, col);
        } else {
            drawGrid(F_MONO, s.c_str(), cellsI(s), xPx, PX(topDp + glyphOff), col);
        }
    };

    bool isActive = (g_curIdx >= 0 && static_cast<size_t>(g_curIdx) < g_rowOf.size() && r == g_rowOf[g_curIdx]);

    // -------- role -1 : previous row (target line + typed line) --------
    float wPast = clamp01(1.0f - std::fabs(d + 1.0f));
    if (wPast > 0.01f) {
        float a = wPast * 0.75f * globalA;

        int x = x0;
        for (int idx : row) {
            const std::string& t = g_words[idx].text;
            drawTargetWord(t, x, y, scaleAlpha(INK, a));
            x += wordPx(t) + gapPx;
        }

        x = x0;
        float yIn = y + LINE_H();
        float shapedBaseIn = std::round(yIn * V.S + static_cast<float>(shapedOffPx));
        for (int idx : row) {
            const WordObj& w = g_words[idx];
            drawWordOrSkip(F_MONO, idx, x, PX(yIn), PX(yIn + glyphOff), shapedBaseIn, wordColor(idx), a);
            if (isSkippedWord(idx))
                x += skipWordWpx(idx, gapPx);
            else
                x += wordPx(w.typed.empty() ? w.text : w.typed) + gapPx;
        }
    }

    // -------- role 0 : current row (target line + input line) --------
    float wCur = clamp01(1.0f - std::fabs(d));
    if (wCur > 0.01f) {
        float a = wCur * globalA;

        // -- target line --
        int x = x0;

        if (isActive && CFG_HL_RUNNING) {
            // soft highlight that glides from word to word
            float hlx = CANVAS_X + g_hlX.x;
            fillRound(RectDp(hlx - 4.0f, y + 3.0f, g_hlW.x + 8.0f, LINE_H() - 6.0f), PX(8),
                      withAlpha(C_BLUE, 0.09f * a));
        }

        for (int idx : row) {
            const std::string& t = g_words[idx].text;
            bool act = isActive && idx == g_curIdx && CFG_HL_RUNNING;
            int wW = wordPx(t);

            // committed-word flash
            const WordAnim& wa = g_wa[idx];
            if (wa.flash > 0.01f) {
                Color fc = wa.flashGood ? C_GREEN : C_RED;
                fillRound(SDL_Rect{x - PX(4.0f), PX(y + 3.0f), wW + PX(8.0f), PX(LINE_H() - 6.0f)},
                          PX(8), withAlpha(fc, 0.18f * wa.flash * a));
            }

            drawTargetWord(t, x, y, scaleAlpha(act ? C_BLUE : INK, a));
            x += wW + gapPx;
        }

        // -- input line --
        float yIn = y + LINE_H() + 2.0f;
        float scroll = isActive ? g_inScroll.x : 0.0f;

        int xi = PX(CANVAS_X - scroll);
        int yi = PX(yIn + glyphOff);
        float shapedBaseIn = std::round(yIn * V.S + static_cast<float>(shapedOffPx));

        for (int idx : row) {
            if (idx >= g_curIdx) break;

            const WordObj& w = g_words[idx];
            drawWordOrSkip(F_MONO, idx, xi, PX(yIn), yi, shapedBaseIn, wordColor(idx), a);
            if (isSkippedWord(idx))
                xi += skipWordWpx(idx, gapPx);
            else
                xi += wordPx(w.typed.empty() ? w.text : w.typed) + gapPx;
        }

        if (isActive && static_cast<size_t>(g_curIdx) < g_words.size()) {
            const std::string& target = g_words[g_curIdx].text;
            const std::string& typed = g_typed;

            if (useShapedText(typed) || CFG_HINDI) {
                drawShapedTypedPx(typed, target, static_cast<float>(xi), shapedBaseIn, a, CFG_HL_WRONG);
            } else {
                for (size_t i = 0; i < typed.size(); ++i) {
                    Color c = INK;
                    if (CFG_HL_WRONG) {
                        bool ok = i < target.size() && typed[i] == target[i];
                        c = ok ? C_GREEN : C_RED;
                    }
                    g_text.drawChar(F_MONO, typed[i], xi + static_cast<int>(i) * g_cellPx, yi, scaleAlpha(c, a));
                }
            }
        }
    }

    // -------- role +1 : next row --------
    float wNext = clamp01(1.0f - std::fabs(d - 1.0f));
    if (wNext > 0.01f) {
        float a = wNext * globalA;

        int x = x0;
        for (int idx : row) {
            const std::string& t = g_words[idx].text;
            drawTargetWord(t, x, y, scaleAlpha(INK, a));
            x += wordPx(t) + gapPx;
        }
    }
}

// Input line geometry of the active row (dp, row-local) -> used for caret + scroll.
static void computeInputGeometry(float& pastW, float& boxW) {
    float gapDp = spaceGapDp();
    float halfCellDp = g_cellHalfPx / V.S;
    pastW = 0.0f;

    if (g_curIdx < 0 || static_cast<size_t>(g_curIdx) >= g_rowOf.size()) return;
    int ar = g_rowOf[g_curIdx];
    if (ar < 0 || static_cast<size_t>(ar) >= g_rows.size()) return;
    for (int idx : g_rows[ar]) {
        if (idx >= g_curIdx) break;
        const WordObj& w = g_words[idx];
        if (isSkippedWord(idx)) {
            pastW += static_cast<float>(std::max(1, cellsI(w.text))) * halfCellDp + gapDp;
        } else {
            pastW += wordDrawWidthDp(w.typed.empty() ? w.text : w.typed) + gapDp;
        }
    }

    boxW = wordDrawWidthDp(g_typed);
}

static void drawCaret(const Anchors& A, float d, float globalA) {
    float gapDp = spaceGapDp();
    float pastW, boxW;
    computeInputGeometry(pastW, boxW);

    float target = pastW + boxW;   // caret sits right after the typed text

    float contentW = target + gapDp + 4.0f;
    float scrollTarget = std::max(0.0f, contentW - canvasW());

    if (g_snap) {
        g_inScroll = Spring{scrollTarget, 0.0f};
        g_caretX = Spring{target, 0.0f};
    } else {
        springStep(g_inScroll, scrollTarget, 28.0f, g_dt);
        springStep(g_caretX, target, 34.0f, g_dt);
    }

    float wCur = clamp01(1.0f - std::fabs(d));
    if (wCur < 0.01f) return;

    float y = rowY(A, d) + LINE_H() + 2.0f;

    float blink = std::min(1.0f, blinkOpacity() + g_keyPulse * 0.6f);
    Color cc = mix(rgb(51, 51, 51), C_RED, g_errPulse);

    float curH = g_fontSize * 1.15f;
    float cx = CANVAS_X - g_inScroll.x + g_caretX.x + (CFG_HINDI ? 2.0f : (g_cellPx / V.S) * 0.25f + 1.0f);

    fillRound(RectDp(cx - 1.25f, y + (LINE_H() - curH) / 2.0f, 2.5f, curH), PX(1.2f), scaleAlpha(cc, blink * wCur * globalA));

    if (!g_started && g_typed.empty()) {
        float pulse = 0.40f + 0.30f * std::sin(g_time * 2.6f);
        drawTextTL(F_HINT, "Start typing to begin...", CANVAS_X + 16.0f, y + (LINE_H() - g_text.heightDp(F_HINT)) / 2.0f,
                   withAlpha(rgb(90, 100, 115), pulse * wCur * globalA));
    }
}

static void drawCanvas() {
    float intro = 1.0f - std::pow(1.0f - clamp01(g_introT * 1.4f), 3.0f);
    float globalA = intro;

    Anchors A = computeAnchors();

    // dividers (fixed)
    float cw = canvasW();
    fill(RectDp(CANVAS_X, A.div1, cw, 1.5f), rgb(232, 232, 232, static_cast<Uint8>(255 * intro)));
    fill(RectDp(CANVAS_X, A.div2, cw, 1.5f), rgb(232, 232, 232, static_cast<Uint8>(255 * intro)));

    SDL_Rect clip = RectDp(CANVAS_X, HEADER_H, cw, V.hdp - HEADER_H);
    SDL_SetRenderClipRect(g_rd, &clip);

    int r0 = std::max(0, static_cast<int>(std::floor(g_rowPos.x)) - 2);
    int r1 = std::min(static_cast<int>(g_rows.size()) - 1, static_cast<int>(std::ceil(g_rowPos.x)) + 2);

    for (int r = r0; r <= r1; ++r) drawRow(A, r, r - g_rowPos.x, globalA);

    // caret of the active row (after all rows so it stays on top)
    if (!g_rows.empty() && g_curIdx >= 0 && static_cast<size_t>(g_curIdx) < g_rowOf.size()) {
        drawCaret(A, g_rowOf[g_curIdx] - g_rowPos.x, globalA);
    }

    // soft fade where rows slide in / out at the top and bottom
    {
        int fh = PX(18.0f);
        fillGradientV(SDL_Rect{clip.x, clip.y, clip.w, fh}, rgb(255, 255, 255, 255), rgb(255, 255, 255, 0));
        fillGradientV(SDL_Rect{clip.x, PX(V.hdp) - fh, clip.w, fh}, rgb(248, 250, 253, 0), rgb(248, 250, 253, 255));
    }

    SDL_SetRenderClipRect(g_rd, nullptr);
}

// =====================================================================
//  RENDERING - SIDEBAR
// =====================================================================

// Flat glass pill with hollow AA border ring & rounded interior (no two-pass border overdraw)
static void drawGlassPill(float x, float y, float w, float h, Color accent, float fillFrac, float press, float pulse, float sweepPhase) {
    (void)sweepPhase;
    SDL_Rect full = RectDp(x, y, w, h);
    SDL_Rect base = pressScale(full, press);
    float rad = static_cast<float>(PX(GLASS_R));
    float bw = std::max(1.0f, 1.5f * V.S);

    float bx = static_cast<float>(base.x), by = static_cast<float>(base.y);
    float bwPx = static_cast<float>(base.w), bhPx = static_cast<float>(base.h);
    Color body = mix(rgb(14, 16, 30), accent, 0.30f + 0.15f * pulse);
    TTS::Utils::fillRoundedPx(g_rd, bx, by, bwPx, bhPx, rad, body.r, body.g, body.b, body.a);

    // progress fill (time pill) clipped cleanly to interior rounded contour
    if (fillFrac >= 0.0f) {
        int inset = std::max(1, PX(1.5f));
        SDL_Rect in{base.x + inset, base.y + inset, base.w - 2 * inset, base.h - 2 * inset};
        float rin = std::max(1.0f, rad - inset);
        int fw = static_cast<int>(in.w * clamp01(fillFrac));
        if (fw >= 3) {
            SDL_Rect clipF{in.x, in.y, fw, in.h};
            SDL_SetRenderClipRect(g_rd, &clipF);
            Color pf = withAlpha(mix(accent, WHITE, 0.15f), 0.85f);
            TTS::Utils::fillRoundedPx(g_rd, static_cast<float>(in.x), static_cast<float>(in.y),
                                      static_cast<float>(in.w), static_cast<float>(in.h),
                                      rin, pf.r, pf.g, pf.b, pf.a);
            SDL_SetRenderClipRect(g_rd, nullptr);
        }
    }

    Color rim = mix(accent, WHITE, 0.25f);
    TTS::Utils::strokeRoundedPx(g_rd, bx, by, bwPx, bhPx, rad, bw, rim.r, rim.g, rim.b, rim.a);
}

// text with a soft dark shadow (readable on the bright parts of the glass)
static void glassText(FontSlot f, const char* s, float cx, float cy, Color c, float spacing) {
    drawTextC(f, s, cx + 0.5f, cy + 0.7f, rgb(0, 0, 0, 120), spacing);
    drawTextC(f, s, cx, cy, c, spacing);
}

static void glassButtonContent(float x, float y, float w, float h, const char* label, int icon, Color c) {
    float tw = g_text.widthDp(F_SUBMIT, label, 0.3f);
    float iconS = 12.0f;
    float groupW = iconS + 4.0f + tw;
    float gx = x + (w - groupW) / 2.0f;
    float cy = y + h / 2.0f;

    drawSprite(icon, gx + 0.4f, cy - iconS / 2.0f + 0.6f, iconS, rgb(0, 0, 0, 110));
    drawSprite(icon, gx, cy - iconS / 2.0f, iconS, c);

    float th = g_text.heightDp(F_SUBMIT);
    drawTextTL(F_SUBMIT, label, gx + iconS + 4.0f + 0.4f, cy - th / 2.0f + 0.6f, rgb(0, 0, 0, 120), 0.3f);
    drawTextTL(F_SUBMIT, label, gx + iconS + 4.0f, cy - th / 2.0f, c, 0.3f);
}

// ---- top header bar: title + status dot + lap progress + TIME pill ----
// (the TIME pill used to live in the sidebar; it now lives here, in place of
// the plain "READY" status the landscape HUD used).
static void drawHeader() {
    float introH = easeOutCubic(clamp01(g_introT * 1.6f));
    float slideY = (1.0f - introH) * (HEADER_H + 10.0f);

    SDL_Rect bar = RectDp(0, slideY, V.wdp, HEADER_H);

    // soft feathered elevation shadow under the header (single quad)
    {
        float yTop = static_cast<float>(bar.y + bar.h);
        float yBot = yTop + 7.0f * V.S;
        SDL_FColor c0{0.f, 0.f, 0.f, 0.16f * introH};
        SDL_FColor c1{0.f, 0.f, 0.f, 0.f};
        SDL_Vertex sv[4] = {{{0.f, yTop}, c0, {0, 0}}, {{(float)V.W, yTop}, c0, {0, 0}},
                            {{(float)V.W, yBot}, c1, {0, 0}}, {{0.f, yBot}, c1, {0, 0}}};
        int sidx[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(g_rd, nullptr, sv, 4, sidx, 6);
    }

    fillGradientV(bar, rgb(30, 33, 41), rgb(19, 21, 26));
    fill(SDL_Rect{bar.x, bar.y + bar.h - std::max(1, PX(1.0f)), bar.w, std::max(1, PX(1.0f))}, rgb(255, 255, 255, static_cast<Uint8>(28 * introH)));

    // slow moving accent light along the bottom edge (smooth continuous gradient)
    SDL_SetRenderClipRect(g_rd, &bar);
    {
        float t = std::fmod(g_time * 0.12f, 1.0f);
        float cx = (-0.25f + 1.5f * t) * V.W;
        float hw = 0.17f * V.W;
        float y0 = (HEADER_H - 1.4f + slideY) * V.S, y1 = (HEADER_H + slideY) * V.S;
        SDL_FColor cZero{C_BLUE.r / 255.f, C_BLUE.g / 255.f, C_BLUE.b / 255.f, 0.f};
        SDL_FColor cPeak{C_BLUE.r / 255.f, C_BLUE.g / 255.f, C_BLUE.b / 255.f, 0.30f * introH};
        SDL_Vertex v[6] = {
            {{cx - hw, y0}, cZero, {0, 0}}, {{cx, y0}, cPeak, {0, 0}}, {{cx + hw, y0}, cZero, {0, 0}},
            {{cx - hw, y1}, cZero, {0, 0}}, {{cx, y1}, cPeak, {0, 0}}, {{cx + hw, y1}, cZero, {0, 0}}
        };
        int ids[12] = {0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4};
        SDL_RenderGeometry(g_rd, nullptr, v, 6, ids, 12);
    }
    SDL_SetRenderClipRect(g_rd, nullptr);

    // ---- left: accent tick (glowing) + title + status dot ----
    float tickH = 18.0f;
    float tickY = slideY + HEADER_H / 2.0f - tickH / 2.0f;

    drawGlowDp(SIDEBAR_PL - 2.0f, slideY + HEADER_H / 2.0f, 13.0f, C_BLUE, (0.35f + 0.20f * std::sin(g_time * 2.2f)) * introH);
    fillRound(RectDp(SIDEBAR_PL - 4.0f, tickY, 3.5f, tickH), PX(1.75f), withAlpha(C_BLUE, introH));

    // compute TIME pill width up front so header title/dot never overlap it on narrow layouts
    float ph = HEADER_H - 12.0f;
    float iconD = ph * 0.72f;
    float padL = 10.0f, padR = 12.0f, gapIcon = 7.0f, gapLbl = 7.0f;
    float cell = g_text.advPx(F_TIME_V, '0') / V.S;
    float digitsW = cell * 5.0f;
    float lblW = g_text.widthDp(F_PILL_LBL, "TIME", 1.2f);
    float pw = padL + iconD + gapIcon + lblW + gapLbl + digitsW + padR;
    float px = V.wdp - SIDEBAR_PL - pw + (1.0f - introH) * 30.0f;

    const char* title = "TYPING MAESTRO";
    float titleX = SIDEBAR_PL + 12.0f;
    float titleSpacing = 1.3f;
    float titleW = g_text.widthDp(F_HEAD, title, titleSpacing);
    if (titleX + titleW + 12.0f > px) {
        titleSpacing = 0.2f;
        titleW = g_text.widthDp(F_HEAD, title, titleSpacing);
    }
    SDL_Rect titleClip = RectDp(0, slideY, std::max(10.0f, px - 10.0f), HEADER_H);
    SDL_SetRenderClipRect(g_rd, &titleClip);
    drawTextTL(F_HEAD, title, titleX, slideY + HEADER_H / 2.0f - g_text.heightDp(F_HEAD) / 2.0f,
               withAlpha(rgb(240, 242, 247), introH), titleSpacing);
    SDL_SetRenderClipRect(g_rd, nullptr);

    // status dot: pulses while actively typing, dim grey when idle/done
    {
        float dotX = titleX + titleW + 14.0f;
        if (dotX + 6.0f < px) {
            float dotY = slideY + HEADER_H / 2.0f;
            bool typing = g_started && !g_submitted;

            Color dotC = g_submitted ? rgb(120, 210, 140) : (typing ? mix(rgb(80, 160, 230), rgb(130, 210, 255), 0.5f + 0.5f * std::sin(g_time * 6.0f))
                                                                     : rgb(130, 136, 148));

            if (typing) drawGlowDp(dotX, dotY, 9.0f, dotC, 0.55f * introH);
            fillRound(RectDp(dotX - 3.0f, dotY - 3.0f, 6.0f, 6.0f), PX(3.0f), withAlpha(dotC, introH));
        }
    }

    // ---- right: the TIME pill - single row: icon, then the "TIME" label,
    //      then the digits (label sits BEFORE/left of the time, not under it) ----
    {
        float py = slideY + (HEADER_H - ph) / 2.0f;
        float cy = py + ph / 2.0f;

        float pulse = 0.5f + 0.5f * std::sin(g_time * 9.0f);
        Color accent = mix(rgb(0, 190, 255), rgb(255, 80, 90), g_urgency);

        drawGlassPill(px, py, pw, ph, accent, g_barTime, 0.0f, g_urgency * pulse, 0.0f);

        // ---- animated clock icon: soft pulsing halo + a real ticking second-hand ----
        float iconR = iconD / 2.0f;
        float iconCx = px + padL + iconR;

        drawGlowDp(iconCx, cy, iconR * 2.3f, mix(accent, WHITE, 0.3f), (0.40f + 0.28f * pulse) * introH);
        drawSprite(SP_CLOCK, iconCx - iconR, cy - iconR, iconD, withAlpha(WHITE, 0.95f * introH));

        {
            float ang = std::fmod(g_time * 95.0f, 360.0f) * 3.14159265f / 180.0f;
            float hx = iconCx + std::sin(ang) * iconR * 0.60f;
            float hy = cy - std::cos(ang) * iconR * 0.60f;

            SDL_SetRenderDrawColor(g_rd, 255, 255, 255, static_cast<Uint8>(235 * introH));
            SDL_RenderLine(g_rd, static_cast<float>(PX(iconCx)), static_cast<float>(PX(cy)),
                           static_cast<float>(PX(hx)), static_cast<float>(PX(hy)));
            fillRound(RectDp(iconCx - 1.2f, cy - 1.2f, 2.4f, 2.4f), PX(1.2f), withAlpha(WHITE, introH));
        }

        // ---- "TIME" label, BEFORE (left of) the digits, same row ----
        float lblX = iconCx + iconR + gapIcon;
        float lblH = g_text.heightDp(F_PILL_LBL);
        glassText(F_PILL_LBL, "TIME", lblX + lblW / 2.0f + 0.3f, cy - lblH * 0.05f, withAlpha(rgb(255, 255, 255, 220), introH), 1.2f);

        // ---- rolling digits, right after the label ----
        float vh = g_text.heightDp(F_TIME_V);
        float tx = lblX + lblW + gapLbl;

        SDL_Rect clip = RectDp(tx - 1.0f, cy - vh / 2.0f - 11.0f, digitsW + 2.0f, vh + 22.0f);
        SDL_SetRenderClipRect(g_rd, &clip);

        for (int i = 0; i < 5; ++i) {
            float cx = tx + i * cell;
            float t = easeOutCubic(g_tRoll[i]);
            float travel = 12.0f;

            auto put = [&](char ch, float dy, float a) {
                g_text.drawChar(F_TIME_V, ch, PX(cx) + 1, PX(cy - vh / 2.0f + dy) + 1, rgb(0, 0, 0, static_cast<Uint8>(110 * a * introH)));
                g_text.drawChar(F_TIME_V, ch, PX(cx), PX(cy - vh / 2.0f + dy), withAlpha(WHITE, a * introH));
            };

            if (t >= 1.0f) put(g_tCur[i], 0.0f, 1.0f);
            else {
                put(g_tPrev[i], -travel * t, 1.0f - t);
                put(g_tCur[i], travel * (1.0f - t), t);
            }
        }

        SDL_SetRenderClipRect(g_rd, nullptr);
    }

    // ---- lap progress bar under the header (extra effect) ----
    {
        float by = slideY + HEADER_H;
        fill(RectDp(0, by, V.wdp, 2.0f), rgb(0, 0, 0, static_cast<Uint8>(10 * introH)));

        float w = V.wdp * g_topBar;
        if (w > 0.5f) {
            fillRound(RectDp(0, by, w, 2.0f), PX(1.0f), withAlpha(C_BLUE, introH));
            fillRound(RectDp(std::max(0.0f, w - 22.0f), by, std::min(22.0f, w), 2.0f), PX(1.0f), withAlpha(WHITE, 0.55f * introH));
        }
    }
}

static void drawSidebar() {
    float slideBase = 46.0f;

    float sbX = V.wdp - SIDEBAR_W;
    float top = HEADER_H + 4.0f;

    fill(RectDp(sbX + (1.0f - easeOutCubic(g_introT * 1.6f)) * slideBase, top, 1.5f, V.hdp - top), rgb(240, 240, 240));

    float px0 = sbX + SIDEBAR_PL;
    float pw = SIDEBAR_W - SIDEBAR_PL - SIDEBAR_PR;      // 74 dp  (20% smaller than before)

    float hStat = 38.0f, hBtn = 34.0f;
    float gapStat = 9.0f, gapGroup = 15.0f, gapBtn = 8.0f;

    // TIME now lives in the header - the sidebar holds WPM / ACCURACY / font size / Switch Custom / Quit / Submit.
    float total = 2.0f * hStat + gapStat + gapGroup + 4.0f * hBtn + 3.0f * gapBtn;
    float y = top + ((V.hdp - 14.0f - top) - total) / 2.0f;

    // each pill slides in one after the other
    auto slideX = [&](int i) { return (1.0f - easeOutCubic(g_introT * 1.6f - 0.12f * i)) * slideBase; };

    // ---------------- WPM ----------------
    {
        float px = px0 + slideX(0);
        Color accent = mix(rgb(255, 160, 40), rgb(70, 220, 120), g_wpmBlue);   // amber (0) -> green, never the same red as Quit

        drawGlassPill(px, y, pw, hStat, accent, -1.0f, 0.0f, 0.0f, 0.7f);

        Color vc = mix(accent, WHITE, 0.80f);
        glassText(F_WPM_V, fmt("%d", static_cast<int>(std::lround(g_dispWpm))), px + pw / 2.0f, y + 14.5f, vc, 0.0f);
        glassText(F_PILL_LBL, "WPM", px + pw / 2.0f + 0.3f, y + hStat - 8.0f, rgb(255, 255, 255, 215), 0.5f);
        y += hStat + gapStat;
    }

    // ---------------- ACCURACY ----------------
    {
        float px = px0 + slideX(1);

        float acc = g_dispAcc;
        Color accent = mix(mix(rgb(255, 80, 90), rgb(255, 170, 60), clamp01((acc - 60.0f) / 15.0f)),
                           rgb(70, 220, 120), clamp01((acc - 80.0f) / 12.0f));

        drawGlassPill(px, y, pw, hStat, accent, -1.0f, 0.0f, 0.0f, 1.4f);

        Color vc = mix(accent, WHITE, 0.80f);
        glassText(F_ACC_V, fmt("%d%%", static_cast<int>(std::lround(acc))), px + pw / 2.0f, y + 14.5f, vc, 0.0f);
        glassText(F_PILL_LBL, "ACCURACY", px + pw / 2.0f + 0.3f, y + hStat - 8.0f, rgb(255, 255, 255, 215), 0.5f);
        y += hStat + gapGroup;
    }

    // ---------------- FONT SIZE: just "-" / "+", no number readout ----------------
    {
        float px = px0 + slideX(2);

        Color accent = rgb(120, 150, 220);
        float pm = g_press[B_FONT_MINUS], pp = g_press[B_FONT_PLUS];

        drawGlassPill(px, y, pw, hBtn, accent, -1.0f, std::max(pm, pp), 0.0f, 1.7f);

        float halfW = pw / 2.0f;
        SDL_Rect minusR = RectDp(px, y, halfW, hBtn);
        SDL_Rect plusR = RectDp(px + halfW, y, halfW, hBtn);
        addBtnMinHit(B_FONT_MINUS, minusR, 0.0f, 3.5f, 44);
        addBtnMinHit(B_FONT_PLUS, plusR, 0.0f, 3.5f, 44);

        // a faint divider between the two halves
        fill(RectDp(px + halfW, y + hBtn * 0.22f, 1.0f, hBtn * 0.56f), rgb(255, 255, 255, 40));

        Color tc = mix(accent, WHITE, 0.85f);
        bool atMin = g_fontSize <= FONT_SIZE_MIN, atMax = g_fontSize >= FONT_SIZE_MAX;

        glassText(F_FONTBTN, "-", px + halfW * 0.5f + 0.3f, y + hBtn / 2.0f - 1.0f * pm, atMin ? withAlpha(tc, 0.4f) : tc, 0.0f);
        glassText(F_FONTBTN, "+", px + halfW * 1.5f + 0.3f, y + hBtn / 2.0f - 1.0f * pp, atMax ? withAlpha(tc, 0.4f) : tc, 0.0f);

        y += hBtn + gapBtn;
    }

    // ---------------- MODE SWITCH (icon-only, no title) ----------------
    {
        float px = px0 + slideX(3);
        SDL_Rect r = RectDp(px, y, pw, hBtn);
        addBtnMinHit(B_SWITCH, r, 3.0f, 3.5f, 44);

        float p = g_press[B_SWITCH];
        Color accent = rgb(60, 175, 255);

        drawGlassPill(px, y, pw, hBtn, accent, -1.0f, p, 0.0f, 0.15f);
        float iconS = 16.0f;
        float ix = px + (pw - iconS) * 0.5f;
        float iy = y + 1.0f * p + (hBtn - iconS) * 0.5f;
        drawSprite(SP_SWAP, ix + 0.4f, iy + 0.6f, iconS, rgb(0, 0, 0, 110));
        drawSprite(SP_SWAP, ix, iy, iconS, mix(accent, WHITE, 0.85f));
        y += hBtn + gapBtn;
    }

    // ---------------- QUIT (right above Submit) ----------------
    {
        float px = px0 + slideX(4);
        SDL_Rect r = RectDp(px, y, pw, hBtn);
        addBtnMinHit(B_CANCEL, r, 3.0f, 3.5f, 44);

        float p = g_press[B_CANCEL];
        Color accent = rgb(255, 70, 110);

        drawGlassPill(px, y, pw, hBtn, accent, -1.0f, p, 0.0f, 0.3f);
        glassButtonContent(px, y + 1.0f * p, pw, hBtn, "Quit", SP_EXIT, mix(accent, WHITE, 0.82f));
        y += hBtn + gapBtn;
    }

    // ---------------- SUBMIT ----------------
    {
        float px = px0 + slideX(5);
        SDL_Rect r = RectDp(px, y, pw, hBtn);
        addBtnMinHit(B_SUBMIT, r, 3.0f, 3.5f, 44);

        float p = g_press[B_SUBMIT];
        Color accent = rgb(150, 110, 255);

        drawGlassPill(px, y, pw, hBtn, accent, -1.0f, p, 0.0f, 1.0f);
        glassButtonContent(px, y + 1.0f * p, pw, hBtn, "Submit", SP_CHECK, mix(accent, WHITE, 0.82f));
    }
}

// =====================================================================
//  RENDERING - SCREENS
// =====================================================================

static void drawTypingScreen() {
    fillGradientV(SDL_Rect{0, 0, V.W, V.H}, rgb(255, 255, 255), rgb(248, 250, 253));

    drawCanvas();
    drawSidebar();
    drawHeader();   // drawn last so it sits cleanly on top of the canvas/sidebar
}

// ================= Embed API (added for Home & Unified Backend integration) =================

static void activate(int id) {
    switch (id) {
    case B_SWITCH:     TTS::requestSwitchMode(); break;
    case B_CANCEL:     sQuit = true; break;
    case B_SUBMIT:     doSubmit(false); break;
    case B_FONT_MINUS: scaleFont(-2); break;
    case B_FONT_PLUS:  scaleFont(2); break;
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
    g_fontSize = std::clamp(AppPrefs::get().ttsRawFontSize, FONT_SIZE_MIN, FONT_SIZE_MAX);
    {
        float availH = V.hdp - (HEADER_H + 12.0f) - 14.0f;
        while (g_fontSize > FONT_SIZE_MIN && estimateCanvasNeed(g_fontSize) > availH) g_fontSize -= 2;
    }
    g_btns.clear();
    g_pressed = B_NONE;
    for (float& p : g_press) p = 0.0f;
    gLastOutW = -1;
    gLastOutH = -1;
    gLastScale = -1.0f;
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
    g_orig = splitWords(g_sourceText);
    if (g_orig.empty()) g_orig.push_back("The");

    TypingBackend::AttemptConfig bcfg;
    bcfg.kind = TypingBackend::EngineKind::Raw;
    bcfg.language = language;
    bcfg.difficulty = "standard";
    bcfg.topic = topic;
    bcfg.paragraphText = text;
    bcfg.durationMin = CFG_DURATION_MIN;
    bcfg.useBackspace = useBackspace;
    bcfg.backspaceWordLock = false;
    bcfg.loopWords = true;
    bcfg.charStreamSkipMode = false;
    bcfg.finishOnExactLastWord = false;
    bcfg.highlightRunning = hlRunning;
    bcfg.highlightWrong = hlWrong;
    bcfg.colorCorrect = clCorrect;
    bcfg.colorWrong = clWrong;
    g_att.init(bcfg, g_orig);

    g_text.buildAll(V.S);
    applyFontMetrics();
    resetTest();
    g_lastTick = g_lastStats = g_real;
    syncFromAttempt();
    bakeSprites();
    sQuit = false;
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
    g_orig.clear();
    g_rows.clear();
    g_rowOf.clear();
    g_wa.clear();
    g_typed.clear();
    g_btns.clear();
    g_boundRd = nullptr;
    g_rd = nullptr;
    sOpen = false;
}

bool isOpen() { return sOpen; }

static void toggleSoftKeyboardOnCanvasTap(int x, int y) {
    // On-screen keyboard is intentionally blocked during active typing sessions.
    (void)x;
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
        fthb::invalidateGlyphCache(); g_text.buildAll(V.S); bakeSprites(); break;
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
            if (g_pressed == B_NONE) toggleSoftKeyboardOnCanvasTap(static_cast<int>(lx), static_cast<int>(ly));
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
        gLastScale = V.S; gLastOutW = W; gLastOutH = H;
        g_text.buildAll(V.S); bakeSprites(); applyFontMetrics(); g_snap = true;
    } else if (std::fabs(V.S - gLastScale) > 0.015f) {
        gLastScale = V.S; gLastOutW = W; gLastOutH = H;
        g_text.buildAll(V.S); applyFontMetrics(); g_snap = true;
    } else if (std::abs(W - gLastOutW) > 2 || std::abs(H - gLastOutH) > 2) {
        gLastOutW = W; gLastOutH = H;
        applyFontMetrics(); g_snap = true;
    }

    if (!g_submitted && g_started) {
        while (g_real - g_lastTick >= 1.0) {
            g_lastTick += 1.0;
            g_remainSec = g_att.remainingSec(g_real);
            if (g_remainSec <= 0) { doSubmit(true); break; }
        }
        if (!g_submitted && g_real - g_lastStats >= 0.25) { g_lastStats = g_real; refreshStats(); }
    }

    for (int i = 0; i < B_COUNT; ++i)
        g_press[i] = approach(g_press[i], g_pressed == i ? 1.0f : 0.0f, 26.0f, clamped);
    if (g_rowsDirty) buildRows();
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
    g_text.buildAll(V.S);
    bakeSprites();
}

}  // namespace Raw
}  // namespace TTS
