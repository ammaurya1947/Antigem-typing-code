#include "typing_test_gfx.hpp"
#include "app_prefs.hpp"
#include "ar_typing_bank.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <list>
#include <unordered_map>

namespace TypingTestGfx {
namespace {

constexpr float PI_F = 3.1415926535897932f;

struct TexEntry {
    SDL_Texture* tex = nullptr;
    float w = 0.f;
    float h = 0.f;
    size_t bytes = 0;
    std::list<std::string>::iterator lruIt;
};

struct WidthEntry {
    int w = 0;
    std::list<std::string>::iterator lruIt;
};

struct FontStore {
    std::unordered_map<int, TTF_Font*> latinFonts;
    std::list<int> latinLru;
    std::unordered_map<int, TTF_Font*> devaFonts;
    std::list<int> devaLru;
    std::unordered_map<std::string, TexEntry> textCache;
    std::list<std::string> textLru;
    size_t textBytes = 0;
    std::unordered_map<std::string, WidthEntry> widthCache;
    std::list<std::string> widthLru;
    SDL_Renderer* boundRen = nullptr;
    static const size_t kMaxTextCache = 512;
    static const size_t kMaxTextBytes = 16u * 1024u * 1024u;
    static const size_t kMaxWidthCache = 1024;
    static const size_t kMaxFontsPerMap = 24;
};

void appendIntKey(std::string& out, int v) {
    char buf[24];
    int n = std::snprintf(buf, sizeof(buf), "%d", v);
    if (n > 0) out.append(buf, (size_t)n);
}

FontStore& store() {
    static FontStore fs;
    return fs;
}

const std::vector<unsigned char>& fontBytes(int idx) {
    return TTF_ScriptText::fb64Bytes(idx);
}

TTF_Font* openMemFont(int fbIdx, float px) {
    const auto& data = fontBytes(fbIdx);
    if (!data.empty()) {
        if (SDL_IOStream* io = SDL_IOFromConstMem(data.data(), data.size())) {
            if (TTF_Font* f = TTF_OpenFontIO(io, true, px)) {
                TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
                return f;
            }
        }
    }
    return nullptr;
}

TTF_Font* getFontRun(Wt wt, int px, bool deva) {
    FontStore& st = store();
    auto& map = deva ? st.devaFonts : st.latinFonts;
    auto& lru = deva ? st.devaLru : st.latinLru;
    int key = (int)wt * 10000 + px;
    auto it = map.find(key);
    if (it != map.end()) {
        lru.remove(key);
        lru.push_front(key);
        return it->second;
    }

    if (map.size() >= FontStore::kMaxFontsPerMap && !lru.empty()) {
        int oldKey = lru.back();
        lru.pop_back();
        auto oit = map.find(oldKey);
        if (oit != map.end()) {
            if (oit->second) TTF_CloseFont(oit->second);
            map.erase(oit);
        }
    }

    TTF_Font* f = nullptr;
    if (deva) {
        f = openMemFont((wt >= SEMI) ? 10 : 9, (float)px);
        if (!f) f = TTF_OpenFont("/system/fonts/NotoSansDevanagari-VF.ttf", (float)px);
    } else {
        f = openMemFont((int)wt, (float)px);
        if (!f) {
            const char* path = (wt >= SEMI) ? "/system/fonts/Roboto-Bold.ttf" : "/system/fonts/Roboto-Regular.ttf";
            f = TTF_OpenFont(path, (float)px);
            if (!f) f = TTF_OpenFont("/system/fonts/Roboto-Regular.ttf", (float)px);
        }
    }
    map[key] = f;
    lru.push_front(key);
    return f;
}

int fontPx(const CanvasState& cs, float dpSize) {
    return std::max(8, (int)std::lround(dpSize * cs.dpScale));
}

size_t utf8Len(unsigned char c);

uint32_t decodeCp(const char* p, size_t n) {
    unsigned char c = (unsigned char)p[0];
    if (n == 1) return c;
    if (n == 2) return ((c & 0x1F) << 6) | (p[1] & 0x3F);
    if (n == 3) return ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    return ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
}

bool isDevaCp(uint32_t cp) {
    return (cp >= 0x0900 && cp <= 0x097F) || cp == 0x200C || cp == 0x200D;
}

bool isDevaClusterCont(uint32_t cp) {
    return (cp >= 0x0900 && cp <= 0x0903) || (cp >= 0x093A && cp <= 0x094F) ||
           (cp >= 0x0951 && cp <= 0x0957) || (cp >= 0x0962 && cp <= 0x0963) ||
           cp == 0x200C || cp == 0x200D;
}

struct ScriptRun {
    std::string text;
    bool deva = false;
};

bool isDevaNeutral(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == 0x00A0 ||
           cp == ',' || cp == '.' || cp == ';' || cp == ':' ||
           cp == '!' || cp == '?' || cp == '-' || cp == '(' ||
           cp == ')' || cp == '\'' || cp == '"' || cp == '/';
}

void splitScriptRuns(const std::string& s, std::vector<ScriptRun>& runs, TTF_Font* latFont, TTF_Font* devaFont) {
    runs.clear();
    if (s.empty()) return;
    bool prevDeva = false;
    bool haveRun = false;
    for (size_t i = 0; i < s.size();) {
        size_t n = std::min(utf8Len((unsigned char)s[i]), s.size() - i);
        uint32_t cp = decodeCp(s.data() + i, n);
        bool d;
        if (isDevaCp(cp)) {
            d = true;
        } else if (isDevaNeutral(cp) && haveRun) {
            d = prevDeva && (cp == ' ' || !devaFont || TTF_FontHasGlyph(devaFont, cp));
        } else if (cp >= 0x80 && latFont && devaFont && !TTF_FontHasGlyph(latFont, cp) && TTF_FontHasGlyph(devaFont, cp)) {
            d = true;
        } else {
            d = false;
        }
        if (!haveRun || d != prevDeva) {
            runs.push_back({s.substr(i, n), d});
            prevDeva = d;
            haveRun = true;
        } else {
            runs.back().text.append(s.data() + i, n);
        }
        i += n;
    }
}

TexEntry* getRunTex(const CanvasState& cs, const std::string& s, bool deva, Wt wt, int px) {
    if (!cs.ren || s.empty()) return nullptr;
    FontStore& st = store();
    if (st.boundRen != cs.ren) {
        clearCaches();
        st.boundRen = cs.ren;
    }
    thread_local std::string key;
    key.clear();
    key.reserve(s.size() + 24);
    key.push_back(deva ? '1' : '0');
    key.push_back('|');
    appendIntKey(key, (int)wt);
    key.push_back('|');
    appendIntKey(key, px);
    key.push_back('|');
    key.append(s);
    auto it = st.textCache.find(key);
    if (it != st.textCache.end()) {
        st.textLru.splice(st.textLru.begin(), st.textLru, it->second.lruIt);
        return it->second.tex ? &it->second : nullptr;
    }

    TexEntry ent;
    if (TTF_Font* f = getFontRun(wt, px, deva)) {
        SDL_Surface* sf = TTF_RenderText_Blended(f, s.c_str(), 0, SDL_Color{255, 255, 255, 255});
        if (sf) {
            ent.tex = SDL_CreateTextureFromSurface(cs.ren, sf);
            if (ent.tex) {
                SDL_SetTextureBlendMode(ent.tex, SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(ent.tex, SDL_SCALEMODE_NEAREST);
                ent.bytes = (size_t)std::max(0, sf->w) * (size_t)std::max(0, sf->h) * 4u;
            }
            ent.w = (float)sf->w;
            ent.h = (float)sf->h;
            SDL_DestroySurface(sf);
        }
    }
    if (!ent.tex) return nullptr;
    while ((st.textCache.size() >= FontStore::kMaxTextCache ||
            (ent.bytes > 0 && st.textBytes + ent.bytes > FontStore::kMaxTextBytes)) &&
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
    ent.lruIt = st.textLru.begin();
    st.textBytes += ent.bytes;
    auto ins = st.textCache.emplace(std::move(storedKey), ent);
    return &ins.first->second;
}

struct PPoint {
    float x, y, nx, ny;
};

void buildRoundedPerimeter(float x, float y, float w, float h, float rad, std::vector<PPoint>& out) {
    out.clear();
    if (w <= 0.f || h <= 0.f) return;
    rad = std::clamp(rad, 0.f, std::min(w, h) * 0.5f);
    if (rad < 0.75f) {
        out.push_back({x, y, -0.7071f, -0.7071f});
        out.push_back({x + w, y, 0.7071f, -0.7071f});
        out.push_back({x + w, y + h, 0.7071f, 0.7071f});
        out.push_back({x, y + h, -0.7071f, 0.7071f});
        return;
    }
    int seg = std::clamp((int)std::ceil(rad * 0.65f), 5, 16);
    float cx[4] = {x + w - rad, x + w - rad, x + rad, x + rad};
    float cy[4] = {y + rad, y + h - rad, y + h - rad, y + rad};
    float a0[4] = {-PI_F * 0.5f, 0.f, PI_F * 0.5f, PI_F};
    out.reserve((size_t)(seg + 1) * 4);
    for (int k = 0; k < 4; ++k) {
        for (int i = 0; i <= seg; ++i) {
            float a = a0[k] + (PI_F * 0.5f) * ((float)i / (float)seg);
            float nx = std::cos(a), ny = std::sin(a);
            out.push_back({cx[k] + rad * nx, cy[k] + rad * ny, nx, ny});
        }
    }
}

SDL_FColor toFC(Color c, float alphaMul) {
    float a = std::clamp((c.a / 255.f) * alphaMul, 0.f, 1.f);
    return SDL_FColor{c.r / 255.f, c.g / 255.f, c.b / 255.f, a};
}

void emitFeatherStrip(SDL_Renderer* ren, const std::vector<PPoint>& pts, const float* offs, const float* alphas, int m, Color col, float baseAlpha) {
    int n = (int)pts.size();
    if (n < 3 || !ren) return;
    static std::vector<SDL_Vertex> vtx;
    static std::vector<int> idx;
    vtx.clear();
    idx.clear();
    vtx.reserve((size_t)n * m);
    idx.reserve((size_t)n * (m - 1) * 6);
    for (int i = 0; i < n; ++i) {
        for (int k = 0; k < m; ++k) {
            SDL_Vertex v{};
            v.position = {pts[i].x + pts[i].nx * offs[k], pts[i].y + pts[i].ny * offs[k]};
            v.color = toFC(col, baseAlpha * alphas[k]);
            vtx.push_back(v);
        }
    }
    for (int s = 0; s < n; ++s) {
        int i = s, j = (s + 1) % n;
        for (int k = 0; k < m - 1; ++k) {
            int a = i * m + k, b = i * m + k + 1, c = j * m + k + 1, d = j * m + k;
            idx.push_back(a); idx.push_back(b); idx.push_back(c);
            idx.push_back(a); idx.push_back(c); idx.push_back(d);
        }
    }
    SDL_RenderGeometry(ren, nullptr, vtx.data(), (int)vtx.size(), idx.data(), (int)idx.size());
}

size_t utf8Len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c >> 5) == 0x6) return 2;
    if ((c >> 4) == 0xE) return 3;
    if ((c >> 3) == 0x1E) return 4;
    return 1;
}

void popGraphemeCluster(std::string& s) {
    while (!s.empty()) {
        size_t pos = s.size() - 1;
        while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) --pos;
        uint32_t cp = decodeCp(s.data() + pos, s.size() - pos);
        s.resize(pos);
        if (!isDevaClusterCont(cp)) {
            if (s.size() >= 3) {
                size_t p2 = s.size() - 3;
                if ((unsigned char)s[p2] == 0xE0 && (unsigned char)s[p2 + 1] == 0xA5 && (unsigned char)s[p2 + 2] == 0x8D) continue;
            }
            break;
        }
    }
}

}  // namespace

