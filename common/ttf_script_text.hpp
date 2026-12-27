#pragma once

#include "hindi_keymap.hpp"
#include "learn_fonts.hpp"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// Shared SDL3_ttf Devanagari + Latin script-run splitter, measurer, and blended renderer.
// SDL3_ttf 3.2.2's TTF_AddFallbackFont drops trailing Devanagari combining marks/matras
// at the end of strings when attached to a Latin primary font; routing Devanagari runs
// directly to a dedicated Devanagari font without TTF_AddFallbackFont avoids this bug
// while preserving baseline alignment and bare-matra rendering.
namespace TTF_ScriptText {

inline bool fileExists(const char* p) {
    if (!p || !*p) return false;
    if (FILE* f = std::fopen(p, "rb")) {
        std::fclose(f);
        return true;
    }
    return false;
}

inline const std::vector<unsigned char>& fb64Bytes(int idx) {
    static std::vector<unsigned char> cache[11];
    static bool decoded[11] = {};
    idx = std::clamp(idx, 0, 10);
    if (decoded[idx]) return cache[idx];
    decoded[idx] = true;

    static int T[256];
    static bool tblInit = false;
    if (!tblInit) {
        for (int& v : T) v = -1;
        const char* al = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) T[(unsigned char)al[i]] = i;
        tblInit = true;
    }
    const char* s = LearnTypingFonts::FB64[idx];
    std::vector<unsigned char>& out = cache[idx];
    if (!s || !*s) return out;
    out.reserve((std::strlen(s) * 3u) / 4u + 4u);
    uint32_t val = 0; int bits = -8;
    for (; *s; ++s) {
        int d = T[(unsigned char)*s];
        if (d < 0) continue;
        val = (val << 6) | (uint32_t)d;
        bits += 6;
        if (bits >= 0) {
            out.push_back((unsigned char)((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

inline TTF_Font* openMemFont(int idx, float px, TTF_HintingFlags hinting = TTF_HINTING_NORMAL) {
    const auto& bytes = fb64Bytes(idx);
    if (bytes.empty()) return nullptr;
    if (SDL_IOStream* io = SDL_IOFromConstMem(bytes.data(), bytes.size())) {
        if (TTF_Font* f = TTF_OpenFontIO(io, true, px)) {
            TTF_SetFontHinting(f, hinting);
            return f;
        }
    }
    return nullptr;
}

inline TTF_Font* openDevaFont(bool bold, float px, TTF_HintingFlags hinting = TTF_HINTING_NORMAL, const char* preferredPath = nullptr) {
    TTF_Font* fb = nullptr;
    bool fromBoldFace = bold;
    if (preferredPath && *preferredPath) {
        static std::string cachedPrefPath;
        static bool cachedPrefExists = false;
        if (cachedPrefPath != preferredPath) {
            cachedPrefPath = preferredPath;
            cachedPrefExists = fileExists(preferredPath);
        }
        if (cachedPrefExists) {
            fb = TTF_OpenFont(preferredPath, px);
            fromBoldFace = false;
        }
    }
    if (!fb) {
        fb = openMemFont(bold ? 10 : 9, px, hinting);
        fromBoldFace = bold;
    }
    if (!fb) {
        static const char* const cands[] = {
            "/system/fonts/NotoSansDevanagari-VF.ttf",
            "/system/fonts/NotoSansDevanagari-Regular.ttf",
            "/system/fonts/NotoSansDevanagariUI-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSansDevanagari-Regular.ttf",
            "/usr/share/fonts/noto/NotoSansDevanagari-Regular.ttf",
            "/usr/share/fonts/TTF/NotoSansDevanagari-Regular.ttf",
            "/usr/share/fonts/truetype/lohit-devanagari/Lohit-Devanagari.ttf",
            "/Library/Fonts/Devanagari Sangam MN.ttc",
            "/System/Library/Fonts/Kohinoor.ttc",
            "/System/Library/Fonts/Supplemental/DevanagariMT.ttc",
        };
        static const char* cachedCand = nullptr;
        static bool candProbed = false;
        if (!candProbed) {
            candProbed = true;
            for (const char* p : cands) {
                if (!fileExists(p)) continue;
                cachedCand = p;
                break;
            }
        }
        if (cachedCand) {
            fb = TTF_OpenFont(cachedCand, px);
            if (fb) fromBoldFace = false;
        }
    }
    if (fb) {
        TTF_SetFontHinting(fb, hinting);
        if (bold && !fromBoldFace) TTF_SetFontStyle(fb, TTF_STYLE_BOLD);
    }
    return fb;
}

inline bool isDevaCp(uint32_t cp) {
    return (cp >= 0x0900 && cp <= 0x097F) ||
           (cp >= 0xA8E0 && cp <= 0xA8FF) ||
           (cp >= 0x1CD0 && cp <= 0x1CFF) ||
           cp == 0x200C || cp == 0x200D || cp == 0x25CC;
}

inline bool isNeutralInDeva(uint32_t cp) {
    switch (cp) {
        case ' ': case '\t': case ',': case '.': case '!': case '?':
        case ':': case ';':  case '-': case '/': case '"': case '\'':
            return true;
        default:
            return false;
    }
}

struct ScriptRun {
    std::string txt;
    bool deva = false;
};

inline bool containsNonAscii(const char* s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if ((unsigned char)s[i] >= 0x80) return true;
    }
    return false;
}

inline void splitRuns(TTF_Font* latFont, TTF_Font* devaFont, const char* s, size_t n, std::vector<ScriptRun>& out) {
    out.clear();
    if (!s || n == 0) return;

    struct Tok {
        size_t a, b;
        bool deva;
        bool neutral;
    };
    thread_local std::vector<Tok> toks;
    thread_local std::vector<uint8_t> nextNonNeutralDeva;
    toks.clear();
    if (toks.capacity() < n) toks.reserve(n);

    size_t i = 0;
    while (i < n) {
        size_t a = i;
        unsigned char c0 = (unsigned char)s[i];
        uint32_t cp = 0;
        if (c0 < 0x80) {
            cp = c0;
            i += 1;
        } else if ((c0 & 0xE0) == 0xC0 && i + 1 < n &&
                   ((unsigned char)s[i + 1] & 0xC0) == 0x80) {
            cp = ((c0 & 0x1F) << 6) | ((unsigned char)s[i + 1] & 0x3F);
            i += 2;
        } else if ((c0 & 0xF0) == 0xE0 && i + 2 < n &&
                   ((unsigned char)s[i + 1] & 0xC0) == 0x80 &&
                   ((unsigned char)s[i + 2] & 0xC0) == 0x80) {
            cp = ((c0 & 0x0F) << 12) | (((unsigned char)s[i + 1] & 0x3F) << 6) | ((unsigned char)s[i + 2] & 0x3F);
            i += 3;
        } else if ((c0 & 0xF8) == 0xF0 && i + 3 < n &&
                   ((unsigned char)s[i + 1] & 0xC0) == 0x80 &&
                   ((unsigned char)s[i + 2] & 0xC0) == 0x80 &&
                   ((unsigned char)s[i + 3] & 0xC0) == 0x80) {
            cp = ((c0 & 0x07) << 18) | (((unsigned char)s[i + 1] & 0x3F) << 12) |
                 (((unsigned char)s[i + 2] & 0x3F) << 6) | ((unsigned char)s[i + 3] & 0x3F);
            i += 4;
        } else {
            cp = 0xFFFD;
            i += 1;
        }

        bool d = isDevaCp(cp);
        if (!d && cp >= 0x80 && latFont && devaFont && !TTF_FontHasGlyph(latFont, cp) && TTF_FontHasGlyph(devaFont, cp)) {
            d = true;
        }
        bool neut = !d && isNeutralInDeva(cp);
        toks.push_back({a, i, d, neut});
    }

    if (toks.empty()) return;

    const size_t m = toks.size();
    nextNonNeutralDeva.resize(m);
    bool upcomingDeva = true; // trailing neutrals after Devanagari stay Devanagari
    for (size_t k = m; k-- > 0;) {
        if (!toks[k].neutral) upcomingDeva = toks[k].deva;
        nextNonNeutralDeva[k] = upcomingDeva ? 1 : 0;
    }

    bool curDeva = false;
    bool haveCur = false;
    size_t runStart = 0;

    for (size_t k = 0; k < m; ++k) {
        bool wantDeva = toks[k].deva;
        if (toks[k].neutral) {
            if (haveCur && curDeva) {
                wantDeva = (k + 1 < m) ? (nextNonNeutralDeva[k + 1] != 0) : true;
            } else {
                wantDeva = false;
            }
        }
        if (!devaFont) wantDeva = false;
        if (!latFont && devaFont) wantDeva = true;

        if (!haveCur) {
            curDeva = wantDeva;
            haveCur = true;
            runStart = toks[k].a;
        } else if (wantDeva != curDeva) {
            out.push_back({std::string(s + runStart, toks[k].a - runStart), curDeva});
            runStart = toks[k].a;
            curDeva = wantDeva;
        }
    }
    if (haveCur && runStart < n) {
        out.push_back({std::string(s + runStart, n - runStart), curDeva});
    }
    if (toks.capacity() > 4096) std::vector<Tok>().swap(toks);
    if (nextNonNeutralDeva.capacity() > 4096) std::vector<uint8_t>().swap(nextNonNeutralDeva);
}

inline void withBareMarkScript(TTF_Font* f, bool isDeva, const char* s, size_t n, bool& didOverride) {
    didOverride = false;
    if (!f || !isDeva || n == 0) return;
    size_t i = 0;
    while (i < n) {
        unsigned char c0 = (unsigned char)s[i];
        uint32_t cp = 0;
        if (c0 < 0x80) {
            cp = c0;
            i += 1;
        } else if ((c0 & 0xE0) == 0xC0 && i + 1 < n && ((unsigned char)s[i + 1] & 0xC0) == 0x80) {
            cp = ((c0 & 0x1F) << 6) | ((unsigned char)s[i + 1] & 0x3F);
            i += 2;
        } else if ((c0 & 0xF0) == 0xE0 && i + 2 < n &&
                   ((unsigned char)s[i + 1] & 0xC0) == 0x80 &&
                   ((unsigned char)s[i + 2] & 0xC0) == 0x80) {
            cp = ((c0 & 0x0F) << 12) | (((unsigned char)s[i + 1] & 0x3F) << 6) | ((unsigned char)s[i + 2] & 0x3F);
            i += 3;
        } else if ((c0 & 0xF8) == 0xF0 && i + 3 < n &&
                   ((unsigned char)s[i + 1] & 0xC0) == 0x80 &&
                   ((unsigned char)s[i + 2] & 0xC0) == 0x80 &&
                   ((unsigned char)s[i + 3] & 0xC0) == 0x80) {
            cp = ((c0 & 0x07) << 18) | (((unsigned char)s[i + 1] & 0x3F) << 12) |
                 (((unsigned char)s[i + 2] & 0x3F) << 6) | ((unsigned char)s[i + 3] & 0x3F);
            i += 4;
        } else {
            i += 1;
            continue;
        }
        if (cp == 0x200C || cp == 0x200D || cp == 0xFEFF) continue;
        if (HindiKeymap::isCombiningDeva(cp)) {
            TTF_SetFontScript(f, TTF_GetGlyphScript(' '));
            didOverride = true;
        }
        return;
    }
}

inline bool measureString(TTF_Font* latFont, TTF_Font* devaFont, const char* s, size_t len, int* outW, int* outH) {
    if (outW) *outW = 0;
    if (outH) *outH = 0;
    if (!s) return false;
    size_t n = (len == 0) ? std::strlen(s) : len;
    if (n == 0) return true;
    if (!latFont && !devaFont) return false;

    if (!devaFont || (latFont && !containsNonAscii(s, n))) {
        TTF_Font* f = latFont ? latFont : devaFont;
        return TTF_GetStringSize(f, s, n, outW, outH);
    }

    thread_local std::vector<ScriptRun> runs;
    splitRuns(latFont, devaFont, s, n, runs);
    if (runs.empty()) return true;

    if (runs.size() == 1) {
        TTF_Font* f = (runs[0].deva && devaFont) ? devaFont : (latFont ? latFont : devaFont);
        bool ov = false;
        withBareMarkScript(f, runs[0].deva, runs[0].txt.c_str(), runs[0].txt.size(), ov);
        bool ok = TTF_GetStringSize(f, runs[0].txt.c_str(), runs[0].txt.size(), outW, outH);
        if (ov) TTF_SetFontScript(f, 0);
        return ok;
    }

    int totalW = 0, maxAsc = 0, maxBelow = 0;
    bool allOk = true;
    for (const auto& r : runs) {
        TTF_Font* f = (r.deva && devaFont) ? devaFont : (latFont ? latFont : devaFont);
        if (!f) continue;
        bool ov = false;
        withBareMarkScript(f, r.deva, r.txt.c_str(), r.txt.size(), ov);
        int rw = 0, rh = 0;
        if (!TTF_GetStringSize(f, r.txt.c_str(), r.txt.size(), &rw, &rh)) allOk = false;
        if (ov) TTF_SetFontScript(f, 0);
        int asc = TTF_GetFontAscent(f);
        totalW += rw;
        maxAsc = std::max(maxAsc, asc);
        maxBelow = std::max(maxBelow, rh - asc);
    }
    if (outW) *outW = totalW;
    if (outH) *outH = maxAsc + std::max(0, maxBelow);
    return allOk;
}

inline SDL_Surface* renderStringBlended(TTF_Font* latFont, TTF_Font* devaFont, const char* s, size_t len, SDL_Color col) {
    if (!s) return nullptr;
    size_t n = (len == 0) ? std::strlen(s) : len;
    if (n == 0 || (!latFont && !devaFont)) return nullptr;

    if (!devaFont || (latFont && !containsNonAscii(s, n))) {
        TTF_Font* f = latFont ? latFont : devaFont;
        return TTF_RenderText_Blended(f, s, n, col);
    }

    thread_local std::vector<ScriptRun> runs;
    splitRuns(latFont, devaFont, s, n, runs);
    if (runs.empty()) return nullptr;

    if (runs.size() == 1) {
        TTF_Font* f = (runs[0].deva && devaFont) ? devaFont : (latFont ? latFont : devaFont);
        bool ov = false;
        withBareMarkScript(f, runs[0].deva, runs[0].txt.c_str(), runs[0].txt.size(), ov);
        SDL_Surface* sf = TTF_RenderText_Blended(f, runs[0].txt.c_str(), runs[0].txt.size(), col);
        if (ov) TTF_SetFontScript(f, 0);
        return sf;
    }

    struct Piece { SDL_Surface* sf = nullptr; int asc = 0; };
    std::vector<Piece> pieces;
    pieces.reserve(runs.size());

    int64_t totalW64 = 0;
    int maxAsc = 0;
    SDL_PixelFormat fmt = SDL_PIXELFORMAT_ARGB8888;
    bool haveFmt = false;
    for (const auto& r : runs) {
        TTF_Font* f = (r.deva && devaFont) ? devaFont : (latFont ? latFont : devaFont);
        if (!f) continue;
        bool ov = false;
        withBareMarkScript(f, r.deva, r.txt.c_str(), r.txt.size(), ov);
        SDL_Surface* sf = TTF_RenderText_Blended(f, r.txt.c_str(), r.txt.size(), col);
        if (ov) TTF_SetFontScript(f, 0);
        int asc = TTF_GetFontAscent(f);
        if (sf) {
            totalW64 += sf->w;
            maxAsc = std::max(maxAsc, asc);
            if (!haveFmt) { fmt = sf->format; haveFmt = true; }
        }
        pieces.push_back({sf, asc});
    }

    int64_t totH64 = 0;
    for (const auto& p : pieces) {
        if (!p.sf) continue;
        totH64 = std::max(totH64, (int64_t)(maxAsc - p.asc) + (int64_t)p.sf->h);
    }

    if (totalW64 <= 0 || totH64 <= 0 || totalW64 > 16384 || totH64 > 16384) {
        for (auto& p : pieces) if (p.sf) SDL_DestroySurface(p.sf);
        return nullptr;
    }

    int totalW = (int)totalW64, totH = (int)totH64;
    SDL_Surface* dst = SDL_CreateSurface(totalW, totH, fmt);
    if (!dst) {
        for (auto& p : pieces) if (p.sf) SDL_DestroySurface(p.sf);
        return nullptr;
    }
    SDL_SetSurfaceBlendMode(dst, SDL_BLENDMODE_BLEND);
    SDL_FillSurfaceRect(dst, nullptr, 0);

    int x = 0;
    for (auto& p : pieces) {
        if (!p.sf) continue;
        SDL_Rect rc{x, maxAsc - p.asc, p.sf->w, p.sf->h};
        SDL_SetSurfaceBlendMode(p.sf, SDL_BLENDMODE_NONE);
        SDL_BlitSurface(p.sf, nullptr, dst, &rc);
        x += p.sf->w;
        SDL_DestroySurface(p.sf);
    }
    return dst;
}

inline void appendUtf8Capped(std::string& dst, const std::string& src, size_t maxCodepoints) {
    size_t cp = 0;
    for (unsigned char c : dst) {
        if ((c & 0xC0) != 0x80) {
            if (++cp >= maxCodepoints) return;
        }
    }
    const size_t srcLen = src.size();
    size_t runStart = 0;
    auto flushRun = [&](size_t end) {
        if (end > runStart) dst.append(src, runStart, end - runStart);
    };
    for (size_t i = 0; i < srcLen;) {
        unsigned char u = (unsigned char)src[i];
        size_t n = 1;
        if (u < 0x80) {
            n = 1;
        } else if ((u & 0xE0) == 0xC0 && i + 1 < srcLen && ((unsigned char)src[i + 1] & 0xC0) == 0x80) {
            n = 2;
        } else if ((u & 0xF0) == 0xE0 && i + 2 < srcLen &&
                   ((unsigned char)src[i + 1] & 0xC0) == 0x80 &&
                   ((unsigned char)src[i + 2] & 0xC0) == 0x80) {
            n = 3;
        } else if ((u & 0xF8) == 0xF0 && i + 3 < srcLen &&
                   ((unsigned char)src[i + 1] & 0xC0) == 0x80 &&
                   ((unsigned char)src[i + 2] & 0xC0) == 0x80 &&
                   ((unsigned char)src[i + 3] & 0xC0) == 0x80) {
            n = 4;
        }
        if (u >= 32 && u != 127) {
            if (cp >= maxCodepoints) {
                flushRun(i);
                return;
            }
            ++cp;
        } else {
            flushRun(i);
            runStart = i + n;
        }
        i += n;
    }
    flushRun(srcLen);
}

}  // namespace TTF_ScriptText
