#include "custom_typing_config.hpp"
#include "app_prefs.hpp"
#include "hindi_keymap.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"
#include "tts_utils.hpp"

#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <unordered_map>
#include <vector>

namespace CustomTypingConfig {
namespace {

struct Color { Uint8 r, g, b, a; };
constexpr Color rgb(Uint32 hex, Uint8 a = 255) {
    return Color{(Uint8)((hex >> 16) & 0xFF), (Uint8)((hex >> 8) & 0xFF), (Uint8)(hex & 0xFF), a};
}

const Color NAVY            = rgb(0x1A5276);
const Color SELECTED_BORDER = rgb(0x3498DB);
const Color WHITE           = rgb(0xFFFFFF);
const Color BLACK           = rgb(0x000000);
const Color DISABLED_BTN    = rgb(0x3A4A56);
const int TIME_OPTIONS[8]   = {2, 5, 10, 15, 20, 25, 30, 60};
const float HEADER_ROW_H    = 36.f;
const float HEADER_TITLE_SZ = 16.5f;
constexpr float kPi         = 3.14159265f;

enum Wt { REG = 0, MED = 1, SEMI = 2, BOLD = 3 };

struct Hit { SDL_FRect r; std::function<void()> fn; };
struct Scroll { float y = 0.f, contentH = 0.f; };
struct TextTex {
    SDL_Texture* tex = nullptr;
    float w = 0.f, h = 0.f;
    size_t bytes = 0;
    std::list<std::string>::iterator lruIt;
};

struct WidthEntry {
    int wPx = 0;
    std::list<std::string>::iterator lruIt;
};

struct WrappedToggle {
    float maxW = -1.f;
    float sc = -1.f;
    std::vector<std::string> lines;
};

void appendIntKey(std::string& out, int v) {
    char buf[24];
    int n = std::snprintf(buf, sizeof(buf), "%d", v);
    if (n > 0) out.append(buf, (size_t)n);
}

static constexpr size_t kMaxCustomTextBytes = 65536u;

size_t utf8SafePrefixLen(const std::string& s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s.size();
    size_t cut = maxBytes;
    while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) --cut;
    return cut;
}

struct State {
    bool open = false;
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    SDL_Renderer* boundRen = nullptr;
    int pxW = 456, pxH = 680;
    float sc = 1.f;
    float W = 456.f, H = 680.f;
    float dt = 0.016f;
    uint64_t frame = 0;
    bool hasLayoutOverride = false;
    bool singleColumn = true;

    // Input & scroll
    float mx = -1e5f, my = -1e5f, downX = -1e5f, downY = -1e5f;
    bool down = false, dragging = false, seenFinger = false;
    bool hasFinger = false;
    SDL_FingerID activeFinger = 0;
    Scroll scroll;
    float scrollVel = 0.f;
    Uint64 lastMoveNs = 0;

    std::vector<Hit> hits;
    bool hasClip = false;
    SDL_FRect hitClip{0, 0, 0, 0};

    // Font & glyph/shape caches
    std::unordered_map<int, TTF_Font*> fonts;
    std::list<int> fontsLru;
    std::unordered_map<int, TTF_Font*> devaFonts;
    std::list<int> devaFontsLru;
    std::unordered_map<std::string, TextTex> textCache;
    std::list<std::string> textLru;
    size_t textBytes = 0;
    std::unordered_map<std::string, TextTex> spacedCache;
    std::list<std::string> spacedLru;
    size_t spacedBytes = 0;
    std::unordered_map<std::string, WidthEntry> widthCache;
    std::list<std::string> widthLru;
    std::unordered_map<std::string, WrappedToggle> toggleWrapCache;
    std::unordered_map<const bool*, float> toggleAnim;

    // Config state (Own Text tab + Notebook tab)
    bool prefsLoaded = false;
    bool notebook = false;
    bool paragraphFocused = false;
    bool targetFocused = false;

    std::string customText;
    bool textDirty = true;
    bool cachedHasText = false;
    int cachedWords = 0;
    int cachedChars = 0;
    std::string language = "en";
    int duration = 2;
    bool useBackspace = true;
    bool highlightRunning = true;
    bool highlightWrong = true;
    bool colorHighlight = true;

    std::string nbLanguage = "en";
    int nbDuration = 15; // 0 = No limit
    bool targetOn = false;
    bool targetWords = true;
    std::string targetStr = "250";
    bool nbBackspace = true;
    bool nbHighlight = true;

    // Wrap cache for Own Text box
    std::vector<std::string> wrapLines;
    float wrapWCached = 0.f;
    bool wrapValid = false;

    // Inline toast
    std::string toastMsg;
    float toastTimer = 0.f;