RuntimeShared& shared() {
    static RuntimeShared s;
    return s;
}

void pushToast(const std::string& msg) {
    if (!msg.empty()) shared().pendingToast = msg;
}

void notifyFilterChanged() {
    shared().filterSeq++;
}

void beginFrame(SDL_Renderer* ren, int pw, int ph, float refW, float refH, CanvasState& cs) {
    cs.ren = ren;
    cs.pxW = std::max(64, pw);
    cs.pxH = std::max(64, ph);
    float effRefW = (cs.pxW < 420 && cs.pxW >= 260) ? std::min(refW, 385.f) : refW;
    float effRefH = std::min(refH, 460.f);
    cs.dpScale = std::clamp(std::min((float)cs.pxW / effRefW, (float)cs.pxH / effRefH), 0.86f, 3.6f);
    cs.W = (float)cs.pxW / cs.dpScale;
    cs.H = (float)cs.pxH / cs.dpScale;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
}

float fontHeight(const CanvasState& cs, Wt wt, float dpSize) {
    int px = fontPx(cs, dpSize);
    TTF_Font* f = getFontRun(wt, px, false);
    return f ? ((float)TTF_GetFontHeight(f) / cs.dpScale) : (dpSize * 1.2f);
}

float textWidth(const CanvasState& cs, const std::string& s, Wt wt, float dpSize) {
    if (s.empty()) return 0.f;
    FontStore& st = store();
    int px = fontPx(cs, dpSize);
    thread_local std::string ckey;
    ckey.clear();
    ckey.reserve(s.size() + 20);
    appendIntKey(ckey, (int)wt);
    ckey.push_back('|');
    appendIntKey(ckey, px);
    ckey.push_back('|');
    ckey.append(s);
    auto cit = st.widthCache.find(ckey);
    if (cit != st.widthCache.end()) {
        st.widthLru.splice(st.widthLru.begin(), st.widthLru, cit->second.lruIt);
        return (float)cit->second.w / cs.dpScale;
    }
    while (st.widthCache.size() >= FontStore::kMaxWidthCache && !st.widthLru.empty()) {
        st.widthCache.erase(st.widthLru.back());
        st.widthLru.pop_back();
    }

    TTF_Font* lf = getFontRun(wt, px, false);
    TTF_Font* df = getFontRun(wt, px, true);
    static std::vector<ScriptRun> runs;
    splitScriptRuns(s, runs, lf, df);
    int totalW = 0;
    for (const auto& r : runs) {
        if (TTF_Font* f = r.deva ? df : lf) {
            int w = 0, h = 0;
            TTF_GetStringSize(f, r.text.c_str(), 0, &w, &h);
            totalW += w;
        }
    }
    std::string storedKey = ckey;
    st.widthLru.push_front(storedKey);
    st.widthCache.emplace(std::move(storedKey), WidthEntry{totalW, st.widthLru.begin()});
    return (float)totalW / cs.dpScale;
}

