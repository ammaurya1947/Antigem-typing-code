#include "notebook_session.hpp"
#include "app_prefs.hpp"
#include "hindi_keymap.hpp"
#include "keymap_heatmap.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"
#include "typing_backend.hpp"
#include "tts_utils.hpp"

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
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace NotebookSession {
namespace {

constexpr float DASH_H_1ROW = 52.f;
constexpr float DASH_H_2ROW = 96.f;
constexpr float TOP_BAR_H   = 28.f;
constexpr float REF_H_DP    = 411.4286f; // 720px / 1.75
constexpr int   START_FS = 28;
constexpr int   MIN_FS   = 14;
constexpr int   MAX_FS   = 48;
constexpr bool  USE_TEXT_INPUT = false; // match tts_custom.cpp / exam_typing.cpp physical key routing

typedef SDL_Color Color;
constexpr Color rgb(int r, int g, int b, int a = 255) {
    return Color{(Uint8)r, (Uint8)g, (Uint8)b, (Uint8)a};
}
const Color BLUE  = rgb(0, 162, 255);
const Color GREEN = rgb(46, 204, 113);
const Color ORANGE= rgb(230, 126, 34);
const Color WHITE = rgb(255, 255, 255);
const Color BLACK = rgb(0, 0, 0);
const Color QUITC = rgb(192, 57, 43);
const Color DARK  = rgb(30, 34, 40);
const Color GRAYT = rgb(120, 126, 136);

float clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }
float easeOutCubic(float t) { t = clamp01(t); return 1.f - std::pow(1.f - t, 3.f); }
Color withA(Color c, float a) { c.a = (Uint8)std::lround(c.a * clamp01(a)); return c; }
Color mixC(Color a, Color b, float t) {
    t = clamp01(t);
    return Color{(Uint8)std::lround(a.r + (b.r - a.r) * t),
                 (Uint8)std::lround(a.g + (b.g - a.g) * t),
                 (Uint8)std::lround(a.b + (b.b - a.b) * t), a.a};
}
std::string fmtS(const char* f, ...) {
    char b[160];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}
std::string upper(std::string s) {
    for (char& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}
std::string mmss(int sec) {
    sec = std::max(0, sec);
    return fmtS("%02d:%02d", sec / 60, sec % 60);
}

// =====================================================================
//  FreeType + HarfBuzz Multi-Script Engine (Latin + Devanagari)
// =====================================================================
namespace fthb {

constexpr int STYLE_BOLD = 1;
using Bytes = std::vector<unsigned char>;
static FT_Library g_lib = nullptr;

bool init() { return g_lib != nullptr || FT_Init_FreeType(&g_lib) == 0; }
void quit() { if (g_lib) { FT_Done_FreeType(g_lib); g_lib = nullptr; } }

const Bytes& decodeFB64(int fbIdx) {
    return TTF_ScriptText::fb64Bytes(fbIdx);
}

std::shared_ptr<Bytes> loadFileBytes(const char* path) {
    static std::unordered_map<std::string, std::shared_ptr<Bytes>> cache;
    auto it = cache.find(path);
    if (it != cache.end()) return it->second;
    std::shared_ptr<Bytes> out;
    auto tryPath = [&](const std::string& p) {
        size_t n = 0;
        if (void* d = SDL_LoadFile(p.c_str(), &n)) {
            if (n > 1024) out = std::make_shared<Bytes>((unsigned char*)d, (unsigned char*)d + n);
            SDL_free(d);
        }
    };
    tryPath(path);
    if (!out && path[0] != '/') {
        if (const char* bp = SDL_GetBasePath()) tryPath(std::string(bp) + path);
    }
    cache[path] = out;
    return out;
}

struct Font {
    uint64_t id = 0;
    std::shared_ptr<Bytes> bytes;
    const Bytes* staticBytes = nullptr;
    FT_Face ft = nullptr;
    hb_blob_t* blob = nullptr;
    hb_face_t* hbFace = nullptr;
    hb_font_t* hbFont = nullptr;
    int px = 0, asc = 0, desc = 0;
    bool bold = false;
};

static uint64_t g_nextFontId = 1;
static hb_buffer_t* g_hbBuf = nullptr;

hb_buffer_t* ensureHbBuf() {
    if (!g_hbBuf) g_hbBuf = hb_buffer_create();
    return g_hbBuf;
}

void dropGlyphsOf(uint64_t fontId);

Font* createFromMemory(const unsigned char* data, size_t len, const std::shared_ptr<Bytes>& owned,
                       const Bytes* staticRef, int px) {
    if (!g_lib || px < 1 || !data || len < 64) return nullptr;
    Font* f = new Font;
    f->id = g_nextFontId++;
    f->bytes = owned;
    f->staticBytes = staticRef;
    f->bytes = owned;
    f->staticBytes = staticRef;
    if (FT_New_Memory_Face(g_lib, data, (FT_Long)len, 0, &f->ft) != 0) {
        delete f;
        return nullptr;
    }
    if (FT_Set_Pixel_Sizes(f->ft, 0, (FT_UInt)px) != 0) {
        FT_Done_Face(f->ft);
        delete f;
        return nullptr;
    }
    f->blob = hb_blob_create(reinterpret_cast<const char*>(data), (unsigned)len,
                             HB_MEMORY_MODE_READONLY, nullptr, nullptr);
    f->hbFace = hb_face_create(f->blob, 0);
    f->hbFont = hb_font_create(f->hbFace);
    hb_ot_font_set_funcs(f->hbFont);
    hb_font_set_scale(f->hbFont, px * 64, px * 64);
    f->px = px;
    f->asc = (int)((f->ft->size->metrics.ascender + 63) >> 6);
    f->desc = (int)((-f->ft->size->metrics.descender + 63) >> 6);
    return f;
}

Font* openEmbedded(int fbIdx, int px) {
    const Bytes& b = decodeFB64(fbIdx);
    if (b.empty()) return nullptr;
    return createFromMemory(b.data(), b.size(), nullptr, &b, px);
}

Font* openPath(const char* path, int px) {
    auto b = loadFileBytes(path);
    if (!b || b->empty()) return nullptr;
    return createFromMemory(b->data(), b->size(), b, nullptr, px);
}

void close(Font* f) {
    if (!f) return;
    dropGlyphsOf(f->id);
    if (f->hbFont) hb_font_destroy(f->hbFont);
    if (f->hbFace) hb_face_destroy(f->hbFace);
    if (f->blob)   hb_blob_destroy(f->blob);
    if (f->ft)     FT_Done_Face(f->ft);
    delete f;
}

void destroyHbBuf() {
    if (g_hbBuf) { hb_buffer_destroy(g_hbBuf); g_hbBuf = nullptr; }
}

void setStyle(Font* f, int style) { if (f) f->bold = (style & STYLE_BOLD) != 0; }
int height(const Font* f) { return f ? (f->asc + f->desc) : 0; }
long boldStrength(const Font* f) {
    return FT_MulFix(f->ft->units_per_EM, f->ft->size->metrics.y_scale) / 14;
}

struct GlyphKey {
    uint64_t fontId = 0;
    uint32_t gid = 0;
    bool operator==(const GlyphKey& o) const { return fontId == o.fontId && gid == o.gid; }
};
struct GlyphHash {
    size_t operator()(const GlyphKey& k) const {
        return std::hash<uint64_t>()(k.fontId) ^ (std::hash<uint32_t>()(k.gid) * 0x9E3779B97F4A7C15ULL);
    }
};
struct GlyphTex {
    SDL_Texture* tex = nullptr;
    int w = 0, h = 0;
    int left = 0, top = 0;
    std::list<GlyphKey>::iterator lruIt;
};
static constexpr size_t kMaxGlyphCache = 1024;
static std::unordered_map<GlyphKey, GlyphTex, GlyphHash> g_glyphCache;
static std::list<GlyphKey> g_glyphLru;

void invalidateGlyphCache() {
    for (auto& kv : g_glyphCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    g_glyphCache.clear();
    g_glyphLru.clear();
}

void dropGlyphsOf(uint64_t fontId) {
    for (auto it = g_glyphCache.begin(); it != g_glyphCache.end();) {
        if (it->first.fontId == fontId) {
            if (it->second.tex) SDL_DestroyTexture(it->second.tex);
            g_glyphLru.erase(it->second.lruIt);
            it = g_glyphCache.erase(it);
        } else {
            ++it;
        }
    }
}

const GlyphTex* getGlyphTex(SDL_Renderer* rd, Font* f, uint32_t gid) {
    if (!f) return nullptr;
    GlyphKey key{f->id, gid};
    auto it = g_glyphCache.find(key);
    if (it != g_glyphCache.end()) {
        g_glyphLru.splice(g_glyphLru.begin(), g_glyphLru, it->second.lruIt);
        return it->second.tex ? &it->second : nullptr;
    }

    if (g_glyphCache.size() >= kMaxGlyphCache && !g_glyphLru.empty()) {
        GlyphKey oldKey = g_glyphLru.back();
        g_glyphLru.pop_back();
        auto oit = g_glyphCache.find(oldKey);
        if (oit != g_glyphCache.end()) {
            if (oit->second.tex) SDL_DestroyTexture(oit->second.tex);
            g_glyphCache.erase(oit);
        }
    }

    GlyphTex gt;
    if (FT_Load_Glyph(f->ft, gid, FT_LOAD_NO_BITMAP | FT_LOAD_DEFAULT) == 0) {
        FT_GlyphSlot slot = f->ft->glyph;
        if (f->bold && slot->format == FT_GLYPH_FORMAT_OUTLINE) {
            FT_Outline_Embolden(&slot->outline, boldStrength(f));
        }
        if (slot->format == FT_GLYPH_FORMAT_BITMAP || FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) == 0) {
            const FT_Bitmap& bm = slot->bitmap;
            gt.left = slot->bitmap_left;
            gt.top  = slot->bitmap_top;
            if (bm.width > 0 && bm.rows > 0) {
                SDL_Surface* sf = SDL_CreateSurface((int)bm.width, (int)bm.rows, SDL_PIXELFORMAT_RGBA32);
                if (sf) {
                    for (int y = 0; y < (int)bm.rows; ++y) {
                        Uint8* d = (Uint8*)sf->pixels + (size_t)y * sf->pitch;
                        const unsigned char* row = bm.buffer + (ptrdiff_t)y * bm.pitch;
                        for (int x = 0; x < (int)bm.width; ++x) {
                            Uint8 a = 0;
                            if (bm.pixel_mode == FT_PIXEL_MODE_GRAY) a = row[x];
                            else if (bm.pixel_mode == FT_PIXEL_MODE_MONO) a = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
                            d[x * 4 + 0] = d[x * 4 + 1] = d[x * 4 + 2] = 255;
                            d[x * 4 + 3] = a;
                        }
                    }
                    gt.tex = SDL_CreateTextureFromSurface(rd, sf);
                    if (gt.tex) {
                        SDL_SetTextureBlendMode(gt.tex, SDL_BLENDMODE_BLEND);
                        SDL_SetTextureScaleMode(gt.tex, SDL_SCALEMODE_NEAREST);
                    }
                    gt.w = (int)bm.width;
                    gt.h = (int)bm.rows;
                    SDL_DestroySurface(sf);
                }
            }
        }
    }
    g_glyphLru.push_front(key);
    gt.lruIt = g_glyphLru.begin();
    auto ins = g_glyphCache.emplace(key, gt);
    return ins.first->second.tex ? &ins.first->second : nullptr;
}

struct RunGlyph {
    uint32_t gid = 0;
    float x = 0.f, y = 0.f;
};
struct ShapedWord {
    std::vector<RunGlyph> glyphs;
    std::vector<Font*> fonts;
    int advPx = 0;
};

ShapedWord shapeMultiScriptWord(const std::string& utf8, Font* latinFont, Font* devaFont) {
    ShapedWord res;
    if (utf8.empty()) return res;
    std::u32string u = TTS::Utils::utf8ToU32(utf8);
    std::vector<TTS::Utils::ScriptSeg> segs;
    TTS::Utils::splitScriptSegs(u, segs);

    float penX = 0.f;
    hb_buffer_t* buf = ensureHbBuf();
    if (!buf) return res;
    for (const auto& seg : segs) {
        Font* f = (seg.deva && devaFont) ? devaFont : latinFont;
        if (!f) f = devaFont ? devaFont : latinFont;
        if (!f) continue;

        hb_buffer_reset(buf);
        hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
        hb_buffer_set_script(buf, seg.deva ? HB_SCRIPT_DEVANAGARI : HB_SCRIPT_LATIN);
        hb_buffer_set_language(buf, hb_language_from_string(seg.deva ? "hi" : "en", -1));
        hb_buffer_add_utf32(buf, reinterpret_cast<const uint32_t*>(seg.text.data()), (int)seg.text.size(), 0, (int)seg.text.size());
        hb_shape(f->hbFont, buf, nullptr, 0);

        unsigned n = 0;
        hb_glyph_info_t*     gi = hb_buffer_get_glyph_infos(buf, &n);
        hb_glyph_position_t* gp = hb_buffer_get_glyph_positions(buf, &n);
        long bAdj = f->bold ? boldStrength(f) : 0;
        for (unsigned i = 0; i < n; ++i) {
            RunGlyph rg;
            rg.gid = gi[i].codepoint;
            rg.x = penX + (gp[i].x_offset / 64.f);
            rg.y = -(gp[i].y_offset / 64.f);
            res.glyphs.push_back(rg);
            res.fonts.push_back(f);
            penX += ((gp[i].x_advance + bAdj) / 64.f);
        }
    }
    res.advPx = (int)std::lround(penX);
    return res;
}

void drawShapedWord(SDL_Renderer* rd, const ShapedWord& sw, float baseX, float baselineY, Color c) {
    if (c.a == 0) return;
    for (size_t i = 0; i < sw.glyphs.size(); ++i) {
        const GlyphTex* gt = getGlyphTex(rd, sw.fonts[i], sw.glyphs[i].gid);
        if (!gt) continue;
        SDL_SetTextureColorMod(gt->tex, c.r, c.g, c.b);
        SDL_SetTextureAlphaMod(gt->tex, c.a);
        SDL_FRect dst{
            std::round(baseX + sw.glyphs[i].x + (float)gt->left),
            std::round(baselineY + sw.glyphs[i].y - (float)gt->top),
            (float)gt->w, (float)gt->h
        };
        SDL_RenderTexture(rd, gt->tex, nullptr, &dst);
    }
}

}  // namespace fthb

// =====================================================================
//  Globals & Font Engine
// =====================================================================
static SDL_Window*   g_win = nullptr;
static SDL_Renderer* g_rd  = nullptr;
static SDL_Renderer* g_boundRd = nullptr;
static int   g_winW = 1280, g_winH = 720;
static float S = 1.75f;
static bool  g_open = false;
static bool  g_softKbActive = false;
static NotebookSession::Config g_cfg;

float curDashH() {
    float W = (float)g_winW / S;
    return (W < 620.f) ? DASH_H_2ROW : DASH_H_1ROW;
}

void startTextInputPlain() {
    // Active typing sessions never show the on-screen keyboard; keep physical
    // keyboard routing on KEY_DOWN (no IME composition state).
    g_softKbActive = false;
}

void stopTextInputPlain() {
    g_softKbActive = false;
    if (g_win) SDL_StopTextInput(g_win);
}

enum Slot {
    F_WORD,      // English mono word text
    F_DEVA,      // Hindi Devanagari word text (proportional HarfBuzz)
    F_PV,        // 16 bold mono (stat value)
    F_PL,        // 7 (stat label)
    F_BTN,       // 11 bold (QUIT / FINISH / CLEAR ALL)
    F_FB,        // 19 bold (- / +)
    F_FV,        // 13 bold mono (font size value)
    F_QT,        // 20 bold (quit title)
    F_QS,        // 13 (quit subtitle)
    F_QB,        // 14 bold (quit buttons)
    F_RT,        // 22 bold (result title)
    F_RL,        // 10 bold (result labels)
    F_RBIG,      // 52 bold mono (result WPM)
    F_RVAL,      // 18 bold mono (result tile values)
    F_RBTN,      // 14 bold (result buttons)
    F_COUNT
};
enum { WT_REG = 0, WT_MED = 1, WT_SEMI = 2, WT_BOLD = 3 };
struct FontDef { float dp; int weight; bool mono; bool deva; };
static const FontDef FONT_DEFS[F_COUNT] = {
    {28.f, WT_REG,  true,  false}, // F_WORD (Mono Regular)
    {28.f, WT_REG,  false, true},  // F_DEVA (Devanagari Regular)
    {14.5f,WT_MED,  false, false}, // F_PV (sleek light status numerals)
    {8.6f, WT_MED,  false, false}, // F_PL (crisp status labels)
    {12.0f,WT_SEMI, false, false}, // F_BTN (action buttons)
    {16.5f,WT_MED,  false, false}, // F_FB (- / +)
    {12.5f,WT_MED,  false, false}, // F_FV (font size value)
    {20.f, WT_BOLD, false, false}, // F_QT (quit title)
    {13.f, WT_REG,  false, false}, // F_QS (quit subtitle)
    {13.5f,WT_SEMI, false, false}, // F_QB (quit buttons)
    {21.f, WT_BOLD, false, false}, // F_RT (result title)
    {10.f, WT_SEMI, false, false}, // F_RL (result labels)
    {50.f, WT_SEMI, false, false}, // F_RBIG (result WPM)
    {17.f, WT_SEMI, false, false}, // F_RVAL (result tile values)
    {13.5f,WT_SEMI, false, false}  // F_RBTN (result buttons)
};

static fthb::Font* loadSlotFont(int px, const FontDef& def) {
    if (def.deva) {
        int emb = (def.weight >= WT_SEMI) ? 10 : 9;
        if (fthb::Font* f = fthb::openEmbedded(emb, px)) return f;
        static const char* devaPaths[] = {"/system/fonts/NotoSansDevanagari-VF.ttf", "/system/fonts/NotoSansDevanagari-Regular.ttf"};
        for (const char* p : devaPaths) if (fthb::Font* f = fthb::openPath(p, px)) {
            if (def.weight >= WT_BOLD) fthb::setStyle(f, fthb::STYLE_BOLD);
            return f;
        }
    }
    if (def.mono) {
        int emb = (def.weight >= WT_BOLD) ? 8 : 7;
        if (fthb::Font* f = fthb::openEmbedded(emb, px)) return f;
        static const char* monoPaths[] = {"/system/fonts/DroidSansMono.ttf", "/system/fonts/RobotoMono-Regular.ttf"};
        for (const char* p : monoPaths) if (fthb::Font* f = fthb::openPath(p, px)) {
            if (def.weight >= WT_BOLD) fthb::setStyle(f, fthb::STYLE_BOLD);
            return f;
        }
    } else {
        int emb = std::clamp(def.weight, 0, 3); // Inter Regular(0), Medium(1), SemiBold(2), Bold(3)
        if (fthb::Font* f = fthb::openEmbedded(emb, px)) return f;
        static const char* sansPaths[] = {"/system/fonts/Roboto-Regular.ttf", "/system/fonts/DroidSans.ttf"};
        for (const char* p : sansPaths) if (fthb::Font* f = fthb::openPath(p, px)) {
            if (def.weight >= WT_BOLD) fthb::setStyle(f, fthb::STYLE_BOLD);
            return f;
        }
    }
    return nullptr;
}

static fthb::Font* g_slotFonts[F_COUNT] = {};
static std::unordered_map<std::string, fthb::ShapedWord> g_wordCache;
static int g_wordCacheFs = -1;
static float g_wordCacheScale = -1.f;

struct UiTextTex {
    SDL_Texture* tex = nullptr;
    int w = 0, h = 0;
    int leftOff = 0, topOff = 0;
    int advPx = 0;
    std::list<std::string>::iterator lruIt;
};
static constexpr size_t kMaxUiTextCache = 256;
static std::unordered_map<std::string, UiTextTex> g_uiTextCache;
static std::list<std::string> g_uiTextLru;

void clearUiTextCache() {
    for (auto& kv : g_uiTextCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    g_uiTextCache.clear();
    g_uiTextLru.clear();
}

void clearCaches() {
    g_wordCache.clear();
    clearUiTextCache();
    fthb::invalidateGlyphCache();
    for (int i = 0; i < F_COUNT; ++i) {
        if (g_slotFonts[i]) { fthb::close(g_slotFonts[i]); g_slotFonts[i] = nullptr; }
    }
    g_boundRd = nullptr;
}

void buildFonts(int wordFsDp) {
    clearCaches();
    for (int i = 0; i < F_COUNT; ++i) {
        float dp = (i == F_WORD || i == F_DEVA) ? (float)wordFsDp : FONT_DEFS[i].dp;
        int px = std::max(8, (int)std::lround(dp * S));
        g_slotFonts[i] = loadSlotFont(px, FONT_DEFS[i]);
    }
    g_wordCacheFs = wordFsDp;
    g_wordCacheScale = S;
    g_boundRd = g_rd;
}

void rebuildWordFonts(int wordFsDp) {
    g_wordCache.clear();
    clearUiTextCache();
    for (int idx : {F_WORD, F_DEVA}) {
        if (g_slotFonts[idx]) { fthb::close(g_slotFonts[idx]); g_slotFonts[idx] = nullptr; }
        int px = std::max(8, (int)std::lround((float)wordFsDp * S));
        g_slotFonts[idx] = loadSlotFont(px, FONT_DEFS[idx]);
    }
    g_wordCacheFs = wordFsDp;
}

const fthb::ShapedWord& shapedWord(const std::string& tok) {
    auto it = g_wordCache.find(tok);
    if (it != g_wordCache.end()) return it->second;
    if (g_wordCache.size() > 1500) g_wordCache.clear();
    fthb::Font* lf = g_slotFonts[F_WORD];
    fthb::Font* df = g_slotFonts[F_DEVA];
    auto ins = g_wordCache.emplace(tok, fthb::shapeMultiScriptWord(tok, lf, df));
    return ins.first->second;
}

const UiTextTex* getUiTextTex(Slot slot, const std::string& s, float spDp) {
    if (s.empty() || !g_slotFonts[slot] || !g_rd) return nullptr;
    int spQ = (int)std::lround(spDp * 100.f);
    std::string key = std::to_string((int)slot) + "|" + std::to_string(spQ) + "|" + s;
    auto it = g_uiTextCache.find(key);
    if (it != g_uiTextCache.end()) {
        g_uiTextLru.splice(g_uiTextLru.begin(), g_uiTextLru, it->second.lruIt);
        return &it->second;
    }

    if (g_uiTextCache.size() >= kMaxUiTextCache && !g_uiTextLru.empty()) {
        const std::string& oldKey = g_uiTextLru.back();
        auto oit = g_uiTextCache.find(oldKey);
        if (oit != g_uiTextCache.end()) {
            if (oit->second.tex) SDL_DestroyTexture(oit->second.tex);
            g_uiTextCache.erase(oit);
        }
        g_uiTextLru.pop_back();
    }

    fthb::Font* lf = g_slotFonts[slot];
    fthb::Font* df = g_slotFonts[F_DEVA];

    struct Placed { fthb::Font* f; uint32_t gid; int x; int y; };
    std::vector<Placed> placed;
    float pen = 0.f;
    if (spDp <= 0.001f) {
        fthb::ShapedWord sw = fthb::shapeMultiScriptWord(s, lf, df);
        placed.reserve(sw.glyphs.size());
        for (size_t i = 0; i < sw.glyphs.size(); ++i) {
            placed.push_back({sw.fonts[i], sw.glyphs[i].gid, (int)std::lround(sw.glyphs[i].x), (int)std::lround(sw.glyphs[i].y)});
        }
        pen = (float)sw.advPx;
    } else {
        float spPx = spDp * S;
        std::u32string u = TTS::Utils::utf8ToU32(s);
        for (size_t idx = 0; idx < u.size(); ++idx) {
            std::string g;
            uint32_t v = (uint32_t)u[idx];
            if (v < 0x80) g.push_back((char)v);
            else if (v < 0x800) { g.push_back((char)(0xC0 | (v >> 6))); g.push_back((char)(0x80 | (v & 0x3F))); }
            else if (v < 0x10000) { g.push_back((char)(0xE0 | (v >> 12))); g.push_back((char)(0x80 | ((v >> 6) & 0x3F))); g.push_back((char)(0x80 | (v & 0x3F))); }
            else { g.push_back((char)(0xF0 | (v >> 18))); g.push_back((char)(0x80 | ((v >> 12) & 0x3F))); g.push_back((char)(0x80 | ((v >> 6) & 0x3F))); g.push_back((char)(0x80 | (v & 0x3F))); }
            fthb::ShapedWord sw = fthb::shapeMultiScriptWord(g, lf, df);
            for (size_t i = 0; i < sw.glyphs.size(); ++i) {
                placed.push_back({sw.fonts[i], sw.glyphs[i].gid, (int)std::lround(pen + sw.glyphs[i].x), (int)std::lround(sw.glyphs[i].y)});
            }
            pen += (float)sw.advPx + (idx + 1 < u.size() ? spPx : 0.f);
        }
    }

    UiTextTex entry;
    entry.advPx = (int)std::lround(pen);

    struct RenderedG { int x0, y0, w, h; std::vector<Uint8> alpha; };
    std::vector<RenderedG> rgs;
    rgs.reserve(placed.size());
    int minX = 100000, minY = 100000, maxX = -100000, maxY = -100000;
    for (const auto& pg : placed) {
        if (!pg.f) continue;
        if (FT_Load_Glyph(pg.f->ft, pg.gid, FT_LOAD_NO_BITMAP | FT_LOAD_DEFAULT) != 0) continue;
        FT_GlyphSlot gs = pg.f->ft->glyph;
        if (pg.f->bold && gs->format == FT_GLYPH_FORMAT_OUTLINE) {
            FT_Outline_Embolden(&gs->outline, fthb::boldStrength(pg.f));
        }
        if (gs->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(gs, FT_RENDER_MODE_NORMAL) != 0) continue;
        const FT_Bitmap& bm = gs->bitmap;
        if (bm.width == 0 || bm.rows == 0) continue;
        RenderedG rg;
        rg.x0 = pg.x + gs->bitmap_left;
        rg.y0 = pg.y - gs->bitmap_top;
        rg.w = (int)bm.width;
        rg.h = (int)bm.rows;
        rg.alpha.resize((size_t)rg.w * rg.h);
        for (int y = 0; y < rg.h; ++y) {
            const unsigned char* row = bm.buffer + (ptrdiff_t)y * bm.pitch;
            for (int x = 0; x < rg.w; ++x) {
                Uint8 a = 0;
                if (bm.pixel_mode == FT_PIXEL_MODE_GRAY) a = row[x];
                else if (bm.pixel_mode == FT_PIXEL_MODE_MONO) a = ((row[x >> 3] >> (7 - (x & 7))) & 1) ? 255 : 0;
                rg.alpha[(size_t)y * rg.w + x] = a;
            }
        }
        minX = std::min(minX, rg.x0);
        minY = std::min(minY, rg.y0);
        maxX = std::max(maxX, rg.x0 + rg.w);
        maxY = std::max(maxY, rg.y0 + rg.h);
        rgs.push_back(std::move(rg));
    }

    if (!rgs.empty() && maxX > minX && maxY > minY) {
        int tw = maxX - minX, th = maxY - minY;
        if (SDL_Surface* sf = SDL_CreateSurface(tw, th, SDL_PIXELFORMAT_RGBA32)) {
            SDL_ClearSurface(sf, 0.f, 0.f, 0.f, 0.f);
            for (const auto& rg : rgs) {
                for (int y = 0; y < rg.h; ++y) {
                    Uint8* d = (Uint8*)sf->pixels + (size_t)(rg.y0 - minY + y) * sf->pitch;
                    for (int x = 0; x < rg.w; ++x) {
                        Uint8 sa = rg.alpha[(size_t)y * rg.w + x];
                        if (!sa) continue;
                        Uint8* px = d + (rg.x0 - minX + x) * 4;
                        px[0] = px[1] = px[2] = 255;
                        px[3] = (Uint8)std::min(255, (int)px[3] + (int)sa - ((int)px[3] * (int)sa) / 255);
                    }
                }
            }
            entry.tex = SDL_CreateTextureFromSurface(g_rd, sf);
            if (entry.tex) {
                SDL_SetTextureBlendMode(entry.tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(entry.tex, SDL_SCALEMODE_NEAREST);
            }
            entry.w = tw;
            entry.h = th;
            entry.leftOff = minX;
            entry.topOff = minY;
            SDL_DestroySurface(sf);
        }
    }

    g_uiTextLru.push_front(key);
    entry.lruIt = g_uiTextLru.begin();
    auto ins = g_uiTextCache.emplace(std::move(key), entry);
    return &ins.first->second;
}

float uiWidthDp(Slot slot, const std::string& s, float spDp = 0.f) {
    const UiTextTex* t = getUiTextTex(slot, s, spDp);
    return t ? (float)t->advPx / S : 0.f;
}

float uiHeightDp(Slot slot) {
    return g_slotFonts[slot] ? (float)fthb::height(g_slotFonts[slot]) / S : 14.f;
}

void drawUi(Slot slot, const std::string& s, float xDp, float yDp, Color c, float spDp = 0.f) {
    if (s.empty() || !g_slotFonts[slot] || c.a == 0) return;
    const UiTextTex* t = getUiTextTex(slot, s, spDp);
    if (!t || !t->tex) return;
    fthb::Font* lf = g_slotFonts[slot];
    float baseline = std::round(yDp * S + (float)lf->asc);
    SDL_SetTextureColorMod(t->tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t->tex, c.a);
    SDL_FRect dst{std::round(xDp * S) + (float)t->leftOff, baseline + (float)t->topOff, (float)t->w, (float)t->h};
    SDL_RenderTexture(g_rd, t->tex, nullptr, &dst);
}

void TC(Slot f, const std::string& s, float cx, float cy, Color c, float sp = 0.f) {
    float w = uiWidthDp(f, s, sp);
    float h = uiHeightDp(f);
    drawUi(f, s, cx - w * 0.5f, cy - h * 0.5f, c, sp);
}
void TB(Slot f, const std::string& s, float x, float y, float w, float h, Color c, float sp = 0.f) {
    TC(f, s, x + w * 0.5f, y + h * 0.5f, c, sp);
}
void TL(Slot f, const std::string& s, float x, float y, Color c, float sp = 0.f) {
    drawUi(f, s, x, y, c, sp);
}

// =====================================================================
//  Rounded AA Helpers & Hit Regions (strictly card-rendering-rules compliant)
// =====================================================================
void fillR(float x, float y, float w, float h, Color c) {
    SDL_SetRenderDrawColor(g_rd, c.r, c.g, c.b, c.a);
    SDL_FRect r{x * S, y * S, w * S, h * S};
    SDL_RenderFillRect(g_rd, &r);
}

void fillRound(float x, float y, float w, float h, float rad, Color c) {
    if (w <= 0.f || h <= 0.f || c.a == 0) return;
    float rx = std::min(rad * S, std::min(w * S, h * S) * 0.5f);
    TTS::Utils::fillRoundedPx(g_rd, x * S, y * S, w * S, h * S, rx, c.r, c.g, c.b, c.a);
}

void strokeRound(float x, float y, float w, float h, float rad, float bw, Color c) {
    if (w <= 0.f || h <= 0.f || c.a == 0) return;
    float rx = std::min(rad * S, std::min(w * S, h * S) * 0.5f);
    TTS::Utils::strokeRoundedPx(g_rd, x * S, y * S, w * S, h * S, rx, std::max(1.f, bw * S), c.r, c.g, c.b, c.a);
}

void shadowRound(float x, float y, float w, float h, float rad, float offY, float blur, float a) {
    float rx = std::min(rad * S, std::min(w * S, h * S) * 0.5f);
    float clampedOff = std::min(offY, 1.0f);
    TTS::Utils::outerHaloRoundedPx(g_rd, x * S, y * S, w * S, h * S, rx,
                                   clampedOff * S, blur * S, 0, 0, 0, a, false);
}

void gradientV(Color top, Color bot) {
    auto fc = [](Color c) { return SDL_FColor{c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f}; };
    SDL_Vertex v[4] = {
        {{0, 0}, fc(top), {0, 0}}, {{(float)g_winW, 0}, fc(top), {0, 0}},
        {{(float)g_winW, (float)g_winH}, fc(bot), {0, 0}}, {{0, (float)g_winH}, fc(bot), {0, 0}},
    };
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(g_rd, nullptr, v, 4, idx, 6);
}

enum Id {
    ID_NONE = 0, ID_FONT_DEC, ID_FONT_INC, ID_CLEAR, ID_QUIT, ID_FINISH, ID_KB,
    ID_Q_BG, ID_Q_CARD, ID_Q_CANCEL, ID_Q_CONFIRM, ID_R_NEW, ID_R_HOME, ID_COUNT
};
struct Reg { SDL_FRect r; int id; };
static std::vector<Reg> g_regs;
void addReg(float x, float y, float w, float h, int id) {
    g_regs.push_back({SDL_FRect{x * S, y * S, w * S, h * S}, id});
}
int regAt(float px, float py) {
    for (int i = (int)g_regs.size() - 1; i >= 0; --i) {
        const SDL_FRect& r = g_regs[i].r;
        if (px >= r.x && px <= r.x + r.w && py >= r.y && py <= r.y + r.h) return g_regs[i].id;
    }
    return ID_NONE;
}

// =====================================================================
//  Session State & Word-Wrap Notebook Engine (UTF-8 + Target Rules)
// =====================================================================
struct TokenBox {
    std::string text;
    int  line = 0;
    float xPx = 0.f;
    float wPx = 0.f;
    bool isActiveWord = false;
};

struct Result {
    int wpm = 0;
    int words = 0;
    int keys = 0;
    int chars = 0;
    int longest = 0;
    int elapsed = 0;
    float avgWord = 0.f;
    std::string reason;
};

static std::string g_text;
static int   g_fs = START_FS;
static int   g_remain = 0, g_elapsed = 0;
static bool  g_started = false, g_finished = false, g_quitVisible = false, g_hasResult = false;
static double g_realNow = 0.0, g_startReal = 0.0, g_simBoost = 0.0;
static Result g_result;
static float g_resT = 0.f;

static std::vector<TokenBox> g_tokens;
static int   g_lines = 1;
static float g_scrollY = 0.f;      // dp
static float g_maxScrollY = 0.f;
static bool  g_autoScroll = true;
static float g_caretXPx = 0.f;
static int   g_caretLine = 0;

static int   g_downId = ID_NONE;
static bool  g_seenFinger = false;
static bool  g_hasFinger = false;
static SDL_FingerID g_activeFinger = 0;
static bool  g_dragging = false;
static bool  g_tapSheet = false;
static float g_downX = 0.f, g_downY = 0.f;
static float g_dragY = 0.f;
static float g_scrollVel = 0.f;
static Uint64 g_lastMoveNs = 0;
static float g_pressV[ID_COUNT] = {};
static std::string g_toast;
static float g_toastT = 0.f;

struct Stats {
    int words = 0;
    int completedWords = 0;
    int keys = 0;
    int chars = 0;
    int wpm = 0;
    int longest = 0;
    float avgWord = 0.f;
};

static Stats g_cachedStats;
static bool  g_statsDirty = true;
static int   g_statsElapsedSec = -1;

Stats calcStats(const std::string& t, double elapsedSec);

const Stats& cachedStats(double elapsedExact) {
    int sec = (int)std::floor(elapsedExact);
    if (g_statsDirty || sec != g_statsElapsedSec) {
        g_cachedStats = calcStats(g_text, elapsedExact);
        g_statsDirty = false;
        g_statsElapsedSec = sec;
    }
    return g_cachedStats;
}

Stats calcStats(const std::string& t, double elapsedSec) {
    Stats st;
    bool inWord = false;
    int curWordCps = 0;
    int totalWordCps = 0;
    std::u32string u = TTS::Utils::utf8ToU32(t);
    for (char32_t cp : u) {
        bool ws = (cp == U' ' || cp == U'\n' || cp == U'\t' || cp == U'\r');
        if (cp != U' ' && cp != U'\n' && cp != U'\r' && cp != U'\t') ++st.keys;
        else if (cp == U' ') ++st.keys;
        if (!ws) {
            if (!inWord) { ++st.words; curWordCps = 0; }
            inWord = true;
            ++curWordCps;
            ++totalWordCps;
        } else {
            if (inWord) {
                ++st.completedWords;
                st.longest = std::max(st.longest, curWordCps);
            }
            inWord = false;
            curWordCps = 0;
        }
    }
    if (inWord) st.longest = std::max(st.longest, curWordCps);
    st.chars = (int)u.size();
    st.avgWord = st.words > 0 ? (float)totalWordCps / (float)st.words : 0.f;

    double mins = elapsedSec / 60.0;
    if (mins > 0.005 && st.chars > 0) {
        st.wpm = (int)std::lround(((double)st.chars / 5.0) / mins);
    }
    return st;
}

void showToast(const std::string& msg) {
    g_toast = msg;
    g_toastT = 1.6f;
}

void layoutText() {
    g_tokens.clear();
    const float maxLineW = std::max(80.f, (float)g_winW * 0.80f);
    const int spaceAdv = std::max(4, shapedWord(" ").advPx);

    // Determine range of current (last non-space) word for highlightRunning
    size_t lastWordStart = std::string::npos;
    {
        size_t p = g_text.size();
        if (p > 0) {
            size_t ls = g_text.find_last_of(" \n\r\t");
            if (ls == std::string::npos) lastWordStart = 0;
            else if (ls + 1 < g_text.size()) lastWordStart = ls + 1;
        }
    }

    int line = 0;
    float xPx = 0.f;
    size_t i = 0;
    while (i < g_text.size()) {
        char c = g_text[i];
        if (c == '\n') {
            ++line;
            xPx = 0.f;
            ++i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            xPx += (float)spaceAdv;
            if (xPx > maxLineW) {
                ++line;
                xPx = 0.f;
            }
            ++i;
            continue;
        }
        size_t j = i;
        while (j < g_text.size() && g_text[j] != ' ' && g_text[j] != '\n' && g_text[j] != '\t' && g_text[j] != '\r') ++j;
        std::string word = g_text.substr(i, j - i);
        const fthb::ShapedWord& sw = shapedWord(word);
        float wPx = (float)sw.advPx;
        if (xPx > 0.5f && xPx + wPx > maxLineW) {
            ++line;
            xPx = 0.f;
        }
        if (wPx <= maxLineW) {
            TokenBox tb;
            tb.text = word;
            tb.line = line;
            tb.xPx = xPx;
            tb.wPx = wPx;
            tb.isActiveWord = (i == lastWordStart);
            g_tokens.push_back(std::move(tb));
            xPx += wPx;
        } else {
            // Very long unbroken token: wrap codepoint by codepoint
            std::string chunk;
            float cxPx = 0.f;
            for (size_t k = 0; k < word.size();) {
                unsigned char uc = (unsigned char)word[k];
                size_t cl = (uc < 0x80) ? 1 : ((uc & 0xE0) == 0xC0) ? 2 : ((uc & 0xF0) == 0xE0) ? 3 : 4;
                if (k + cl > word.size()) cl = word.size() - k;
                std::string next = chunk + word.substr(k, cl);
                float nw = (float)shapedWord(next).advPx;
                if (!chunk.empty() && xPx + nw > maxLineW) {
                    g_tokens.push_back({chunk, line, xPx, cxPx, (i == lastWordStart)});
                    ++line;
                    xPx = 0.f;
                    chunk = word.substr(k, cl);
                    cxPx = (float)shapedWord(chunk).advPx;
                } else {
                    chunk = next;
                    cxPx = nw;
                }
                k += cl;
            }
            if (!chunk.empty()) {
                g_tokens.push_back({chunk, line, xPx, cxPx, (i == lastWordStart)});
                xPx += cxPx;
            }
        }
        i = j;
    }

    g_lines = line + 1;
    g_caretLine = line;
    g_caretXPx = xPx;

    float lh = g_fs * 1.8f;
    float displayH = g_winH / S - (curDashH() + 2.f) - TOP_BAR_H;
    g_maxScrollY = std::max(0.f, (g_lines + 1) * lh - displayH);
    if (g_autoScroll) g_scrollY = g_maxScrollY;
    else g_scrollY = std::clamp(g_scrollY, 0.f, g_maxScrollY);
}

void setFontSize(int fs) {
    g_fs = std::clamp(fs, MIN_FS, MAX_FS);
    rebuildWordFonts(g_fs);
    layoutText();
}

void finishSession(const std::string& reason) {
    if (g_finished) return;
    g_finished = true;
    stopTextInputPlain();

    double elapsedExact = g_started ? std::max(0.0, g_realNow - g_startReal) : 0.0;
    int el = (int)std::lround(elapsedExact);
    Stats st = calcStats(g_text, elapsedExact);

    g_result = {st.wpm, st.words, st.keys, st.chars, st.longest, el, st.avgWord, reason};
    g_hasResult = true;
    g_resT = 0.f;

    // Record active notebook duration & streak into Home Telemetry without altering keymap stats
    if (g_started && elapsedExact >= 1.0 && st.keys > 0) {
        KeymapHeatmap::KeyGrid empty[2];
        bool isHi = (g_cfg.language == "hi");
        empty[0].initForLayout(isHi ? 1 : 0, 0);
        empty[1].initForLayout(isHi ? 1 : 0, 1);
        TypingBackend::recordLearnPractice(isHi, elapsedExact, st.keys, 0, empty);
    }
}

void newSession(bool rebuildFonts = true) {
    g_text.clear();
    g_statsDirty = true;
    g_statsElapsedSec = -1;
    g_remain = g_cfg.durationMin > 0 ? g_cfg.durationMin * 60 : 0;
    g_elapsed = 0;
    g_simBoost = 0.0;
    static const Uint64 freq = SDL_GetPerformanceFrequency();
    g_realNow = (double)SDL_GetPerformanceCounter() / (double)freq;
    g_started = g_finished = g_quitVisible = g_hasResult = false;
    g_autoScroll = true;
    g_scrollY = g_maxScrollY = 0.f;
    g_scrollVel = 0.f;
    g_toastT = 0.f;
    if (rebuildFonts) rebuildWordFonts(g_fs);
    layoutText();
    if (USE_TEXT_INPUT) startTextInputPlain();
    else stopTextInputPlain();
}

void clearAll() {
    if (g_finished || g_quitVisible) return;
    g_text.clear();
    g_statsDirty = true;
    g_autoScroll = true;
    g_scrollVel = 0.f;
    layoutText();
}

void checkTargetsAfterInput(bool endedWord) {
    if (!g_cfg.targetEnabled || g_cfg.targetValue <= 0 || g_finished) return;
    double elapsedExact = g_started ? std::max(0.0, g_realNow - g_startReal) : 0.0;
    const Stats& st = cachedStats(elapsedExact);
    if (g_cfg.targetWords) {
        if (endedWord && st.completedWords >= g_cfg.targetValue) {
            finishSession("Word Target Reached!");
        }
    } else {
        if (st.keys >= g_cfg.targetValue) {
            finishSession("Keystroke Target Reached!");
        }
    }
}

static constexpr size_t kMaxNotebookTextBytes = 65536u;

static size_t utf8SafePrefixLen(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s.size();
    size_t cut = maxBytes;
    while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) --cut;
    return cut;
}

void typeUtf8(const std::string& rawAdd) {
    if (g_finished || g_quitVisible || rawAdd.empty()) return;
    if (g_text.size() >= kMaxNotebookTextBytes) {
        showToast("Notebook limit reached (64 KB)");
        return;
    }
    std::string add = rawAdd;
    bool endedWord = false;
    if (g_cfg.language == "hi" && add.size() == 1 && (unsigned char)add[0] >= 32 && (unsigned char)add[0] < 127) {
        char c = add[0];
        if (c == ' ') {
            endedWord = true;
        } else if (c == 'z' || c == 'Z') {
            return;
        } else {
            add = HindiKeymap::mapChar(add, true);
            if (add.empty()) return;
        }
    } else if (add == " " || add == "\n") {
        endedWord = true;
    }

    size_t room = kMaxNotebookTextBytes - g_text.size();
    if (add.size() > room) {
        add.resize(utf8SafePrefixLen(add, room));
        if (add.empty()) {
            showToast("Notebook limit reached (64 KB)");
            return;
        }
    }

    if (!g_started) {
        g_started = true;
        g_startReal = g_realNow;
    }
    g_text += add;
    g_statsDirty = true;
    g_autoScroll = true;
    layoutText();
    bool trailingEnded = endedWord || (!g_text.empty() && (g_text.back() == ' ' || g_text.back() == '\n'));
    checkTargetsAfterInput(trailingEnded);
}

void typeBackspace(bool wholeWord) {
    if (g_finished || g_quitVisible) return;
    if (!g_cfg.useBackspace) {
        showToast("Backspace disabled by settings");
        return;
    }
    if (g_text.empty()) return;
    if (wholeWord) {
        while (!g_text.empty() && (g_text.back() == ' ' || g_text.back() == '\n' ||
                                   g_text.back() == '\r' || g_text.back() == '\t')) {
            TTS::Utils::popLastUtf8(g_text);
        }
        while (!g_text.empty() && g_text.back() != ' ' && g_text.back() != '\n' &&
               g_text.back() != '\r' && g_text.back() != '\t') {
            TTS::Utils::popLastUtf8(g_text);
        }
    } else {
        TTS::Utils::popLastUtf8(g_text);
    }
    g_statsDirty = true;
    g_autoScroll = true;
    layoutText();
}

bool keyToChar(SDL_Keycode k, SDL_Keymod m, char& out) {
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

// =====================================================================
//  Rendering
// =====================================================================
void drawPillStat(float x, float y, float w, float h, const std::string& val, const char* label, Color vc, float frac = -1.f) {
    fillRound(x, y, w, h, 9.f, rgb(18, 27, 46));
    strokeRound(x, y, w, h, 9.f, 1.3f, withA(vc, 0.52f));
    TC(F_PV, val, x + w * 0.5f, y + h * 0.34f, vc);
    TC(F_PL, label, x + w * 0.5f, y + h * 0.70f, rgb(226, 232, 240), 0.6f);
    if (frac >= 0.f) {
        float bw = std::max(4.f, w - 12.f);
        fillRound(x + 6.f, y + h - 4.5f, bw, 2.2f, 1.1f, rgb(255, 255, 255, 26));
        if (frac > 0.005f) {
            fillRound(x + 6.f, y + h - 4.5f, std::max(2.2f, bw * clamp01(frac)), 2.2f, 1.1f, vc);
        }
    }
}

void drawQuitModal() {
    const float W = g_winW / S, H = g_winH / S;
    fillR(0.f, 0.f, W, H, rgb(0, 0, 0, 191));
    addReg(0.f, 0.f, W, H, ID_Q_BG);
    float cw = std::min(340.f, W - 64.f), pad = 26.f;
    float tH = uiHeightDp(F_QT), sH = uiHeightDp(F_QS), bH = uiHeightDp(F_QB) + 24.f;
    float ch = pad + tH + 8.f + sH + 22.f + bH + pad;
    float cx = (W - cw) * 0.5f, cy = (H - ch) * 0.5f;
    shadowRound(cx, cy, cw, ch, 20.f, 6.f, 18.f, 0.35f);
    fillRound(cx, cy, cw, ch, 20.f, WHITE);
    addReg(cx, cy, cw, ch, ID_Q_CARD);
    TB(F_QT, "Quit Session?", cx, cy + pad, cw, tH, rgb(26, 26, 26));
    TB(F_QS, "Return to Typing Maestro Home?", cx, cy + pad + tH + 8.f, cw, sH, rgb(102, 102, 102));
    float by = cy + pad + tH + 8.f + sH + 22.f, bw = (cw - 2.f * pad - 12.f) * 0.5f;
    fillRound(cx + pad, by, bw, bH, 12.f, rgb(240, 242, 245));
    TB(F_QB, "Keep Typing", cx + pad, by, bw, bH, rgb(51, 51, 51));
    addReg(cx + pad, by, bw, bH, ID_Q_CANCEL);
    fillRound(cx + pad + bw + 12.f, by, bw, bH, 12.f, QUITC);
    TB(F_QB, "Quit", cx + pad + bw + 12.f, by, bw, bH, WHITE);
    addReg(cx + pad + bw + 12.f, by, bw, bH, ID_Q_CONFIRM);
}

void drawTyping() {
    const float W = g_winW / S, H = g_winH / S;
    const float dashH = curDashH();
    fillR(0.f, 0.f, W, H, rgb(252, 253, 255));

    const float lh = g_fs * 1.8f;
    const float vpTop = TOP_BAR_H, vpBot = H - dashH - 2.f;
    const float leftPx = g_winW * 0.1f;
    const float padTop = (lh - g_fs) * 0.5f;
    auto lineTop = [&](int line) { return TOP_BAR_H + padTop + line * lh - g_scrollY; };

    // Classic subtle notebook vertical left margin rule
    {
        float mx = std::max(8.f * S, leftPx - 14.f * S);
        SDL_SetRenderDrawColor(g_rd, 244, 114, 136, 135);
        SDL_FRect mr{std::floor(mx), vpTop * S, 1.2f, (vpBot - vpTop) * S};
        SDL_RenderFillRect(g_rd, &mr);
    }

    // Notebook horizontal rules aligned cleanly under each text row (start directly at first visible rule)
    int firstRule = std::max(0, (int)std::floor((g_scrollY - padTop * 1.45f - g_fs * 1.15f) / lh));
    for (int i = firstRule;; ++i) {
        float y = lineTop(i) + padTop * 0.45f + g_fs * 1.15f;
        if (y > vpBot) break;
        if (y < vpTop) continue;
        SDL_SetRenderDrawColor(g_rd, 176, 198, 224, 135);
        SDL_FRect r{leftPx, std::floor(y * S), g_winW * 0.8f, 1.f};
        SDL_RenderFillRect(g_rd, &r);
    }

    // Clip text region cleanly to notebook sheet
    SDL_Rect vpClip{(int)std::floor(leftPx - 12.f), (int)std::floor(vpTop * S),
                    (int)std::ceil(g_winW * 0.8f + 24.f), (int)std::ceil((vpBot - vpTop) * S)};
    SDL_SetRenderClipRect(g_rd, &vpClip);

    // Current word highlight (when enabled) + crisp subtle bottom accent underline
    if (g_cfg.highlightRunning) {
        bool seenActive = false;
        for (auto it = g_tokens.rbegin(); it != g_tokens.rend(); ++it) {
            if (!it->isActiveWord) {
                if (seenActive) break;
                continue;
            }
            seenActive = true;
            float ty = lineTop(it->line);
            if (ty > vpBot || ty + lh < vpTop) continue;
            float rxDp = (leftPx + it->xPx) / S - 4.f;
            float rwDp = it->wPx / S + 8.f;
            fillRound(rxDp, ty + 2.f, rwDp, lh - 4.f, 7.f, rgb(14, 165, 233, 42));
            fillRound(rxDp + 2.f, ty + lh - 5.f, std::max(4.f, rwDp - 4.f), 2.f, 1.f, rgb(14, 165, 233, 185));
        }
    }

    // Render shaped words (binary-search first visible line + early exit below viewport)
    fthb::Font* lf = g_slotFonts[F_WORD];
    fthb::Font* df = g_slotFonts[F_DEVA];
    int wordAsc = lf ? lf->asc : (df ? df->asc : (int)(g_fs * S * 0.78f));
    int wordH = lf ? fthb::height(lf) : (df ? fthb::height(df) : (int)(g_fs * S));
    int firstVisLine = std::max(0, (int)std::floor((g_scrollY - padTop) / lh) - 1);
    auto tokIt = std::lower_bound(g_tokens.begin(), g_tokens.end(), firstVisLine,
                                  [](const TokenBox& tb, int ln) { return tb.line < ln; });
    for (; tokIt != g_tokens.end(); ++tokIt) {
        const TokenBox& tb = *tokIt;
        float ty = lineTop(tb.line);
        if (ty > vpBot) break;
        if (ty + lh < vpTop) continue;
        float baselineY = std::round(ty * S + (lh * S - (float)wordH) * 0.5f + (float)wordAsc);
        fthb::drawShapedWord(g_rd, shapedWord(tb.text), std::round(leftPx + tb.xPx), baselineY, BLACK);
    }

    // Blinking blue caret right after typed words/characters
    {
        float ty = lineTop(g_caretLine);
        if (ty <= vpBot && ty + lh >= vpTop) {
            float ph = (SDL_GetTicks() % 1000) / 500.f;
            float t = ph < 1.f ? ph : 2.f - ph;
            t = t * t * (3.f - 2.f * t);
            float bw = std::max(2.f, g_fs * S * 0.0816f), bh = g_fs * S * 1.02f;
            float cxPx = leftPx + g_caretXPx + 2.f;
            float cyPx = ty * S + (lh * S - bh) * 0.5f + 1.f;
            TTS::Utils::fillRoundedPx(g_rd, cxPx, cyPx, bw, bh, bw * 0.5f,
                                      BLUE.r, BLUE.g, BLUE.b, (Uint8)((1.f - 0.8f * t) * 255));
        }
    }

    SDL_SetRenderClipRect(g_rd, nullptr);

    // Top embellished notebook header strip + subtle badges + progress line
    fillR(0.f, 0.f, W, vpTop, rgb(248, 250, 252));
    fillR(0.f, vpTop - 1.f / S, W, 1.f / S, rgb(226, 232, 240));
    double elapsedExact = g_started ? std::max(0.0, g_realNow - g_startReal) : 0.0;
    const Stats& st = cachedStats(elapsedExact);
    {
        float marginX = std::min(W * 0.1f, 24.f);
        float maxRight = W - marginX - 44.f; // reserve room for KB pill
        float bx = marginX, bh = 18.f, by = 3.f + (vpTop - 3.f - bh) * 0.5f;
        const char* langTag = (g_cfg.language == "hi") ? "NOTEBOOK | HI" : "NOTEBOOK | EN";
        float lw = uiWidthDp(F_PL, langTag, 0.5f) + 12.f;
        if (bx + lw <= maxRight) {
            fillRound(bx, by, lw, bh, 9.f, rgb(224, 242, 254));
            strokeRound(bx, by, lw, bh, 9.f, 0.8f, rgb(186, 230, 253));
            TC(F_PL, langTag, bx + lw * 0.5f, by + bh * 0.5f, rgb(3, 105, 161), 0.5f);
            bx += lw + 6.f;
        }
        if (g_cfg.targetEnabled && g_cfg.targetValue > 0) {
            std::string tStr = g_cfg.targetWords
                ? fmtS("Target: %dW", g_cfg.targetValue)
                : fmtS("Target: %dK", g_cfg.targetValue);
            float tw = uiWidthDp(F_PL, tStr, 0.4f) + 12.f;
            if (bx + tw <= maxRight) {
                fillRound(bx, by, tw, bh, 9.f, rgb(220, 252, 231));
                strokeRound(bx, by, tw, bh, 9.f, 0.8f, rgb(187, 247, 208));
                TC(F_PL, tStr, bx + tw * 0.5f, by + bh * 0.5f, rgb(21, 128, 61), 0.4f);
            }
        } else if (g_cfg.durationMin == 0) {
            float tw = uiWidthDp(F_PL, "No Limit", 0.4f) + 12.f;
            if (bx + tw <= maxRight) {
                fillRound(bx, by, tw, bh, 9.f, rgb(241, 245, 249));
                strokeRound(bx, by, tw, bh, 9.f, 0.8f, rgb(203, 213, 225));
                TC(F_PL, "No Limit", bx + tw * 0.5f, by + bh * 0.5f, rgb(71, 85, 105), 0.4f);
            }
        }
        float kbW = 36.f;
        float kbX = W - marginX - kbW;
        Color kbBg = g_softKbActive ? rgb(2, 132, 199) : rgb(226, 232, 240);
        Color kbFg = g_softKbActive ? WHITE : rgb(51, 65, 85);
        fillRound(kbX, by, kbW, bh, 9.f, kbBg);
        TC(F_PL, "KB", kbX + kbW * 0.5f, by + bh * 0.5f, kbFg, 0.6f);
        addReg(kbX - 6.f, 0.f, kbW + 12.f, vpTop + 8.f, ID_KB);
    }
    {
        float prog = 0.f;
        if (g_cfg.targetEnabled && g_cfg.targetValue > 0) {
            int curVal = g_cfg.targetWords ? st.words : st.keys;
            prog = clamp01((float)curVal / (float)g_cfg.targetValue);
        } else if (g_cfg.durationMin > 0) {
            prog = clamp01((float)elapsedExact / (float)(g_cfg.durationMin * 60));
        }
        fillR(0.f, 0.f, W, 3.f, rgb(226, 232, 240));
        if (prog > 0.002f) {
            Color pc = g_cfg.targetEnabled ? rgb(22, 163, 74) : rgb(2, 132, 199);
            fillRound(0.f, 0.f, std::max(4.f, W * prog), 3.f, 1.5f, pc);
        }
    }

    // Bottom Slate Status Dashboard (responsive 1-row wide / 2-row narrow)
    float dashY = H - dashH;
    {
        auto fc = [](Color c) { return SDL_FColor{c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f}; };
        Color topC = rgb(12, 18, 30), botC = rgb(6, 9, 16);
        SDL_Vertex v[4] = {
            {{0.f, dashY * S}, fc(topC), {0, 0}}, {{W * S, dashY * S}, fc(topC), {0, 0}},
            {{W * S, H * S},     fc(botC), {0, 0}}, {{0.f, H * S},     fc(botC), {0, 0}},
        };
        const int idx[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(g_rd, nullptr, v, 4, idx, 6);
    }
    fillR(0.f, dashY, W, 1.f / S, rgb(148, 163, 184, 58));

    const Color skyC   = rgb(96, 185, 255);
    const Color mintC  = rgb(74, 222, 128);
    const Color coralC = rgb(248, 113, 113);

    std::string timeStr = g_cfg.durationMin > 0 ? mmss(g_remain) : mmss(g_elapsed);
    Color timeCol = (g_cfg.durationMin > 0 && g_remain <= 30 && g_started) ? coralC : skyC;
    float timeFrac = g_cfg.durationMin > 0 ? clamp01((float)g_remain / (float)(g_cfg.durationMin * 60)) : -1.f;

    std::string wordsStr = (g_cfg.targetEnabled && g_cfg.targetWords && g_cfg.targetValue > 0)
        ? fmtS("%d/%d", st.words, g_cfg.targetValue) : std::to_string(st.words);
    float wordsFrac = (g_cfg.targetEnabled && g_cfg.targetWords && g_cfg.targetValue > 0)
        ? clamp01((float)st.words / (float)g_cfg.targetValue) : -1.f;
    Color wordsCol = (wordsFrac >= 1.f) ? mintC : skyC;

    std::string keysStr = (g_cfg.targetEnabled && !g_cfg.targetWords && g_cfg.targetValue > 0)
        ? fmtS("%d/%d", st.keys, g_cfg.targetValue) : std::to_string(st.keys);
    float keysFrac = (g_cfg.targetEnabled && !g_cfg.targetWords && g_cfg.targetValue > 0)
        ? clamp01((float)st.keys / (float)g_cfg.targetValue) : -1.f;
    Color keysCol = (keysFrac >= 1.f) ? mintC : skyC;

    struct P { std::string v; const char* l; Color c; float frac; } pills[4] = {
        {timeStr, "TIME", timeCol, timeFrac},
        {std::to_string(st.wpm), "WPM", mintC, -1.f},
        {wordsStr, "WORDS", wordsCol, wordsFrac},
        {keysStr,  "KEYS",  keysCol,  keysFrac}
    };

    const bool twoRow = (dashH > DASH_H_1ROW + 1.f);
    std::string fsStr = std::to_string(g_fs);
    float pad = std::clamp(W * 0.025f, 8.f, 20.f);
    float contentW = std::max(120.f, W - 2.f * pad);

    if (twoRow) {
        float pGap = 6.f;
        float pW = (contentW - 3.f * pGap) * 0.25f;
        float pH = 40.f, pY = dashY + 6.f;
        for (int i = 0; i < 4; ++i) {
            drawPillStat(pad + i * (pW + pGap), pY, pW, pH, pills[i].v, pills[i].l, pills[i].c, pills[i].frac);
        }
        float ah = 36.f, ay = dashY + 52.f;
        float btnW = 20.f, valW = 22.f;
        float fontW = 8.f + btnW + 2.f + valW + 2.f + btnW + 8.f;
        const char* cLbl = (contentW < 360.f) ? "CLEAR" : "CLEAR ALL";
        float g2 = 6.f;
        float remW = std::max(100.f, contentW - fontW - g2);
        float cW = std::max(44.f, uiWidthDp(F_BTN, cLbl, 0.3f) + 14.f);
        float qW = std::max(44.f, uiWidthDp(F_BTN, "QUIT", 0.3f) + 14.f);
        float fW = std::max(50.f, uiWidthDp(F_BTN, "FINISH", 0.3f) + 14.f);
        float rawAct = cW + qW + fW + 2.f * g2;
        if (rawAct > remW) {
            float availBtns = std::max(60.f, remW - 2.f * g2);
            float scaleF = std::max(0.5f, availBtns / std::max(1.f, cW + qW + fW));
            cW *= scaleF; qW *= scaleF; fW *= scaleF;
        }
        float fx = pad;
        fillRound(fx, ay, fontW, ah, 18.f, rgb(255, 255, 255, 14));
        strokeRound(fx, ay, fontW, ah, 18.f, 1.f, rgb(255, 255, 255, 28));
        TB(F_FB, "-", fx + 6.f, ay, btnW, ah, rgb(226, 232, 240));
        addReg(fx, ay - 4.f, btnW + 8.f, ah + 8.f, ID_FONT_DEC);
        TB(F_FV, fsStr, fx + 8.f + btnW + 2.f, ay, valW, ah, rgb(241, 245, 249, 225));
        TB(F_FB, "+", fx + fontW - 6.f - btnW, ay, btnW, ah, rgb(226, 232, 240));
        addReg(fx + fontW - btnW - 8.f, ay - 4.f, btnW + 8.f, ah + 8.f, ID_FONT_INC);

        float ax = std::max(fx + fontW + g2, pad + contentW - (cW + qW + fW + 2.f * g2));
        fillRound(ax, ay, cW, ah, 8.f, rgb(217, 119, 6));
        strokeRound(ax, ay, cW, ah, 8.f, 1.f, rgb(253, 224, 71, 70));
        TB(F_BTN, cLbl, ax, ay, cW, ah, WHITE, 0.3f);
        addReg(ax, ay, cW, ah, ID_CLEAR);
        ax += cW + g2;
        fillRound(ax, ay, qW, ah, 8.f, rgb(220, 38, 38));
        strokeRound(ax, ay, qW, ah, 8.f, 1.f, rgb(252, 165, 165, 70));
        TB(F_BTN, "QUIT", ax, ay, qW, ah, WHITE, 0.3f);
        addReg(ax, ay, qW, ah, ID_QUIT);
        ax += qW + g2;
        fillRound(ax, ay, fW, ah, 8.f, rgb(2, 132, 199));
        strokeRound(ax, ay, fW, ah, 8.f, 1.f, rgb(125, 211, 252, 85));
        TB(F_BTN, "FINISH", ax, ay, fW, ah, WHITE, 0.3f);
        addReg(ax, ay, fW, ah, ID_FINISH);
    } else {
        float pw[4], statsW = 0.f;
        float statGap = 6.f;
        for (int i = 0; i < 4; ++i) {
            pw[i] = std::max(58.f, std::max(uiWidthDp(F_PV, pills[i].v), uiWidthDp(F_PL, pills[i].l, 0.6f)) + 18.f);
            statsW += pw[i];
        }
        statsW += 3.f * statGap;
        float btnW = std::max(18.f, uiWidthDp(F_FB, "+") + 8.f);
        float valW = std::max(24.f, uiWidthDp(F_FV, fsStr));
        float fontW = 8.f + btnW + 6.f + valW + 6.f + btnW + 8.f;
        auto bw = [](const char* s) { return uiWidthDp(F_BTN, s, 0.5f) + 22.f; };
        const char* cLbl = "CLEAR ALL";
        float actGap = 8.f;
        float cW = bw(cLbl), qW = bw("QUIT"), fW = bw("FINISH");
        float actW = cW + actGap + qW + actGap + fW;
        if (statsW + fontW + actW + 12.f > contentW) {
            cLbl = "CLEAR";
            cW = uiWidthDp(F_BTN, cLbl, 0.3f) + 14.f;
            qW = uiWidthDp(F_BTN, "QUIT", 0.3f) + 14.f;
            fW = uiWidthDp(F_BTN, "FINISH", 0.3f) + 14.f;
            actGap = 5.f;
            actW = cW + actGap + qW + actGap + fW;
            statGap = 4.f;
            statsW = 0.f;
            for (int i = 0; i < 4; ++i) {
                pw[i] = std::max(46.f, std::max(uiWidthDp(F_PV, pills[i].v), uiWidthDp(F_PL, pills[i].l, 0.4f)) + 10.f);
                statsW += pw[i];
            }
            statsW += 3.f * statGap;
            if (statsW + fontW + actW + 8.f > contentW) {
                float availAct = std::max(120.f, contentW - statsW - fontW - 8.f - 2.f * actGap);
                float sf = std::clamp(availAct / std::max(1.f, cW + qW + fW), 0.7f, 1.f);
                cW *= sf; qW *= sf; fW *= sf;
                actW = cW + actGap + qW + actGap + fW;
            }
        }
        float gap = std::max(4.f, (contentW - statsW - fontW - actW) * 0.5f);

        float x = pad, pH = 40.f, pY = dashY + (dashH - pH) * 0.5f;
        for (int i = 0; i < 4; ++i) {
            drawPillStat(x, pY, pw[i], pH, pills[i].v, pills[i].l, pills[i].c, pills[i].frac);
            x += pw[i] + statGap;
        }
        float fx = pad + statsW + gap, fh = 36.f, fy = dashY + (dashH - fh) * 0.5f;
        fillRound(fx, fy, fontW, fh, 18.f, rgb(255, 255, 255, 14));
        strokeRound(fx, fy, fontW, fh, 18.f, 1.f, rgb(255, 255, 255, 28));
        fillRound(fx + 6.f, fy + 6.f, btnW + 2.f, fh - 12.f, (fh - 12.f) * 0.5f, rgb(255, 255, 255, 16));
        TB(F_FB, "-", fx + 7.f, fy, btnW, fh, rgb(226, 232, 240));
        addReg(fx, fy - 8.f, 10.f + btnW + 6.f, fh + 16.f, ID_FONT_DEC);
        TB(F_FV, fsStr, fx + 8.f + btnW + 6.f, fy, valW, fh, rgb(241, 245, 249, 225));
        fillRound(fx + fontW - 6.f - btnW - 2.f, fy + 6.f, btnW + 2.f, fh - 12.f, (fh - 12.f) * 0.5f, rgb(255, 255, 255, 16));
        TB(F_FB, "+", fx + 8.f + btnW + 6.f + valW + 6.f, fy, btnW, fh, rgb(226, 232, 240));
        addReg(fx + fontW - 10.f - btnW - 6.f, fy - 8.f, 10.f + btnW + 6.f, fh + 16.f, ID_FONT_INC);

        float ax = std::max(fx + fontW + 4.f, pad + contentW - actW), ah = 34.f, ay = dashY + (dashH - ah) * 0.5f;
        fillRound(ax, ay, cW, ah, 8.f, rgb(217, 119, 6));
        strokeRound(ax, ay, cW, ah, 8.f, 1.f, rgb(253, 224, 71, 70));
        TB(F_BTN, cLbl, ax, ay, cW, ah, WHITE, 0.5f);
        addReg(ax, ay, cW, ah, ID_CLEAR);
        ax += cW + actGap;
        fillRound(ax, ay, qW, ah, 8.f, rgb(220, 38, 38));
        strokeRound(ax, ay, qW, ah, 8.f, 1.f, rgb(252, 165, 165, 70));
        TB(F_BTN, "QUIT", ax, ay, qW, ah, WHITE, 0.5f);
        addReg(ax, ay, qW, ah, ID_QUIT);
        ax += qW + actGap;
        fillRound(ax, ay, fW, ah, 8.f, rgb(2, 132, 199));
        strokeRound(ax, ay, fW, ah, 8.f, 1.f, rgb(125, 211, 252, 85));
        TB(F_BTN, "FINISH", ax, ay, fW, ah, WHITE, 0.5f);
        addReg(ax, ay, fW, ah, ID_FINISH);
    }

    if (g_toastT > 0.f && !g_toast.empty()) {
        float a = clamp01(g_toastT * 2.5f);
        float tw = uiWidthDp(F_QS, g_toast) + 24.f, th = 28.f;
        float tx = (W - tw) * 0.5f, ty = dashY - th - 12.f;
        shadowRound(tx, ty, tw, th, 14.f, 2.f, 6.f, 0.2f * a);
        fillRound(tx, ty, tw, th, 14.f, withA(DARK, 0.94f * a));
        TB(F_QS, g_toast, tx, ty, tw, th, withA(WHITE, a));
    }

    if (g_quitVisible) drawQuitModal();
}

void drawResultButton(int id, float x, float y, float w, float h, const char* label, Color c, float a) {
    addReg(x, y, w, h, id);
    float p = g_pressV[id];
    float in = p * 2.5f;
    shadowRound(x + in, y + in, w - 2 * in, h - 2 * in, 10.f, 3.f, 8.f, 0.16f * a);
    fillRound(x + in, y + in, w - 2 * in, h - 2 * in, 10.f, withA(mixC(c, BLACK, 0.22f * p), a));
    TB(F_RBTN, label, x, y, w, h, withA(WHITE, a), 0.5f);
}

void drawTile(float x, float y, float w, float h, const char* label, const std::string& value, Color vc, float appear) {
    float e = easeOutCubic(appear);
    if (e <= 0.001f) return;
    float yy = y + (1.f - e) * 16.f;
    shadowRound(x, yy, w, h, 11.f, 2.f, 7.f, 0.08f * e);
    fillRound(x, yy, w, h, 11.f, WHITE);
    strokeRound(x, yy, w, h, 11.f, 1.f, rgb(226, 232, 240, (int)(255 * e)));
    fillRound(x + 4.5f, yy + 10.f, 3.5f, h - 20.f, 1.75f, withA(vc, 0.9f * e));
    TC(F_RL, label, x + w * 0.5f, yy + 13.f, withA(GRAYT, e), 0.8f);
    TC(F_RVAL, value, x + w * 0.5f, yy + h - 16.f, withA(vc, e));
}

void drawResultPage() {
    const float W = g_winW / S, H = g_winH / S;
    const bool port = (W < H);
    gradientV(rgb(255, 255, 255), rgb(244, 247, 251));

    const Result& r = g_result;
    const float t = g_resT;
    const float cw = port ? std::min(520.f, W - 36.f) : std::min(640.f, W - 60.f), cx = (W - cw) * 0.5f;

    fillR(0.f, 0.f, W * easeOutCubic(t / 0.45f), 4.f, BLUE);

    float head = easeOutCubic(t / 0.35f);
    float topPad = port ? 28.f : 0.f;
    TC(F_RT, "NOTEBOOK SESSION RESULT", W * 0.5f, topPad + 24.f - (1.f - head) * 10.f, withA(DARK, head), 1.6f);
    TC(F_RL, upper(r.reason), W * 0.5f, topPad + 44.f - (1.f - head) * 10.f, withA(GRAYT, head), 1.2f);

    float count = easeOutCubic((t - 0.05f) / 0.55f);
    int shown = (int)std::lround(r.wpm * count);
    float bigA = clamp01((t - 0.05f) / 0.25f);
    TC(F_RBIG, std::to_string(shown), W * 0.5f, topPad + 88.f, withA(BLUE, bigA));
    TC(F_RL, "WORDS PER MINUTE", W * 0.5f, topPad + 124.f, withA(GRAYT, bigA), 1.2f);

    {
        const char* tag; Color col;
        if (r.wpm < 20)      { tag = "WARMING UP"; col = GRAYT; }
        else if (r.wpm < 40) { tag = "STEADY";     col = BLUE; }
        else if (r.wpm < 60) { tag = "FAST";       col = GREEN; }
        else                 { tag = "BLAZING";    col = ORANGE; }
        float a = easeOutCubic((t - 0.35f) / 0.3f);
        float cwid = uiWidthDp(F_RL, tag, 1.2f) + 24.f, chh = 20.f;
        float cyy = topPad + 144.f + (1.f - a) * 6.f;
        fillRound(W * 0.5f - cwid * 0.5f, cyy, cwid, chh, 10.f, withA(col, 0.14f * a));
        TC(F_RL, tag, W * 0.5f, cyy + chh * 0.5f, withA(col, a), 1.2f);
    }

    int cols = port ? 2 : 3;
    int rows = (6 + cols - 1) / cols;
    float tw = (cw - (cols - 1) * 10.f) / (float)cols;
    float th = port ? 58.f : 46.f, ty = topPad + (port ? 186.f : 170.f);
    float c2 = easeOutCubic((t - 0.10f) / 0.55f);
    std::string wordVal = (g_cfg.targetEnabled && g_cfg.targetWords && g_cfg.targetValue > 0)
        ? fmtS("%d / %d", (int)std::lround(r.words * c2), g_cfg.targetValue)
        : std::to_string((int)std::lround(r.words * c2));
    std::string keyVal = (g_cfg.targetEnabled && !g_cfg.targetWords && g_cfg.targetValue > 0)
        ? fmtS("%d / %d", (int)std::lround(r.keys * c2), g_cfg.targetValue)
        : std::to_string((int)std::lround(r.keys * c2));

    struct T { const char* l; std::string v; Color c; };
    T tiles[6] = {
        {"TIME",         mmss((int)std::lround(r.elapsed * c2)),                     DARK},
        {"WORDS",        wordVal,                                                    (g_cfg.targetEnabled && g_cfg.targetWords && r.words >= g_cfg.targetValue) ? GREEN : DARK},
        {"KEYSTROKES",   keyVal,                                                     (g_cfg.targetEnabled && !g_cfg.targetWords && r.keys >= g_cfg.targetValue) ? GREEN : DARK},
        {"CHARACTERS",   std::to_string((int)std::lround(r.chars * c2)),             DARK},
        {"AVG WORD",     fmtS("%.1f", r.avgWord * c2),                               BLUE},
        {"LONGEST WORD", std::to_string((int)std::lround(r.longest * c2)),           GREEN},
    };
    for (int k = 0; k < 6; ++k) {
        int row = k / cols, col = k % cols;
        float delay = 0.08f + 0.12f * row + 0.04f * col;
        drawTile(cx + col * (tw + 10.f), ty + row * (th + (port ? 10.f : 8.f)), tw, th, tiles[k].l, tiles[k].v, tiles[k].c, (t - delay) / 0.30f);
    }

    float tileBlockH = rows * th + (rows - 1) * (port ? 10.f : 8.f);
    if (g_cfg.targetEnabled && g_cfg.targetValue > 0) {
        float by = ty + tileBlockH + (port ? 34.f : 28.f);
        float a = clamp01((t - 0.30f) / 0.35f);
        int cur = g_cfg.targetWords ? r.words : r.keys;
        float frac = std::min(1.f, (float)cur / (float)g_cfg.targetValue) * easeOutCubic((t - 0.30f) / 0.5f);
        TL(F_RL, g_cfg.targetWords ? "WORD TARGET PROGRESS" : "KEYSTROKE TARGET PROGRESS", cx, by - 14.f, withA(GRAYT, a), 1.0f);
        std::string right = fmtS("%d / %d", cur, g_cfg.targetValue);
        TL(F_RL, right, cx + cw - uiWidthDp(F_RL, right, 0.8f), by - 14.f, withA(GRAYT, a), 0.8f);
        fillRound(cx, by, cw, 7.f, 3.5f, rgb(228, 232, 238, (int)(255 * a)));
        if (frac > 0.002f) fillRound(cx, by, std::max(7.f, cw * frac), 7.f, 3.5f, withA(cur >= g_cfg.targetValue ? GREEN : BLUE, a));
    } else if (g_cfg.durationMin > 0) {
        float by = ty + tileBlockH + (port ? 34.f : 28.f);
        float a = clamp01((t - 0.30f) / 0.35f);
        float frac = std::min(1.f, r.elapsed / (g_cfg.durationMin * 60.f)) * easeOutCubic((t - 0.30f) / 0.5f);
        TL(F_RL, "TIME USED", cx, by - 14.f, withA(GRAYT, a), 1.0f);
        std::string right = mmss(r.elapsed) + " / " + mmss(g_cfg.durationMin * 60);
        TL(F_RL, right, cx + cw - uiWidthDp(F_RL, right, 0.8f), by - 14.f, withA(GRAYT, a), 0.8f);
        fillRound(cx, by, cw, 7.f, 3.5f, rgb(228, 232, 238, (int)(255 * a)));
        if (frac > 0.002f) fillRound(cx, by, std::max(7.f, cw * frac), 7.f, 3.5f, withA(BLUE, a));
    }

    float bA = clamp01((t - 0.35f) / 0.30f);
    float byy = H - (port ? 64.f : 52.f) + (1.f - easeOutCubic(bA)) * 16.f;
    float bw = port ? (cw - 12.f) * 0.5f : std::min(155.f, (cw - 16.f) * 0.5f);
    float bh = port ? 42.f : 38.f;
    float bx0 = port ? cx : (W * 0.5f - bw - 8.f);
    float bx1 = port ? (cx + bw + 12.f) : (W * 0.5f + 8.f);
    drawResultButton(ID_R_NEW, bx0, byy, bw, bh, "NEW SESSION", BLUE, bA);
    drawResultButton(ID_R_HOME, bx1, byy, bw, bh, "BACK TO HOME", QUITC, bA);

    float fade = 1.f - clamp01(t / 0.25f);
    if (fade > 0.01f) fillR(0.f, 0.f, W, H, rgb(255, 255, 255, (int)(255 * fade)));
}

void handleClick(int id) {
    switch (id) {
        case ID_FONT_DEC:
            if (!g_hasResult && !g_quitVisible) {
                setFontSize(g_fs - 2);
                AppPrefs::update([](AppPrefs::State& p) { p.notebookFontSize = g_fs; });
            }
            break;
        case ID_FONT_INC:
            if (!g_hasResult && !g_quitVisible) {
                setFontSize(g_fs + 2);
                AppPrefs::update([](AppPrefs::State& p) { p.notebookFontSize = g_fs; });
            }
            break;
        case ID_CLEAR:     clearAll(); break;
        case ID_KB:
            // On-screen keyboard is intentionally blocked during typing sessions.
            break;
        case ID_QUIT:      if (!g_hasResult) { stopTextInputPlain(); g_quitVisible = true; } break;
        case ID_FINISH:    if (!g_quitVisible) finishSession("Test Complete!"); break;
        case ID_Q_BG:
        case ID_Q_CANCEL:  g_quitVisible = false; break;
        case ID_Q_CONFIRM: Embed::close(); break;
        case ID_R_NEW:     newSession(); break;
        case ID_R_HOME:    Embed::close(); break;
        default: break;
    }
}

float computeScale(int nw, int nh) {
    return (nw < nh)
        ? std::clamp((float)nw / 390.f, 0.85f, 3.6f)
        : std::clamp(std::min((float)nw / 620.f, (float)nh / 385.f), 0.85f, 3.6f);
}

void syncSize(int fw, int fh) {
    int nw = std::max(64, fw), nh = std::max(64, fh);
    float newS = computeScale(nw, nh);
    bool dimChanged = (nw != g_winW || nh != g_winH);
    bool scaleChanged = (std::fabs(newS - g_wordCacheScale) > 0.01f || std::fabs(newS - S) > 0.01f);
    if (dimChanged || scaleChanged) {
        g_winW = nw;
        g_winH = nh;
        if (scaleChanged) {
            S = newS;
            buildFonts(g_fs);
        }
        layoutText();
    }
}

}  // namespace

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Config& cfg) {
    if (g_open) close();
    g_win = win;
    g_rd = ren;
    g_cfg = cfg;
    if (!fthb::init()) return;

    static const Uint64 freq = SDL_GetPerformanceFrequency();
    g_realNow = (double)SDL_GetPerformanceCounter() / (double)freq + g_simBoost;
    g_winW = std::max(64, fw);
    g_winH = std::max(64, fh);
    S = computeScale(g_winW, g_winH);
    g_fs = std::clamp(AppPrefs::get().notebookFontSize, MIN_FS, MAX_FS);
    buildFonts(g_fs);
    g_open = true;
    g_seenFinger = false;
    g_hasFinger = false;
    g_tapSheet = false;
    g_scrollVel = 0.f;
    g_downId = ID_NONE;
    for (float& v : g_pressV) v = 0.f;
    newSession(false);
}

void close() {
    if (!g_open) return;
    g_open = false;
    stopTextInputPlain();
    clearCaches();
    g_text.clear();
    g_tokens.clear();
    g_regs.clear();
    g_toast.clear();
    fthb::destroyHbBuf();
    fthb::quit();
}

bool isOpen() { return g_open; }

bool isActiveTyping() { return g_open && !g_hasResult && !g_quitVisible; }

Config activeConfig() { return g_cfg; }

void injectTextForTest(const std::string& utf8, double dtPerStep) {
    for (size_t i = 0; i < utf8.size();) {
        unsigned char uc = (unsigned char)utf8[i];
        size_t n = (uc < 0x80) ? 1 : ((uc & 0xE0) == 0xC0) ? 2 : ((uc & 0xF0) == 0xE0) ? 3 : 4;
        if (i + n > utf8.size()) n = utf8.size() - i;
        g_simBoost += dtPerStep;
        g_realNow += dtPerStep;
        typeUtf8(utf8.substr(i, n));
        i += n;
    }
}

void finishForTest(const std::string& reason) {
    finishSession(reason);
}

bool inResultForTest() {
    return g_hasResult;
}

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    if (!g_open) return;
    syncSize(fw, fh);

    switch (e.type) {
    case SDL_EVENT_QUIT:
        close();
        break;
    case SDL_EVENT_RENDER_DEVICE_RESET:
    case SDL_EVENT_RENDER_TARGETS_RESET:
        buildFonts(g_fs);
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (!g_hasResult && !g_quitVisible && e.text.text &&
            (USE_TEXT_INPUT || g_softKbActive || TTS::Utils::hasNonAscii(e.text.text))) {
            TTS::Utils::dispatchTextInputTokens(e.text.text, [&](const std::string& tok) { typeUtf8(tok); });
        }
        break;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e.key.key;
        SDL_Keymod m = e.key.mod;
        bool ctrl = (m & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
        if (k == SDLK_ESCAPE || k == SDLK_AC_BACK) {
            if (g_hasResult) close();
            else g_quitVisible = !g_quitVisible;
            break;
        }
        if (g_hasResult || g_quitVisible) break;
        if (k == SDLK_BACKSPACE) {
            typeBackspace(ctrl);
        } else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
            typeUtf8("\n");
        } else if (k == SDLK_V && ctrl) {
            if (char* clip = SDL_GetClipboardText()) {
                typeUtf8(clip);
                SDL_free(clip);
            }
        } else if (k == SDLK_EQUALS && ctrl) {
            setFontSize(g_fs + 2);
        } else if (k == SDLK_MINUS && ctrl) {
            setFontSize(g_fs - 2);
        } else if (!USE_TEXT_INPUT && !g_softKbActive && !e.key.repeat) {
            char ch = 0;
            if (!ctrl && keyToChar(k, m, ch)) typeUtf8(std::string(1, ch));
        }
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!g_hasResult && !g_quitVisible) {
            float dy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f);
            g_autoScroll = false;
            g_scrollVel = 0.f;
            g_scrollY = std::clamp(g_scrollY - dy * 36.f, 0.f, g_maxScrollY);
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && !g_hasFinger && (!g_seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            g_downId = regAt(lx, ly);
            g_downX = lx; g_downY = ly; g_dragY = ly;
            g_dragging = false;
            g_tapSheet = (g_downId == ID_NONE && !g_hasResult && !g_quitVisible && ly / S > TOP_BAR_H && ly / S < g_winH / S - curDashH());
            g_scrollVel = 0.f;
            g_lastMoveNs = 0;
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (!g_hasFinger && (!g_seenFinger || e.motion.which != SDL_TOUCH_MOUSEID) && g_tapSheet) {
            if (!g_dragging && std::hypot(lx - g_downX, ly - g_downY) > 8.f * S) g_dragging = true;
            if (g_dragging) {
                float dy = (ly - g_dragY) / S;
                g_dragY = ly;
                g_autoScroll = false;
                g_scrollY = std::clamp(g_scrollY - dy, 0.f, g_maxScrollY);
                Uint64 ts = e.motion.timestamp;
                float dts = (g_lastMoveNs && ts > g_lastMoveNs) ? (float)(ts - g_lastMoveNs) / 1e9f : 0.f;
                if (dts > 0.0005f) g_scrollVel = 0.5f * g_scrollVel + 0.5f * std::clamp(-dy / dts, -6000.f, 6000.f);
                g_lastMoveNs = ts;
            }
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT && !g_hasFinger && (!g_seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            {
                Uint64 now = SDL_GetTicksNS();
                if (g_dragging && (!g_lastMoveNs || (now > g_lastMoveNs && now - g_lastMoveNs > 80000000ULL))) g_scrollVel = 0.f;
            }
            if (!g_dragging) {
                int id = regAt(lx, ly);
                if (id != ID_NONE && id == g_downId) handleClick(id);
                else if (g_tapSheet) startTextInputPlain();
            }
            g_downId = ID_NONE;
            g_dragging = false;
            g_tapSheet = false;
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        g_seenFinger = true;
        if (g_hasFinger) break;
        g_hasFinger = true;
        g_activeFinger = e.tfinger.fingerID;
        g_downId = regAt(lx, ly);
        g_downX = lx; g_downY = ly; g_dragY = ly;
        g_dragging = false;
        g_tapSheet = (g_downId == ID_NONE && !g_hasResult && !g_quitVisible && ly / S > TOP_BAR_H && ly / S < g_winH / S - curDashH());
        g_scrollVel = 0.f;
        g_lastMoveNs = 0;
        break;
    case SDL_EVENT_FINGER_MOTION:
        g_seenFinger = true;
        if (!g_hasFinger || e.tfinger.fingerID != g_activeFinger) break;
        if (g_tapSheet) {
            if (!g_dragging && std::hypot(lx - g_downX, ly - g_downY) > 8.f * S) g_dragging = true;
            if (g_dragging) {
                float dy = (ly - g_dragY) / S;
                g_dragY = ly;
                g_autoScroll = false;
                g_scrollY = std::clamp(g_scrollY - dy, 0.f, g_maxScrollY);
                Uint64 ts = e.tfinger.timestamp;
                float dts = (g_lastMoveNs && ts > g_lastMoveNs) ? (float)(ts - g_lastMoveNs) / 1e9f : 0.f;
                if (dts > 0.0005f) g_scrollVel = 0.5f * g_scrollVel + 0.5f * std::clamp(-dy / dts, -6000.f, 6000.f);
                g_lastMoveNs = ts;
            }
        }
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        g_seenFinger = true;
        if (!g_hasFinger || e.tfinger.fingerID != g_activeFinger) break;
        g_hasFinger = false;
        {
            Uint64 now = SDL_GetTicksNS();
            if (e.type == SDL_EVENT_FINGER_CANCELED ||
                (g_dragging && (!g_lastMoveNs || (now > g_lastMoveNs && now - g_lastMoveNs > 80000000ULL)))) {
                g_scrollVel = 0.f;
            }
        }
        if (e.type == SDL_EVENT_FINGER_UP && !g_dragging) {
            int id = regAt(lx, ly);
            if (id != ID_NONE && id == g_downId) handleClick(id);
            else if (g_tapSheet) startTextInputPlain();
        }
        g_downId = ID_NONE;
        g_dragging = false;
        g_tapSheet = false;
        break;
    default: break;
    }
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh) {
    if (!g_open || !ren) return false;
    g_rd = ren;
    if (g_boundRd != ren) {
        buildFonts(g_fs);
        layoutText();
    }
    syncSize(fw, fh);

    static const Uint64 freq = SDL_GetPerformanceFrequency();
    g_realNow = (double)SDL_GetPerformanceCounter() / (double)freq + g_simBoost;
    float clamped = std::clamp(dt, 0.0005f, 0.05f);

    if (!g_dragging && !g_hasResult && !g_quitVisible) {
        if (std::fabs(g_scrollVel) > 20.f) {
            float next = g_scrollY + g_scrollVel * clamped;
            if (next <= 0.f || next >= g_maxScrollY) {
                g_scrollY = std::clamp(next, 0.f, g_maxScrollY);
                g_scrollVel = 0.f;
            } else {
                g_scrollY = next;
                g_scrollVel *= std::exp(-4.f * clamped);
            }
        } else {
            g_scrollVel = 0.f;
        }
    }

    if (g_toastT > 0.f) g_toastT = std::max(0.f, g_toastT - clamped);

    if (g_started && !g_finished) {
        g_elapsed = (int)std::floor(std::max(0.0, g_realNow - g_startReal));
        if (g_cfg.durationMin > 0) {
            int rem = g_cfg.durationMin * 60 - g_elapsed;
            if (rem <= 0) {
                g_remain = 0;
                finishSession("Time is up!");
            } else {
                g_remain = rem;
            }
        }
    }
    if (g_hasResult) g_resT += clamped;
    for (int i = 0; i < ID_COUNT; ++i) {
        float target = (g_downId == i) ? 1.f : 0.f;
        g_pressV[i] += (target - g_pressV[i]) * std::min(1.f, clamped * 18.f);
    }

    g_regs.clear();
    SDL_SetRenderTarget(g_rd, nullptr);
    SDL_SetRenderDrawBlendMode(g_rd, SDL_BLENDMODE_BLEND);
    SDL_SetRenderClipRect(g_rd, nullptr);
    SDL_SetRenderDrawColor(g_rd, 255, 255, 255, 255);
    SDL_RenderClear(g_rd);

    if (g_hasResult) drawResultPage();
    else drawTyping();

    return g_open;
}

void resetAssets() {
    clearCaches();
    if (g_open && g_rd) {
        buildFonts(g_fs);
        layoutText();
    }
}

}  // namespace Embed
}  // namespace NotebookSession