    OwnTextHandler  onStartOwnText;
    NotebookHandler onStartNotebook;
};

State& S() {
    static State s;
    return s;
}

float snap(float v) {
    float p = std::max(0.5f, S().sc);
    return std::round(v * p) / p;
}

void markTextDirty() {
    State& st = S();
    st.textDirty = true;
    st.wrapValid = false;
}

void startTextInputPlain(bool numeric = false) {
    State& st = S();
    if (!st.win) return;
    SDL_PropertiesID p = SDL_CreateProperties();
    if (!p) { SDL_StartTextInput(st.win); return; }
    if (numeric) {
        SDL_SetNumberProperty(p, SDL_PROP_TEXTINPUT_TYPE_NUMBER, SDL_TEXTINPUT_TYPE_NUMBER);
    } else {
        const bool android = SDL_strcmp(SDL_GetPlatform(), "Android") == 0;
        SDL_SetNumberProperty(p, SDL_PROP_TEXTINPUT_TYPE_NUMBER,
                              android ? SDL_TEXTINPUT_TYPE_TEXT_PASSWORD_VISIBLE : SDL_TEXTINPUT_TYPE_TEXT);
    }
    SDL_SetNumberProperty(p, SDL_PROP_TEXTINPUT_CAPITALIZATION_NUMBER, SDL_CAPITALIZE_NONE);
    SDL_SetBooleanProperty(p, SDL_PROP_TEXTINPUT_AUTOCORRECT_BOOLEAN, false);
    SDL_SetBooleanProperty(p, SDL_PROP_TEXTINPUT_MULTILINE_BOOLEAN, false);
    SDL_StartTextInputWithProperties(st.win, p);
    SDL_DestroyProperties(p);
}

// ── UTF-8 helpers ────────────────────────────────────────────────────────────
bool isWideLayout() {
    State& st = S();
    if (st.hasLayoutOverride) return !st.singleColumn;
    return st.pxW >= 580 && st.pxW >= (int)(st.pxH * 0.90f);
}

int utf8CharCount(const std::string& t) {
    int n = 0;
    for (unsigned char c : t) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

int wordCount(const std::string& t) {
    int n = 0;
    bool inWord = false;
    for (unsigned char c : t) {
        bool sp = (c == ' ' || c == '\n' || c == '\r' || c == '\t');
        if (!sp && !inWord) ++n;
        inWord = !sp;
    }
    return n;
}

bool hasNonSpace(const std::string& t) {
    for (unsigned char ch : t) {
        if (ch != ' ' && ch != '\n' && ch != '\r' && ch != '\t') return true;
    }
    return false;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

// ── Embedded FB64 Fonts + Fallback ───────────────────────────────────────────
const std::vector<unsigned char>& decodeFB64(int idx) {
    return TTF_ScriptText::fb64Bytes(idx);
}

TTF_Font* openMemFont(int idx, float px) {
    const auto& bytes = decodeFB64(idx);
    if (bytes.empty()) return nullptr;
    if (SDL_IOStream* io = SDL_IOFromConstMem(bytes.data(), bytes.size())) {
        if (TTF_Font* f = TTF_OpenFontIO(io, true, px)) {
            TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
            return f;
        }
    }
    return nullptr;
}

TTF_Font* font(Wt wt, float size) {
    State& st = S();
    int px = std::max(8, (int)std::lround(size * st.sc));
    int key = (int)wt * 100000 + px;
    auto it = st.fonts.find(key);
    if (it != st.fonts.end()) {
        st.fontsLru.remove(key);
        st.fontsLru.push_front(key);
        return it->second;
    }

    if (st.fonts.size() >= 28 && !st.fontsLru.empty()) {
        int oldKey = st.fontsLru.back();
        st.fontsLru.pop_back();
        auto oit = st.fonts.find(oldKey);
        if (oit != st.fonts.end()) {
            if (oit->second) TTF_CloseFont(oit->second);
            st.fonts.erase(oit);
        }
    }

    TTF_Font* f = openMemFont((int)wt, (float)px);
    if (!f) {
        const char* sysPath = (wt >= SEMI) ? "/system/fonts/Roboto-Bold.ttf" : "/system/fonts/Roboto-Regular.ttf";
        f = TTF_OpenFont(sysPath, (float)px);
        if (!f) f = TTF_OpenFont("/system/fonts/Roboto-Regular.ttf", (float)px);
        if (f) TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
    }
    if (f) TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
    st.fonts[key] = f;
    st.fontsLru.push_front(key);
    return f;
}

TTF_Font* devaFont(Wt wt, float size) {
    State& st = S();
    int px = std::max(8, (int)std::lround(size * st.sc));
    bool bold = (wt >= SEMI);
    int key = (bold ? 1 : 0) * 100000 + px;
    auto it = st.devaFonts.find(key);
    if (it != st.devaFonts.end()) {
        st.devaFontsLru.remove(key);
        st.devaFontsLru.push_front(key);
        return it->second;
    }
    if (st.devaFonts.size() >= 20 && !st.devaFontsLru.empty()) {
        int oldKey = st.devaFontsLru.back();
        st.devaFontsLru.pop_back();
        auto oit = st.devaFonts.find(oldKey);
        if (oit != st.devaFonts.end()) {
            if (oit->second) TTF_CloseFont(oit->second);
            st.devaFonts.erase(oit);
        }
    }
    TTF_Font* df = TTF_ScriptText::openDevaFont(bold, (float)px, TTF_HINTING_NORMAL);
    st.devaFonts[key] = df;
    st.devaFontsLru.push_front(key);
    return df;
}

float fh(Wt wt, float size) {
    TTF_Font* f = font(wt, size);
    return f ? (float)TTF_GetFontHeight(f) / S().sc : size * 1.2f;
}

static constexpr size_t kMaxWidthCache = 1024;
static constexpr size_t kMaxTextCache = 512;
static constexpr size_t kMaxTextBytes = 16u * 1024u * 1024u;
static constexpr size_t kMaxSpacedCache = 64;
static constexpr size_t kMaxSpacedBytes = 4u * 1024u * 1024u;

float textW(const std::string& s, Wt wt, float size) {
    if (s.empty()) return 0.f;
    State& st = S();
    int px = std::max(8, (int)std::lround(size * st.sc));
    thread_local std::string key;
    key.clear();
    key.reserve(s.size() + 20);
    appendIntKey(key, (int)wt);
    key.push_back('|');
    appendIntKey(key, px);
    key.push_back('|');
    key.append(s);
    auto cit = st.widthCache.find(key);
    if (cit != st.widthCache.end()) {
        st.widthLru.splice(st.widthLru.begin(), st.widthLru, cit->second.lruIt);
        return (float)cit->second.wPx / st.sc;
    }
    TTF_Font* f = font(wt, size);
    TTF_Font* df = devaFont(wt, size);
    if (!f && !df) return 0.f;
    int w = 0, h = 0;
    TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &w, &h);
    while (st.widthCache.size() >= kMaxWidthCache && !st.widthLru.empty()) {
        st.widthCache.erase(st.widthLru.back());
        st.widthLru.pop_back();
    }
    std::string storedKey = key;
    st.widthLru.push_front(storedKey);
    st.widthCache.emplace(std::move(storedKey), WidthEntry{w, st.widthLru.begin()});
    return (float)w / st.sc;
}

void clearTextCache() {
    State& st = S();
    for (auto& kv : st.textCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    st.textCache.clear();
    st.textLru.clear();
    st.textBytes = 0;
    for (auto& kv : st.spacedCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    st.spacedCache.clear();
    st.spacedLru.clear();
    st.spacedBytes = 0;
    st.widthCache.clear();
    st.widthLru.clear();
    st.toggleWrapCache.clear();
}

void releaseAssets() {
    State& st = S();
    clearTextCache();
    for (auto& kv : st.fonts) if (kv.second) TTF_CloseFont(kv.second);
    st.fonts.clear();
    st.fontsLru.clear();
    for (auto& kv : st.devaFonts) if (kv.second) TTF_CloseFont(kv.second);
    st.devaFonts.clear();
    st.devaFontsLru.clear();
    st.boundRen = nullptr;
}

TextTex* textTex(const std::string& s, Wt wt, float size) {
    State& st = S();
    if (!st.ren || s.empty()) return nullptr;
    if (st.boundRen != st.ren) {
        clearTextCache();
        st.boundRen = st.ren;
    }
    thread_local std::string key;
    key.clear();
    key.reserve(s.size() + 24);
    appendIntKey(key, (int)wt);
    key.push_back('|');
    appendIntKey(key, (int)std::lround(size * 10.f * st.sc));
    key.push_back('|');
    key.append(s);
    auto it = st.textCache.find(key);
    if (it != st.textCache.end()) {
        st.textLru.splice(st.textLru.begin(), st.textLru, it->second.lruIt);
        return it->second.tex ? &it->second : nullptr;
    }
    TextTex tt;
    TTF_Font* f = font(wt, size);
    TTF_Font* df = devaFont(wt, size);
    if (f || df) {
        if (SDL_Surface* surf = TTF_ScriptText::renderStringBlended(f, df, s.c_str(), s.size(), SDL_Color{255, 255, 255, 255})) {
            tt.tex = SDL_CreateTextureFromSurface(st.ren, surf);
            if (tt.tex) {
                SDL_SetTextureBlendMode(tt.tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(tt.tex, SDL_SCALEMODE_NEAREST);
                tt.bytes = (size_t)std::max(0, surf->w) * (size_t)std::max(0, surf->h) * 4u;
            }
            tt.w = (float)surf->w / st.sc;
            tt.h = (float)surf->h / st.sc;
            SDL_DestroySurface(surf);
        }
    }
    if (!tt.tex) return nullptr;
    while ((st.textCache.size() >= kMaxTextCache ||
            (tt.bytes > 0 && st.textBytes + tt.bytes > kMaxTextBytes)) &&
           !st.textLru.empty()) {
        const std::string& oldKey = st.textLru.back();
        auto oit = st.textCache.find(oldKey);
        if (oit != st.textCache.end()) {
            if (oit->second.tex) SDL_DestroyTexture(oit->second.tex);
            st.textBytes = (st.textBytes > oit->second.bytes) ? (st.textBytes - oit->second.bytes) : 0;
            st.textCache.erase(oit);
        }
        st.textLru.pop_back();
    }
    std::string storedKey = key;
    st.textLru.push_front(storedKey);
    tt.lruIt = st.textLru.begin();
    st.textBytes += tt.bytes;
    auto ins = st.textCache.emplace(std::move(storedKey), tt);
    return &ins.first->second;
}

float drawText(const std::string& s, float x, float y, Wt wt, float size, const Color& c, float alpha = 1.f) {
    TextTex* t = textTex(s, wt, size);
    if (!t) return 0.f;
    float p = S().sc;
    SDL_SetTextureColorMod(t->tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t->tex, (Uint8)std::clamp(c.a * alpha, 0.f, 255.f));
    SDL_FRect dst{snap(x) * p, snap(y) * p, t->w * p, t->h * p};
    SDL_RenderTexture(S().ren, t->tex, nullptr, &dst);
    return t->w;
}

void drawTextCentered(const std::string& s, const SDL_FRect& r, Wt wt, float size, const Color& c, float alpha = 1.f) {
    float tw = textW(s, wt, size), th = fh(wt, size);
    drawText(s, r.x + (r.w - tw) * 0.5f, r.y + (r.h - th) * 0.5f, wt, size, c, alpha);
}

float drawTextSpaced(const std::string& s, float x, float y, Wt wt, float size, const Color& c,
                     float spacing, float alpha = 1.f) {
    State& st = S();
    if (!st.ren || s.empty()) return 0.f;
    if (st.boundRen != st.ren) {
        clearTextCache();
        st.boundRen = st.ren;
    }
    float p = st.sc;
    thread_local std::string key;
    key.clear();
    key.reserve(s.size() + 28);
    appendIntKey(key, (int)wt);
    key.push_back('|');
    appendIntKey(key, (int)std::lround(size * 10.f * p));
    key.push_back('|');
    appendIntKey(key, (int)std::lround(spacing * 10.f * p));
    key.push_back('|');
    key.append(s);
    auto it = st.spacedCache.find(key);
    TextTex* tt = nullptr;
    if (it != st.spacedCache.end()) {
        st.spacedLru.splice(st.spacedLru.begin(), st.spacedLru, it->second.lruIt);
        tt = it->second.tex ? &it->second : nullptr;
    } else {
        TTF_Font* f = font(wt, size);
        TTF_Font* df = devaFont(wt, size);
        std::u32string u = TTS::Utils::utf8ToU32(s);
        std::vector<SDL_Surface*> glyphs;
        std::vector<int> xs;
        glyphs.reserve(u.size());
        xs.reserve(u.size());
        int curPx = 0, maxH = 0;
        int spaceAdvPx = (int)std::lround((textW(" ", wt, size) + spacing) * p);
        int gapPx = (int)std::lround(spacing * p);
        for (char32_t cp : u) {
            if (cp == U' ') { curPx += spaceAdvPx; continue; }
            std::string g;
            uint32_t v = (uint32_t)cp;
            if (v < 0x80) g.push_back((char)v);
            else if (v < 0x800) { g.push_back((char)(0xC0 | (v >> 6))); g.push_back((char)(0x80 | (v & 0x3F))); }
            else if (v < 0x10000) { g.push_back((char)(0xE0 | (v >> 12))); g.push_back((char)(0x80 | ((v >> 6) & 0x3F))); g.push_back((char)(0x80 | (v & 0x3F))); }
            else { g.push_back((char)(0xF0 | (v >> 18))); g.push_back((char)(0x80 | ((v >> 12) & 0x3F))); g.push_back((char)(0x80 | ((v >> 6) & 0x3F))); g.push_back((char)(0x80 | (v & 0x3F))); }
            SDL_Surface* gs = TTF_ScriptText::renderStringBlended(f, df, g.c_str(), g.size(), SDL_Color{255, 255, 255, 255});
            if (gs) {
                glyphs.push_back(gs);
                xs.push_back(curPx);
                curPx += gs->w + gapPx;
                if (gs->h > maxH) maxH = gs->h;
            }
        }
        TextTex ent;
        if (curPx > 0 && maxH > 0) {
            if (SDL_Surface* dst = SDL_CreateSurface(curPx, maxH, SDL_PIXELFORMAT_RGBA32)) {
                SDL_ClearSurface(dst, 0.f, 0.f, 0.f, 0.f);
                for (size_t i = 0; i < glyphs.size(); ++i) {
                    SDL_Rect dr{xs[i], 0, glyphs[i]->w, glyphs[i]->h};
                    SDL_BlitSurface(glyphs[i], nullptr, dst, &dr);
                }
                ent.tex = SDL_CreateTextureFromSurface(st.ren, dst);
                if (ent.tex) {
                    SDL_SetTextureBlendMode(ent.tex, SDL_BLENDMODE_BLEND);
                    SDL_SetTextureScaleMode(ent.tex, SDL_SCALEMODE_NEAREST);
                    ent.bytes = (size_t)std::max(0, dst->w) * (size_t)std::max(0, dst->h) * 4u;
                }
                ent.w = (float)dst->w / p;
                ent.h = (float)dst->h / p;
                SDL_DestroySurface(dst);
            }
        }
        for (SDL_Surface* gs : glyphs) SDL_DestroySurface(gs);
        if (!ent.tex) return 0.f;
        while ((st.spacedCache.size() >= kMaxSpacedCache ||
                (ent.bytes > 0 && st.spacedBytes + ent.bytes > kMaxSpacedBytes)) &&
               !st.spacedLru.empty()) {
            const std::string& oldKey = st.spacedLru.back();
            auto oit = st.spacedCache.find(oldKey);
            if (oit != st.spacedCache.end()) {
                if (oit->second.tex) SDL_DestroyTexture(oit->second.tex);
                st.spacedBytes = (st.spacedBytes > oit->second.bytes) ? (st.spacedBytes - oit->second.bytes) : 0;
                st.spacedCache.erase(oit);
            }
            st.spacedLru.pop_back();
        }
        std::string storedKey = key;
        st.spacedLru.push_front(storedKey);
        ent.lruIt = st.spacedLru.begin();
        st.spacedBytes += ent.bytes;
        auto ins = st.spacedCache.emplace(std::move(storedKey), ent);
        tt = &ins.first->second;
    }
    if (!tt) return 0.f;
    SDL_SetTextureColorMod(tt->tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(tt->tex, (Uint8)std::clamp(c.a * alpha, 0.f, 255.f));
    SDL_FRect dst{snap(x) * p, snap(y) * p, tt->w * p, tt->h * p};
    SDL_RenderTexture(st.ren, tt->tex, nullptr, &dst);
    return tt->w;
}

void wrapPara(const std::string& para, Wt wt, float sz, float maxW, std::vector<std::string>& out) {
    std::vector<std::string> words;
    {
        std::string cur;
        for (char ch : para) {
            if (ch == ' ' || ch == '\t' || ch == '\r') {
                if (!cur.empty()) { words.push_back(cur); cur.clear(); }
            } else {
                cur += ch;
            }
        }
        if (!cur.empty()) words.push_back(cur);
    }
    if (words.empty()) { out.push_back(""); return; }

    std::string line;
    for (const std::string& word : words) {
        std::string cand = line.empty() ? word : (line + " " + word);
        if (textW(cand, wt, sz) <= maxW) { line = cand; continue; }
        if (!line.empty()) { out.push_back(line); line.clear(); }
        if (textW(word, wt, sz) <= maxW) { line = word; continue; }
        std::string chunk;
        for (size_t k = 0; k < word.size();) {
            unsigned char u = (unsigned char)word[k];
            size_t n = (u < 0x80) ? 1 : ((u & 0xE0) == 0xC0) ? 2 : ((u & 0xF0) == 0xE0) ? 3 : 4;
            if (k + n > word.size()) n = word.size() - k;
            std::string piece = word.substr(k, n);
            if (!chunk.empty() && textW(chunk + piece, wt, sz) > maxW) {
                out.push_back(chunk);
                chunk.clear();
            }
            chunk += piece;
            k += n;
        }
        line = chunk;
    }
    out.push_back(line);
}

std::vector<std::string> wrapText(const std::string& text, Wt wt, float sz, float maxW) {
    std::vector<std::string> out;
    size_t p = 0;
    while (true) {
        size_t nl = text.find('\n', p);
        wrapPara(text.substr(p, nl == std::string::npos ? std::string::npos : nl - p), wt, sz, maxW, out);
        if (nl == std::string::npos) break;
        p = nl + 1;
    }
    return out;
}

// ── Primitives & Anti-Aliased SDF 9-Slice Shapes ─────────────────────────────
void setC(const Color& c, float am = 1.f) {
    SDL_SetRenderDrawColor(S().ren, c.r, c.g, c.b, (Uint8)std::clamp(c.a * am, 0.f, 255.f));
}

void fillRect(float x, float y, float w, float h, const Color& c, float am = 1.f) {
    if (w <= 0 || h <= 0) return;
    float p = S().sc;
    setC(c, am);
    SDL_FRect r{x * p, y * p, w * p, h * p};
    SDL_RenderFillRect(S().ren, &r);
}

void thickLine(float x0, float y0, float x1, float y1, float t, const Color& c, float am = 1.f, float ext = 0.f) {
    float p = S().sc;
    x0 *= p; y0 *= p; x1 *= p; y1 *= p; t *= p; ext *= p;
    float dx = x1 - x0, dy = y1 - y0, len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0.001f) return;
    dx /= len; dy /= len;
    x0 -= dx * ext; y0 -= dy * ext; x1 += dx * ext; y1 += dy * ext;
    float nx = -dy * t * 0.5f, ny = dx * t * 0.5f;
    SDL_FColor fc{c.r / 255.f, c.g / 255.f, c.b / 255.f, std::clamp(c.a * am, 0.f, 255.f) / 255.f};
    SDL_Vertex v[4] = {
        {SDL_FPoint{x0 + nx, y0 + ny}, fc, SDL_FPoint{0, 0}},
        {SDL_FPoint{x1 + nx, y1 + ny}, fc, SDL_FPoint{0, 0}},
        {SDL_FPoint{x1 - nx, y1 - ny}, fc, SDL_FPoint{0, 0}},
        {SDL_FPoint{x0 - nx, y0 - ny}, fc, SDL_FPoint{0, 0}},
    };
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(S().ren, nullptr, v, 4, idx, 6);
}

void fillTriangle(float x0, float y0, float x1, float y1, float x2, float y2, const Color& c, float am = 1.f) {
    float p = S().sc;
    SDL_FColor fc{c.r / 255.f, c.g / 255.f, c.b / 255.f, std::clamp(c.a * am, 0.f, 255.f) / 255.f};
    SDL_Vertex v[3] = {
        {SDL_FPoint{x0 * p, y0 * p}, fc, SDL_FPoint{0, 0}},
        {SDL_FPoint{x1 * p, y1 * p}, fc, SDL_FPoint{0, 0}},
        {SDL_FPoint{x2 * p, y2 * p}, fc, SDL_FPoint{0, 0}}
    };
    SDL_RenderGeometry(S().ren, nullptr, v, 3, nullptr, 0);
}

void strokeCircle(float cx, float cy, float r, float t, const Color& c, float am = 1.f) {
    const int N = 28;
    float p = S().sc;
    float px = cx * p, py = cy * p, pr = r * p, ht = std::max(0.5f, t * 0.5f * p);
    float rIn = std::max(0.f, pr - ht), rOut = pr + ht;
    SDL_FColor fc{c.r / 255.f, c.g / 255.f, c.b / 255.f, std::clamp(c.a * am, 0.f, 255.f) / 255.f};
    SDL_Vertex v[N * 2];
    int idx[N * 6];
    for (int i = 0; i < N; ++i) {
        float a = 2.f * kPi * (float)i / (float)N;
        float ca = std::cos(a), sa = std::sin(a);
        v[i * 2 + 0] = {{px + rIn * ca, py + rIn * sa}, fc, {0, 0}};
        v[i * 2 + 1] = {{px + rOut * ca, py + rOut * sa}, fc, {0, 0}};
        int j = (i + 1) % N;
        int k = i * 6;
        idx[k + 0] = i * 2 + 0; idx[k + 1] = i * 2 + 1; idx[k + 2] = j * 2 + 1;
        idx[k + 3] = i * 2 + 0; idx[k + 4] = j * 2 + 1; idx[k + 5] = j * 2 + 0;
    }
    SDL_RenderGeometry(S().ren, nullptr, v, N * 2, idx, N * 6);
}

void fillRRect(float x, float y, float w, float h, float r, const Color& c, float am = 1.f) {
    float p = S().sc;
    if (w <= 0.f || h <= 0.f) return;
    Uint8 a = (Uint8)std::clamp(c.a * am, 0.f, 255.f);
    TTS::Utils::fillRoundedPx(S().ren, x * p, y * p, w * p, h * p, r * p, c.r, c.g, c.b, a);
}

void strokeRRect(float x, float y, float w, float h, float r, float bw, const Color& c, float am = 1.f) {
    float p = S().sc;
    if (w <= 0.f || h <= 0.f || bw <= 0.f) return;
    Uint8 a = (Uint8)std::clamp(c.a * am, 0.f, 255.f);
    TTS::Utils::strokeRoundedPx(S().ren, x * p, y * p, w * p, h * p, r * p, bw * p, c.r, c.g, c.b, a);
}

void boxBordered(float x, float y, float w, float h, float r, float bw, const Color& border,
                 const Color& fill, float am = 1.f) {
    fillRRect(x, y, w, h, r, fill, am);
    strokeRRect(x, y, w, h, r, bw, border, am);
}

void shadowRRect(float x, float y, float w, float h, float r, float offY, float spread,
                 const Color& c, float opacity) {
    float p = S().sc;
    if (w <= 0.f || h <= 0.f || opacity <= 0.002f) return;
    TTS::Utils::outerHaloRoundedPx(S().ren, x * p, y * p, w * p, h * p, r * p,
                                   offY * p, spread * p, c.r, c.g, c.b, opacity, true);
}

void drawGradient(const Color& top, const Color& bottom) {
    State& st = S();
    if (!st.ren) return;
    float Wp = (float)st.pxW, Hp = (float)st.pxH;
    SDL_FColor c0{top.r / 255.f, top.g / 255.f, top.b / 255.f, top.a / 255.f};
    SDL_FColor c1{bottom.r / 255.f, bottom.g / 255.f, bottom.b / 255.f, bottom.a / 255.f};
    SDL_Vertex v[4] = {
        {{0.f, 0.f}, c0, {0, 0}},
        {{Wp, 0.f}, c0, {0, 0}},
        {{Wp, Hp}, c1, {0, 0}},
        {{0.f, Hp}, c1, {0, 0}},
    };
    const int ids[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(st.ren, nullptr, v, 4, ids, 6);
}

// ── Clean Vector Icons for Section Labels & Buttons ──────────────────────────
enum IconKind {
    ICO_PARAGRAPH, ICO_NOTEBOOK, ICO_GLOBE, ICO_STOPWATCH, ICO_BACKSPACE,
    ICO_SPARKLE, ICO_TARGET, ICO_GEAR, ICO_PASTE, ICO_TRASH
};

void drawVectorIcon(IconKind kind, float x, float y, float s, const Color& c) {
    float cx = x + s * 0.5f, cy = y + s * 0.5f;
    if (kind == ICO_STOPWATCH) {
        float r = s * 0.36f, scy = y + s * 0.60f;
        strokeCircle(cx, scy, r, 1.2f, c);
        thickLine(cx, scy, cx, scy - r * 0.65f, 1.2f, c, 1.f, 0.3f);
        thickLine(cx, scy - r, cx, y + s * 0.10f, 1.2f, c);
        thickLine(cx - s * 0.15f, y + s * 0.10f, cx + s * 0.15f, y + s * 0.10f, 1.2f, c);
    } else if (kind == ICO_BACKSPACE) {
        float w = s * 1.15f, h = s * 0.78f, tip = s * 0.34f;
        float yt = cy - h * 0.5f, yb = cy + h * 0.5f, x1 = x + w;
        thickLine(x, cy, x + tip, yt, 1.15f, c, 1.f, 0.3f);
        thickLine(x + tip, yt, x1, yt, 1.15f, c, 1.f, 0.3f);
        thickLine(x1, yt, x1, yb, 1.15f, c, 1.f, 0.3f);
        thickLine(x1, yb, x + tip, yb, 1.15f, c, 1.f, 0.3f);
        thickLine(x + tip, yb, x, cy, 1.15f, c, 1.f, 0.3f);
        float mx = x + (tip + w) * 0.5f + 0.4f, k = h * 0.2f;
        thickLine(mx - k, cy - k, mx + k, cy + k, 1.15f, c);
        thickLine(mx - k, cy + k, mx + k, cy - k, 1.15f, c);
    } else if (kind == ICO_GLOBE) {
        float r = s * 0.40f;
        fillRRect(cx - r, cy - r, r * 2.f, r * 2.f, r, Color{0x38, 0xBD, 0xF8, 64});
        strokeCircle(cx, cy, r, 1.2f, c);
        thickLine(cx - r, cy, cx + r, cy, 1.0f, c);
        thickLine(cx, cy - r, cx, cy + r, 1.0f, c);
    } else if (kind == ICO_SPARKLE) {
        float r = s * 0.42f;
        fillTriangle(cx, cy - r, cx - r * 0.25f, cy, cx + r * 0.25f, cy, c);
        fillTriangle(cx, cy + r, cx - r * 0.25f, cy, cx + r * 0.25f, cy, c);
        fillTriangle(cx - r, cy, cx, cy - r * 0.25f, cx, cy + r * 0.25f, c);
        fillTriangle(cx + r, cy, cx, cy - r * 0.25f, cx, cy + r * 0.25f, c);
    } else if (kind == ICO_TARGET) {
        float r = s * 0.40f;
        strokeCircle(cx, cy, r, 1.2f, c);
        strokeCircle(cx, cy, r * 0.50f, 1.1f, c);
        fillRRect(cx - s * 0.08f, cy - s * 0.08f, s * 0.16f, s * 0.16f, s * 0.08f, c);
    } else if (kind == ICO_GEAR) {
        float r = s * 0.28f;
        strokeCircle(cx, cy, r, 1.4f, c);
        for (int i = 0; i < 6; ++i) {
            float a = i * kPi / 3.f;
            thickLine(cx + std::cos(a) * r * 1.1f, cy + std::sin(a) * r * 1.1f,
                      cx + std::cos(a) * r * 1.6f, cy + std::sin(a) * r * 1.6f, 1.3f, c);
        }
    } else if (kind == ICO_PARAGRAPH) {
        strokeRRect(x + s * 0.15f, y + s * 0.10f, s * 0.70f, s * 0.80f, s * 0.12f, 1.15f, c);
        thickLine(x + s * 0.30f, y + s * 0.35f, x + s * 0.70f, y + s * 0.35f, 1.05f, c);
        thickLine(x + s * 0.30f, y + s * 0.54f, x + s * 0.70f, y + s * 0.54f, 1.05f, c);
        thickLine(x + s * 0.30f, y + s * 0.73f, x + s * 0.55f, y + s * 0.73f, 1.05f, c);
    } else if (kind == ICO_NOTEBOOK) {
        strokeRRect(x + s * 0.20f, y + s * 0.10f, s * 0.66f, s * 0.80f, s * 0.11f, 1.15f, c);
        for (int r = 0; r < 3; ++r) {
            float ry = y + s * (0.28f + r * 0.22f);
            thickLine(x + s * 0.10f, ry, x + s * 0.28f, ry, 1.25f, c);
        }
        thickLine(x + s * 0.38f, y + s * 0.35f, x + s * 0.72f, y + s * 0.35f, 1.0f, c);
        thickLine(x + s * 0.38f, y + s * 0.55f, x + s * 0.72f, y + s * 0.55f, 1.0f, c);
        thickLine(x + s * 0.38f, y + s * 0.73f, x + s * 0.60f, y + s * 0.73f, 1.0f, c);
    } else if (kind == ICO_PASTE) {
        strokeRRect(x + s * 0.18f, y + s * 0.20f, s * 0.64f, s * 0.72f, s * 0.10f, 1.1f, c);
        fillRRect(x + s * 0.34f, y + s * 0.08f, s * 0.32f, s * 0.18f, s * 0.06f, c);
        thickLine(x + s * 0.32f, y + s * 0.46f, x + s * 0.68f, y + s * 0.46f, 1.0f, c);
        thickLine(x + s * 0.32f, y + s * 0.66f, x + s * 0.58f, y + s * 0.66f, 1.0f, c);
    } else if (kind == ICO_TRASH) {
        thickLine(x + s * 0.18f, y + s * 0.26f, x + s * 0.82f, y + s * 0.26f, 1.2f, c);
        thickLine(x + s * 0.38f, y + s * 0.14f, x + s * 0.62f, y + s * 0.14f, 1.2f, c);
        strokeRRect(x + s * 0.26f, y + s * 0.28f, s * 0.48f, s * 0.60f, s * 0.08f, 1.1f, c);
        thickLine(x + s * 0.42f, y + s * 0.40f, x + s * 0.42f, y + s * 0.76f, 1.0f, c);
        thickLine(x + s * 0.58f, y + s * 0.40f, x + s * 0.58f, y + s * 0.76f, 1.0f, c);
    }
}

// ── Hit & Clip helpers ───────────────────────────────────────────────────────
bool pointIn(const SDL_FRect& r, float x, float y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}
SDL_FRect intersect(const SDL_FRect& a, const SDL_FRect& b) {
    float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
    float x1 = std::min(a.x + a.w, b.x + b.w), y1 = std::min(a.y + a.h, b.y + b.h);
    return SDL_FRect{x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
}
void addHit(SDL_FRect r, std::function<void()> fn) {
    State& st = S();
    if (st.hasClip) r = intersect(r, st.hitClip);
    if (r.w <= 0 || r.h <= 0) return;
    st.hits.push_back({r, std::move(fn)});
}
bool pressedRect(SDL_FRect r) {
    State& st = S();
    if (st.hasClip) r = intersect(r, st.hitClip);
    return st.down && !st.dragging && pointIn(r, st.downX, st.downY) && pointIn(r, st.mx, st.my);
}
void applyClip(const SDL_FRect& r) {
    float p = S().sc;
    SDL_Rect c{(int)std::floor(r.x * p), (int)std::floor(r.y * p),
               (int)std::ceil(r.w * p), (int)std::ceil(r.h * p)};
    SDL_SetRenderClipRect(S().ren, &c);
}
void beginScroll(Scroll& sc, const SDL_FRect& vp) {
    State& st = S();
    sc.y = std::clamp(sc.y, 0.f, std::max(0.f, sc.contentH - vp.h));
    applyClip(vp);
    st.hasClip = true;
    st.hitClip = vp;
}
void endScroll() {
    SDL_SetRenderClipRect(S().ren, nullptr);
    S().hasClip = false;
}
void pushClip(const SDL_FRect& r) {
    State& st = S();
    applyClip(st.hasClip ? intersect(r, st.hitClip) : r);
}
void restoreClip() {
    State& st = S();
    if (st.hasClip) applyClip(st.hitClip);
    else SDL_SetRenderClipRect(st.ren, nullptr);
}

// ── UI Components ────────────────────────────────────────────────────────────
const float TRACK_W = 44.f, TRACK_H = 22.f, THUMB_SIZE = 18.f, THUMB_OFF = 2.f;
const float THUMB_ON = TRACK_W - THUMB_SIZE - THUMB_OFF;

void saveCustomPrefs();

void drawIOSToggle(float x, float y, float rowY, float rowW, float rowH, bool& value) {
    State& st = S();
    auto it = st.toggleAnim.find(&value);
    if (it == st.toggleAnim.end()) it = st.toggleAnim.emplace(&value, value ? 1.f : 0.f).first;
    float target = value ? 1.f : 0.f;
    it->second += (target - it->second) * std::min(1.f, st.dt * 16.f);
    if (std::fabs(target - it->second) < 0.005f) it->second = target;
    float a = it->second;

    Color off = rgb(0xCBD5E1), on = rgb(0x16A34A);
    Color track{(Uint8)(off.r + (on.r - off.r) * a), (Uint8)(off.g + (on.g - off.g) * a),
                (Uint8)(off.b + (on.b - off.b) * a), 255};
    fillRRect(x, y, TRACK_W, TRACK_H, TRACK_H * 0.5f, track);
    float tx = x + THUMB_OFF + (THUMB_ON - THUMB_OFF) * a;
    float ty = y + (TRACK_H - THUMB_SIZE) * 0.5f;
    shadowRRect(tx, ty, THUMB_SIZE, THUMB_SIZE, THUMB_SIZE * 0.5f, 1.f, 2.5f, BLACK, 0.20f);
    fillRRect(tx, ty, THUMB_SIZE, THUMB_SIZE, THUMB_SIZE * 0.5f, WHITE);

    bool* vp = &value;
    addHit(SDL_FRect{x + TRACK_W - rowW, rowY, rowW, rowH}, [vp] { *vp = !*vp; saveCustomPrefs(); });
}

void saveCustomPrefs() {
    const State& st = S();
    AppPrefs::update([&](AppPrefs::State& p) {
        p.ccNotebookTab = st.notebook;
        p.ccLanguage = (st.language == "hi") ? "hi" : "en";
        p.ccDuration = st.duration;
        p.ccUseBackspace = st.useBackspace;
        p.ccHighlightRunning = st.highlightRunning;
        p.ccHighlightWrong = st.highlightWrong;
        p.ccColorHighlight = st.colorHighlight;
        p.ccNbLanguage = (st.nbLanguage == "hi") ? "hi" : "en";
        p.ccNbDuration = st.nbDuration;
        p.ccNbTargetOn = st.targetOn;
        p.ccNbTargetWords = st.targetWords;
        if (!st.targetStr.empty()) p.ccNbTargetStr = st.targetStr;
        p.ccNbBackspace = st.nbBackspace;
        p.ccNbHighlight = st.nbHighlight;
    });
}

void loadCustomPrefsOnce() {
    State& st = S();
    if (st.prefsLoaded) return;
    st.prefsLoaded = true;
    const auto& p = AppPrefs::get();
    st.notebook = p.ccNotebookTab;
    st.language = (p.ccLanguage == "hi") ? "hi" : "en";
    st.duration = std::clamp(p.ccDuration, 1, 180);
    st.useBackspace = p.ccUseBackspace;
    st.highlightRunning = p.ccHighlightRunning;
    st.highlightWrong = p.ccHighlightWrong;
    st.colorHighlight = p.ccColorHighlight;
    st.nbLanguage = (p.ccNbLanguage == "hi") ? "hi" : "en";
    st.nbDuration = std::clamp(p.ccNbDuration, 0, 180);
    st.targetOn = p.ccNbTargetOn;
    st.targetWords = p.ccNbTargetWords;
    if (!p.ccNbTargetStr.empty()) st.targetStr = p.ccNbTargetStr;
    st.nbBackspace = p.ccNbBackspace;
    st.nbHighlight = p.ccNbHighlight;
}

float labelH() { return fh(SEMI, 11.2f) + 6.f; }
float pillH() { return std::max(38.f, 14.f + fh(SEMI, 12.5f)); }
float timePillH() { return std::max(36.f, 12.f + fh(MED, 12.5f)); }
float timeGridH() { return 2 * timePillH() + 6.f; }
const std::vector<std::string>& cachedToggleLines(const char* label, float maxW) {
    State& st = S();
    std::string key(label ? label : "");
    auto& ent = st.toggleWrapCache[key];
    if (std::fabs(ent.maxW - maxW) >= 0.5f || std::fabs(ent.sc - st.sc) >= 0.01f) {
        ent.maxW = maxW;
        ent.sc = st.sc;
        ent.lines = wrapText(key, REG, 12.5f, maxW);
    }
    return ent.lines;
}

float measureToggleRowH(const char* label, float w) {
    float maxW = std::max(40.f, w - 44.f - 14.f);
    const auto& lines = cachedToggleLines(label, maxW);
    float lineH = fh(REG, 12.5f) + 1.f;
    float textH = std::max(1, (int)lines.size()) * lineH;
    return std::max(38.f, std::max(textH, 22.f) + 10.f);
}

void drawCardBg(float x, float y, float w, float h) {
    shadowRRect(x, y, w, h, 16, 3.f, 8.f, BLACK, 0.20f);
    fillRRect(x, y, w, h, 16, WHITE);
    strokeRRect(x, y, w, h, 16, 1.35f, rgb(0x9EC3AE));
}

void drawCardLabel(float x, float y, const std::string& txt, IconKind ico) {
    Color icoCol = rgb(0x475569);
    if (ico == ICO_GLOBE)          icoCol = rgb(0x0284C7);
    else if (ico == ICO_PARAGRAPH) icoCol = rgb(0x0284C7);
    else if (ico == ICO_STOPWATCH) icoCol = rgb(0x475569);
    else if (ico == ICO_BACKSPACE) icoCol = rgb(0x334155);
    else if (ico == ICO_SPARKLE)   icoCol = rgb(0xFBBF24);
    else if (ico == ICO_TARGET)    icoCol = rgb(0xE74C3C);
    const float IS = 14.f;
    float lh = fh(SEMI, 11.2f);
    drawVectorIcon(ico, x, y + lh * 0.5f - IS * 0.5f, IS, icoCol);
    drawText(txt, x + 19.f, y, SEMI, 11.2f, rgb(0x334155));
}

void pillPair(float x, float y, float w, const char* a, const char* b, bool aActive, bool bActive,
              std::function<void()> onA, std::function<void()> onB, float customPh = -1.f) {
    float pw = (w - 10.f) * 0.5f, ph = (customPh > 0.f) ? customPh : pillH();
    auto one = [&](float px, const char* label, bool active, std::function<void()> fn) {
        SDL_FRect r{px, y, pw, ph};
        float am = pressedRect(r) ? 0.84f : 1.f;
        fillRRect(px, y, pw, ph, 10, active ? rgb(0x0F4C81) : rgb(0xEAF0F6), am);
        strokeRRect(px, y, pw, ph, 10, 1.25f, active ? rgb(0x0F4C81) : rgb(0xB8C7D9), am);
        drawTextCentered(label, r, SEMI, 13.f, active ? WHITE : rgb(0x0F2942), am);
        addHit(r, std::move(fn));
    };
    one(x, a, aActive, std::move(onA));
    one(x + pw + 10.f, b, bActive, std::move(onB));
}

void flatPill(float x, float y, float w, float h, const std::string& label, bool active, std::function<void()> fn) {
    SDL_FRect r{x, y, w, h};
    bool pr = pressedRect(r);
    bool hov = !S().dragging && pointIn(r, S().mx, S().my);
    float am = pr ? 0.84f : 1.f;
    if (active) {
        boxBordered(x, y, w, h, 9, 1.3f, rgb(0x60A5FA), rgb(0x0F4C81), am);
    } else {
        boxBordered(x, y, w, h, 9, 1.25f, rgb(0xB8C7D9), (pr || hov) ? rgb(0xDCE6F2) : rgb(0xEAF0F6), 1.f);
    }
    drawTextCentered(label, r, active ? BOLD : SEMI, 13, active ? WHITE : rgb(0x0F2942), am);
    addHit(r, std::move(fn));
}

void flatPillPair(float x, float y, float w, float h, const char* a, const char* b, bool aActive,
                  std::function<void()> onA, std::function<void()> onB) {
    float pw = (w - 8.f) * 0.5f;
    flatPill(x, y, pw, h, a, aActive, std::move(onA));
    flatPill(x + pw + 8.f, y, pw, h, b, !aActive, std::move(onB));
}

void timeGrid(float x, float y, float w, int current, std::function<void(int)> onPick,
              float customPh = -1.f, float gap = 6.f) {
    float pw = (w - 3.f * gap) / 4.f, ph = (customPh > 0.f) ? customPh : timePillH();
    for (int i = 0; i < 8; ++i) {
        float px = x + (i % 4) * (pw + gap), py = y + (i / 4) * (ph + gap);
        bool active = TIME_OPTIONS[i] == current;
        SDL_FRect r{px, py, pw, ph};
        bool pr = pressedRect(r);
        float am = pr ? 0.84f : 1.f;
        if (active) {
            fillRRect(px, py, pw, ph, 9, rgb(0x0F4C81), am);
            strokeRRect(px, py, pw, ph, 9, 1.25f, rgb(0x60A5FA), am);
        } else {
            bool hov = !S().dragging && pointIn(r, S().mx, S().my);
            fillRRect(px, py, pw, ph, 9, (pr || hov) ? rgb(0xDCE6F2) : rgb(0xEAF0F6), 1.f);
            strokeRRect(px, py, pw, ph, 9, 1.2f, rgb(0xC2D0E0), 1.f);
        }
        drawTextCentered(std::to_string(TIME_OPTIONS[i]), r, active ? BOLD : SEMI, 13.f,
                         active ? WHITE : rgb(0x0F2942), am);
        int v = TIME_OPTIONS[i];
        addHit(r, [onPick, v] { onPick(v); });
    }
}

void timeRowNb(float x, float y, float w, int current, std::function<void(int)> onPick,
               float customPh = -1.f, float gap = 6.f) {
    const int opts[5] = {2, 5, 10, 15, 20};
    float ph = (customPh > 0.f) ? customPh : timePillH(), pw = (w - 4 * gap) / 5.f;
    for (int i = 0; i < 5; ++i) {
        int v = opts[i];
        flatPill(x + i * (pw + gap), y, pw, ph, std::to_string(v), current == v, [onPick, v] { onPick(v); });
    }
    flatPill(x, y + ph + gap, w, ph, "No limit", current == 0, [onPick] { onPick(0); });
}

float measureToggleRowHMin(const char* label, float w, float minRh) {
    float maxW = std::max(40.f, w - 44.f - 14.f);
    const auto& lines = cachedToggleLines(label, maxW);
    float lineH = fh(REG, 12.5f) + 1.f;
    float textH = std::max(1, (int)lines.size()) * lineH;
    return std::max(minRh, std::max(textH, 22.f) + 10.f);
}

float toggleRow(float x, float y, float w, const char* label, bool& value, bool isLast = false, float minRh = 38.f) {
    (void)isLast;
    float maxW = std::max(40.f, w - 44.f - 14.f);
    const auto& lines = cachedToggleLines(label, maxW);
    float lineH = fh(REG, 12.5f) + 1.f;
    float textH = std::max(1, (int)lines.size()) * lineH;
    float rh = std::max(minRh, std::max(textH, 22.f) + 10.f);
    float ty = y + (rh - textH) * 0.5f;
    for (const auto& ln : lines) {
        drawText(ln, x, ty, REG, 12.5f, rgb(0x1E293B));
        ty += lineH;
    }
    drawIOSToggle(x + w - 44.f, y + (rh - 22.f) * 0.5f, y, w, rh, value);
    return rh;
}

void pushToast(const std::string& msg) {
    S().toastMsg = msg;
    S().toastTimer = 2.0f;
}

void handlePasteOwn() {
    State& st = S();
    if (SDL_HasClipboardText()) {
        if (char* t = SDL_GetClipboardText()) {
            std::string txt = trim(t);
            SDL_free(t);
            if (!txt.empty()) {
                if (txt.size() > kMaxCustomTextBytes) {
                    txt.resize(utf8SafePrefixLen(txt, kMaxCustomTextBytes));
                }
                st.customText = std::move(txt);
                markTextDirty();
                st.paragraphFocused = true;
                pushToast("Pasted " + std::to_string(wordCount(st.customText)) + " words");
                return;
            }
        }
    }
    pushToast("Clipboard is empty");
}

void appendDigits(const std::string& t) {
    State& st = S();
    for (unsigned char ch : t) {
        if (std::isdigit(ch) && st.targetStr.size() < 6) st.targetStr += (char)ch;
    }
}

void appendOwnCapped(const std::string& s) {
    State& st = S();
    if (s.empty() || st.customText.size() >= kMaxCustomTextBytes) return;
    size_t room = kMaxCustomTextBytes - st.customText.size();
    if (s.size() <= room) {
        st.customText += s;
    } else {
        st.customText.append(s, 0, utf8SafePrefixLen(s, room));
    }
    markTextDirty();
}

void insertOwnInput(const std::string& utf8) {
    State& st = S();
    if (utf8.empty()) return;
    if (st.language == "hi" && utf8.size() == 1 && (unsigned char)utf8[0] >= 32 && (unsigned char)utf8[0] < 127) {
        char c = utf8[0];
        if (c == ' ') { appendOwnCapped(" "); return; }
        if (c == 'z' || c == 'Z') return;
        appendOwnCapped(HindiKeymap::mapChar(utf8, true));
        return;
    }
    appendOwnCapped(utf8);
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

void handleStart() {
    State& st = S();
    saveCustomPrefs();
    if (st.notebook) {
        int target = std::atoi(st.targetStr.c_str());
        if (st.targetOn && target <= 0) {
            pushToast("Enter a target greater than 0");
            return;
        }
        NotebookLaunch nb;
        nb.language         = st.nbLanguage;
        nb.durationMin      = st.nbDuration;
        nb.targetEnabled    = st.targetOn;
        nb.targetWords      = st.targetWords;
        nb.targetValue      = target;
        nb.useBackspace     = st.nbBackspace;
        nb.highlightRunning = st.nbHighlight;
        if (st.onStartNotebook) st.onStartNotebook(nb);
        return;
    }

    std::string cleaned = trim(st.customText);
    if (cleaned.empty()) {
        pushToast("Type or paste a paragraph first");
        return;
    }
    OwnTextLaunch ot;
    ot.text             = st.customText;
    ot.language         = st.language;
    ot.durationMin      = st.duration;
    ot.useBackspace     = st.useBackspace;
    ot.highlightRunning = st.highlightRunning;
    ot.highlightWrong   = st.highlightWrong;
    ot.colorCorrect     = st.colorHighlight;
    ot.colorWrong       = st.colorHighlight;
    if (st.onStartOwnText) st.onStartOwnText(ot);
}

void syncMetrics(int midW, int midH) {
    State& st = S();
    st.pxW = std::max(64, midW);
    st.pxH = std::max(64, midH);
    bool wide = isWideLayout();
    float targetSc = wide
        ? std::clamp(std::min((float)st.pxW / 860.f, (float)st.pxH / 620.f), 0.68f, 2.6f)
        : std::clamp(std::min((float)st.pxW / 390.f, (float)st.pxH / 450.f), 0.90f, 3.6f);
    if (std::fabs(targetSc - st.sc) > 0.08f) {
        st.sc = targetSc;
        clearTextCache();
    } else if (st.sc <= 0.f) {
        st.sc = targetSc;
    }
    st.W = (float)st.pxW / st.sc;
    st.H = (float)st.pxH / st.sc;
}

void drawParagraphCard(float cx, float y, float cw, float cardH, float padX, float padY,
                       bool hasText, int words, bool showChars) {
    State& st = S();
    const float lblH = labelH();
    const float ix = cx + padX, iw = cw - 2.f * padX;
    const float tb = 1.5f, tpad = showChars ? 12.f : 10.f, lineH = showChars ? 21.f : 20.f;
    float wrapW = std::max(40.f, iw - 2 * (tb + tpad));
    if (!st.wrapValid || std::fabs(wrapW - st.wrapWCached) > 0.5f) {
        st.wrapLines = wrapText(st.customText, REG, 13.5f, wrapW);
        st.wrapWCached = wrapW;
        st.wrapValid = true;
    }
    const auto& lines = st.wrapLines;
    float textH = lines.size() * lineH;

    const std::string actText = hasText ? "Clear All" : "Paste";
    const float icoSz = 13.f, icoGap = 6.f;
    float contentW = icoSz + icoGap + textW(actText, BOLD, 12.5f);
    float contentH = std::max(fh(BOLD, 12.5f), icoSz);
    float abH = std::max(38.f, 14.f + contentH), abW = contentW + 26.f;
    float rowH = std::max(fh(REG, 12.5f), abH);

    float boxH = (cardH > 0.f)
        ? std::max(96.f, cardH - padY - lblH - 10.f - rowH - padY)
        : std::clamp(textH + 2 * (tb + tpad), 96.f * 0.70f, 168.f * 0.70f);
    float h = (cardH > 0.f) ? cardH : (padY + lblH + boxH + 8.f + rowH + padY);

    drawCardBg(cx, y, cw, h);
    drawCardLabel(ix, y + padY - 1.f, "YOUR PARAGRAPH", ICO_PARAGRAPH);

    float by = y + padY + lblH;
    boxBordered(ix, by, iw, boxH, 10, tb,
                (st.paragraphFocused || hasText) ? SELECTED_BORDER : rgb(0xE0E0E0),
                hasText ? rgb(0xFAFCFF) : rgb(0xF5F5F5));
    addHit(SDL_FRect{ix, by, iw, boxH}, [] {
        S().paragraphFocused = true;
        S().targetFocused = false;
        startTextInputPlain(false);
    });

    float innerX = ix + tb + tpad, innerY = by + tb + tpad;
    float innerH = boxH - 2 * (tb + tpad);
    pushClip(SDL_FRect{ix + tb, by + tb, iw - 2 * tb, boxH - 2 * tb});
    if (st.customText.empty()) {
        const char* ph = (st.language == "hi") ? "Paste or type Hindi text (Mangal InScript)..." : "Paste your Text here...";
        drawText(ph, innerX, innerY + (lineH - fh(REG, 13.5f)) * 0.5f, REG, 13.5f, rgb(0xA6AEB8));
    }
    float scrollOff = std::max(0.f, textH - innerH);
    for (size_t i = 0; i < lines.size(); ++i) {
        float ly = innerY - scrollOff + i * lineH;
        if (ly + lineH < by || ly > by + boxH) continue;
        drawText(lines[i], innerX, ly + (lineH - fh(REG, 13.5f)) * 0.5f, REG, 13.5f, rgb(0x222222));
    }
    if (st.paragraphFocused && ((SDL_GetTicks() / 530) & 1) == 0) {
        size_t li = lines.empty() ? 0 : lines.size() - 1;
        float caretX = innerX + (lines.empty() ? 0.f : textW(lines[li], REG, 13.5f)) + 1.f;
        float caretY = innerY - scrollOff + li * lineH + (lineH - 17.f) * 0.5f;
        fillRect(caretX, caretY, 1.8f, 17.f, NAVY);
    }
    restoreClip();

    float ry = by + boxH + (showChars ? 10.f : 8.f);
    {
        std::string wStr = "Words: " + std::to_string(words);
        float maxBadgesW = std::max(44.f, iw - abW - 8.f);
        float badgeW = std::min(maxBadgesW, textW(wStr, SEMI, 12.f) + 20.f);
        float badgeH = 26.f;
        float badgeY = ry + (rowH - badgeH) * 0.5f;
        boxBordered(ix, badgeY, badgeW, badgeH, 13.f, 1.f,
                    words > 0 ? rgb(0xBFDBFE) : rgb(0xE2E8F0),
                    words > 0 ? rgb(0xEEF6FF) : rgb(0xF8FAFC));
        drawTextCentered(wStr, SDL_FRect{ix, badgeY, badgeW, badgeH}, SEMI, 12.f,
                         words > 0 ? rgb(0x0369A1) : rgb(0x64748B));

        if (showChars) {
            int chars = st.cachedChars;
            std::string cStr = "Chars: " + std::to_string(chars);
            float cW = textW(cStr, SEMI, 12.f) + 20.f;
            float cX = ix + badgeW + 8.f;
            if (cX + cW <= ix + maxBadgesW) {
                boxBordered(cX, badgeY, cW, badgeH, 13.f, 1.f,
                            chars > 0 ? rgb(0xBFDBFE) : rgb(0xE2E8F0),
                            chars > 0 ? rgb(0xEEF6FF) : rgb(0xF8FAFC));
                drawTextCentered(cStr, SDL_FRect{cX, badgeY, cW, badgeH}, SEMI, 12.f,
                                 chars > 0 ? rgb(0x0369A1) : rgb(0x64748B));
            }
        }
    }

    SDL_FRect b{ix + iw - abW, ry + (rowH - abH) * 0.5f, abW, abH};
    bool pr = pressedRect(b);
    SDL_FRect d = b;
    if (pr) { d.x += b.w * 0.015f; d.y += b.h * 0.015f; d.w *= 0.97f; d.h *= 0.97f; }
    float am = pr ? 0.84f : 1.f;
    shadowRRect(d.x, d.y, d.w, d.h, 10, 1.5f, 4.f, BLACK, 0.16f);
    boxBordered(d.x, d.y, d.w, d.h, 10, 1.f,
                hasText ? rgb(0xFCA5A5) : rgb(0x7DD3FC),
                hasText ? rgb(0xDC2626) : rgb(0x0284C7), am);
    {
        float scf = pr ? 0.97f : 1.f;
        float cx0 = d.x + (d.w - contentW * scf) * 0.5f, cy0 = d.y + d.h * 0.5f;
        drawVectorIcon(hasText ? ICO_TRASH : ICO_PASTE, cx0, cy0 - icoSz * 0.5f, icoSz, WHITE);
        drawText(actText, cx0 + icoSz + icoGap, cy0 - fh(BOLD, 12.5f) * 0.5f, BOLD, 12.5f, WHITE, am);
    }
    addHit(b, [hasText] {
        if (hasText) { S().customText.clear(); markTextDirty(); }
        else handlePasteOwn();
    });
}

void drawTargetLimitCard(float cx, float y, float cw, float padX, float padY,
                         float pH, float inH, float rowMinH, float ctrlGap, float cardH = -1.f) {
    State& st = S();
    const float lblH = labelH();
    const float ix = cx + padX, iw = cw - 2.f * padX;
    float trH = measureToggleRowHMin("Set a target", iw, rowMinH);
    float natH = padY + lblH + trH + (st.targetOn ? ctrlGap + pH + ctrlGap + inH : 0.f) + padY;
    float h = (cardH > 0.f) ? std::max(natH, cardH) : natH;
    drawCardBg(cx, y, cw, h);
    drawCardLabel(ix, y + padY - 1.f, "TARGET LIMIT", ICO_TARGET);
    float extraY = (!st.targetOn && h > natH) ? (h - natH) * 0.5f : 0.f;
    float ty = y + padY + lblH + extraY;
    ty += toggleRow(ix, ty, iw, "Set a target", st.targetOn, true, rowMinH);
    if (st.targetOn) {
        ty += ctrlGap;
        flatPillPair(ix, ty, iw, pH, "Words", "Keystrokes", st.targetWords,
                     [] { S().targetWords = true; saveCustomPrefs(); },
                     [] { S().targetWords = false; saveCustomPrefs(); });
        ty += pH + ctrlGap;
        boxBordered(ix, ty, iw, inH, 10, 1.5f, st.targetFocused ? SELECTED_BORDER : rgb(0xE0E0E0),
                    rgb(0xFAFAFA));
        float tx = ix + 14.f, tyy = ty + (inH - fh(REG, 13.5f)) * 0.5f;
        if (st.targetStr.empty()) drawText("Enter target", tx, tyy, REG, 13.5f, rgb(0xA6AEB8));
        else drawText(st.targetStr, tx, tyy, SEMI, 13.5f, rgb(0x222222));
        {
            const char* unit = st.targetWords ? "words" : "keys";
            float uw = textW(unit, MED, 11.5f);
            drawText(unit, ix + iw - 14.f - uw, ty + (inH - fh(MED, 11.5f)) * 0.5f, MED, 11.5f, rgb(0x64748B));
        }
        if (st.targetFocused && ((SDL_GetTicks() / 530) & 1) == 0)
            fillRect(tx + textW(st.targetStr, SEMI, 13.5f) + 1.f, ty + (inH - 17.f) * 0.5f, 1.8f, 17.f, NAVY);
        addHit(SDL_FRect{ix, ty, iw, inH}, [] {
            S().targetFocused = true;
            S().paragraphFocused = false;
            startTextInputPlain(true);
        });
    }
}

void drawModeSegment(float bx, float sy, float sw, float pH, const char* lbl, IconKind ico, bool active,
                     const Color& actFill, const Color& actRim, float fontSz, float isz, std::function<void()> fn) {
    SDL_FRect br{bx, sy, sw, pH};
    float am = pressedRect(br) ? 0.84f : 1.f;
    if (active) {
        shadowRRect(bx, sy, sw, pH, 9, 1.5f, 5.f, BLACK, 0.30f);
        fillRRect(bx, sy, sw, pH, 9, actFill, am);
        strokeRRect(bx, sy, sw, pH, 9, 1.2f, actRim, 0.65f * am);
    } else {
        fillRRect(bx, sy, sw, pH, 9, WHITE, 0.06f * am);
    }
    const float ig = 6.5f;
    float lw = textW(lbl, active ? BOLD : SEMI, fontSz);
    float x0 = bx + (sw - (isz + ig + lw)) * 0.5f;
    float cy = sy + pH * 0.5f;
    Color tc = active ? WHITE : rgb(0xC7F2D9);
    drawVectorIcon(ico, x0, cy - isz * 0.5f, isz, tc);
    drawText(lbl, x0 + isz + ig, cy - fh(active ? BOLD : SEMI, fontSz) * 0.5f,
             active ? BOLD : SEMI, fontSz, tc, active ? 1.f : 0.85f);
    addHit(br, std::move(fn));
}

void drawFooterCtaButton(const SDL_FRect& b, bool hasText) {
    State& st = S();
    bool enabled = st.notebook || hasText;
    float am = (enabled && pressedRect(b)) ? 0.88f : 1.f;
    if (enabled) shadowRRect(b.x, b.y, b.w, b.h, 13, 2.f, 7.f, BLACK, 0.26f);
    Color ctaFill = !enabled ? DISABLED_BTN : (st.notebook ? rgb(0xB45309) : rgb(0x0369A1));
    Color ctaRim  = !enabled ? rgb(0x475569) : (st.notebook ? rgb(0xFCD34D) : rgb(0x7DD3FC));
    boxBordered(b.x, b.y, b.w, b.h, 13, 1.2f, ctaRim, ctaFill, am);
    if (st.notebook) {
        const std::string lbl = "Start Typing";
        float arrW = 13.f, gap = 8.f, lw = textW(lbl, BOLD, 13.5f);
        float x0 = b.x + (b.w - (lw + gap + arrW)) * 0.5f, cy = b.y + b.h * 0.5f;
        drawText(lbl, x0, cy - fh(BOLD, 13.5f) * 0.5f, BOLD, 13.5f, WHITE, am);
        float ax = x0 + lw + gap;
        thickLine(ax, cy, ax + arrW, cy, 1.8f, WHITE, am, 0.5f);
        thickLine(ax + arrW - 4.5f, cy - 4.5f, ax + arrW, cy, 1.8f, WHITE, am, 0.5f);
        thickLine(ax + arrW - 4.5f, cy + 4.5f, ax + arrW, cy, 1.8f, WHITE, am, 0.5f);
    } else if (hasText) {
        const std::string lbl = "Start Test";
        float triW = 8.5f, triH = 10.5f, gap = 9.f, lw = textW(lbl, BOLD, 13.5f);
        float x0 = b.x + (b.w - (triW + gap + lw)) * 0.5f, cy = b.y + b.h * 0.5f;
        fillTriangle(x0, cy - triH * 0.5f, x0, cy + triH * 0.5f, x0 + triW, cy, WHITE, am);
        drawText(lbl, x0 + triW + gap, cy - fh(BOLD, 13.5f) * 0.5f, BOLD, 13.5f, WHITE, am);
    } else {
        drawTextCentered("Paste or Type a Paragraph First", b, BOLD, 12.8f, WHITE, am);
    }
    addHit(b, [] { handleStart(); });
}

}  // namespace

void open(SDL_Window* win, SDL_Renderer* ren, int midW, int midH) {
    loadCustomPrefsOnce();
    State& st = S();
    st.win = win;
    st.ren = ren;
    st.open = true;
    st.hits.clear();
    st.hasClip = false;
    st.down = st.dragging = false;
    st.hasFinger = false;
    st.scroll.y = 0.f;
    st.scrollVel = 0.f;
    st.paragraphFocused = false;   // keyboard opens only after the user taps the paragraph box
    st.targetFocused = false;
    st.textDirty = true;
    st.wrapValid = false;
    st.toastTimer = 0.f;
    syncMetrics(midW, midH);
    if (st.win) SDL_StopTextInput(st.win);
}

void close() {
    State& st = S();
    if (!st.open) return;
    saveCustomPrefs();
    st.open = false;
    st.hits.clear();
    clearTextCache();
    if (st.win) SDL_StopTextInput(st.win);
}

bool isOpen() { return S().open; }

void resetAssets() {
    releaseAssets();
}

void setSingleColumnMode(bool single) {
    State& st = S();
    if (!st.hasLayoutOverride || st.singleColumn != single) {
        st.hasLayoutOverride = true;
        st.singleColumn = single;
        st.scroll.y = 0.f;
        st.scrollVel = 0.f;
        st.wrapValid = false;
    }
}

void setStartOwnTextHandler(OwnTextHandler fn) {
    S().onStartOwnText = std::move(fn);
}

void setStartNotebookHandler(NotebookHandler fn) {
    S().onStartNotebook = std::move(fn);
}

void setOwnTextForTest(const std::string& text, const std::string& lang, int dur) {
    State& st = S();
    st.notebook = false;
    st.customText = text;
    st.language = lang;
    st.duration = dur;
    markTextDirty();
}

void selectTabForTest(bool notebook) {
    State& st = S();
    st.notebook = notebook;
    st.scroll.y = 0.f;
    st.scrollVel = 0.f;
}

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int midW, int midH) {
    State& st = S();
    if (!st.open) return;
    syncMetrics(midW, midH);
    float vx = lx / st.sc;
    float vy = ly / st.sc;

    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION: {
        if (st.hasFinger || (st.seenFinger && e.motion.which == SDL_TOUCH_MOUSEID)) break;
        if (!inside && !st.down) break;
        if (st.down) {
            if (!st.dragging && std::hypot(vx - st.downX, vy - st.downY) > 8.f) st.dragging = true;
            if (st.dragging) {
                float dy = vy - st.my;
                st.scroll.y -= dy;
                Uint64 ts = e.motion.timestamp;
                float dts = (st.lastMoveNs && ts > st.lastMoveNs) ? (float)(ts - st.lastMoveNs) / 1e9f : 0.f;
                if (dts > 0.0005f) st.scrollVel = 0.5f * st.scrollVel + 0.5f * std::clamp(-dy / dts, -6000.f, 6000.f);
                st.lastMoveNs = ts;
            }
        }
        st.mx = vx; st.my = vy;
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && !st.hasFinger && (!st.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            if (!inside) {
                bool hadFocus = st.paragraphFocused || st.targetFocused;
                st.paragraphFocused = false;
                st.targetFocused = false;
                if (hadFocus && st.win) SDL_StopTextInput(st.win);
                break;
            }
            st.mx = st.downX = vx;
            st.my = st.downY = vy;
            st.down = true;
            st.dragging = false;
            st.scrollVel = 0.f;
            st.lastMoveNs = 0;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT && !st.hasFinger && (!st.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            st.mx = vx; st.my = vy;
            bool tap = st.down && !st.dragging;
            {
                Uint64 now = SDL_GetTicksNS();
                if (st.dragging && (!st.lastMoveNs || (now > st.lastMoveNs && now - st.lastMoveNs > 80000000ULL))) st.scrollVel = 0.f;
            }
            st.down = false;
            st.dragging = false;
            if (tap && inside) {
                bool hadFocus = st.paragraphFocused || st.targetFocused;
                st.paragraphFocused = false;
                st.targetFocused = false;
                for (size_t i = st.hits.size(); i-- > 0;) {
                    if (pointIn(st.hits[i].r, st.mx, st.my)) {
                        auto fn = st.hits[i].fn;
                        fn();
                        if (st.open && hadFocus && !st.paragraphFocused && !st.targetFocused && st.win) SDL_StopTextInput(st.win);
                        return;
                    }
                }
                if (st.open && hadFocus && st.win) SDL_StopTextInput(st.win);
            }
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        st.seenFinger = true;
        if (!inside) {
            bool hadFocus = st.paragraphFocused || st.targetFocused;
            st.paragraphFocused = false;
            st.targetFocused = false;
            if (hadFocus && st.win) SDL_StopTextInput(st.win);
            break;
        }
        if (st.hasFinger) break;
        st.hasFinger = true;
        st.activeFinger = e.tfinger.fingerID;
        st.mx = st.downX = vx;
        st.my = st.downY = vy;
        st.down = true;
        st.dragging = false;
        st.scrollVel = 0.f;
        st.lastMoveNs = 0;
        break;
    case SDL_EVENT_FINGER_MOTION:
        st.seenFinger = true;
        if (!st.hasFinger || e.tfinger.fingerID != st.activeFinger) break;
        if (!inside && !st.down) break;
        if (st.down) {
            if (!st.dragging && std::hypot(vx - st.downX, vy - st.downY) > 8.f) st.dragging = true;
            if (st.dragging) {
                float dy = vy - st.my;
                st.scroll.y -= dy;
                Uint64 ts = e.tfinger.timestamp;
                float dts = (st.lastMoveNs && ts > st.lastMoveNs) ? (float)(ts - st.lastMoveNs) / 1e9f : 0.f;
                if (dts > 0.0005f) st.scrollVel = 0.5f * st.scrollVel + 0.5f * std::clamp(-dy / dts, -6000.f, 6000.f);
                st.lastMoveNs = ts;
            }
        }
        st.mx = vx; st.my = vy;
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        st.seenFinger = true;
        if (!st.hasFinger || e.tfinger.fingerID != st.activeFinger) break;
        st.hasFinger = false;
        st.mx = vx; st.my = vy;
        {
            bool tap = (e.type == SDL_EVENT_FINGER_UP) && st.down && !st.dragging;
            {
                Uint64 now = SDL_GetTicksNS();
                if (e.type == SDL_EVENT_FINGER_CANCELED ||
                    (st.dragging && (!st.lastMoveNs || (now > st.lastMoveNs && now - st.lastMoveNs > 80000000ULL)))) {
                    st.scrollVel = 0.f;
                }
            }
            st.down = false;
            st.dragging = false;
            if (tap && inside) {
                bool hadFocus = st.paragraphFocused || st.targetFocused;
                st.paragraphFocused = false;
                st.targetFocused = false;
                for (size_t i = st.hits.size(); i-- > 0;) {
                    if (pointIn(st.hits[i].r, st.mx, st.my)) {
                        auto fn = st.hits[i].fn;
                        st.mx = st.my = -1e5f;
                        st.scrollVel = 0.f;
                        fn();
                        if (st.open && hadFocus && !st.paragraphFocused && !st.targetFocused && st.win) SDL_StopTextInput(st.win);
                        return;
                    }
                }
                if (st.open && hadFocus && st.win) SDL_StopTextInput(st.win);
            }
            st.mx = st.my = -1e5f;
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (inside) {
            float dy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f);
            st.scroll.y -= dy * 40.f;
            st.scrollVel = 0.f;
        }
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (e.text.text) {
            if (!st.notebook && st.paragraphFocused) insertOwnInput(e.text.text);
            else if (st.notebook && st.targetFocused) appendDigits(e.text.text);
        }
        break;
    case SDL_EVENT_KEY_DOWN: {
        SDL_Keycode k = e.key.key;
        SDL_Keymod m = e.key.mod;
        bool ctrl = (m & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
        if (!e.key.repeat && (k == SDLK_ESCAPE || k == SDLK_AC_BACK)) {
            close();
            break;
        }
        if (k == SDLK_BACKSPACE) {
            if (!st.notebook && st.paragraphFocused) {
                if (ctrl) {
                    while (!st.customText.empty() && (st.customText.back() == ' ' || st.customText.back() == '\n' ||
                                                      st.customText.back() == '\r' || st.customText.back() == '\t')) {
                        TTS::Utils::popLastUtf8(st.customText);
                    }
                    while (!st.customText.empty() && st.customText.back() != ' ' && st.customText.back() != '\n' &&
                           st.customText.back() != '\r' && st.customText.back() != '\t') {
                        TTS::Utils::popLastUtf8(st.customText);
                    }
                } else {
                    TTS::Utils::popLastUtf8(st.customText);
                }
                markTextDirty();
            } else if (st.notebook && st.targetFocused) {
                TTS::Utils::popLastUtf8(st.targetStr);
            }
        } else if (k == SDLK_V && ctrl) {
            if (char* t = SDL_GetClipboardText()) {
                if (!st.notebook && st.paragraphFocused) { appendOwnCapped(t); }
                else if (st.notebook && st.targetFocused) appendDigits(t);
                SDL_free(t);
            }
        } else if ((k == SDLK_RETURN || k == SDLK_KP_ENTER) && !st.notebook && st.paragraphFocused) {
            appendOwnCapped("\n");
        } else if (!e.key.repeat && (!st.win || !SDL_TextInputActive(st.win))) {
            // Fallback only when text input is inactive
            char ch = 0;
            if (!ctrl && keyToChar(k, m, ch)) {
                if (!st.notebook && st.paragraphFocused) insertOwnInput(std::string(1, ch));
                else if (st.notebook && st.targetFocused) appendDigits(std::string(1, ch));
            }
        }
        break;
    }
    default: break;
    }
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int midW, int midH) {
    State& st = S();
    if (!st.open || !ren) return false;
    st.ren = ren;
    st.dt = std::clamp(dt, 0.0005f, 0.05f);
    ++st.frame;
    if (st.toastTimer > 0.f) st.toastTimer = std::max(0.f, st.toastTimer - st.dt);

    if (!(st.down && st.dragging)) {
        if (std::fabs(st.scrollVel) > 20.f) {
            st.scroll.y += st.scrollVel * st.dt;
            st.scrollVel *= std::exp(-4.f * st.dt);
        } else {
            st.scrollVel = 0.f;
        }
    }

    syncMetrics(midW, midH);
    st.hits.clear();
    st.hasClip = false;

    SDL_SetRenderDrawBlendMode(st.ren, SDL_BLENDMODE_BLEND);
    drawGradient(rgb(0x0D8247), rgb(0x063E21));

    const float W = st.W, H = st.H;
    const bool wide = isWideLayout();
    // Subtle corner ambient highlights (no square backdrop)
    strokeCircle(W - 22.f, 26.f, 76.f, 1.5f, WHITE, 0.08f);
    strokeCircle(W - 22.f, 26.f, 108.f, 1.2f, WHITE, 0.05f);

    if (st.textDirty) {
        st.cachedHasText = hasNonSpace(st.customText);
        st.cachedWords = wordCount(st.customText);
        st.cachedChars = utf8CharCount(st.customText);
        st.textDirty = false;
    }
    bool hasText = st.cachedHasText;
    int words = st.cachedWords;
    const float lblH = labelH();

    if (wide) {
        const float padX = 20.f;
        const float contentW = std::max(320.f, W - 2.f * padX);
        const float navH = 62.f;

        // Single-row Desktop/Tablet Header: Back + Title (left), Mode Switcher (right)
        {
            const float cy = navH * 0.5f;
            SDL_FRect br{padX - 8.f, 6.f, 44.f, navH - 12.f};
            float am = pressedRect(br) ? 0.6f : 1.f;
            fillRRect(padX, cy - 15.f, 30.f, 30.f, 15.f, WHITE, 0.14f * am);
            strokeRRect(padX, cy - 15.f, 30.f, 30.f, 15.f, 1.f, WHITE, 0.25f * am);
            float bcx = padX + 15.5f;
            thickLine(bcx + 3.f, cy - 5.5f, bcx - 2.5f, cy, 2.1f, WHITE, am, 0.8f);
            thickLine(bcx - 2.5f, cy, bcx + 3.f, cy + 5.5f, 2.1f, WHITE, am, 0.8f);
            addHit(br, [] { close(); });

            const float swW = std::clamp(contentW * 0.38f, 272.f, 316.f);
            const float swH = 38.f, swX = padX + contentW - swW, swY = cy - swH * 0.5f;
            const float titleX = padX + 42.f;
            const float availTitleW = std::max(60.f, swX - titleX - 16.f);
            const float titleSz = 17.5f;
            std::string hdr = "Custom Typing Test";
            if (textW(hdr, SEMI, titleSz) > availTitleW) {
                const std::string dots = "...";
                while (!hdr.empty() && textW(hdr + dots, SEMI, titleSz) > availTitleW) TTS::Utils::popLastUtf8(hdr);
                while (!hdr.empty() && hdr.back() == ' ') hdr.pop_back();
                hdr += dots;
            }
            drawText(hdr, titleX, cy - fh(SEMI, titleSz) * 0.5f, SEMI, titleSz, WHITE);

            shadowRRect(swX, swY, swW, swH, 12, 2.f, 6.f, BLACK, 0.24f);
            fillRRect(swX, swY, swW, swH, 12, rgb(0x092E1A), 0.88f);
            strokeRRect(swX, swY, swW, swH, 12, 1.2f, rgb(0x4ADE80), 0.36f);
            const float pH = swH - 8.f, gap = 5.f, segW = (swW - 8.f - gap) * 0.5f;
            const float sx0 = swX + 4.f, sx1 = sx0 + segW + gap, sy = swY + 4.f;
            drawModeSegment(sx0, sy, segW, pH, "Own Text", ICO_PARAGRAPH, !st.notebook,
                            rgb(0x0284C7), rgb(0x7DD3FC), 12.8f, 13.f, [] {
                State& s = S();
                if (s.notebook) { s.notebook = false; s.targetFocused = false; s.paragraphFocused = false; s.scroll.y = 0.f; s.scrollVel = 0.f; if (s.win) SDL_StopTextInput(s.win); saveCustomPrefs(); }
            });
            drawModeSegment(sx1, sy, segW, pH, "Notebook", ICO_NOTEBOOK, st.notebook,
                            rgb(0xD97706), rgb(0xFDE68A), 12.8f, 13.f, [] {
                State& s = S();
                if (!s.notebook) { s.notebook = true; s.paragraphFocused = false; s.targetFocused = false; s.scroll.y = 0.f; s.scrollVel = 0.f; if (s.win) SDL_StopTextInput(s.win); saveCustomPrefs(); }
            });

            fillRect(padX, navH - 1.f, contentW, 1.f, rgb(0x4ADE80), 0.16f);
        }

        const float btnH = 44.f;
        const float footH = 66.f;
        SDL_FRect vp{0.f, navH, W, std::max(80.f, H - navH - footH)};

        beginScroll(st.scroll, vp);
        if (st.scroll.y <= 0.f || st.scroll.y >= std::max(0.f, st.scroll.contentH - vp.h)) st.scrollVel = 0.f;
        const float origin = vp.y - st.scroll.y;
        float contentEndY = origin;

        if (!st.notebook) {
            // Own Text: Balanced 2-column grid (Left: full-height Paragraph card, Right: 4 stacked config cards)
            const float colGap = 16.f;
            const float leftW = std::round((contentW - colGap) * 0.545f);
            const float rightW = contentW - colGap - leftW;
            const float leftX = padX;
            const float rightX = leftX + leftW + colGap;

            const float cardPadX = 14.f, cardPadY = 11.f, cardGap = 12.f;
            const float pH = 39.f, tpH = 37.f, tGap = 6.f, tRowMin = 38.f;
            const float riw = rightW - 2.f * cardPadX;

            const float hLang = cardPadY + lblH + pH + cardPadY;
            const float hTime = cardPadY + lblH + (2.f * tpH + tGap) + cardPadY;
            const float rhBs = measureToggleRowHMin("Use Backspace", riw, tRowMin);
            const float hBs = cardPadY + lblH + rhBs + 10.f;
            const char* hl0 = "Highlight current word";
            const char* hl1 = "Highlight wrong word (while typing)";
            const char* hl2 = "Highlight correct/wrong word (typed)";
            const float hHl = cardPadY + lblH +
                              measureToggleRowHMin(hl0, riw, tRowMin) +
                              measureToggleRowHMin(hl1, riw, tRowMin) +
                              measureToggleRowHMin(hl2, riw, tRowMin) + 10.f;
            const float rightTotalH = hLang + hTime + hBs + hHl + 3.f * cardGap;

            const float topPad = std::max(14.f, (vp.h - rightTotalH) * 0.5f);
            const float gridTop = origin + topPad;

            // Left column: YOUR PARAGRAPH matched exactly to Right column top & bottom
            drawParagraphCard(leftX, gridTop, leftW, rightTotalH, cardPadX, cardPadY, hasText, words, true);

            // Right column: LANGUAGE -> TIME DURATION -> BACKSPACE -> WORD HIGHLIGHT
            float ry = gridTop;
            {
                drawCardBg(rightX, ry, rightW, hLang);
                drawCardLabel(rightX + cardPadX, ry + cardPadY - 1.f, "LANGUAGE", ICO_GLOBE);
                pillPair(rightX + cardPadX, ry + cardPadY + lblH, riw, "English", "Hindi",
                         st.language == "en", st.language == "hi",
                         [] { S().language = "en"; saveCustomPrefs(); },
                         [] { S().language = "hi"; saveCustomPrefs(); }, pH);
                ry += hLang + cardGap;
            }
            {
                drawCardBg(rightX, ry, rightW, hTime);
                drawCardLabel(rightX + cardPadX, ry + cardPadY - 1.f, "TIME DURATION (MINUTES)", ICO_STOPWATCH);
                timeGrid(rightX + cardPadX, ry + cardPadY + lblH, riw, st.duration,
                         [](int v) { S().duration = v; saveCustomPrefs(); }, tpH, tGap);
                ry += hTime + cardGap;
            }
            {
                drawCardBg(rightX, ry, rightW, hBs);
                drawCardLabel(rightX + cardPadX, ry + cardPadY - 1.f, "BACKSPACE", ICO_BACKSPACE);
                toggleRow(rightX + cardPadX, ry + cardPadY + lblH, riw, "Use Backspace", st.useBackspace, true, tRowMin);
                ry += hBs + cardGap;
            }
            {
                drawCardBg(rightX, ry, rightW, hHl);
                drawCardLabel(rightX + cardPadX, ry + cardPadY - 1.f, "WORD HIGHLIGHT", ICO_SPARKLE);
                float ty = ry + cardPadY + lblH;
                ty += toggleRow(rightX + cardPadX, ty, riw, hl0, st.highlightRunning, false, tRowMin);
                ty += toggleRow(rightX + cardPadX, ty, riw, hl1, st.highlightWrong, false, tRowMin);
                toggleRow(rightX + cardPadX, ty, riw, hl2, st.colorHighlight, true, tRowMin);
                ry += hHl;
            }

            contentEndY = std::max(gridTop + rightTotalH, ry) + 14.f;
        } else {
            // Notebook: Crisp 2x2 symmetric grid (Row 1: Language | Target Limit, Row 2: Time Duration | Typing Settings)
            const float colGap = 16.f;
            const float halfW = (contentW - colGap) * 0.5f;
            const float col1X = padX;
            const float col2X = col1X + halfW + colGap;

            const float cardPadX = 16.f, cardPadY = 15.f, rowGap = 16.f;
            const float pH = 44.f, tpH = 42.f, tGap = 7.f, tRowMin = 44.f, inH = 42.f, ctrlGap = 10.f;
            const float iw = halfW - 2.f * cardPadX;

            const float langNatH = cardPadY + lblH + pH + cardPadY;
            const float timeNatH = cardPadY + lblH + (2.f * tpH + tGap) + cardPadY;
            const char* nl0 = "Use Backspace";
            const char* nl1 = "Highlight current word";
            const float tr0 = measureToggleRowHMin(nl0, iw, tRowMin);
            const float tr1 = measureToggleRowHMin(nl1, iw, tRowMin);
            const float settingsNatH = cardPadY + lblH + tr0 + tr1 + 14.f;
            const float targetOffH = cardPadY + lblH + measureToggleRowHMin("Set a target", iw, tRowMin) + cardPadY;

            const float row1BaseH = std::max(langNatH, targetOffH);
            const float row2H = std::max(timeNatH, settingsNatH);
            const float baseGridH = row1BaseH + rowGap + row2H;

            // Keep top row anchored when toggling "Set a target" so cards do not jump vertically.
            const float targetOnH = cardPadY + lblH + measureToggleRowHMin("Set a target", iw, tRowMin) +
                                    ctrlGap + pH + ctrlGap + inH + cardPadY;
            const float maxGridH = std::max(row1BaseH, targetOnH) + rowGap + row2H;
            const float topPad = (vp.h >= maxGridH + 32.f)
                ? std::max(18.f, (vp.h - baseGridH) * 0.44f)
                : std::max(16.f, (vp.h - maxGridH) * 0.5f);
            const float gridTop = origin + topPad;

            // Col 1: LANGUAGE (top) + TIME DURATION (bottom)
            {
                drawCardBg(col1X, gridTop, halfW, row1BaseH);
                drawCardLabel(col1X + cardPadX, gridTop + cardPadY - 1.f, "LANGUAGE", ICO_GLOBE);
                float extra = (row1BaseH - langNatH) * 0.5f;
                flatPillPair(col1X + cardPadX, gridTop + cardPadY + lblH + extra, iw, pH,
                             "English", "Hindi", st.nbLanguage == "en",
                             [] { S().nbLanguage = "en"; saveCustomPrefs(); },
                             [] { S().nbLanguage = "hi"; saveCustomPrefs(); });
            }
            const float col1Row2Y = gridTop + row1BaseH + rowGap;
            {
                drawCardBg(col1X, col1Row2Y, halfW, row2H);
                drawCardLabel(col1X + cardPadX, col1Row2Y + cardPadY - 1.f, "TIME DURATION (MINUTES)", ICO_STOPWATCH);
                float extra = (row2H - timeNatH) * 0.5f;
                timeRowNb(col1X + cardPadX, col1Row2Y + cardPadY + lblH + extra, iw, st.nbDuration,
                          [](int v) { S().nbDuration = v; saveCustomPrefs(); }, tpH, tGap);
            }

            // Col 2: TARGET LIMIT (top, expands downward cleanly) + TYPING SETTINGS (bottom)
            const float targetH = st.targetOn ? std::max(row1BaseH, targetOnH) : row1BaseH;
            drawTargetLimitCard(col2X, gridTop, halfW, cardPadX, cardPadY, pH, inH, tRowMin, ctrlGap, targetH);

            const float col2Row2Y = gridTop + targetH + rowGap;
            {
                drawCardBg(col2X, col2Row2Y, halfW, row2H);
                drawCardLabel(col2X + cardPadX, col2Row2Y + cardPadY - 1.f, "TYPING SETTINGS", ICO_GEAR);
                float extra = (row2H - settingsNatH) * 0.5f;
                float ty = col2Row2Y + cardPadY + lblH + extra;
                ty += toggleRow(col2X + cardPadX, ty, iw, nl0, st.nbBackspace, false, tRowMin);
                toggleRow(col2X + cardPadX, ty, iw, nl1, st.nbHighlight, true, tRowMin);
            }

            contentEndY = std::max(col1Row2Y + row2H, col2Row2Y + row2H) + 16.f;
        }

        st.scroll.contentH = contentEndY - origin;
        endScroll();

        if (st.scroll.contentH > vp.h + 1.f) {
            float maxS = st.scroll.contentH - vp.h;
            float th = std::max(28.f, vp.h * vp.h / st.scroll.contentH);
            float sy = vp.y + 4.f + std::clamp(st.scroll.y / maxS, 0.f, 1.f) * (vp.h - 8.f - th);
            fillRRect(W - 5.5f, sy, 3.f, th, 1.5f, WHITE, 0.38f);
        }

        // Footer bar: subtle live summary on left, normal-sized right-aligned CTA button
        fillRect(0.f, H - footH, W, footH, rgb(0x063B20), 0.96f);
        fillRect(0.f, H - footH, W, 1.f, rgb(0x4ADE80), 0.25f);

        float ctaW = 236.f;
        if (!st.notebook && !hasText) {
            ctaW = std::clamp(textW("Paste or Type a Paragraph First", BOLD, 12.8f) + 40.f, 236.f, 290.f);
        }
        SDL_FRect ctaB{padX + contentW - ctaW, H - footH + (footH - btnH) * 0.5f, ctaW, btnH};
        drawFooterCtaButton(ctaB, hasText);

        {
            std::string summary;
            if (st.notebook) {
                summary = (st.nbLanguage == "hi" ? "Hindi" : "English");
                summary += "  \xC2\xB7  ";
                summary += (st.nbDuration == 0 ? "No limit" : (std::to_string(st.nbDuration) + " min"));
                summary += "  \xC2\xB7  ";
                if (st.targetOn) {
                    int tv = std::atoi(st.targetStr.c_str());
                    summary += "Target: " + std::to_string(std::max(0, tv)) + (st.targetWords ? " words" : " keys");
                } else {
                    summary += "No target";
                }
            } else {
                summary = (st.language == "hi" ? "Hindi" : "English");
                summary += "  \xC2\xB7  " + std::to_string(st.duration) + " min";
                summary += std::string("  \xC2\xB7  Backspace ") + (st.useBackspace ? "On" : "Off");
                if (hasText) {
                    summary += "  \xC2\xB7  " + std::to_string(words) + (words == 1 ? " word" : " words");
                }
            }
            float maxSumW = std::max(60.f, ctaB.x - padX - 24.f);
            if (textW(summary, MED, 12.f) > maxSumW) {
                const std::string dots = "...";
                while (!summary.empty() && textW(summary + dots, MED, 12.f) > maxSumW) TTS::Utils::popLastUtf8(summary);
                while (!summary.empty() && summary.back() == ' ') summary.pop_back();
                summary += dots;
            }
            float scy = H - footH + footH * 0.5f;
            fillRRect(padX, scy - 3.f, 6.f, 6.f, 3.f, st.notebook ? rgb(0xFBBF24) : rgb(0x38BDF8), 0.9f);
            drawText(summary, padX + 14.f, scy - fh(MED, 12.f) * 0.5f, MED, 12.f, rgb(0xC7F2D9), 0.92f);
        }

        if (st.toastTimer > 0.f && !st.toastMsg.empty()) {
            float ta = std::min(1.f, st.toastTimer * 2.5f);
            float tw = textW(st.toastMsg, SEMI, 12.f) + 24.f;
            float th = 28.f;
            float tx = (W - tw) * 0.5f;
            float ty = H - footH - th - 12.f;
            shadowRRect(tx, ty, tw, th, 14, 3, 6, BLACK, 0.25f * ta);
            fillRRect(tx, ty, tw, th, 14, rgb(0x0F172A), 0.94f * ta);
            strokeRRect(tx, ty, tw, th, 14, 1.f, rgb(0x38BDF8), 0.45f * ta);
            drawTextCentered(st.toastMsg, SDL_FRect{tx, ty, tw, th}, SEMI, 12.f, WHITE, ta);
        }

        return st.open;
    }

    // Header: frosted back pill + centered "Custom Typing Test"
    float navTop = 10.f;
    float navH = 0.f;
    {
        const float rowH = std::max(HEADER_ROW_H, 40.f);
        float availW = std::max(60.f, W - 116.f);
        std::string hdr = "Custom Typing Test";
        if (textW(hdr, SEMI, HEADER_TITLE_SZ) > availW) {
            const std::string dots = "...";
            while (!hdr.empty() && textW(hdr + dots, SEMI, HEADER_TITLE_SZ) > availW) TTS::Utils::popLastUtf8(hdr);
            while (!hdr.empty() && hdr.back() == ' ') hdr.pop_back();
            hdr += dots;
        }
        drawText(hdr, 58.f + (availW - textW(hdr, SEMI, HEADER_TITLE_SZ)) * 0.5f,
                 navTop + (rowH - fh(SEMI, HEADER_TITLE_SZ)) * 0.5f, SEMI, HEADER_TITLE_SZ, WHITE);

        SDL_FRect r{8.f, navTop, 46.f, rowH};
        float am = pressedRect(r) ? 0.6f : 1.f;
        fillRRect(14.f, navTop + (rowH - 28.f) * 0.5f, 28.f, 28.f, 14.f, WHITE, 0.14f * am);
        strokeRRect(14.f, navTop + (rowH - 28.f) * 0.5f, 28.f, 28.f, 14.f, 1.f, WHITE, 0.25f * am);
        float cx = 29.5f, cy = navTop + rowH * 0.5f;
        thickLine(cx + 3.f, cy - 5.5f, cx - 2.5f, cy, 2.1f, WHITE, am, 0.8f);
        thickLine(cx - 2.5f, cy, cx + 3.f, cy + 5.5f, 2.1f, WHITE, am, 0.8f);
        addHit(r, [] { close(); });
        navH = navTop + rowH + 6.f;
    }

    // Distinct dark glass segmented Mode Switcher: Own Text <-> Notebook (clearly separate from white config cards)
    const float cardMargin = 14.f;
    const float cw = std::min(W - cardMargin * 2.f, 490.f);
    const float cx = (W - cw) * 0.5f;
    {
        const float pH = 35.2f;    // 20% shorter than the previous 44dp segments
        const float ch = pH + 8.f;
        shadowRRect(cx, navH, cw, ch, 13, 2.f, 7.f, BLACK, 0.24f);
        fillRRect(cx, navH, cw, ch, 13, rgb(0x092E1A), 0.88f);
        strokeRRect(cx, navH, cw, ch, 13, 1.2f, rgb(0x4ADE80), 0.36f);

        float gap = 8.f;
        float sw = (cw - 12.f - gap) * 0.5f;
        float sx0 = cx + 6.f, sx1 = sx0 + sw + gap, sy = navH + (ch - pH) * 0.5f;
        drawModeSegment(sx0, sy, sw, pH, "Own Text", ICO_PARAGRAPH, !st.notebook,
                        rgb(0x0284C7), rgb(0x7DD3FC), 13.f, 13.5f, [] {
            State& s = S();
            if (s.notebook) { s.notebook = false; s.targetFocused = false; s.paragraphFocused = false; s.scroll.y = 0.f; s.scrollVel = 0.f; if (s.win) SDL_StopTextInput(s.win); saveCustomPrefs(); }
        });
        drawModeSegment(sx1, sy, sw, pH, "Notebook", ICO_NOTEBOOK, st.notebook,
                        rgb(0xD97706), rgb(0xFDE68A), 13.f, 13.5f, [] {
            State& s = S();
            if (!s.notebook) { s.notebook = true; s.paragraphFocused = false; s.targetFocused = false; s.scroll.y = 0.f; s.scrollVel = 0.f; if (s.win) SDL_StopTextInput(s.win); saveCustomPrefs(); }
        });
        navH += ch + 8.f;
    }

    float btnH = 28.f + fh(BOLD, 14);
    float footH = 10.f + btnH + 12.f;
    SDL_FRect vp{0.f, navH, W, std::max(80.f, H - navH - footH)};

    beginScroll(st.scroll, vp);
    if (st.scroll.y <= 0.f || st.scroll.y >= std::max(0.f, st.scroll.contentH - vp.h)) st.scrollVel = 0.f;
    float origin = vp.y - st.scroll.y;
    float y = origin + 6.f;
    float ix = cx + 12.f, iw = cw - 24.f;
    const float cardGap = 11.f;

    if (!st.notebook) {
        // 1. Your Paragraph card
        {
            const float tb = 1.5f, tpad = 10.f, lineH = 20.f;
            float wrapW = iw - 2 * (tb + tpad);
            if (!st.wrapValid || std::fabs(wrapW - st.wrapWCached) > 0.5f) {
                st.wrapLines = wrapText(st.customText, REG, 13.5f, wrapW);
                st.wrapWCached = wrapW;
                st.wrapValid = true;
            }
            float textH = st.wrapLines.size() * lineH;
            float boxH = std::clamp(textH + 2 * (tb + tpad), 96.f * 0.70f, 168.f * 0.70f);
            const std::string actText = hasText ? "Clear All" : "Paste";
            float contentH = std::max(fh(BOLD, 12.5f), 13.f);
            float abH = std::max(38.f, 14.f + contentH);
            float rowH = std::max(fh(REG, 12.5f), abH);
            float h = 10.f + lblH + boxH + 8.f + rowH + 10.f;
            drawParagraphCard(cx, y, cw, 0.f, 12.f, 10.f, hasText, words, false);
            y += h + cardGap;
        }

        // 2. Language
        {
            float h = 10.f + lblH + pillH() + 10.f;
            drawCardBg(cx, y, cw, h);
            drawCardLabel(ix, y + 9.f, "LANGUAGE", ICO_GLOBE);
            pillPair(ix, y + 10.f + lblH, iw, "English", "Hindi",
                     st.language == "en", st.language == "hi",
                     [] { S().language = "en"; saveCustomPrefs(); },
                     [] { S().language = "hi"; saveCustomPrefs(); });
            y += h + cardGap;
        }

        // 3. Time Duration
        {
            float h = 10.f + lblH + timeGridH() + 10.f;
            drawCardBg(cx, y, cw, h);
            drawCardLabel(ix, y + 9.f, "TIME DURATION (MINUTES)", ICO_STOPWATCH);
            timeGrid(ix, y + 10.f + lblH, iw, st.duration, [](int v) { S().duration = v; saveCustomPrefs(); });
            y += h + cardGap;
        }

        // 4. Backspace
        {
            float rh0 = measureToggleRowH("Use Backspace", iw);
            float h = 10.f + lblH + rh0 + 8.f;
            drawCardBg(cx, y, cw, h);
            drawCardLabel(ix, y + 9.f, "BACKSPACE", ICO_BACKSPACE);
            toggleRow(ix, y + 10.f + lblH, iw, "Use Backspace", st.useBackspace, true);
            y += h + cardGap;
        }

        // 5. Word Highlight
        {
            const char* l0 = "Highlight current word";
            const char* l1 = "Highlight wrong word (while typing)";
            const char* l2 = "Highlight correct/wrong word (typed)";
            float h = 10.f + lblH + measureToggleRowH(l0, iw) + measureToggleRowH(l1, iw) + measureToggleRowH(l2, iw) + 8.f;
            drawCardBg(cx, y, cw, h);
            drawCardLabel(ix, y + 9.f, "WORD HIGHLIGHT", ICO_SPARKLE);
            float ty = y + 10.f + lblH;
            ty += toggleRow(ix, ty, iw, l0, st.highlightRunning);
            ty += toggleRow(ix, ty, iw, l1, st.highlightWrong);
            toggleRow(ix, ty, iw, l2, st.colorHighlight, true);
            y += h + 10.f;
        }
    } else {
        // NOTEBOOK (FREE HAND) TAB
        // 1. Language
        {
            float h = 10.f + lblH + pillH() + 10.f;
            drawCardBg(cx, y, cw, h);
            drawCardLabel(ix, y + 9.f, "LANGUAGE", ICO_GLOBE);
            flatPillPair(ix, y + 10.f + lblH, iw, pillH(), "English", "Hindi", st.nbLanguage == "en",
                         [] { S().nbLanguage = "en"; saveCustomPrefs(); },
                         [] { S().nbLanguage = "hi"; saveCustomPrefs(); });
            y += h + cardGap;
        }

        // 2. Time Duration
        {
            float h = 10.f + lblH + timeGridH() + 10.f;
            drawCardBg(cx, y, cw, h);
            drawCardLabel(ix, y + 9.f, "TIME DURATION (MINUTES)", ICO_STOPWATCH);
            timeRowNb(ix, y + 10.f + lblH, iw, st.nbDuration, [](int v) { S().nbDuration = v; saveCustomPrefs(); });
            y += h + cardGap;
        }

        // 3. Target Limit
        {
            const float inH = 40.f;
            float trH = measureToggleRowH("Set a target", iw);
            float h = 10.f + lblH + trH + (st.targetOn ? 8.f + pillH() + 8.f + inH : 0.f) + 10.f;
            drawTargetLimitCard(cx, y, cw, 12.f, 10.f, pillH(), inH, 38.f, 8.f);
            y += h + cardGap;
        }

        // 4. Typing Settings
        {
            const char* l0 = "Use Backspace";
            const char* l1 = "Highlight current word";
            float h = 10.f + lblH + measureToggleRowH(l0, iw) + measureToggleRowH(l1, iw) + 8.f;
            drawCardBg(cx, y, cw, h);
            drawCardLabel(ix, y + 9.f, "TYPING SETTINGS", ICO_GEAR);
            float ty = y + 10.f + lblH;
            ty += toggleRow(ix, ty, iw, l0, st.nbBackspace);
            toggleRow(ix, ty, iw, l1, st.nbHighlight, true);
            y += h + 10.f;
        }
    }

    st.scroll.contentH = y - origin;
    endScroll();

    if (st.scroll.contentH > vp.h + 1.f) {
        float maxS = st.scroll.contentH - vp.h;
        float th = std::max(28.f, vp.h * vp.h / st.scroll.contentH);
        float sy = vp.y + 4.f + std::clamp(st.scroll.y / maxS, 0.f, 1.f) * (vp.h - 8.f - th);
        fillRRect(W - 5.5f, sy, 3.f, th, 1.5f, WHITE, 0.38f);
    }

    // Sticky Footer CTA (distinct elevated footer with rounded pill border)
    fillRect(0.f, H - footH, W, footH, rgb(0x063B20), 0.96f);
    fillRect(0.f, H - footH, W, 1.f, rgb(0x4ADE80), 0.25f);
    SDL_FRect b{cx, H - footH + 10.f, cw, btnH};
    drawFooterCtaButton(b, hasText);

    if (st.toastTimer > 0.f && !st.toastMsg.empty()) {
        float ta = std::min(1.f, st.toastTimer * 2.5f);
        float tw = textW(st.toastMsg, SEMI, 12.f) + 24.f;
        float th = 28.f;
        float tx = (W - tw) * 0.5f;
        float ty = H - footH - th - 10.f;
        shadowRRect(tx, ty, tw, th, 14, 3, 6, BLACK, 0.25f * ta);
        fillRRect(tx, ty, tw, th, 14, rgb(0x0F172A), 0.94f * ta);
        strokeRRect(tx, ty, tw, th, 14, 1.f, rgb(0x38BDF8), 0.45f * ta);
        drawTextCentered(st.toastMsg, SDL_FRect{tx, ty, tw, th}, SEMI, 12.f, WHITE, ta);
    }

    return st.open;
}

}  // namespace CustomTypingConfig