float drawText(const CanvasState& cs, const std::string& s, float x, float y, Wt wt, float dpSize, Color c, float alpha) {
    if (s.empty() || !cs.ren) return 0.f;
    int px = fontPx(cs, dpSize);
    Uint8 modA = (Uint8)std::clamp(c.a * alpha, 0.f, 255.f);
    TTF_Font* lf = getFontRun(wt, px, false);
    TTF_Font* df = getFontRun(wt, px, true);
    static std::vector<ScriptRun> runs;
    splitScriptRuns(s, runs, lf, df);

    int baseAsc = lf ? TTF_GetFontAscent(lf) : (int)std::lround(px * 0.8f);
    float curX = std::round(x * cs.dpScale);
    float topY = std::round(y * cs.dpScale);
    float startX = curX;

    for (const auto& r : runs) {
        TTF_Font* rf = r.deva ? df : lf;
        int runAsc = rf ? TTF_GetFontAscent(rf) : baseAsc;
        TexEntry* t = getRunTex(cs, r.text, r.deva, wt, px);
        if (!t) continue;
        if (modA > 0) {
            SDL_SetTextureColorMod(t->tex, c.r, c.g, c.b);
            SDL_SetTextureAlphaMod(t->tex, modA);
            SDL_FRect dst{std::round(curX), std::round(topY + (float)(baseAsc - runAsc)), t->w, t->h};
            SDL_RenderTexture(cs.ren, t->tex, nullptr, &dst);
        }
        curX += t->w;
    }
    return (curX - startX) / cs.dpScale;
}

void drawTextCentered(const CanvasState& cs, const std::string& s, SDL_FRect r, Wt wt, float dpSize, Color c, float alpha) {
    float tw = textWidth(cs, s, wt, dpSize);
    float th = fontHeight(cs, wt, dpSize);
    drawText(cs, s, r.x + (r.w - tw) * 0.5f, r.y + (r.h - th) * 0.5f, wt, dpSize, c, alpha);
}

std::vector<std::string> wrapText(const CanvasState& cs, const std::string& text, Wt wt, float dpSize, float maxW) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (true) {
        size_t nl = text.find('\n', pos);
        std::string para = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        std::vector<std::string> words;
        std::string cur;
        for (char ch : para) {
            if (ch == ' ' || ch == '\t' || ch == '\r') {
                if (!cur.empty()) { words.push_back(std::move(cur)); cur.clear(); }
            } else {
                cur.push_back(ch);
            }
        }
        if (!cur.empty()) words.push_back(std::move(cur));
        if (words.empty()) {
            out.push_back("");
        } else {
            std::string line;
            for (const std::string& word : words) {
                std::string cand = line.empty() ? word : (line + " " + word);
                if (textWidth(cs, cand, wt, dpSize) <= maxW) { line = std::move(cand); continue; }
                if (!line.empty()) { out.push_back(std::move(line)); line.clear(); }
                if (textWidth(cs, word, wt, dpSize) <= maxW) { line = word; continue; }
                std::string chunk;
                for (size_t k = 0; k < word.size();) {
                    size_t n = std::min(utf8Len((unsigned char)word[k]), word.size() - k);
                    std::string piece = word.substr(k, n);
                    if (!chunk.empty() && textWidth(cs, chunk + piece, wt, dpSize) > maxW) {
                        out.push_back(std::move(chunk));
                        chunk.clear();
                    }
                    chunk += piece;
                    k += n;
                }
                line = std::move(chunk);
            }
            out.push_back(std::move(line));
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return out;
}

std::string ellipsize(const CanvasState& cs, std::string s, Wt wt, float dpSize, float maxW, bool forceDots) {
    const std::string dots = "...";
    if (!forceDots && textWidth(cs, s, wt, dpSize) <= maxW) return s;
    while (!s.empty() && textWidth(cs, s + dots, wt, dpSize) > maxW) popGraphemeCluster(s);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s + dots;
}

void drawGradient(const CanvasState& cs, Color top, Color bot) {
    if (!cs.ren) return;
    float Wp = (float)cs.pxW, Hp = (float)cs.pxH;
    SDL_FColor c0 = toFC(top, 1.f), c1 = toFC(bot, 1.f);
    SDL_Vertex v[4] = {
        {{0.f, 0.f}, c0, {0, 0}},
        {{Wp, 0.f}, c0, {0, 0}},
        {{Wp, Hp}, c1, {0, 0}},
        {{0.f, Hp}, c1, {0, 0}},
    };
    int ids[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(cs.ren, nullptr, v, 4, ids, 6);
}

void drawGlow(const CanvasState& cs, float cx, float cy, float radDp, Color c, float alpha) {
    if (!cs.ren || radDp <= 1.f || alpha <= 0.001f) return;
    float px = cx * cs.dpScale, py = cy * cs.dpScale, r = radDp * cs.dpScale;
    const int segs = 28;
    SDL_Vertex v[29];
    int ids[28 * 3];
    v[0].position = {px, py};
    v[0].color = toFC(c, alpha);
    for (int i = 0; i < segs; ++i) {
        float a = (float)i / (float)segs * 2.f * PI_F;
        v[i + 1].position = {px + r * std::cos(a), py + r * std::sin(a)};
        v[i + 1].color = toFC(c, 0.f);
        int k = i * 3;
        ids[k] = 0; ids[k + 1] = i + 1; ids[k + 2] = (i + 1) % segs + 1;
    }
    SDL_RenderGeometry(cs.ren, nullptr, v, segs + 1, ids, segs * 3);
}

void fillRR(const CanvasState& cs, float x, float y, float w, float h, float rad, Color c, float alpha) {
    if (!cs.ren || w <= 0.f || h <= 0.f || alpha <= 0.001f) return;
    float px = x * cs.dpScale, py = y * cs.dpScale, pw = w * cs.dpScale, ph = h * cs.dpScale;
    float prad = rad * cs.dpScale;
    static std::vector<PPoint> pts;
    buildRoundedPerimeter(px, py, pw, ph, prad, pts);
    int n = (int)pts.size();
    if (n < 3) return;

    static std::vector<SDL_Vertex> vtx;
    static std::vector<int> idx;
    vtx.clear(); idx.clear();
    vtx.reserve((size_t)n + 1);
    idx.reserve((size_t)n * 3);
    SDL_FColor fc = toFC(c, alpha);
    vtx.push_back({{px + pw * 0.5f, py + ph * 0.5f}, fc, {0, 0}});
    for (int i = 0; i < n; ++i) {
        vtx.push_back({{pts[i].x - pts[i].nx * 0.45f, pts[i].y - pts[i].ny * 0.45f}, fc, {0, 0}});
        idx.push_back(0);
        idx.push_back(i + 1);
        idx.push_back((i + 1) % n + 1);
    }
    SDL_RenderGeometry(cs.ren, nullptr, vtx.data(), (int)vtx.size(), idx.data(), (int)idx.size());

    const float offs[2] = {-0.45f, 0.55f};
    const float als[2] = {1.f, 0.f};
    emitFeatherStrip(cs.ren, pts, offs, als, 2, c, alpha);
}

void strokeRR(const CanvasState& cs, float x, float y, float w, float h, float rad, float bw, Color c, float alpha) {
    if (!cs.ren || w <= 0.f || h <= 0.f || bw <= 0.f || alpha <= 0.001f) return;
    float tp = std::max(1.f, bw * cs.dpScale);
    float px = x * cs.dpScale + tp * 0.5f;
    float py = y * cs.dpScale + tp * 0.5f;
    float pw = w * cs.dpScale - tp;
    float ph = h * cs.dpScale - tp;
    float prad = std::max(0.5f, rad * cs.dpScale - tp * 0.5f);
    if (pw <= 0.f || ph <= 0.f) return;

    static std::vector<PPoint> pts;
    buildRoundedPerimeter(px, py, pw, ph, prad, pts);
    float ht = tp * 0.5f;
    float inn = std::max(0.f, ht - 0.5f);
    float offs[4] = {-ht - 0.5f, -inn, inn, ht + 0.5f};
    const float als[4] = {0.f, 1.f, 1.f, 0.f};
    emitFeatherStrip(cs.ren, pts, offs, als, 4, c, alpha);
}

void shadowRR(const CanvasState& cs, float x, float y, float w, float h, float rad, float offY, float spread, Color c, float alpha) {
    if (!cs.ren || w <= 0.f || h <= 0.f || alpha <= 0.001f || spread <= 0.f) return;
    float px = x * cs.dpScale, py = (y + offY) * cs.dpScale, pw = w * cs.dpScale, ph = h * cs.dpScale;
    float prad = rad * cs.dpScale;
    float sp = spread * cs.dpScale;
    static std::vector<PPoint> pts;
    buildRoundedPerimeter(px, py, pw, ph, prad, pts);
    // Feathered drop shadow matching exact card contour cleanly with zero square bleed
    const float offs[5] = {-1.f, 0.18f * sp, 0.45f * sp, 0.72f * sp, sp};
    const float als[5] = {1.f, 0.62f, 0.28f, 0.09f, 0.f};
    emitFeatherStrip(cs.ren, pts, offs, als, 5, c, alpha);
}

void drawCard(const CanvasState& cs, float x, float y, float w, float h, float rad, Color fill, Color border, float bw, Color shadowCol, float shadowAlpha, float spread) {
    shadowRR(cs, x, y, w, h, rad, 3.f, spread, shadowCol, shadowAlpha);
    fillRR(cs, x, y, w, h, rad, fill, 1.f);
    if (bw > 0.f && border.a > 0) strokeRR(cs, x, y, w, h, rad, bw, border, 1.f);
}

void fillCircle(const CanvasState& cs, float cx, float cy, float rad, Color c, float alpha) {
    fillRR(cs, cx - rad, cy - rad, rad * 2.f, rad * 2.f, rad, c, alpha);
}

void strokeCircle(const CanvasState& cs, float cx, float cy, float rad, float bw, Color c, float alpha) {
    strokeRR(cs, cx - rad, cy - rad, rad * 2.f, rad * 2.f, rad, bw, c, alpha);
}

void drawArrowRight(const CanvasState& cs, float x, float cy, float sizeDp, float bw, Color c, float alpha) {
    if (!cs.ren || alpha <= 0.001f) return;
    float sc = cs.dpScale;
    float x0 = (x - sizeDp * 0.55f) * sc;
    float x1 = (x + sizeDp * 0.45f) * sc;
    float yc = cy * sc;
    float hw = sizeDp * 0.36f * sc;
    float ht = std::max(0.8f, bw * 0.5f * sc);
    SDL_FColor fc = toFC(c, alpha);
    auto seg = [&](float ax, float ay, float bx, float by) {
        float dx = bx - ax, dy = by - ay;
        float len = std::hypot(dx, dy);
        if (len < 0.5f) return;
        float nx = -dy / len * ht, ny = dx / len * ht;
        SDL_Vertex v[4] = {
            {{ax + nx, ay + ny}, fc, {0, 0}},
            {{ax - nx, ay - ny}, fc, {0, 0}},
            {{bx - nx, by - ny}, fc, {0, 0}},
            {{bx + nx, by + ny}, fc, {0, 0}},
        };
        int ids[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(cs.ren, nullptr, v, 4, ids, 6);
    };
    seg(x0, yc, x1, yc);
    seg(x1 - hw, yc - hw, x1, yc);
    seg(x1 - hw, yc + hw, x1, yc);
}

namespace {
void drawSegPx(SDL_Renderer* ren, float ax, float ay, float bx, float by, float bwPx, Color c, float alpha) {
    float dx = bx - ax, dy = by - ay;
    float len = std::hypot(dx, dy);
    if (len < 0.4f || !ren) return;
    float ht = std::max(0.6f, bwPx * 0.5f);
    float nx = -dy / len * ht, ny = dx / len * ht;
    SDL_FColor fc = toFC(c, alpha);
    SDL_Vertex v[4] = {
        {{ax + nx, ay + ny}, fc, {0, 0}},
        {{ax - nx, ay - ny}, fc, {0, 0}},
        {{bx - nx, by - ny}, fc, {0, 0}},
        {{bx + nx, by + ny}, fc, {0, 0}},
    };
    int ids[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(ren, nullptr, v, 4, ids, 6);
}

void drawTriPx(SDL_Renderer* ren, float x0, float y0, float x1, float y1, float x2, float y2, Color c, float alpha) {
    if (!ren) return;
    SDL_FColor fc = toFC(c, alpha);
    SDL_Vertex v[3] = {{{x0, y0}, fc, {0, 0}}, {{x1, y1}, fc, {0, 0}}, {{x2, y2}, fc, {0, 0}}};
    int ids[3] = {0, 1, 2};
    SDL_RenderGeometry(ren, nullptr, v, 3, ids, 3);
}
}  // namespace

void drawChevronLeft(const CanvasState& cs, float cx, float cy, float sizeDp, float bw, Color c, float alpha) {
    if (!cs.ren || alpha <= 0.001f) return;
    float sc = cs.dpScale;
    float x = cx * sc, y = cy * sc;
    float dx = sizeDp * 0.34f * sc, dy = sizeDp * 0.55f * sc;
    float bwp = bw * sc;
    drawSegPx(cs.ren, x + dx, y - dy, x - dx, y, bwp, c, alpha);
    drawSegPx(cs.ren, x - dx, y, x + dx, y + dy, bwp, c, alpha);
}

void drawLabelIcon(const CanvasState& cs, int kind, float cx, float cy, float radDp) {
    if (!cs.ren) return;
    float sc = cs.dpScale;
    float x = cx * sc, y = cy * sc, r = radDp * sc;
    if (kind == 0) {
        // Globe (LANGUAGE)
        Color cFill = rgb(0x38BDF8), cLine = rgb(0x0284C7);
        fillCircle(cs, cx, cy, radDp, cFill, 0.25f);
        strokeCircle(cs, cx, cy, radDp, 1.25f, cLine, 1.f);
        drawSegPx(cs.ren, x - r * 0.9f, y, x + r * 0.9f, y, 1.1f * sc, cLine, 1.f);
        drawSegPx(cs.ren, x, y - r * 0.95f, x, y + r * 0.95f, 1.1f * sc, cLine, 1.f);
        strokeRR(cs, cx - radDp * 0.48f, cy - radDp * 0.95f, radDp * 0.96f, radDp * 1.9f, radDp * 0.48f, 1.f, cLine, 1.f);
    } else if (kind == 1) {
        // Lightning bolt (DIFFICULTY)
        Color bolt = rgb(0xF59E0B);
        drawTriPx(cs.ren, x + r * 0.15f, y - r, x - r * 0.68f, y + r * 0.10f, x + r * 0.10f, y + r * 0.10f, bolt, 1.f);
        drawTriPx(cs.ren, x - r * 0.10f, y - r * 0.08f, x + r * 0.68f, y - r * 0.08f, x - r * 0.15f, y + r, bolt, 1.f);
    } else if (kind == 2) {
        // Stopwatch (TIME DURATION)
        Color watch = rgb(0x475569);
        drawSegPx(cs.ren, x - r * 0.35f, y - r * 1.1f, x + r * 0.35f, y - r * 1.1f, 1.5f * sc, watch, 1.f);
        strokeCircle(cs, cx, cy + radDp * 0.08f, radDp * 0.85f, 1.3f, watch, 1.f);
        drawSegPx(cs.ren, x, y + r * 0.08f, x, y - r * 0.42f, 1.3f * sc, watch, 1.f);
        drawSegPx(cs.ren, x, y + r * 0.08f, x + r * 0.36f, y + r * 0.28f, 1.2f * sc, watch, 1.f);
    } else if (kind == 3) {
        // Backspace tag icon (BACKSPACE)
        Color bk = rgb(0x334155);
        float lx = x - r * 0.95f, mx = x - r * 0.32f, rx = x + r * 0.95f, ty = y - r * 0.65f, by = y + r * 0.65f;
        drawSegPx(cs.ren, lx, y, mx, ty, 1.3f * sc, bk, 1.f);
        drawSegPx(cs.ren, mx, ty, rx, ty, 1.3f * sc, bk, 1.f);
        drawSegPx(cs.ren, rx, ty, rx, by, 1.3f * sc, bk, 1.f);
        drawSegPx(cs.ren, rx, by, mx, by, 1.3f * sc, bk, 1.f);
        drawSegPx(cs.ren, mx, by, lx, y, 1.3f * sc, bk, 1.f);
        float cx0 = (mx + rx) * 0.5f, d = r * 0.26f;
        drawSegPx(cs.ren, cx0 - d, y - d, cx0 + d, y + d, 1.3f * sc, bk, 1.f);
        drawSegPx(cs.ren, cx0 - d, y + d, cx0 + d, y - d, 1.3f * sc, bk, 1.f);
    } else {
        // Sparkle (WORD HIGHLIGHT)
        Color sp = rgb(0xFBBF24);
        drawTriPx(cs.ren, x, y - r, x - r * 0.24f, y, x + r * 0.24f, y, sp, 1.f);
        drawTriPx(cs.ren, x, y + r, x - r * 0.24f, y, x + r * 0.24f, y, sp, 1.f);
        drawTriPx(cs.ren, x - r, y, x, y - r * 0.24f, x, y + r * 0.24f, sp, 1.f);
        drawTriPx(cs.ren, x + r, y, x, y - r * 0.24f, x, y + r * 0.24f, sp, 1.f);
        float sx = x + r * 0.72f, sy = y - r * 0.68f, sr = r * 0.38f;
        drawTriPx(cs.ren, sx, sy - sr, sx - sr * 0.35f, sy, sx + sr * 0.35f, sy, sp, 1.f);
        drawTriPx(cs.ren, sx, sy + sr, sx - sr * 0.35f, sy, sx + sr * 0.35f, sy, sp, 1.f);
    }
}

void drawFooterPanel(const CanvasState& cs, float y, float h, Color bg, Color topBorder) {
    if (!cs.ren || h <= 0.f) return;
    // Soft vertical feather from top of footer down cleanly inside rounded HUD host clip
    float Wp = (float)cs.pxW;
    float py0 = y * cs.dpScale, py1 = (y + h) * cs.dpScale;
    SDL_FColor ct = toFC(bg, 0.90f), cb = toFC(bg, 0.98f);
    SDL_Vertex v[4] = {
        {{0.f, py0}, ct, {0, 0}},
        {{Wp, py0}, ct, {0, 0}},
        {{Wp, py1}, cb, {0, 0}},
        {{0.f, py1}, cb, {0, 0}},
    };
    int ids[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(cs.ren, nullptr, v, 4, ids, 6);
    if (topBorder.a > 0) {
        SDL_SetRenderDrawColor(cs.ren, topBorder.r, topBorder.g, topBorder.b, topBorder.a);
        SDL_FRect hr{0.f, py0, Wp, std::max(1.f, cs.dpScale)};
        SDL_RenderFillRect(cs.ren, &hr);
    }
}

void setClipDp(const CanvasState& cs, const SDL_FRect* vp) {
    if (!cs.ren) return;
    if (!vp) {
        SDL_SetRenderClipRect(cs.ren, nullptr);
        return;
    }
    SDL_Rect rc{
        (int)std::floor(vp->x * cs.dpScale),
        (int)std::floor(vp->y * cs.dpScale),
        std::max(0, (int)std::ceil(vp->w * cs.dpScale)),
        std::max(0, (int)std::ceil(vp->h * cs.dpScale))
    };
    SDL_SetRenderClipRect(cs.ren, &rc);
}

bool pointIn(const SDL_FRect& r, float x, float y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

SDL_FRect intersectRect(const SDL_FRect& a, const SDL_FRect& b) {
    float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
    float x1 = std::min(a.x + a.w, b.x + b.w), y1 = std::min(a.y + a.h, b.y + b.h);
    return SDL_FRect{x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
}

void trimTextCache() {
    FontStore& st = store();
    for (auto& kv : st.textCache) {
        if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    }
    st.textCache.clear();
    st.textLru.clear();
    st.textBytes = 0;
}

void clearCaches() {
    FontStore& st = store();
    // Textures are renderer-bound: destroy all when renderer changes.
    for (auto& kv : st.textCache) {
        if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    }
    st.textCache.clear();
    st.textLru.clear();
    st.textBytes = 0;
    st.widthCache.clear();
    st.widthLru.clear();
    st.boundRen = nullptr;
    // Fonts are NOT renderer-bound: keep them to avoid expensive reload stutter.
}

}  // namespace TypingTestGfx

namespace TypingTestSetup {

void open(SDL_Window* /*win*/, SDL_Renderer* /*ren*/, int /*midW*/, int /*midH*/, int /*rightW*/, int /*rightH*/,
          const std::string& playerName, const std::string& source) {
    auto& st = TypingTestGfx::shared();
    st.cfg.source = source.empty() ? "typing-test" : source;
    if (!playerName.empty()) st.cfg.playerName = playerName;
    if (st.cfg.source != "exam") {
        const auto& pr = AppPrefs::get();
        st.cfg.language = (pr.ttLanguage == "hi") ? "hi" : "en";
        st.cfg.difficulty = (pr.ttDifficulty == "advanced") ? "advanced" : "standard";
        st.cfg.duration = std::clamp(pr.ttDuration, 1, 180);
        st.cfg.useBackspace = pr.ttUseBackspace;
        st.cfg.highlightRunning = pr.ttHighlightRunning;
        st.cfg.highlightWrong = pr.ttHighlightWrong;
        st.cfg.colorCorrect = pr.ttColorWords;
        st.cfg.colorWrong = pr.ttColorWords;
        st.cfg.testMode = (pr.ttTestMode == "raw") ? "raw" : "custom";
        st.cfg.selectedParagraphId.clear();
        st.cfg.selectedParagraphTopic.clear();
    } else {
        if (st.cfg.difficulty == "advance") st.cfg.difficulty = "advanced";
        else if (st.cfg.difficulty == "ar" || (st.cfg.difficulty != "standard" && st.cfg.difficulty != "advanced")) {
            st.cfg.difficulty = "standard";
        }
    }
    st.configOpen = true;
    st.examOpen = false;
    st.paragraphOpen = !st.singleColumnMode;
    st.filterSeq++;
}

void openParagraphForExam(const std::string& playerName, const std::string& lang, const std::string& diff) {
    auto& st = TypingTestGfx::shared();
    st.cfg.source = "exam";
    if (!playerName.empty()) st.cfg.playerName = playerName;
    if (lang == "en" || lang == "hi") st.cfg.language = lang;
    if (diff == "advance") st.cfg.difficulty = "advanced";
    else if (diff == "standard" || diff == "advanced" || diff == "ar") st.cfg.difficulty = diff;
    else if (st.cfg.difficulty == "advance") st.cfg.difficulty = "advanced";
    if (st.cfg.difficulty == "ar") ArTypingBank::refreshIfNeeded();
    st.cfg.selectedParagraphId.clear();
    st.cfg.selectedParagraphTopic.clear();
    st.configOpen = false;
    st.examOpen = true;
    st.paragraphOpen = !st.singleColumnMode;
    st.paragraphPulseT = 0.6f;
    st.filterSeq++;
}

void setExamSync(const std::string& examName, const std::string& subExamName,
                 const std::string& lang, const std::string& diff,
                 int durationMin, bool useBackspace, bool hlRunning,
                 bool hlWrong, bool clCorrect, bool clWrong,
                 int keystrokeTarget, const std::string& speedNote, const std::string& backspaceNote) {
    auto& st = TypingTestGfx::shared();
    std::string normDiff = (diff == "ar") ? "ar" : ((diff == "advance" || diff == "advanced") ? "advanced" : "standard");
    std::string normLang = (lang == "hi") ? "hi" : "en";
    if (normDiff == "ar") ArTypingBank::refreshIfNeeded();
    bool filterChanged = (st.cfg.language != normLang || st.cfg.difficulty != normDiff);
    st.cfg.examName = examName;
    st.cfg.subExamName = subExamName;
    st.cfg.language = normLang;
    st.cfg.difficulty = normDiff;
    st.cfg.duration = durationMin;
    st.cfg.useBackspace = useBackspace;
    st.cfg.highlightRunning = hlRunning;
    st.cfg.highlightWrong = hlWrong;
    st.cfg.colorCorrect = clCorrect;
    st.cfg.colorWrong = clWrong;
    st.cfg.keystrokeTarget = keystrokeTarget;
    st.cfg.speedNote = speedNote;
    st.cfg.backspaceNote = backspaceNote;
    if (filterChanged) {
        st.cfg.selectedParagraphId.clear();
        st.cfg.selectedParagraphTopic.clear();
        st.paragraphPulseT = 0.7f;
        st.filterSeq++;
    }
}

void close() {
    auto& st = TypingTestGfx::shared();
    st.configOpen = false;
    st.examOpen = false;
    st.paragraphOpen = false;
    TypingTestGfx::trimTextCache();
}

void setUserName(const std::string& name) {
    if (!name.empty()) TypingTestGfx::shared().cfg.playerName = name;
}

void setStartHandler(StartHandler h) {
    TypingTestGfx::shared().startHandler = std::move(h);
}

void requestStart(const std::string& paragraphText) {
    auto& st = TypingTestGfx::shared();
    if (st.startHandler) st.startHandler(paragraphText);
}

bool isOpen() {
    auto& st = TypingTestGfx::shared();
    return st.configOpen || st.examOpen;
}

bool isConfigOpen() {
    return TypingTestGfx::shared().configOpen;
}

bool isParagraphOpen() {
    auto& st = TypingTestGfx::shared();
    return (st.configOpen || st.examOpen) && st.paragraphOpen;
}

void openParagraphPanel() {
    auto& st = TypingTestGfx::shared();
    if (st.configOpen || st.examOpen) {
        st.paragraphOpen = true;
        st.paragraphPulseT = 1.f;
    }
}

void closeParagraphPanel() {
    TypingTestGfx::shared().paragraphOpen = false;
}

void setSingleColumnMode(bool enabled) {
    TypingTestGfx::shared().singleColumnMode = enabled;
}

bool isSingleColumnMode() {
    return TypingTestGfx::shared().singleColumnMode;
}

bool consumeNotification(std::string& outToast) {
    auto& st = TypingTestGfx::shared();
    if (st.pendingToast.empty()) return false;
    outToast = std::move(st.pendingToast);
    st.pendingToast.clear();
    return true;
}

void onEventConfig(const SDL_Event& e, float lx, float ly, bool inside, int mw, int mh) {
    if (!isConfigOpen()) return;
    TypingTestGfx::onConfigEvent(e, lx, ly, inside, mw, mh);
}

void onEventParagraph(const SDL_Event& e, float lx, float ly, bool inside, int rw, int rh) {
    if (!isParagraphOpen()) return;
    TypingTestGfx::onParagraphEvent(e, lx, ly, inside, rw, rh);
}

bool stepAndDrawConfig(SDL_Renderer* ren, float dt, int mw, int mh) {
    if (!isConfigOpen()) return false;
    return TypingTestGfx::drawConfigPanel(ren, dt, mw, mh);
}

bool stepAndDrawParagraph(SDL_Renderer* ren, float dt, int rw, int rh) {
    if (!isParagraphOpen()) return false;
    return TypingTestGfx::drawParagraphPanel(ren, dt, rw, rh);
}

void resetAssets() {
    TypingTestGfx::clearCaches();
    TypingTestGfx::resetConfigUi();
    TypingTestGfx::resetParagraphUi();
}

void setSelection(const std::string& lang, const std::string& diff) {
    auto& st = TypingTestGfx::shared();
    if (lang == "en" || lang == "hi") st.cfg.language = lang;
    if (diff == "standard" || diff == "advanced") st.cfg.difficulty = diff;
    st.cfg.selectedParagraphId.clear();
    st.cfg.selectedParagraphTopic.clear();
    st.filterSeq++;
}

void setTestMode(const std::string& mode) {
    auto& st = TypingTestGfx::shared();
    if (mode == "custom" || mode == "raw") {
        st.cfg.testMode = mode;
        AppPrefs::update([&](AppPrefs::State& s) { s.ttTestMode = mode; });
    }
}

const ConfigState& state() {
    return TypingTestGfx::shared().cfg;
}

}  // namespace TypingTestSetup
