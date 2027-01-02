#include "online_test_hub.hpp"
#include "create_room.hpp"
#include "exam_typing.hpp"
#include "ar_typing_bank.hpp"
#include "firebase_client.hpp"
#include "learn_fonts.hpp"
#include "ttf_script_text.hpp"
#include "online_test_common.hpp"
#include "paragraph_bank.hpp"
#include "profile_page.hpp"
#include "review_page.hpp"
#include "tts_utils.hpp"

#include <SDL3_ttf/SDL_ttf.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <unordered_map>

namespace OnlineTestHub {
namespace {

enum class HubTab { LiveTest = 0, CreateRoom = 1, CreateLiveTest = 2 };

struct Color { Uint8 r, g, b, a; };
constexpr Color rgb(Uint32 hex, Uint8 a = 255) {
    return Color{(Uint8)((hex >> 16) & 0xFF), (Uint8)((hex >> 8) & 0xFF), (Uint8)(hex & 0xFF), a};
}
constexpr Color PUREW  = rgb(0xFFFFFF);
constexpr Color WHITE  = rgb(0xECF4FF);
constexpr Color BLACK  = rgb(0x000000);
constexpr Color BG0    = rgb(0x050811);
constexpr Color BG1    = rgb(0x0C1428);
constexpr Color CYAN   = rgb(0x22D3EE);
constexpr Color ROOMACC = rgb(0x3B82F6);
constexpr Color VIOLET = rgb(0x9D7CF7);
constexpr Color GOLD   = rgb(0xFBBF24);
constexpr Color GREEN  = rgb(0x34D399);
constexpr Color RED    = rgb(0xFB5162);
constexpr Color GREY   = rgb(0xC2D0E6);
constexpr float HDR_H  = 78.f;

enum Wt { REG = 0, MED = 1, SEMI = 2, BOLD = 3 };
struct Hit { SDL_FRect r; std::function<void()> fn; };
struct TextTex { SDL_Texture* tex = nullptr; float w = 0.f, h = 0.f; uint64_t used = 0; };

struct PanelGfx {
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    int pxW = 1280, pxH = 720;
    float sc = 1.f, W = 1280.f, H = 720.f;
    uint64_t frame = 0;
    float tAnim = 0.f;
    float mx = -1e5f, my = -1e5f, downX = -1e5f, downY = -1e5f;
    bool down = false, dragging = false, seenFinger = false;
    bool hasActiveFinger = false;
    SDL_FingerID activeFinger = 0;
    bool hasClip = false;
    SDL_FRect hitClip{0, 0, 0, 0};
    float scrollY = 0.f, contentH = 0.f;
    std::vector<Hit> hits;
    std::unordered_map<int, TTF_Font*> fonts;
    std::unordered_map<int, TTF_Font*> devaFonts;
    std::unordered_map<uint64_t, TextTex> textCache;
    float dt = 0.016f;                         // frame delta for UI animations
    float amul = 1.f;                          // global alpha multiplier (entrance fades)
    std::unordered_map<std::string, std::pair<float, uint64_t>> anim;
    std::unordered_map<uint64_t, float> wCache;   // measured text widths
};

static size_t utf8SeqLen(const std::string& s, size_t i) {
    if (i >= s.size()) return 0;
    unsigned char u = (unsigned char)s[i];
    size_t n = 1;
    if (u < 0x80) n = 1;
    else if (u >= 0xC2 && u <= 0xDF) n = 2;
    else if (u >= 0xE0 && u <= 0xEF) n = 3;
    else if (u >= 0xF0 && u <= 0xF7) n = 4;
    else return 1;
    if (i + n > s.size()) return 1;
    for (size_t k = 1; k < n; ++k) {
        unsigned char c = (unsigned char)s[i + k];
        if (c < 0x80 || c > 0xBF) return 1;
    }
    return n;
}

static std::string firstUtf8Initial(const std::string& s) {
    if (s.empty()) return "?";
    size_t n = utf8SeqLen(s, 0);
    if (n == 1 && (unsigned char)s[0] < 0x80) {
        return std::string(1, (char)std::toupper((unsigned char)s[0]));
    }
    return s.substr(0, n);
}

static uint64_t hashStr(const std::string& s, uint64_t seed) {
    uint64_t h = 1469598103934665603ULL ^ (seed * 0x9E3779B97F4A7C15ULL);
    for (unsigned char ch : s) { h ^= ch; h *= 1099511628211ULL; }
    return h;
}

struct HubState {
    bool hubOpen = false;
    bool inRoomOverlay = false;
    bool viewingRemoteReview = false;
    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    int fw = 1280, fh = 720;

    HubTab activeTab = HubTab::LiveTest;
    std::string playerName = "Maestro";

    std::vector<OnlineTest::RoomInfo> liveRooms;
    std::vector<size_t> shownRoomIdx;  // reusable scratch index list (avoids per-frame RoomInfo copies)
    bool lobbyLoading = false;
    bool lobbyHasError = false;
    bool lobbyIsNetError = false;
    std::string lobbyErrorMsg;
    bool joinLoading = false;
    bool skipNextLeaveRefresh = false;
    float lobbyRefreshT = 0.f;
    std::string toast;
    float toastT = 0.f;
    bool toastIsError = false;

    // Join-by-name modal for published Live Tests (creator does not participate)
    bool nameModalOpen = false;
    float nameModalT = 0.f;
    std::string inName;
    OnlineTest::RoomInfo pendingNameRoom;

    int phoneModeOverride = -1;   // -1 = auto, 0 = tablet/desktop, 1 = phone

    // Stage slide transition between Hub tabs (Active Tests <-> Create Live Test <-> Create Room)
    SDL_Texture* stagePrevTex = nullptr;
    SDL_Texture* stageCurTex = nullptr;
    int stageTexW = 0, stageTexH = 0;
    float stageTransT = 1.f;
    int stageTransDir = 1;       // +1 forward (old left, new right), -1 back

    SDL_Texture* logoTex = nullptr;
    bool logoLoadAttempted = false;
    float logoAspect = 124.f / 128.f;

    PanelGfx mainGfx;
};

static HubState& S() { static HubState s; return s; }
static void toastMsg(const std::string& m) { S().toast = m; S().toastT = 2.6f; S().toastIsError = false; }
static void toastErr(const std::string& m) { S().toast = m; S().toastT = 3.8f; S().toastIsError = true; }
static void submitNameModal();

// ---- Embedded Font & Typing-Race Glass Rendering Helpers ----
static const std::vector<unsigned char>& decodeFB64(PanelGfx&, int idx) {
    return TTF_ScriptText::fb64Bytes(idx);
}

static TTF_Font* fontOf(PanelGfx& g, Wt wt, float sz) {
    int px = std::max(8, (int)std::lround(sz * g.sc));
    int key = (int)wt * 100000 + px;
    auto it = g.fonts.find(key);
    if (it != g.fonts.end()) return it->second;
    TTF_Font* f = nullptr;
    const auto& bytes = decodeFB64(g, (int)wt);
    if (!bytes.empty()) {
        if (SDL_IOStream* io = SDL_IOFromConstMem(bytes.data(), bytes.size())) {
            f = TTF_OpenFontIO(io, true, (float)px);
            if (f) TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
        }
    }
    if (!f) {
        f = TTF_OpenFont(wt >= SEMI ? "/system/fonts/Roboto-Bold.ttf" : "/system/fonts/Roboto-Regular.ttf", (float)px);
        if (f) TTF_SetFontHinting(f, TTF_HINTING_NORMAL);
    }
    if (f) g.fonts[key] = f;  // do not cache nullptr forever on transient failure
    return f;
}

static TTF_Font* devaFontOf(PanelGfx& g, Wt wt, float sz) {
    int px = std::max(8, (int)std::lround(sz * g.sc));
    bool bold = (wt >= SEMI);
    int key = (bold ? 1 : 0) * 100000 + px;
    auto it = g.devaFonts.find(key);
    if (it != g.devaFonts.end()) return it->second;
    TTF_Font* df = TTF_ScriptText::openDevaFont(bold, (float)px, TTF_HINTING_NORMAL);
    if (df) g.devaFonts[key] = df;
    return df;
}

static void freeGfx(PanelGfx& g) {
    for (auto& kv : g.textCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    g.textCache.clear();
    for (auto& kv : g.fonts) if (kv.second) TTF_CloseFont(kv.second);
    g.fonts.clear();
    for (auto& kv : g.devaFonts) if (kv.second) TTF_CloseFont(kv.second);
    g.devaFonts.clear();
}

static float fh(PanelGfx& g, Wt wt, float sz) {
    TTF_Font* f = fontOf(g, wt, sz);
    return f ? (float)TTF_GetFontHeight(f) / g.sc : sz * 1.2f;
}

static float tw(PanelGfx& g, const std::string& s, Wt wt, float sz) {
    if (s.empty()) return 0.f;
    const int px = std::max(8, (int)std::lround(sz * g.sc));
    const uint64_t key = hashStr(s, ((uint64_t)wt * 100003ULL + (uint64_t)px) * 4099ULL + (uint64_t)std::lround(g.sc * 1000.f));
    auto it = g.wCache.find(key);
    if (it != g.wCache.end()) return it->second;
    TTF_Font* f = fontOf(g, wt, sz);
    TTF_Font* df = devaFontOf(g, wt, sz);
    if (!f && !df) return 0.f;
    int w = 0, h = 0;
    TTF_ScriptText::measureString(f, df, s.c_str(), s.size(), &w, &h);
    if (g.wCache.size() > 6000) g.wCache.clear();
    return g.wCache[key] = (float)w / g.sc;
}

static void evictTextCacheLRU(PanelGfx& g) {
    if (g.textCache.size() <= 1200) return;
    const uint64_t cutoff = g.frame > 120 ? g.frame - 120 : 0;
    for (auto it2 = g.textCache.begin(); it2 != g.textCache.end();) {
        if (it2->second.used < cutoff) {
            if (it2->second.tex) SDL_DestroyTexture(it2->second.tex);
            it2 = g.textCache.erase(it2);
        } else ++it2;
    }
    if (g.textCache.size() > 1600) {
        std::vector<std::pair<uint64_t, uint64_t>> order;
        order.reserve(g.textCache.size());
        for (const auto& kv : g.textCache) order.emplace_back(kv.second.used, kv.first);
        const size_t dropN = g.textCache.size() - 1200;
        std::nth_element(order.begin(), order.begin() + (ptrdiff_t)dropN, order.end());
        for (size_t i = 0; i < dropN; ++i) {
            auto it2 = g.textCache.find(order[i].second);
            if (it2 != g.textCache.end()) {
                if (it2->second.tex) SDL_DestroyTexture(it2->second.tex);
                g.textCache.erase(it2);
            }
        }
    }
}

static float drawT(PanelGfx& g, const std::string& s, float x, float y, Wt wt, float sz, Color col, float am = 1.f) {
    if (!g.ren || s.empty()) return 0.f;
    evictTextCacheLRU(g);
    const uint64_t seed = ((uint64_t)(int)wt << 40) ^ (uint64_t)(uint32_t)std::lround(sz * 10.f * g.sc);
    const uint64_t k = hashStr(s, seed);
    auto it = g.textCache.find(k);
    if (it == g.textCache.end()) {
        TextTex tt; tt.used = g.frame;
        TTF_Font* f = fontOf(g, wt, sz);
        TTF_Font* df = devaFontOf(g, wt, sz);
        if (f || df) {
            if (SDL_Surface* sf = TTF_ScriptText::renderStringBlended(f, df, s.c_str(), s.size(), SDL_Color{255, 255, 255, 255})) {
                tt.tex = SDL_CreateTextureFromSurface(g.ren, sf);
                if (tt.tex) {
                    SDL_SetTextureBlendMode(tt.tex, SDL_BLENDMODE_BLEND);
                    SDL_SetTextureScaleMode(tt.tex, SDL_SCALEMODE_NEAREST);
                }
                tt.w = (float)sf->w / g.sc;
                tt.h = (float)sf->h / g.sc;
                SDL_DestroySurface(sf);
            }
        }
        if (!tt.tex) return 0.f;
        it = g.textCache.emplace(k, tt).first;
    }
    it->second.used = g.frame;
    if (!it->second.tex) return 0.f;
    SDL_SetTextureColorMod(it->second.tex, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(it->second.tex, (Uint8)std::clamp(col.a * am * g.amul, 0.f, 255.f));
    SDL_FRect dst{std::round(x * g.sc), std::round(y * g.sc), it->second.w * g.sc, it->second.h * g.sc};
    SDL_RenderTexture(g.ren, it->second.tex, nullptr, &dst);
    return it->second.w;
}

static void drawC(PanelGfx& g, const std::string& s, SDL_FRect r, Wt wt, float sz, Color col, float am = 1.f) {
    float w = tw(g, s, wt, sz), h = fh(g, wt, sz);
    drawT(g, s, r.x + (r.w - w) * 0.5f, r.y + (r.h - h) * 0.5f, wt, sz, col, am);
}

static std::string clipT(PanelGfx& g, const std::string& s, Wt wt, float sz, float maxW) {
    if (tw(g, s, wt, sz) <= maxW) return s;
    std::string out;
    for (size_t i = 0; i < s.size();) {
        size_t n = utf8SeqLen(s, i);
        std::string cand = out + s.substr(i, n);
        if (tw(g, cand + "...", wt, sz) > maxW) break;
        out = std::move(cand); i += n;
    }
    return out + "...";
}

static void fillRR(PanelGfx& g, float x, float y, float w, float h, float r, Color col, float am = 1.f) {
    if (w <= 0.f || h <= 0.f) return;
    Uint8 a = (Uint8)std::clamp(col.a * am * g.amul, 0.f, 255.f);
    TTS::Utils::fillRoundedPx(g.ren, x * g.sc, y * g.sc, w * g.sc, h * g.sc, r * g.sc, col.r, col.g, col.b, a);
}
static void strokeRR(PanelGfx& g, float x, float y, float w, float h, float r, float bw, Color col, float am = 1.f) {
    if (w <= 0.f || h <= 0.f || bw <= 0.f) return;
    Uint8 a = (Uint8)std::clamp(col.a * am * g.amul, 0.f, 255.f);
    TTS::Utils::strokeRoundedPx(g.ren, x * g.sc, y * g.sc, w * g.sc, h * g.sc, r * g.sc, bw * g.sc, col.r, col.g, col.b, a);
}
static void boxRR(PanelGfx& g, float x, float y, float w, float h, float r, float bw, Color brd, Color fill, float am = 1.f) {
    fillRR(g, x, y, w, h, r, fill, am);
    if (bw > 0.f) strokeRR(g, x, y, w, h, r, bw, brd, am);
}
static void shadowRR(PanelGfx& g, float x, float y, float w, float h, float r, float oy, float sp, Color col, float op) {
    TTS::Utils::outerHaloRoundedPx(g.ren, x * g.sc, y * g.sc, w * g.sc, h * g.sc, r * g.sc,
                                   oy * g.sc, sp * g.sc, col.r, col.g, col.b, op * g.amul, true);
}
static void gradBg(PanelGfx& g, Color top, Color bot) {
    auto fc = [&g](Color c) { return SDL_FColor{c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f * g.amul}; };
    float x1 = g.W * g.sc, y1 = g.H * g.sc;
    SDL_Vertex v[4] = {{{0, 0}, fc(top), {0, 0}}, {{x1, 0}, fc(top), {0, 0}},
                       {{x1, y1}, fc(bot), {0, 0}}, {{0, y1}, fc(bot), {0, 0}}};
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(g.ren, nullptr, v, 4, idx, 6);
}
static void hGrad(PanelGfx& g, float x, float y, float w, float h, Color left, Color right) {
    auto fc = [&g](Color c) { return SDL_FColor{c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f * g.amul}; };
    float x0 = x * g.sc, y0 = y * g.sc, x1 = (x + w) * g.sc, y1 = (y + h) * g.sc;
    SDL_Vertex v[4] = {{{x0, y0}, fc(left), {0, 0}}, {{x1, y0}, fc(right), {0, 0}},
                       {{x1, y1}, fc(right), {0, 0}}, {{x0, y1}, fc(left), {0, 0}}};
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(g.ren, nullptr, v, 4, idx, 6);
}
static void radialGlow(PanelGfx& g, float cx, float cy, float rad, Color col) {
    if (rad <= 1.f || col.a == 0) return;
    const int seg = 32;
    SDL_Vertex v[seg + 2];
    int idx[seg * 3];
    SDL_FColor c0{col.r / 255.f, col.g / 255.f, col.b / 255.f, col.a / 255.f * g.amul};
    SDL_FColor c1{col.r / 255.f, col.g / 255.f, col.b / 255.f, 0.f};
    v[0] = {{cx * g.sc, cy * g.sc}, c0, {0, 0}};
    for (int i = 0; i <= seg; ++i) {
        float a = (float)i / seg * 6.2831853f;
        v[i + 1] = {{(cx + std::cos(a) * rad) * g.sc, (cy + std::sin(a) * rad) * g.sc}, c1, {0, 0}};
    }
    for (int i = 0; i < seg; ++i) { idx[i * 3] = 0; idx[i * 3 + 1] = i + 1; idx[i * 3 + 2] = i + 2; }
    SDL_RenderGeometry(g.ren, nullptr, v, seg + 2, idx, seg * 3);
}
static void gradG(PanelGfx& g, float x, float y, float w, float h, float r, Color top, Color bot, float am = 1.f);
static void glassPanel(PanelGfx& g, float x, float y, float w, float h, float r = 15.f,
                       Color tint = rgb(0x2C528E, 165), Color rim = rgb(0x8CDBFF, 95)) {
    shadowRR(g, x, y, w, h, r, 6.f, 14.f, BLACK, 0.36f);
    fillRR(g, x, y, w, h, r, rgb(0x182138, 224));
    gradG(g, x + 1.f, y + 1.f, w - 2.f, h - 2.f, std::max(0.f, r - 1.f), rgb(0x2C528E, 26), rgb(0x2C528E, 0));
    (void)tint;
    strokeRR(g, x, y, w, h, r, 1.15f, rim);
}
static void thickL(PanelGfx& g, float x0, float y0, float x1, float y1, float t, Color col) {
    float p = g.sc;
    x0 *= p; y0 *= p; x1 *= p; y1 *= p; t *= p;
    float dx = x1 - x0, dy = y1 - y0, len = std::hypot(dx, dy);
    if (len < 0.001f) return;
    dx /= len; dy /= len;
    float nx = -dy * t * 0.5f, ny = dx * t * 0.5f;
    SDL_FColor fc{col.r / 255.f, col.g / 255.f, col.b / 255.f, col.a / 255.f};
    SDL_Vertex v[4] = {{{x0 + nx, y0 + ny}, fc, {0, 0}}, {{x1 + nx, y1 + ny}, fc, {0, 0}},
                       {{x1 - nx, y1 - ny}, fc, {0, 0}}, {{x0 - nx, y0 - ny}, fc, {0, 0}}};
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(g.ren, nullptr, v, 4, idx, 6);
}

static bool ptIn(SDL_FRect r, float x, float y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }
static SDL_FRect sect(SDL_FRect a, SDL_FRect b) {
    float x0 = std::max(a.x, b.x), y0 = std::max(a.y, b.y);
    float x1 = std::min(a.x + a.w, b.x + b.w), y1 = std::min(a.y + a.h, b.y + b.h);
    return SDL_FRect{x0, y0, std::max(0.f, x1 - x0), std::max(0.f, y1 - y0)};
}
static void addHit(PanelGfx& g, SDL_FRect r, std::function<void()> fn) {
    if (g.hasClip) r = sect(r, g.hitClip);
    if (r.w > 0 && r.h > 0) g.hits.push_back({r, std::move(fn)});
}
static void clipR(PanelGfx& g, SDL_FRect r) {
    SDL_Rect ir{(int)std::floor(r.x * g.sc), (int)std::floor(r.y * g.sc),
                (int)std::ceil(r.w * g.sc), (int)std::ceil(r.h * g.sc)};
    SDL_SetRenderClipRect(g.ren, &ir);
}

// ---- Exact Responsive 3-Column Stage Geometry matching Typing Race Arena ----
struct Layout {
    float sc, W, H;
    bool portrait = false;
    float hdrH = HDR_H;
    float leftX, leftW;
    float stageX, stageY, stageW, stageH;
    float midW, rightX, rightW;
};

static SDL_Window* g_hubWinForScale = nullptr;

static float hubDisplayScale() {
    if (!g_hubWinForScale) return 1.f;
    float ds = SDL_GetWindowDisplayScale(g_hubWinForScale);
    return (ds > 0.5f && ds < 8.f) ? ds : 1.f;
}

static bool effectivePhoneMode(const HubState& st, int fw, int fh) {
    if (st.phoneModeOverride == 1) return true;
    if (st.phoneModeOverride == 0) return false;
    if (fw <= 0 || fh <= 0) return false;
    float ds = hubDisplayScale();
    if (st.win) {
        if (SDL_DisplayID did = SDL_GetDisplayForWindow(st.win)) {
            float cs = SDL_GetDisplayContentScale(did);
            if (cs > 0.5f && cs < 8.f) ds = std::max(ds, cs);
        }
    }
    if (ds > 1.05f) return ((float)std::min(fw, fh) / ds) < 600.f;
    return std::min(fw, fh) <= 600;
}

static Layout computeLayout(int fw, int fh) {
    Layout l;
    l.portrait = fw < fh;
    if (l.portrait) {
        // Portrait phones & tall narrow windows: density-based, at least 380 units wide.
        l.sc = OnlineTest::Gfx::uiScale(g_hubWinForScale, fw, fh, 380.f, 600.f);
        l.W = (float)fw / l.sc;
        l.H = (float)fh / l.sc;
        l.hdrH = 116.f;
        l.leftX = 16.f;
        l.leftW = 0.f;
        l.stageX = 16.f;
        l.stageY = l.hdrH + 12.f;
        l.stageW = std::max(200.f, l.W - 32.f);
        l.stageH = std::max(200.f, l.H - l.stageY - 16.f);
        float gap = 16.f;
        l.midW = (l.stageW - gap) * 0.52f;
        l.rightX = l.stageX + l.midW + gap;
        l.rightW = l.stageW - l.midW - gap;
        return l;
    }
    const bool phoneMode = effectivePhoneMode(S(), fw, fh);
    l.sc = OnlineTest::Gfx::uiScale(g_hubWinForScale, fw, fh, 960.f, 540.f);
    l.W = (float)fw / l.sc;
    l.H = (float)fh / l.sc;
    const bool tightH = l.H < 640.f;
    const bool tightW = l.W < 1080.f;
    if (phoneMode) {
        // Phone landscape: keep the exact existing layout untouched.
        l.hdrH = tightH ? 62.f : HDR_H;
        l.leftX = tightW ? 16.f : 24.f;
        l.leftW = tightW ? 236.f : 244.f;
        l.stageX = l.leftX + l.leftW + (tightW ? 16.f : 30.f);
        l.stageY = l.hdrH + (tightH ? 16.f : 28.f);
        l.stageW = std::max(360.f, l.W - l.stageX - (tightW ? 16.f : 24.f));
        l.stageH = std::max(240.f, l.H - l.stageY - (tightH ? 14.f : 20.f));
    } else {
        // Tablet / desktop: slightly narrower lobby sidebar & generous full-height stage for single-page config.
        l.hdrH = tightH ? 58.f : 68.f;
        l.leftX = tightW ? 12.f : 14.f;
        l.leftW = tightW ? 204.f : 212.f;
        l.stageX = l.leftX + l.leftW + (tightW ? 16.f : 22.f);
        l.stageY = l.hdrH + (tightH ? 12.f : 16.f);
        l.stageW = std::max(360.f, l.W - l.stageX - (tightW ? 12.f : 16.f));
        l.stageH = std::max(240.f, l.H - l.stageY - (tightH ? 10.f : 14.f));
    }
    float gap = 16.f;
    l.midW = (l.stageW - gap) * 0.52f;
    l.rightX = l.stageX + l.midW + gap;
    l.rightW = l.stageW - l.midW - gap;
    return l;
}

// Active Tests grid uses the full stage area (no outer frame in the new lobby design).
static SDL_FRect activeArenaRect(const Layout& l) {
    return SDL_FRect{l.stageX, l.stageY, l.stageW, l.stageH};
}
// Create config frame: exact existing card on phone; full spacious stage on tablet/desktop.
static SDL_FRect configRectFor(const Layout& l) {
    if (l.portrait) return SDL_FRect{l.stageX, l.stageY, l.stageW, l.stageH};
    const bool phoneMode = effectivePhoneMode(S(), S().fw, S().fh);
    float w = phoneMode ? std::min(l.stageW, 780.f) : std::min(l.stageW, 1180.f);
    const float h = phoneMode ? l.stageH : std::min(l.stageH, 720.f);   // don't stretch the form on tall screens
    return SDL_FRect{l.stageX + (l.stageW - w) * 0.5f, l.stageY + (l.stageH - h) * 0.5f, w, h};
}

static void loadLogoTexture(HubState& st, SDL_Renderer* ren) {
    if (st.logoTex || st.logoLoadAttempted || !ren) return;
    st.logoLoadAttempted = true;
    std::vector<std::string> cands;
    if (const char* bp = SDL_GetBasePath()) {
        cands.push_back(std::string(bp) + "online_test/assets/typing_maestro_logo.bmp");
        cands.push_back(std::string(bp) + "assets/typing_maestro_logo.bmp");
        cands.push_back(std::string(bp) + "../assets/typing_maestro_logo.bmp");
    }
    cands.push_back("online_test/assets/typing_maestro_logo.bmp");
    cands.push_back("assets/typing_maestro_logo.bmp");
    for (const auto& p : cands) {
        SDL_Surface* sf = SDL_LoadBMP(p.c_str());
        if (!sf) continue;
        st.logoAspect = (sf->h > 0) ? (float)sf->w / (float)sf->h : 1.f;
        st.logoTex = SDL_CreateTextureFromSurface(ren, sf);
        SDL_DestroySurface(sf);
        if (st.logoTex) {
            SDL_SetTextureBlendMode(st.logoTex, SDL_BLENDMODE_BLEND);
            SDL_SetTextureScaleMode(st.logoTex, SDL_SCALEMODE_LINEAR);
            break;
        }
    }
}

// ---- Lobby Sync & Backend Actions ----
static void refreshLobby(bool quiet = false) {
    HubState& st = S();
    if (st.lobbyLoading) return;
    st.lobbyLoading = true;
    AnywhereOnlineTest::fetchLiveRooms([quiet](bool ok, const std::vector<OnlineTest::RoomInfo>& list, const std::string& err) {
        S().lobbyLoading = false;
        if (!ok) {
            if (err == "Request superseded") return;
            S().lobbyHasError = true;
            S().lobbyErrorMsg = err;
            S().lobbyIsNetError = (err.find("No internet") != std::string::npos || err.find("no internet") != std::string::npos);
            if (!quiet && !err.empty()) toastErr(err);
        } else {
            S().lobbyHasError = false;
            S().lobbyIsNetError = false;
            S().lobbyErrorMsg.clear();
            S().liveRooms = list;
        }
    });
}

static void drawCreatedRoomsBox(PanelGfx& g, float x, float y, float w, float h, int cols, float titleSz,
                                const char* modeFilter);

static int tabOrder(HubTab t) {
    if (t == HubTab::LiveTest) return 0;
    if (t == HubTab::CreateLiveTest) return 1;
    return 2;
}

static void freeStageTrans(HubState& st) {
    if (st.stagePrevTex) { SDL_DestroyTexture(st.stagePrevTex); st.stagePrevTex = nullptr; }
    if (st.stageCurTex) { SDL_DestroyTexture(st.stageCurTex); st.stageCurTex = nullptr; }
    st.stageTexW = st.stageTexH = 0;
    st.stageTransT = 1.f;
}

static bool ensureStageTex(HubState& st, SDL_Texture*& tex, int pw, int ph) {
    if (pw <= 0 || ph <= 0 || !st.ren) return false;
    if (tex) {
        float cw = 0.f, ch = 0.f;
        if (SDL_GetTextureSize(tex, &cw, &ch) && (int)std::lround(cw) == pw && (int)std::lround(ch) == ph) {
            return true;
        }
        SDL_DestroyTexture(tex);
        tex = nullptr;
    }
    tex = SDL_CreateTexture(st.ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, pw, ph);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex != nullptr;
}

static void fillStageBgSlice(SDL_Renderer* ren, const Layout& l, int pw, int ph) {
    float t0 = std::clamp(l.stageY / std::max(1.f, l.H), 0.f, 1.f);
    float t1 = std::clamp((l.stageY + l.stageH) / std::max(1.f, l.H), 0.f, 1.f);
    auto mixC = [](Color a, Color b, float t) {
        return SDL_FColor{(a.r + (b.r - a.r) * t) / 255.f,
                          (a.g + (b.g - a.g) * t) / 255.f,
                          (a.b + (b.b - a.b) * t) / 255.f, 1.f};
    };
    SDL_FColor c0 = mixC(BG1, BG0, t0), c1 = mixC(BG1, BG0, t1);
    float x1 = (float)pw, y1 = (float)ph;
    SDL_Vertex v[4] = {{{0, 0}, c0, {0, 0}}, {{x1, 0}, c0, {0, 0}},
                       {{x1, y1}, c1, {0, 0}}, {{0, y1}, c1, {0, 0}}};
    const int idx[6] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(ren, nullptr, v, 4, idx, 6);
}

static void renderCurrentStageToTex(HubState& st, const Layout& l, SDL_Texture* tex, int pw, int ph) {
    if (!st.ren || !tex) return;
    SDL_Texture* prevTarget = SDL_GetRenderTarget(st.ren);
    if (!SDL_SetRenderTarget(st.ren, tex)) return;
    SDL_SetRenderDrawBlendMode(st.ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderViewport(st.ren, nullptr);
    SDL_SetRenderClipRect(st.ren, nullptr);
    SDL_SetRenderScale(st.ren, 1.f, 1.f);
    fillStageBgSlice(st.ren, l, pw, ph);

    if (st.activeTab == HubTab::LiveTest) {
        PanelGfx& g = st.mainGfx;
        float savedW = g.W, savedH = g.H, savedSc = g.sc, savedAmul = g.amul;
        int savedPxW = g.pxW, savedPxH = g.pxH;
        auto savedHits = g.hits;
        g.ren = st.ren;
        g.sc = l.sc;
        g.W = l.stageW; g.H = l.stageH;
        g.pxW = pw; g.pxH = ph;
        g.amul = 1.f;
        g.hasClip = false;
        int cols = std::clamp((int)(l.stageW / 340.f), 1, 4);
        drawCreatedRoomsBox(g, 0.f, 0.f, l.stageW, l.stageH, cols, 21.f, "all");
        g.W = savedW; g.H = savedH; g.sc = savedSc; g.amul = savedAmul;
        g.pxW = savedPxW; g.pxH = savedPxH;
        g.hits = std::move(savedHits);
    } else if (OnlineTest::HostConfigUI::isOpen()) {
        SDL_FRect cfg = configRectFor(l);
        SDL_Rect mv{(int)std::lround((cfg.x - l.stageX) * l.sc),
                    (int)std::lround((cfg.y - l.stageY) * l.sc),
                    (int)std::lround(cfg.w * l.sc),
                    (int)std::lround(cfg.h * l.sc)};
        SDL_SetRenderViewport(st.ren, &mv);
        OnlineTest::HostConfigUI::stepAndDraw(st.ren, 0.f, mv.w, mv.h, true);
        SDL_SetRenderViewport(st.ren, nullptr);
    }
    SDL_SetRenderClipRect(st.ren, nullptr);
    SDL_SetRenderTarget(st.ren, prevTarget);
    SDL_SetRenderDrawBlendMode(st.ren, SDL_BLENDMODE_BLEND);
}

static void startStageTransition(HubState& st, HubTab nextTab) {
    if (!st.hubOpen || !st.ren || st.activeTab == nextTab) return;
    Layout l = computeLayout(st.fw, st.fh);
    int pw = std::max(64, (int)std::lround(l.stageW * l.sc));
    int ph = std::max(64, (int)std::lround(l.stageH * l.sc));
    if (st.stageTexW != pw || st.stageTexH != ph) {
        freeStageTrans(st);
        st.stageTexW = pw;
        st.stageTexH = ph;
    }
    if (ensureStageTex(st, st.stagePrevTex, pw, ph) && ensureStageTex(st, st.stageCurTex, pw, ph)) {
        renderCurrentStageToTex(st, l, st.stagePrevTex, pw, ph);
        st.stageTransDir = (tabOrder(nextTab) >= tabOrder(st.activeTab)) ? 1 : -1;
        st.stageTransT = 0.f;
    }
}

static void openLiveTab(bool doRefresh = true) {
    HubState& s = S();
    if (s.activeTab != HubTab::LiveTest) startStageTransition(s, HubTab::LiveTest);
    s.activeTab = HubTab::LiveTest;
    s.nameModalOpen = false;
    s.nameModalT = 0.f;
    OnlineTest::HostConfigUI::close();
    s.mainGfx.scrollY = 0.f;
    if (doRefresh) refreshLobby();
}

static void openCreateTab(HubTab tab) {
    HubState& s = S();
    if (s.activeTab == tab && OnlineTest::HostConfigUI::isOpen()) return;
    if (s.activeTab != tab) startStageTransition(s, tab);
    s.activeTab = tab;
    s.nameModalOpen = false;
    s.nameModalT = 0.f;
    s.mainGfx.scrollY = 0.f;
    s.lobbyRefreshT = 0.f;
    OnlineTest::HostConfigUI::setPhoneMode(effectivePhoneMode(s, s.fw, s.fh));
    OnlineTest::HostConfigUI::setCreateMode(tab == HubTab::CreateLiveTest ? "live" : "room");
    Layout ll = computeLayout(s.fw, s.fh);
    SDL_FRect cfg = configRectFor(ll);
    OnlineTest::HostConfigUI::open(s.win, s.ren, s.playerName,
                                   (int)std::lround(cfg.w * ll.sc),
                                   (int)std::lround(cfg.h * ll.sc));
}

static void leaveToLobby();

static OnlineTest::RoomBackendOps makeRoomOps() {
    OnlineTest::RoomBackendOps ops;
    ops.onLeaveOrExit = [] { leaveToLobby(); };
    ops.onToggleReady = [] { AnywhereOnlineTest::toggleReady(); };
    ops.onStartExam = [] { AnywhereOnlineTest::startExam(); };
    ops.onRemoveCandidate = [](const std::string& pid) { AnywhereOnlineTest::removeCandidate(pid); };
    ops.onCancelRoom = [] {
        std::string rid = AnywhereOnlineTest::state().room.roomId;
        auto& rooms = S().liveRooms;
        rooms.erase(std::remove_if(rooms.begin(), rooms.end(),
                                   [&](const OnlineTest::RoomInfo& r) { return r.roomId == rid; }),
                    rooms.end());
        S().skipNextLeaveRefresh = true;
        AnywhereOnlineTest::cancelRoom([] { refreshLobby(); });
    };
    ops.onUpdatePreTestSettings = [](const OnlineTest::TestSettings& ts) { AnywhereOnlineTest::updatePreTestSettings(ts); };
    ops.onOpenCandidateReview = [](const OnlineTest::CandidateEntry& c) {
        OnlineTest::RoomScreen::openParticipantView(c.participantId);
    };
    return ops;
}

static void leaveToLobby() {
    AnywhereOnlineTest::leaveRoom();
    OnlineTest::BreakScreen::close();
    OnlineTest::ExamIntro::close();
    OnlineTest::RoomScreen::close();
    S().inRoomOverlay = false;
    S().joinLoading = false;
    bool skip = S().skipNextLeaveRefresh;
    S().skipNextLeaveRefresh = false;
    openLiveTab(!skip);
}

static void showRoomConsole() {
    int nfw = 1280, nfh = 720;
    if (S().ren) SDL_GetRenderOutputSize(S().ren, &nfw, &nfh);
    OnlineTest::RoomScreen::open(S().win, S().ren, nfw, nfh, makeRoomOps());
    S().inRoomOverlay = true;
}

static void launchSession(int idx);

static void showBreakScreen(int finishedIdx, const TypingBackend::SessionResult& sr) {
    const auto& ast = AnywhereOnlineTest::state();
    const auto& ts = ast.room.settings;
    OnlineTest::BreakScreen::Info bi;
    bi.testName = OnlineTest::displayTestName(ts, ast.room.hostName);
    bi.finishedSession = finishedIdx + 1;
    bi.totalSessions = OnlineTest::sessionCount(ts);
    bi.netWpm = sr.netWpm; bi.rawWpm = sr.rawWpm; bi.accuracy = sr.accuracy; bi.errors = sr.keysError;
    bi.nextDurationMin = OnlineTest::sessionDurationMin(ts, finishedIdx + 1);
    bi.nextWords = 0;
    {
        const std::string& t = OnlineTest::sessionPassageText(ts, finishedIdx + 1);
        bool inW = false;
        for (unsigned char ch : t) {
            bool sp = (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t');
            if (!sp && !inW) ++bi.nextWords;
            inW = !sp;
        }
    }
    bi.nextTopic = OnlineTest::sessionPassageTopic(ts, finishedIdx + 1);
    bi.nextStartEpochMs = AnywhereOnlineTest::sessionStartMs(finishedIdx + 1);
    bi.canSkip = (ts.roomMode == "live");
    bi.targetWpm = ts.targetWpm;
    bi.targetAccuracy = ts.targetAccuracy;
    int nfw = 1280, nfh = 720;
    if (S().ren) SDL_GetRenderOutputSize(S().ren, &nfw, &nfh);
    OnlineTest::BreakScreen::open(S().win, S().ren, nfw, nfh, bi,
        [] { return FirebaseClient::serverNowMs(); },
        [](bool skipped) {
            if (skipped) AnywhereOnlineTest::startNextSessionNow();
            AnywhereOnlineTest::advanceToNextSession();
            OnlineTest::BreakScreen::close();
            launchSession(AnywhereOnlineTest::state().currentSession);
        },
        [] { leaveToLobby(); });
}

static void launchSession(int idx) {
    HubState& st = S();
    const auto& ast = AnywhereOnlineTest::state();
    const OnlineTest::RoomInfo rm = ast.room;
    const auto& ts = rm.settings;
    const int total = OnlineTest::sessionCount(ts);
    idx = std::clamp(idx, 0, total - 1);

    OnlineTest::RoomScreen::close();
    OnlineTest::ExamIntro::close();
    OnlineTest::BreakScreen::close();
    int fw = 1280, fh = 720;
    if (st.ren) SDL_GetRenderOutputSize(st.ren, &fw, &fh);

    ExamTyping::Config ecfg;
    const OnlineTest::SessionRules rules = OnlineTest::sessionRules(ts, idx);
    ecfg.language         = OnlineTest::sessionLanguage(ts, idx);
    ecfg.difficulty       = ts.difficulty;
    ecfg.durationMin      = OnlineTest::sessionDurationMin(ts, idx);
    ecfg.useBackspace     = rules.useBackspace;
    ecfg.backspaceWordLock= rules.backspaceWordLock;
    ecfg.highlightRunning = rules.highlightRunning;
    ecfg.highlightWrong   = rules.highlightWrong;
    ecfg.colorCorrect     = rules.colorCorrect;
    ecfg.colorWrong       = rules.colorWrong;
    ecfg.playerName       = ast.myName;
    // The typing header shows the test name and, for 2-session tests, which session is running.
    ecfg.examName         = OnlineTest::displayTestName(ts, rm.hostName);
    ecfg.subExamName      = total > 1 ? "Session " + std::to_string(idx + 1) + " / " + std::to_string(total) : rm.hostName;
    ecfg.topic            = total > 1 ? "Session " + std::to_string(idx + 1) + " of " + std::to_string(total) + "  -  " + OnlineTest::displayTestName(ts, rm.hostName)
                                      : rm.hostName + "'s Live Test";
    ecfg.paragraphText    = OnlineTest::sessionPassageText(ts, idx);

    ecfg.onlineMode         = true;
    ecfg.errorLimit         = 0;
    ecfg.onlineStartEpochMs = AnywhereOnlineTest::sessionStartMs(idx);
    ecfg.serverNowMsFn      = [] { return FirebaseClient::serverNowMs(); };
    if (idx == 0 && ast.nameAdjusted && !ast.nameAdjustedMsg.empty()) {
        ecfg.initialToast = ast.nameAdjustedMsg;
    }

    ecfg.onOnlineProgress = [](int wpm, int acc, float pct, int /*keysT*/, int err, int /*wordsOk*/, const std::string& liveTyped) {
        AnywhereOnlineTest::sendLiveProgress(wpm, acc, pct, err, liveTyped);
    };
    ecfg.onOnlineFinish = [idx](const TypingBackend::SessionResult& sr, bool /*timedOut*/, const std::string& reason) {
        AnywhereOnlineTest::submitFinalResult(sr, reason);
        if (AnywhereOnlineTest::hasNextSession()) showBreakScreen(idx, sr);
        else showRoomConsole();      // leaderboard / test status
    };
    ecfg.onOnlineQuit = []() {
        AnywhereOnlineTest::markExamQuit();
        showRoomConsole();
    };

    AnywhereOnlineTest::notifyExamLaunched();
    ExamTyping::Embed::open(st.win, st.ren, fw, fh, ecfg);
}

static void launchSynchronizedExam(const OnlineTest::RoomInfo& /*rm*/, const OnlineTest::CandidateEntry& /*me*/) {
    launchSession(AnywhereOnlineTest::state().currentSession);
}

static void openRoomConsole() {
    HubState& st = S();
    st.nameModalOpen = false;
    OnlineTest::HostConfigUI::close();
    int fw = 1280, fh = 720;
    if (st.ren) SDL_GetRenderOutputSize(st.ren, &fw, &fh);
    st.fw = fw; st.fh = fh;
    st.inRoomOverlay = true;
    OnlineTest::RoomScreen::open(st.win, st.ren, fw, fh, makeRoomOps());
}

static void joinOrOpenRoom(const OnlineTest::RoomInfo& rc, bool isLiveTest) {
    HubState& s = S();
    if (isLiveTest) {
        if (rc.isCreator) {
            if (s.joinLoading) return;
            s.joinLoading = true;
            AnywhereOnlineTest::openLiveAnalysis(rc.roomId, [](bool ok, const OnlineTest::RoomInfo&, const std::string& err) {
                S().joinLoading = false;
                if (!ok) { toastErr(err); return; }
                openRoomConsole();
            });
            return;
        }
        // Live test: no waiting room. Exam-style instruction screen first; joining + launch happen on "Start Exam".
        // If someone on this system has already taken this live test, leave the name box blank for the next person.
        std::string nm = (rc.iJoined || rc.iCompleted)
                             ? std::string()
                             : (s.playerName.empty() ? ProfilePage::Embed::userName() : s.playerName);
        if (!rc.iJoined && !rc.iCompleted && nm.empty()) nm = "Candidate";
        OnlineTest::ExamIntro::Ops ops;
        const std::string rid = rc.roomId;
        ops.onStart = [rid](const std::string& name) {
            AnywhereOnlineTest::joinRoomById(rid, name, [](bool ok, const OnlineTest::RoomInfo&, const std::string& err) {
                if (!ok) OnlineTest::ExamIntro::showError(err.empty() ? "Could not join this test" : err);
                // On success the backend launches the exam automatically (launchSession closes the intro).
            });
        };
        ops.onBack = [] { OnlineTest::ExamIntro::close(); refreshLobby(); };
        int nfw = s.fw, nfh = s.fh;
        if (s.ren) SDL_GetRenderOutputSize(s.ren, &nfw, &nfh);
        OnlineTest::ExamIntro::open(s.win, s.ren, nfw, nfh, rc, nm, ops);
        return;
    }
    if (rc.iCompleted || rc.effectiveCompleted) {
        if (s.joinLoading) return;
        s.joinLoading = true;
        AnywhereOnlineTest::openRoomForReview(rc.roomId, [](bool ok, const OnlineTest::RoomInfo&, const std::string& err) {
            S().joinLoading = false;
            if (!ok) { toastErr(err); return; }
            openRoomConsole();
            const auto& ast = AnywhereOnlineTest::state();
            OnlineTest::RoomScreen::updateState(ast.room, ast.candidates, ast.myParticipantId,
                                                FirebaseClient::authUid(), ast.isHost,
                                                FirebaseClient::serverNowMs(), ast.statusBanner, ast.revision);
            if (!ast.myParticipantId.empty()) {
                for (const auto& c : ast.candidates) {
                    if (c.participantId == ast.myParticipantId &&
                        c.status == OnlineTest::CandidateStatus::Completed &&
                        (c.hasReview || !c.reviewBlob.empty())) {
                        OnlineTest::RoomScreen::openParticipantView(c.participantId);
                        break;
                    }
                }
            }
        });
        return;
    }
    if (s.joinLoading) return;
    s.joinLoading = true;
    std::string nm = s.playerName.empty() ? ProfilePage::Embed::userName() : s.playerName;
    if (nm.empty()) nm = "Candidate";
    // Every room is open — join directly, no PIN / password gate.
    AnywhereOnlineTest::joinRoomById(rc.roomId, nm, [](bool ok, const OnlineTest::RoomInfo&, const std::string& err) {
        S().joinLoading = false;
        if (!ok) { toastErr(err); return; }
        openRoomConsole();
        const auto& ast = AnywhereOnlineTest::state();
        if (ast.nameAdjusted && !ast.nameAdjustedMsg.empty()) {
            OnlineTest::RoomScreen::showToast(ast.nameAdjustedMsg, 4.5f);
        }
    });
}

static void wireBackendCallbacks() {
    AnywhereOnlineTest::setExamLaunchCallback([](const OnlineTest::RoomInfo& rm, const OnlineTest::CandidateEntry& me) {
        launchSynchronizedExam(rm, me);
    });
    OnlineTest::HostConfigUI::setBackHandler([] { close(); });
    OnlineTest::HostConfigUI::setPublishHandler([](const OnlineTest::HostCreateDraft& draft) {
        std::string host = S().playerName.empty() ? ProfilePage::Embed::userName() : S().playerName;
        if (host.empty()) host = "Host";
        bool liveTest = (draft.settings.roomMode == "live");
        AnywhereOnlineTest::createRoom(draft, host, [liveTest](bool ok, const OnlineTest::RoomInfo&, const std::string& err) {
            OnlineTest::HostConfigUI::setPublishedBusy(false);
            if (!ok) { OnlineTest::HostConfigUI::showExternalError(err); return; }
            if (liveTest) {
                OnlineTest::HostConfigUI::close();
                S().activeTab = HubTab::LiveTest;
                S().nameModalOpen = false;
                openRoomConsole();
                OnlineTest::RoomScreen::showToast("Live Test published! Monitor participants & reviews here.", 3.6f);
                return;
            }
            openRoomConsole();
        });
    });
}

static void submitNameModal() {
    HubState& st = S();
    if (!st.nameModalOpen || st.joinLoading) return;
    std::string nm = st.inName.empty() ? (st.playerName.empty() ? "Candidate" : st.playerName) : st.inName;
    if (nm.empty()) nm = "Candidate";
    st.joinLoading = true;
    AnywhereOnlineTest::joinRoomById(st.pendingNameRoom.roomId, nm,
                                     [](bool ok, const OnlineTest::RoomInfo&, const std::string& err) {
        S().joinLoading = false;
        if (!ok) { toastErr(err); return; }
        S().nameModalOpen = false;
        if (S().win) SDL_StopTextInput(S().win);
        // A published Live Test is already Running: the exam launches automatically
        // through the backend exam callback. Do NOT open the host console here.
    });
}

static void handleNameModalKey(const SDL_Event& e) {
    HubState& st = S();
    auto appendName = [](std::string& dst, const std::string& txt) {
        TTF_ScriptText::appendUtf8Capped(dst, txt, 32);
    };
    if (e.type == SDL_EVENT_TEXT_INPUT && e.text.text) {
        appendName(st.inName, e.text.text);
    } else if (e.type == SDL_EVENT_KEY_DOWN) {
        SDL_Keycode k = e.key.key;
        SDL_Keymod m = e.key.mod;
        bool ctrl = (m & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
        if (k == SDLK_ESCAPE) {
            st.nameModalOpen = false;
            if (st.win) SDL_StopTextInput(st.win);
            return;
        }
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER) { submitNameModal(); return; }
        if (k == SDLK_BACKSPACE) {
            TTS::Utils::popLastUtf8(st.inName);
            return;
        }
        if (k == SDLK_V && ctrl) {
            if (char* clip = SDL_GetClipboardText()) {
                appendName(st.inName, clip);
                SDL_free(clip);
            }
            return;
        }
        if (!e.key.repeat && (!st.win || !SDL_TextInputActive(st.win))) {
            char ch = 0;
            if (k >= SDLK_0 && k <= SDLK_9) ch = (char)('0' + (k - SDLK_0));
            if (!ch && k == SDLK_SPACE) ch = ' ';
            else if (!ch && k >= SDLK_A && k <= SDLK_Z) ch = (char)(((m & SDL_KMOD_SHIFT) ? 'A' : 'a') + (k - SDLK_A));
            if (ch) st.inName.push_back(ch);
        }
    }
}

static bool handlePointer(PanelGfx& g, const SDL_Event& e, float lx, float ly, bool inside, float& scrollY, float maxS) {
    float vx = lx / g.sc, vy = ly / g.sc;
    switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:
        if (g.seenFinger && e.motion.which == SDL_TOUCH_MOUSEID) break;
        if (!inside && !g.down) break;
        if (g.down) {
            if (!g.dragging && std::hypot(vx - g.downX, vy - g.downY) > 8.f) g.dragging = true;
            if (g.dragging) scrollY = std::clamp(scrollY - (vy - g.my), 0.f, maxS);
        }
        g.mx = vx; g.my = vy;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (e.button.button == SDL_BUTTON_LEFT && (!g.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            if (!inside) break;
            g.mx = g.downX = vx; g.my = g.downY = vy;
            g.down = true; g.dragging = false;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.button == SDL_BUTTON_LEFT && (!g.seenFinger || e.button.which != SDL_TOUCH_MOUSEID)) {
            bool tap = g.down && !g.dragging;
            g.down = false; g.dragging = false;
            if (tap && inside) {
                for (size_t i = g.hits.size(); i-- > 0;) {
                    if (ptIn(g.hits[i].r, vx, vy)) { auto fn = g.hits[i].fn; fn(); return true; }
                }
            }
        }
        break;
    case SDL_EVENT_FINGER_DOWN:
        g.seenFinger = true;
        if (g.hasActiveFinger) break;
        if (!inside) break;
        g.hasActiveFinger = true;
        g.activeFinger = e.tfinger.fingerID;
        g.mx = g.downX = vx; g.my = g.downY = vy;
        g.down = true; g.dragging = false;
        break;
    case SDL_EVENT_FINGER_MOTION:
        g.seenFinger = true;
        if (!g.hasActiveFinger || e.tfinger.fingerID != g.activeFinger) break;
        if (!inside && !g.down) break;
        if (g.down) {
            if (!g.dragging && std::hypot(vx - g.downX, vy - g.downY) > 8.f) g.dragging = true;
            if (g.dragging) scrollY = std::clamp(scrollY - (vy - g.my), 0.f, maxS);
        }
        g.mx = vx; g.my = vy;
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        g.seenFinger = true;
        if (!g.hasActiveFinger || e.tfinger.fingerID != g.activeFinger) break;
        g.hasActiveFinger = false;
        {
            bool tap = (e.type == SDL_EVENT_FINGER_UP) && g.down && !g.dragging;
            g.down = false; g.dragging = false;
            if (tap && inside) {
                for (size_t i = g.hits.size(); i-- > 0;) {
                    if (ptIn(g.hits[i].r, vx, vy)) { auto fn = g.hits[i].fn; fn(); return true; }
                }
            }
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (inside) scrollY = std::clamp(scrollY - e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f) * 38.f, 0.f, maxS);
        break;
    default: break;
    }
    return false;
}

// ---- Arena Card & Track Embellishment Helpers ----
static Color blendC(Color a, Color b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    return Color{(Uint8)std::lround((float)a.r + ((float)b.r - a.r) * t),
                 (Uint8)std::lround((float)a.g + ((float)b.g - a.g) * t),
                 (Uint8)std::lround((float)a.b + ((float)b.b - a.b) * t),
                 (Uint8)std::lround((float)a.a + ((float)b.a - a.a) * t)};
}
static Color withA(Color c, int a) { c.a = (Uint8)std::clamp(a, 0, 255); return c; }

// ---- Animation / icon / gradient helpers ----
static float easeOut(float t) { t = std::clamp(t, 0.f, 1.f); return 1.f - (1.f - t) * (1.f - t) * (1.f - t); }

static float animTo(PanelGfx& g, const std::string& key, float target, float speed = 12.f, float init = 0.f) {
    auto it = g.anim.find(key);
    if (it == g.anim.end()) {
        if (g.anim.size() >= 512) {
            const uint64_t cutoff = g.frame > 180 ? g.frame - 180 : 0;
            for (auto aIt = g.anim.begin(); aIt != g.anim.end();) {
                if (aIt->second.second < cutoff) aIt = g.anim.erase(aIt);
                else ++aIt;
            }
            if (g.anim.size() >= 512) g.anim.clear();
        }
        it = g.anim.emplace(key, std::make_pair(init, g.frame)).first;
    }
    it->second.second = g.frame;
    it->second.first += (target - it->second.first) * std::min(1.f, g.dt * speed);
    if (std::fabs(target - it->second.first) < 0.001f) it->second.first = target;
    return it->second.first;
}

static void iconG(PanelGfx& g, int id, float cx, float cy, float size, Color col, float am = 1.f,
                  float sw = 2.f, float angleDeg = 0.f) {
    OnlineTest::Gfx::drawIcon(g.ren, id, cx * g.sc, cy * g.sc, size * g.sc, col.r, col.g, col.b,
                              (Uint8)std::clamp(col.a * am * g.amul, 0.f, 255.f), sw, angleDeg);
}

static void gradG(PanelGfx& g, float x, float y, float w, float h, float r, Color top, Color bot, float am) {
    if (w <= 0.f || h <= 0.f) return;
    float k = am * g.amul;
    OnlineTest::Gfx::gradRoundedPx(g.ren, x * g.sc, y * g.sc, w * g.sc, h * g.sc, r * g.sc,
                                   top.r, top.g, top.b, (Uint8)std::clamp(top.a * k, 0.f, 255.f),
                                   bot.r, bot.g, bot.b, (Uint8)std::clamp(bot.a * k, 0.f, 255.f));
}

static void labelIconG(PanelGfx& g, SDL_FRect r, const std::string& s, Wt wt, float sz, Color col, int iconId,
                       float isz, bool iconRight = true, float nudge = 0.f) {
    float w = tw(g, s, wt, sz), gap = 7.f, total = w + gap + isz;
    float sx = r.x + (r.w - total) * 0.5f, ty = r.y + (r.h - fh(g, wt, sz)) * 0.5f - 0.5f;
    if (iconRight) {
        drawT(g, s, sx, ty, wt, sz, col);
        iconG(g, iconId, sx + w + gap + isz * 0.5f + nudge, r.y + r.h * 0.5f, isz, col, 1.f, 2.2f);
    } else {
        iconG(g, iconId, sx + isz * 0.5f, r.y + r.h * 0.5f, isz, col, 1.f, 2.2f);
        drawT(g, s, sx + isz + gap, ty, wt, sz, col);
    }
}

static float drawChip(PanelGfx& g, const std::string& text, float x, float y, Color accent, bool filled, int iconId = -1) {
    float sz = 9.f;
    float iw = iconId >= 0 ? 13.f : 0.f;
    float w = tw(g, text, SEMI, sz) + 17.f + iw, h = 22.f;
    fillRR(g, x, y, w, h, 7.f, filled ? blendC(rgb(0x222E4A), accent, 0.22f) : rgb(0x182137));
    strokeRR(g, x, y, w, h, 7.f, 1.f, withA(filled ? accent : rgb(0x7F99C4), filled ? 170 : 90));
    float tx = x + 8.5f;
    if (iconId >= 0) {
        iconG(g, iconId, x + 8.5f + 5.f, y + h * 0.5f, 11.f, filled ? accent : blendC(accent, rgb(0xC3D2E8), 0.5f), 1.f, 2.2f);
        tx += iw;
    }
    drawT(g, text, tx, y + (h - fh(g, SEMI, sz)) * 0.5f - 0.5f, SEMI, sz,
          filled ? accent : rgb(0xC3D2E8));
    return w;
}

static void drawSidebarGlyph(PanelGfx& g, int kind, float cx, float cy, Color col, float size = 20.f, float ang = 0.f) {
    using namespace OnlineTest::Gfx;
    static const int kMap[8] = {IC_RADIO, IC_PLUS, IC_POWER, IC_RADIO, IC_USERS, IC_ARROW_RIGHT, IC_REFRESH, IC_GRID};
    if (kind < 0 || kind > 7) return;
    iconG(g, kMap[kind], cx, cy, size, col, 1.f, 2.f, ang);
}

static void drawJoinButton(PanelGfx& g, SDL_FRect b, Color accent, bool hover, int idx,
                           int actionMode /* 0 = JOIN, 1 = REVIEW, 2 = OPEN, 3 = ANALYSIS */) {
    bool goldBtn = (actionMode == 0 && accent.r > 200 && accent.g > 150);
    float ha = animTo(g, "join.h" + std::to_string(idx), hover ? 1.f : 0.f, 14.f);
    Color fill = (actionMode == 1)
                     ? blendC(rgb(0x1E9E73), rgb(0x27C48F), ha)
                     : ((actionMode == 3)
                            ? blendC(rgb(0x6C4CE0), rgb(0x8262F5), ha)
                            : (goldBtn ? blendC(rgb(0xE5AB2E), rgb(0xF2B530), ha) : blendC(rgb(0x2E76E8), rgb(0x3982F7), ha)));
    Color ink = goldBtn ? rgb(0x1A1304) : PUREW;
    const char* lbl = (actionMode == 1) ? "REVIEW"
                    : ((actionMode == 2) ? "OPEN"
                    : ((actionMode == 3) ? "ANALYSIS" : "JOIN"));
    fillRR(g, b.x, b.y, b.w, b.h, 11.f, fill);
    labelIconG(g, b, lbl, BOLD, 11.f, ink, OnlineTest::Gfx::IC_ARROW_RIGHT, 15.f, true, 3.f * ha);
}

static void drawTestCard(PanelGfx& g, const OnlineTest::RoomInfo& r, SDL_FRect rc, bool compact, int idx) {
    bool live = (r.settings.roomMode == "live");
    bool liveAnalysis = (live && r.isCreator);
    bool reviewReady = (!live && (r.iCompleted || r.effectiveCompleted));
    bool resumeRunning = (!live && !reviewReady && r.status == OnlineTest::RoomStatus::Running && r.iJoined);
    Color accent = live ? GOLD : (reviewReady ? GREEN : ROOMACC);
    bool hov = ptIn(rc, g.mx, g.my);
    float ha = animTo(g, "card.h" + std::to_string(idx), hov ? 1.f : 0.f, 12.f);
    float e = easeOut((g.tAnim - 0.05f - (float)idx * 0.07f) / 0.42f);
    g.amul = e;
    rc.y += (1.f - e) * 16.f - ha * 2.f;

    float pulse = 0.5f + 0.5f * std::sin(g.tAnim * 3.f + (float)idx);
    shadowRR(g, rc.x, rc.y, rc.w, rc.h, 16.f, 6.f, 14.f, BLACK, 0.28f + 0.12f * ha);

    Color topC = live ? blendC(rgb(0x20283A), GOLD, 0.04f + 0.05f * ha) : blendC(rgb(0x1E2944), ROOMACC, 0.05f + 0.07f * ha);
    Color botC = live ? blendC(rgb(0x151A26), GOLD, 0.02f + 0.03f * ha) : blendC(rgb(0x141C30), ROOMACC, 0.02f + 0.04f * ha);
    gradG(g, rc.x, rc.y, rc.w, rc.h, 16.f, topC, botC);
    // Hover glow stays strictly inside the rounded card perimeter (zero bleed).
    if (ha > 0.01f) {
        fillRR(g, rc.x + 1.f, rc.y + 1.f, rc.w - 2.f, rc.h - 2.f, 15.f,
               withA(accent, (int)((live ? 12 : 16) * ha)));
    }
    strokeRR(g, rc.x, rc.y, rc.w, rc.h, 16.f, 1.1f,
             withA(accent, live ? (int)(95 + 90 * ha) : (int)(80 + 100 * ha)));
    hGrad(g, rc.x + 16.f, rc.y + 1.5f, rc.w - 32.f, 1.f, withA(accent, live ? 80 : 60), withA(accent, 0));
    // left accent rail
    fillRR(g, rc.x + 1.f, rc.y + rc.h * 0.28f, 3.f, rc.h * 0.44f, 1.5f, withA(accent, (int)(120 + 100 * ha)));

    std::string hostDisp = r.hostName.empty() ? "Host" : r.hostName;
    float av = compact ? 42.f : 46.f;
    float ax = rc.x + 20.f, ay = rc.y + (rc.h - av) * 0.5f;
    // avatar: breathing ring + gradient disc
    float ringR = av * 0.5f + 4.f + 1.5f * pulse;
    strokeRR(g, ax + av * 0.5f - ringR, ay + av * 0.5f - ringR, ringR * 2.f, ringR * 2.f, ringR, 1.2f,
             withA(accent, live ? (int)(40 + 50 * pulse) : (int)(30 + 40 * pulse + 60 * ha)));
    gradG(g, ax, ay, av, av, av * 0.5f, live ? rgb(0x4A3812) : rgb(0x1E4C95), live ? rgb(0x241B08) : rgb(0x202F50));
    strokeRR(g, ax, ay, av, av, av * 0.5f, 1.4f, withA(accent, live ? 200 : 180));
    std::string ini = firstUtf8Initial(hostDisp);
    drawC(g, ini, SDL_FRect{ax, ay, av, av}, BOLD, compact ? 17.f : 18.f, live ? GOLD : rgb(0xC7DEFF));

    float tx = ax + av + 16.f;
    float jbW = compact ? (liveAnalysis ? 108.f : 96.f) : (liveAnalysis ? 120.f : 112.f);
    float jbH = compact ? 38.f : 42.f;
    float jbX = rc.x + rc.w - jbW - 18.f;
    float jbY = rc.y + (rc.h - jbH) * 0.5f;
    float nameSz = compact ? 14.5f : 16.f;
    float badgeReserve = 0.f;
    if (live) {
        badgeReserve = 56.f;
        if (r.joinedCount > 0) badgeReserve += 6.f + 34.f + tw(g, std::to_string(r.joinedCount), BOLD, 9.f);
    } else if (reviewReady) {
        badgeReserve = 22.f + tw(g, "COMPLETED", BOLD, 8.5f);
        if (r.joinedCount > 0) badgeReserve += 6.f + 34.f + tw(g, std::to_string(r.joinedCount), BOLD, 9.f);
    } else if (resumeRunning) {
        badgeReserve = 22.f + tw(g, "RUNNING", BOLD, 8.5f);
    } else if (r.joinedCount > 0) {
        badgeReserve = 34.f + tw(g, std::to_string(r.joinedCount), BOLD, 9.f);
    }
    float nameMax = std::max(40.f, jbX - tx - (badgeReserve > 0.f ? badgeReserve + 18.f : 10.f));
    std::string nameS = clipT(g, OnlineTest::displayTestName(r.settings, hostDisp), BOLD, nameSz, nameMax);
    float nameY = rc.y + (compact ? 13.f : 15.f);
    drawT(g, nameS, tx, nameY, BOLD, nameSz, PUREW);

    // status tag next to the name: LIVE (live), COMPLETED / RUNNING (room), or joined count
    {
        float nw = tw(g, nameS, BOLD, nameSz);
        const float ph = 20.f;
        float px = tx + nw + 10.f, py = nameY + (fh(g, BOLD, nameSz) - ph) * 0.5f;
        if (live) {
            const float tagSz = 10.2f;
            float pw = 24.f + tw(g, "LIVE", BOLD, tagSz);
            if (px + pw < jbX - 8.f) {
                fillRR(g, px, py, pw, ph, ph * 0.5f, rgb(0x2A0F11));
                strokeRR(g, px, py, pw, ph, ph * 0.5f, 1.f, rgb(0xF74D5B, 170));
                radialGlow(g, px + 11.f, py + ph * 0.5f, 8.f, rgb(0xF73E4E, (int)(40 + 90 * pulse)));
                fillRR(g, px + 8.f, py + ph * 0.5f - 3.f, 6.f, 6.f, 3.f, rgb(0xF73E4E));
                drawT(g, "LIVE", px + 18.f, py + (ph - fh(g, BOLD, tagSz)) * 0.5f, BOLD, tagSz, rgb(0xFF848E));
                px += pw + 6.f;
            }
            if (r.joinedCount > 0) {
                std::string jc = std::to_string(r.joinedCount);
                float uw = 34.f + tw(g, jc, BOLD, 10.5f);
                if (px + uw < jbX - 8.f) {
                    fillRR(g, px, py, uw, ph, ph * 0.5f, rgb(0x261F10));
                    strokeRR(g, px, py, uw, ph, ph * 0.5f, 1.f, withA(GOLD, 120));
                    iconG(g, OnlineTest::Gfx::IC_USERS, px + 13.f, py + ph * 0.5f, 13.f, GOLD, 1.f, 2.3f);
                    drawT(g, jc, px + 23.f, py + (ph - fh(g, BOLD, 10.5f)) * 0.5f, BOLD, 10.5f, rgb(0xFFE7B0));
                }
            }
        } else if (reviewReady) {
            const char* tag = "COMPLETED";
            float pw = 22.f + tw(g, tag, BOLD, 10.f);
            if (px + pw < jbX - 8.f) {
                fillRR(g, px, py, pw, ph, ph * 0.5f, rgb(0x0E3A2A));
                strokeRR(g, px, py, pw, ph, ph * 0.5f, 1.f, withA(GREEN, 175));
                drawC(g, tag, SDL_FRect{px, py, pw, ph}, BOLD, 10.f, GREEN);
                px += pw + 6.f;
            }
            if (r.joinedCount > 0) {
                std::string jc = std::to_string(r.joinedCount);
                float uw = 34.f + tw(g, jc, BOLD, 10.5f);
                if (px + uw < jbX - 8.f) {
                    fillRR(g, px, py, uw, ph, ph * 0.5f, rgb(0x1E2A47));
                    strokeRR(g, px, py, uw, ph, ph * 0.5f, 1.f, withA(ROOMACC, 130));
                    iconG(g, OnlineTest::Gfx::IC_USERS, px + 13.f, py + ph * 0.5f, 13.f, rgb(0x8CB8FF), 1.f, 2.3f);
                    drawT(g, jc, px + 23.f, py + (ph - fh(g, BOLD, 10.5f)) * 0.5f, BOLD, 10.5f, rgb(0xC7DEFF));
                }
            }
        } else if (resumeRunning) {
            const char* tag = "RUNNING";
            float pw = 22.f + tw(g, tag, BOLD, 10.f);
            if (px + pw < jbX - 8.f) {
                fillRR(g, px, py, pw, ph, ph * 0.5f, rgb(0x1E3057));
                strokeRR(g, px, py, pw, ph, ph * 0.5f, 1.f, withA(GOLD, 165));
                drawC(g, tag, SDL_FRect{px, py, pw, ph}, BOLD, 10.f, GOLD);
            }
        } else if (r.joinedCount > 0) {
            std::string jc = std::to_string(r.joinedCount);
            float pw = 34.f + tw(g, jc, BOLD, 10.5f);
            if (px + pw < jbX - 8.f) {
                fillRR(g, px, py, pw, ph, ph * 0.5f, rgb(0x1E2A47));
                strokeRR(g, px, py, pw, ph, ph * 0.5f, 1.f, withA(ROOMACC, 130));
                iconG(g, OnlineTest::Gfx::IC_USERS, px + 13.f, py + ph * 0.5f, 13.f, rgb(0x8CB8FF), 1.f, 2.3f);
                drawT(g, jc, px + 23.f, py + (ph - fh(g, BOLD, 10.5f)) * 0.5f, BOLD, 10.5f, rgb(0xC7DEFF));
            }
        }
    }

    float chipY = rc.y + (compact ? 42.f : 47.f);
    float chipX = tx;
    auto tryChip = [&](const std::string& txt, int ic) {
        float cw = tw(g, txt, SEMI, 9.5f) + 18.f + 14.f;
        if (chipX + cw > jbX - 8.f) return;
        chipX += drawChip(g, txt, chipX, chipY, accent, false, ic) + 6.f;
    };
    tryChip(r.settings.language == "hi" ? "HINDI" : "ENGLISH", OnlineTest::Gfx::IC_GLOBE);
    if (OnlineTest::sessionCount(r.settings) > 1)
        tryChip(std::to_string(OnlineTest::sessionDurationMin(r.settings, 0)) + "+" +
                std::to_string(OnlineTest::sessionDurationMin(r.settings, 1)) + " MIN", OnlineTest::Gfx::IC_TIMER);
    else
        tryChip(std::to_string(std::clamp(r.settings.durationMin, 1, 20)) + " MIN", OnlineTest::Gfx::IC_TIMER);
    tryChip(r.settings.useBackspace ? "BACKSPACE" : "NO BS", OnlineTest::Gfx::IC_DELETE);

    const int actionMode = liveAnalysis ? 3 : (reviewReady ? 1 : (resumeRunning ? 2 : 0));
    drawJoinButton(g, SDL_FRect{jbX, jbY, jbW, jbH}, accent, hov, idx, actionMode);
    g.amul = 1.f;
}

// ---- Reusable Framed Arena for Active Tests / Live Tests / Created Rooms ----
static void drawCreatedRoomsBox(PanelGfx& g, float x, float y, float w, float h, int cols, float titleSz,
                                const char* modeFilter = "room") {
    HubState& st = S();
    std::string modeStr = modeFilter ? modeFilter : "all";
    bool allMode = (modeStr == "all");
    bool liveMode = (modeStr == "live");
    bool roomMode = (modeStr == "room");
    auto& shown = st.shownRoomIdx;
    shown.clear();
    shown.reserve(st.liveRooms.size());
    for (size_t i = 0; i < st.liveRooms.size(); ++i) {
        const auto& rr = st.liveRooms[i];
        const bool isLive = (rr.settings.roomMode == "live");
        if (allMode || (liveMode ? isLive : !isLive)) shown.push_back(i);
    }
    Color accent = liveMode ? GOLD : (roomMode ? ROOMACC : CYAN);
    bool wide = (w > 620.f);

    // Title row: big section heading + subtle count pill
    {
        const char* title = allMode ? "LIVE ROOMS & TESTS" : (liveMode ? "LIVE TESTS" : "ROOMS");
        float tsz = titleSz > 0.f ? titleSz : 21.f;
        drawT(g, title, x, y - 2.f, BOLD, tsz, PUREW);
        float titleW = tw(g, title, BOLD, tsz);
        std::string cnt = std::to_string(shown.size()) + (shown.size() == 1 ? " TEST" : " TESTS");
        float pw = tw(g, cnt, BOLD, 10.8f) + 24.f;
        float px = x + titleW + 12.f, py = y + 3.f;
        fillRR(g, px, py, pw, 24.f, 12.f, rgb(0x172036));
        strokeRR(g, px, py, pw, 24.f, 12.f, 1.f, withA(rgb(0x86A2CF), 105));
        drawC(g, cnt, SDL_FRect{px, py, pw, 24.f}, BOLD, 10.8f, rgb(0xB9C9E0));
    }

    float contentTop = y + 40.f;
    if (!shown.empty() && st.lobbyHasError && st.lobbyIsNetError) {
        float bh = 36.f;
        boxRR(g, x, contentTop, w, bh, 11.f, 1.2f, withA(RED, 195), rgb(0x3B1118, 225));
        float rbW = 76.f, rbH = 26.f;
        SDL_FRect rb{x + w - rbW - 6.f, contentTop + (bh - rbH) * 0.5f, rbW, rbH};
        bool rh = ptIn(rb, g.mx, g.my);
        fillRR(g, rb.x, rb.y, rb.w, rb.h, 8.f, rh ? rgb(0x3B82F6) : rgb(0x2563EB));
        drawC(g, "Retry", rb, BOLD, 10.5f, PUREW);
        addHit(g, rb, [] { refreshLobby(false); });
        drawT(g, clipT(g, "No internet connection — showing saved list", SEMI, 11.5f, std::max(40.f, rb.x - x - 20.f)),
              x + 14.f, contentTop + (bh - fh(g, SEMI, 11.5f)) * 0.5f, SEMI, 11.5f, rgb(0xFFD2D7));
        contentTop += bh + 10.f;
    }
    SDL_FRect vp{x, contentTop, w, std::max(80.f, y + h - contentTop)};
    g.scrollY = std::clamp(g.scrollY, 0.f, std::max(0.f, g.contentH - vp.h));
    clipR(g, vp);
    g.hasClip = true;
    g.hitClip = vp;

    float origin = vp.y - g.scrollY;
    if (shown.empty() && st.lobbyHasError) {
        bool big = wide;
        float cw2 = big ? std::min(560.f, vp.w - 32.f) : vp.w - 24.f;
        float ch2 = big ? 248.f : 212.f;
        float cx2 = vp.x + (vp.w - cw2) * 0.5f;
        float cy2 = vp.y + std::max(0.f, (vp.h - ch2) * 0.42f);

        radialGlow(g, cx2 + cw2 * 0.5f, cy2 + ch2 * 0.40f, cw2 * 0.48f, withA(RED, 28));
        shadowRR(g, cx2, cy2, cw2, ch2, 18.f, 8.f, 18.f, BLACK, 0.34f);
        gradG(g, cx2, cy2, cw2, ch2, 18.f, rgb(0x1E1522), rgb(0x101320));
        strokeRR(g, cx2, cy2, cw2, ch2, 18.f, 1.35f, withA(RED, 165));
        hGrad(g, cx2 + 24.f, cy2 + 1.5f, cw2 - 48.f, 1.3f, withA(RED, 180), withA(RED, 0));

        float icx = cx2 + cw2 * 0.5f, icy = cy2 + (big ? 58.f : 48.f);
        float ib = big ? 50.f : 42.f;
        gradG(g, icx - ib * 0.5f, icy - ib * 0.5f, ib, ib, ib * 0.30f, rgb(0xF76874), rgb(0xC92A38));
        iconG(g, OnlineTest::Gfx::IC_X, icx, icy, big ? 24.f : 20.f, PUREW, 1.f, 2.8f);

        const char* et = st.lobbyIsNetError ? "NO INTERNET CONNECTION" : "COULDN'T LOAD TESTS";
        std::string es = st.lobbyIsNetError ? "Check your internet connection and try again."
                                            : (st.lobbyErrorMsg.empty() ? "Please try again." : st.lobbyErrorMsg);
        drawC(g, clipT(g, et, BOLD, big ? 17.f : 14.5f, cw2 - 28.f),
              SDL_FRect{cx2 + 14.f, cy2 + (big ? 102.f : 84.f), cw2 - 28.f, 26.f}, BOLD, big ? 17.f : 14.5f, rgb(0xFF9EA7));
        drawC(g, clipT(g, es, MED, big ? 12.5f : 11.f, cw2 - 32.f),
              SDL_FRect{cx2 + 16.f, cy2 + (big ? 132.f : 110.f), cw2 - 32.f, 22.f}, MED, big ? 12.5f : 11.f, GREY);

        float rbW = 148.f, rbH = 40.f;
        SDL_FRect rb{cx2 + (cw2 - rbW) * 0.5f, cy2 + (big ? 172.f : 148.f), rbW, rbH};
        bool rh = ptIn(rb, g.mx, g.my);
        float ra = animTo(g, "cta.retry", rh ? 1.f : 0.f, 14.f);
        fillRR(g, rb.x, rb.y, rb.w, rb.h, 12.f, blendC(rgb(0x2E76E8), PUREW, 0.12f * ra));
        labelIconG(g, rb, "Retry", BOLD, 13.f, PUREW, OnlineTest::Gfx::IC_REFRESH, 15.f, false);
        addHit(g, rb, [] { refreshLobby(false); });
        g.contentH = vp.h;
    } else if (shown.empty()) {
        bool big = wide;
        float cw2 = big ? std::min(600.f, vp.w - 40.f) : vp.w - 24.f;
        float ch2 = big ? 262.f : 206.f;
        float cx2 = vp.x + (vp.w - cw2) * 0.5f;
        float cy2 = vp.y + std::max(0.f, (vp.h - ch2) * 0.42f);

        float ent = easeOut((g.tAnim - 0.05f) / 0.5f);
        g.amul = ent;
        cy2 += (1.f - ent) * 14.f;

        radialGlow(g, cx2 + cw2 * 0.5f, cy2 + ch2 * 0.42f, cw2 * 0.5f, withA(accent, 30));
        shadowRR(g, cx2, cy2, cw2, ch2, 18.f, 8.f, 18.f, BLACK, 0.34f);
        gradG(g, cx2, cy2, cw2, ch2, 18.f, rgb(0x16213A), rgb(0x0D1426));
        strokeRR(g, cx2, cy2, cw2, ch2, 18.f, 1.35f, withA(rgb(0x7FA3DC), 140));
        hGrad(g, cx2 + 24.f, cy2 + 1.5f, cw2 - 48.f, 1.3f, withA(accent, 150), withA(accent, 0));

        float icx = cx2 + cw2 * 0.5f, icy0 = cy2 + (big ? 62.f : 50.f);
        float bob = std::sin(g.tAnim * 1.7f) * 3.f;
        float icy = icy0 + bob;
        float ringBase = big ? 15.f : 12.f;
        for (int i = 0; i < 3; ++i) {              // expanding radar rings
            float ph = std::fmod(g.tAnim * 0.45f + (float)i / 3.f, 1.f);
            float rr2 = ringBase * (0.9f + ph * 3.2f);
            strokeRR(g, icx - rr2, icy0 - rr2, rr2 * 2.f, rr2 * 2.f, rr2, 1.2f, withA(accent, (int)((1.f - ph) * 85.f)));
        }
        radialGlow(g, icx, icy, big ? 52.f : 40.f, withA(accent, 62));
        float ib = big ? 52.f : 42.f;
        Color tileTop = allMode ? rgb(0x38B9F5) : (liveMode ? rgb(0xF7BB38) : rgb(0x4D8EF7));
        Color tileBot = allMode ? rgb(0x2791C2) : (liveMode ? rgb(0xE0A72D) : rgb(0x2B6CD6));
        gradG(g, icx - ib * 0.5f, icy - ib * 0.5f, ib, ib, ib * 0.30f, tileTop, tileBot);
        gradG(g, icx - ib * 0.5f + 1.5f, icy - ib * 0.5f + 1.5f, ib - 3.f, ib - 3.f, ib * 0.27f,
              rgb(0xFFFFFF, 40), rgb(0xFFFFFF, 0));
        drawSidebarGlyph(g, allMode ? 7 : (liveMode ? 3 : 4), icx, icy, PUREW, big ? 26.f : 21.f);

        const char* et = allMode ? "NO ACTIVE TESTS YET" : (liveMode ? "NO LIVE TESTS ON AIR" : "NO ROOMS YET");
        const char* es = allMode ? "Publish a Live Test or create a Room to get started."
                                 : (liveMode ? "Publish a test - players join by entering their name."
                                             : "Create a room from the config panel.");
        drawC(g, et, SDL_FRect{cx2, cy2 + (big ? 108.f : 88.f), cw2, 26.f}, BOLD, big ? 17.f : 14.5f, PUREW);
        drawC(g, es, SDL_FRect{cx2, cy2 + (big ? 136.f : 112.f), cw2, 22.f}, MED, big ? 12.5f : 11.f, GREY);

        auto ctaBtn = [&](SDL_FRect cta, const char* label, Color fill, Color ink, const std::string& key,
                          std::function<void()> fn) {
            bool chov = ptIn(cta, g.mx, g.my);
            float ca = animTo(g, "cta." + key, chov ? 1.f : 0.f, 14.f);
            fillRR(g, cta.x, cta.y, cta.w, cta.h, 12.f, blendC(fill, PUREW, 0.12f * ca));
            labelIconG(g, cta, label, BOLD, 12.5f, ink, OnlineTest::Gfx::IC_ARROW_RIGHT, 16.f, true, 3.f * ca);
            addHit(g, cta, std::move(fn));
        };
        if (big && allMode) {
            float bw = 184.f, cgap = 12.f;
            float bx = cx2 + (cw2 - (bw * 2.f + cgap)) * 0.5f, byy = cy2 + 172.f;
            ctaBtn(SDL_FRect{bx, byy, bw, 40.f}, "Create Live Test", rgb(0xE5AB2E), rgb(0x1A1304), "live",
                   [] { openCreateTab(HubTab::CreateLiveTest); });
            ctaBtn(SDL_FRect{bx + bw + cgap, byy, bw, 40.f}, "Create Room", rgb(0x2E76E8), PUREW, "room",
                   [] { openCreateTab(HubTab::CreateRoom); });
        } else if (big && liveMode) {
            ctaBtn(SDL_FRect{cx2 + (cw2 - 210.f) * 0.5f, cy2 + 172.f, 210.f, 40.f}, "Publish Live Test",
                   rgb(0xE5AB2E), rgb(0x1A1304), "pub", [] { openCreateTab(HubTab::CreateLiveTest); });
        }
        g.amul = 1.f;
        g.contentH = vp.h;
    } else {
        float gap = 18.f;
        float cardW = (vp.w - (cols - 1) * gap) / cols;
        float cardH = 92.f;
        for (size_t i = 0; i < shown.size(); ++i) {
            const auto& r = st.liveRooms[shown[i]];
            int colIdx = (int)(i % (size_t)cols);
            float rx = vp.x + colIdx * (cardW + gap);
            float ry = origin + (float)(i / (size_t)cols) * (cardH + gap);
            if (ry + cardH < vp.y - 4.f || ry > vp.y + vp.h + 4.f) continue;  // viewport culling
            SDL_FRect rc{rx, ry, cardW, cardH};
            drawTestCard(g, r, rc, cols == 1, (int)i);

            std::string rid = r.roomId;
            bool isLiveTest = (r.settings.roomMode == "live");
            addHit(g, rc, [rid, isLiveTest] {
                for (const auto& rm : S().liveRooms) {
                    if (rm.roomId == rid) { joinOrOpenRoom(rm, isLiveTest); return; }
                }
            });
        }
        size_t rowsN = (shown.size() + cols - 1) / cols;
        g.contentH = (float)rowsN * (cardH + gap) - gap;
    }

    g.hasClip = false;
    SDL_SetRenderClipRect(g.ren, nullptr);
}

static void drawChromeLeftAndTop(PanelGfx& g, const Layout& l) {
    HubState& st = S();
    const float W = g.W, H = g.H;
    const float HH = l.hdrH;
    int liveCount = 0, roomCount = 0;
    for (const auto& rr : st.liveRooms) {
        std::string md = rr.settings.roomMode.empty() ? std::string("room") : rr.settings.roomMode;
        if (md == "live") ++liveCount; else ++roomCount;
    }

    // ---- Animated deep-space background ----
    gradBg(g, BG1, BG0);
    radialGlow(g, 180.f + std::sin(g.tAnim * 0.22f) * 70.f, 110.f, 300.f, rgb(0x317DF7, 32));
    radialGlow(g, W - 180.f + std::cos(g.tAnim * 0.18f) * 60.f, H - 110.f, 340.f, rgb(0x8359F7, 28));
    radialGlow(g, W * 0.56f, H * 0.72f, 360.f, rgb(0x6C39F7, 16));
    for (int i = 0; i < 28; ++i) {
        float sx = std::fmod(i * 173.7f + g.tAnim * (4.f + (i % 5) * 2.f), W + 40.f) - 20.f;
        float sy = HH + std::fmod(i * 97.3f, std::max(20.f, H - HH - 20.f)) + 8.f;
        float twk = 0.5f + 0.5f * std::sin(g.tAnim * 1.25f + i * 1.7f);
        SDL_SetRenderDrawColor(g.ren, 199, 222, 255, (Uint8)(20 + 42 * twk));
        SDL_FRect star{sx * g.sc, sy * g.sc, 1.6f * g.sc, 1.6f * g.sc};
        SDL_RenderFillRect(g.ren, &star);
    }

    // ---- Top header band ----
    gradG(g, 0.f, 0.f, W, HH, 0.f, rgb(0x18223A, 242), rgb(0x0F1626, 242));
    hGrad(g, 0.f, 0.f, W, 1.4f, withA(CYAN, 70), withA(VIOLET, 40));
    hGrad(g, 0.f, HH - 1.2f, W, 1.2f, withA(rgb(0x4F7FCC), 120), withA(rgb(0x8359F7), 90));
    {   // travelling highlight on the header rule
        float sweepX = -120.f + std::fmod(g.tAnim * 170.f, W + 240.f);
        SDL_FRect sr{0.f, HH - 2.f, W, 3.f};
        const bool had = SDL_RenderClipEnabled(g.ren);
        SDL_Rect old{0, 0, 0, 0};
        if (had) SDL_GetRenderClipRect(g.ren, &old);
        clipR(g, sr);
        hGrad(g, sweepX, HH - 2.f, 60.f, 2.f, withA(CYAN, 0), withA(CYAN, 230));
        hGrad(g, sweepX + 60.f, HH - 2.f, 60.f, 2.f, withA(CYAN, 230), withA(VIOLET, 0));
        SDL_SetRenderClipRect(g.ren, had ? &old : nullptr);
    }

    // ---- Portrait compact header + horizontal tab strip ----
    if (l.portrait) {
        const float padX = 16.f, rowH = 58.f;
        const float logoH = 32.f, logoW = logoH * st.logoAspect;
        const float logoX = padX, logoY = (rowH - logoH) * 0.5f;
        const float lp = 0.5f + 0.5f * std::sin(g.tAnim * 1.8f);
        radialGlow(g, logoX + logoW * 0.5f, logoY + logoH * 0.5f, 28.f, withA(CYAN, (int)(22 + 26 * lp)));
        if (st.logoTex) {
            SDL_FRect dst{std::round(logoX * g.sc), std::round(logoY * g.sc), logoW * g.sc, logoH * g.sc};
            SDL_RenderTexture(g.ren, st.logoTex, nullptr, &dst);
        } else {
            gradG(g, logoX, logoY, logoW, logoH, 9.f, rgb(0x39528A), rgb(0x182138));
            strokeRR(g, logoX, logoY, logoW, logoH, 9.f, 1.3f, withA(CYAN, 170));
            drawC(g, "TM", SDL_FRect{logoX, logoY, logoW, logoH}, BOLD, 13.f, CYAN);
        }

        // Right-hand avatar (lobby refresh now runs automatically in the background).
        const float av = 30.f, ax = W - padX - av, ay = (rowH - av) * 0.5f;
        const float titleSz = 17.5f, titleX = logoX + logoW + 8.f;
        const float titleW = tw(g, "TYPING MAESTRO", BOLD, titleSz);
        const float pillSz = 10.f, liveW = 28.f + tw(g, "LIVE", BOLD, pillSz);
        const float pillX = titleX + titleW + 8.f;
        const bool showPill = (pillX + liveW <= ax - 8.f);
        const float titleMax = std::max(30.f, (showPill ? pillX - 8.f : ax - 8.f) - titleX);
        drawT(g, clipT(g, "TYPING MAESTRO", BOLD, titleSz, titleMax), titleX,
              (rowH - fh(g, BOLD, titleSz)) * 0.5f, BOLD, titleSz, PUREW);
        if (showPill) {
            const float ph2 = 22.f, py = (rowH - ph2) * 0.5f;
            const float bl = 0.5f + 0.5f * std::sin(g.tAnim * 4.f);
            shadowRR(g, pillX, py, liveW, ph2, ph2 * 0.5f, 0.f, 8.f, rgb(0xF5B731), 0.20f + 0.12f * bl);
            fillRR(g, pillX, py, liveW, ph2, ph2 * 0.5f, rgb(0x1E1708));
            strokeRR(g, pillX, py, liveW, ph2, ph2 * 0.5f, 1.1f, rgb(0xF5B731));
            radialGlow(g, pillX + 12.f, py + ph2 * 0.5f, 9.f, rgb(0xF73E4E, (int)(40 + 100 * bl)));
            fillRR(g, pillX + 9.f, py + ph2 * 0.5f - 3.f, 6.f, 6.f, 3.f, rgb(0xF73E4E));
            drawT(g, "LIVE", pillX + 20.f, py + (ph2 - fh(g, BOLD, pillSz)) * 0.5f, BOLD, pillSz, rgb(0xF7B931));
        }

        {
            std::string nm = st.playerName.empty() ? "Maestro" : st.playerName;
            std::string ini = firstUtf8Initial(nm);
            float ap = 0.5f + 0.5f * std::sin(g.tAnim * 2.f);
            radialGlow(g, ax + av * 0.5f, rowH * 0.5f, 22.f, withA(ROOMACC, (int)(26 + 24 * ap)));
            gradG(g, ax, ay, av, av, av * 0.5f, rgb(0x5895F7), rgb(0x2A69D0));
            drawC(g, ini, SDL_FRect{ax, ay, av, av}, BOLD, 13.f, PUREW);
        }

        // Navigation tabs along row 2 (>=44dp touch targets), with a compact Quit button on the right.
        const float tabY = 64.f, tabH = 44.f, quitW = 44.f, gap = 6.f;
        const float quitX = W - padX - quitW;
        const float tabsAvail = W - 2.f * padX - quitW - 8.f;
        struct PTab {
            const char* label; Color acc, tTop, tBot; int glyph; int badge; bool active; std::function<void()> fn;
        };
        PTab tabs[3] = {
            {"Active Tests", CYAN, rgb(0x3ABCF7), rgb(0x2791C2), 7, liveCount + roomCount,
             st.activeTab == HubTab::LiveTest, [] { openLiveTab(); }},
            {"Live Test", rgb(0xF7B931), rgb(0xF7C048), rgb(0xE0A72D), 3, liveCount,
             st.activeTab == HubTab::CreateLiveTest, [] { openCreateTab(HubTab::CreateLiveTest); }},
            {"Room", ROOMACC, rgb(0x5A96F7), rgb(0x2B6CD6), 4, roomCount,
             st.activeTab == HubTab::CreateRoom, [] { openCreateTab(HubTab::CreateRoom); }},
        };
        float nat[3], sumNat = 0.f;
        for (int i = 0; i < 3; ++i)
            nat[i] = 8.f + 16.f + 5.f + tw(g, tabs[i].label, SEMI, 11.f) + 4.f + 17.f + 6.f;
        const float body = tabsAvail - 2.f * gap;
        float k = 1.f, extra = 0.f;
        sumNat = nat[0] + nat[1] + nat[2];
        if (sumNat > body) k = body / sumNat;
        else extra = (body - sumNat) / 3.f;
        float tx = padX;
        for (int i = 0; i < 3; ++i) {
            PTab& tb = tabs[i];
            float twd = nat[i] * k + extra;
            SDL_FRect rc{tx, tabY, twd, tabH};
            bool hov = ptIn(rc, g.mx, g.my);
            std::string key = std::to_string(i);
            float ha = animTo(g, "ptab.h" + key, hov ? 1.f : 0.f, 14.f);
            float aa = animTo(g, "ptab.a" + key, tb.active ? 1.f : 0.f, 10.f, tb.active ? 1.f : 0.f);
            Color base = blendC(rgb(0x141C2F), blendC(rgb(0x18223A), tb.acc, 0.08f), ha);
            Color fill = blendC(base, blendC(rgb(0x1C2741), tb.acc, 0.17f), aa);
            fillRR(g, rc.x, rc.y, rc.w, rc.h, 12.f, fill);
            if (aa > 0.01f) {
                gradG(g, rc.x + 1.f, rc.y + 1.f, rc.w - 2.f, rc.h - 2.f, 11.f,
                      withA(tb.acc, (int)(20 * aa)), withA(tb.acc, 0));
                hGrad(g, rc.x + 14.f, rc.y + 1.2f, rc.w - 28.f, 1.2f, withA(tb.acc, (int)(160 * aa)), withA(tb.acc, 0));
                fillRR(g, rc.x + 1.f, rc.y + rc.h * (0.5f - 0.2f * aa), 3.f, rc.h * 0.4f * aa, 1.5f, withA(tb.acc, (int)(235 * aa)));
            }
            Color ink = blendC(rgb(0xB9C9E0), PUREW, aa);
            const bool showBadge = (twd >= 98.f);
            const float bd = (twd < 118.f) ? 15.f : 17.f;
            drawSidebarGlyph(g, tb.glyph, rc.x + 15.f, rc.y + rc.h * 0.5f, ink, 14.5f);
            float labelX = rc.x + 28.f;
            float badgeCx = rc.x + rc.w - 6.f - bd * 0.5f;
            float labelMax = std::max(12.f, (showBadge ? (badgeCx - bd * 0.5f - 4.f) : (rc.x + rc.w - 6.f)) - labelX);
            drawT(g, clipT(g, tb.label, BOLD, 11.f, labelMax), labelX,
                  rc.y + (rc.h - fh(g, BOLD, 11.f)) * 0.5f - 0.5f, BOLD, 11.f, ink);
            if (showBadge) {
                float bx = badgeCx - bd * 0.5f, by = rc.y + (rc.h - bd) * 0.5f;
                fillRR(g, bx, by, bd, bd, bd * 0.5f, withA(tb.acc, (int)(14 + 42 * aa)));
                strokeRR(g, bx, by, bd, bd, bd * 0.5f, 1.1f, withA(blendC(rgb(0x9AADC6), tb.acc, aa), (int)(130 + 100 * aa)));
                drawC(g, std::to_string(tb.badge), SDL_FRect{bx, by, bd, bd}, BOLD, twd < 118.f ? 8.5f : 9.5f,
                      blendC(rgb(0xB9C9E0), PUREW, aa));
            }
            addHit(g, rc, tb.fn);
            tx += twd + gap;
        }
        {
            SDL_FRect qr{quitX, tabY, quitW, tabH};
            bool hov = ptIn(qr, g.mx, g.my);
            float ha = animTo(g, "ptab.hquit", hov ? 1.f : 0.f, 14.f);
            gradG(g, qr.x, qr.y, qr.w, qr.h, 12.f, blendC(rgb(0x2B1A24), rgb(0x3D1E28), ha),
                  blendC(rgb(0x1D141F), rgb(0x2A161F), ha));
            strokeRR(g, qr.x, qr.y, qr.w, qr.h, 12.f, 1.1f, withA(RED, (int)(120 + 100 * ha)));
            drawSidebarGlyph(g, 2, qr.x + qr.w * 0.5f, qr.y + qr.h * 0.5f, blendC(rgb(0xF76874), PUREW, ha), 17.f);
            addHit(g, qr, [] { close(); });
        }
        return;
    }

    // Landscape header with overlap guard when W < ~790
    {
        const bool compactBar = (HH < 68.f);
        const float rightEdge = W - (l.leftX < 20.f ? 16.f : 24.f);

        float logoH = compactBar ? 42.f : 50.f, logoW = logoH * st.logoAspect;
        float logoX = l.leftX, logoY = (HH - logoH) * 0.5f;
        float titleX = logoX + logoW + 12.f;
        float hTitleSz = compactBar ? 23.f : 27.f;
        float titleW = tw(g, "TYPING MAESTRO", BOLD, hTitleSz);
        float pillSz = 11.5f;
        float liveW = 36.f + tw(g, "LIVE", BOLD, pillSz);

        std::string nm = st.playerName.empty() ? "Maestro" : st.playerName;
        std::string ini = firstUtf8Initial(nm);
        float nameSz = 15.f;
        float rawNmW = std::min(tw(g, nm, SEMI, nameSz), 150.f);
        float leftNeed = titleX + titleW + 14.f + liveW + 16.f;
        float availNm = rightEdge - 50.f - leftNeed;
        bool showName = (W >= 720.f) && (availNm >= 40.f || rawNmW <= rightEdge - 50.f - (titleX + titleW + 16.f));
        float nmW = showName ? std::min(rawNmW, std::max(40.f, std::min(150.f, availNm > 0.f ? availNm : 96.f))) : 0.f;
        float totalW = 40.f + (showName ? (10.f + nmW) : 0.f);
        float ux = rightEdge - totalW;
        float leftLimit = ux - 16.f;

        float lp = 0.5f + 0.5f * std::sin(g.tAnim * 1.8f);
        radialGlow(g, logoX + logoW * 0.5f, logoY + logoH * 0.5f, 40.f, withA(CYAN, (int)(22 + 26 * lp)));
        if (st.logoTex) {
            SDL_FRect dst{std::round(logoX * g.sc), std::round(logoY * g.sc),
                          logoW * g.sc, logoH * g.sc};
            SDL_RenderTexture(g.ren, st.logoTex, nullptr, &dst);
        } else {
            gradG(g, logoX, logoY, logoW, logoH, 12.f, rgb(0x39528A), rgb(0x182138));
            strokeRR(g, logoX, logoY, logoW, logoH, 12.f, 1.4f, withA(CYAN, 170));
            drawC(g, "TM", SDL_FRect{logoX, logoY, logoW, logoH}, BOLD, 18.f, CYAN);
        }
        bool showLivePill = (titleX + titleW + 14.f + liveW <= leftLimit);
        float titleMax = std::max(40.f, (showLivePill ? (leftLimit - liveW - 14.f) : leftLimit) - titleX);
        std::string titleDrawn = clipT(g, "TYPING MAESTRO", BOLD, hTitleSz, titleMax);
        drawT(g, titleDrawn, titleX, (HH - fh(g, BOLD, hTitleSz)) * 0.5f, BOLD, hTitleSz, PUREW);
        if (showLivePill) {
            float px = titleX + tw(g, titleDrawn, BOLD, hTitleSz) + 14.f, py = (HH - 28.f) * 0.5f;
            float bl = 0.5f + 0.5f * std::sin(g.tAnim * 4.f);
            shadowRR(g, px, py, liveW, 28.f, 14.f, 0.f, 10.f, rgb(0xF5B731), 0.22f + 0.14f * bl);
            fillRR(g, px, py, liveW, 28.f, 14.f, rgb(0x1E1708));
            strokeRR(g, px, py, liveW, 28.f, 14.f, 1.3f, rgb(0xF5B731));
            radialGlow(g, px + 17.f, py + 14.f, 13.f, rgb(0xF73E4E, (int)(40 + 100 * bl)));
            fillRR(g, px + 13.f, py + 10.f, 8.f, 8.f, 4.f, rgb(0xF73E4E));
            drawT(g, "LIVE", px + 28.f, py + (28.f - fh(g, BOLD, pillSz)) * 0.5f, BOLD, pillSz, rgb(0xF7B931));
        }

        float ap = 0.5f + 0.5f * std::sin(g.tAnim * 2.f);
        radialGlow(g, ux + 20.f, HH * 0.5f, 28.f, withA(ROOMACC, (int)(26 + 24 * ap)));
        gradG(g, ux, HH * 0.5f - 20.f, 40.f, 40.f, 20.f, rgb(0x5895F7), rgb(0x2A69D0));
        drawC(g, ini, SDL_FRect{ux, HH * 0.5f - 20.f, 40.f, 40.f}, BOLD, 17.f, PUREW);
        if (showName) {
            drawT(g, clipT(g, nm, SEMI, nameSz, nmW), ux + 40.f + 10.f, (HH - fh(g, SEMI, nameSz)) * 0.5f, SEMI, nameSz, PUREW);
        }
    }

    // ---- Left sidebar panel ----
    const bool tabletCompact = !effectivePhoneMode(st, st.fw, st.fh);
    float divX = l.leftX + l.leftW + (tabletCompact ? 9.f : 12.f);
    gradG(g, 0.f, HH, divX, H - HH, 0.f, rgb(0x131B2F, 190), rgb(0x0D1320, 200));
    fillRR(g, divX, HH, 1.2f, H - HH, 0.f, withA(rgb(0x5D84C4), 60));

    {
        const float lblY = HH + (tabletCompact ? 12.f : (H < 640.f ? 14.f : 18.f));
        float lw = tw(g, "LOBBY", BOLD, tabletCompact ? 10.5f : 11.f);
        drawT(g, "LOBBY", l.leftX + 4.f, lblY, BOLD, tabletCompact ? 10.5f : 11.f, rgb(0x9BADC7));
        hGrad(g, l.leftX + 4.f + lw + 10.f, lblY + 6.5f, l.leftW - lw - 14.f, 1.f, withA(rgb(0x6D90C7), 90), withA(rgb(0x6D90C7), 0));
    }

    auto drawOptionCard = [&](int idx, float y, float h, const char* title, Color acc, Color tTop, Color tBot,
                              int glyphKind, bool active, int badge, bool showBadge, std::function<void()> fn) {
        SDL_FRect rc{l.leftX, y, l.leftW, h};
        bool hov = ptIn(rc, g.mx, g.my);
        std::string k = std::to_string(idx);
        float ha = animTo(g, "nav.h" + k, hov ? 1.f : 0.f, 14.f);
        float aa = animTo(g, "nav.a" + k, active ? 1.f : 0.f, 10.f, active ? 1.f : 0.f);

        Color base = blendC(rgb(0x141C2F), blendC(rgb(0x18223A), acc, 0.08f), ha);
        Color fill = blendC(base, blendC(rgb(0x1C2741), acc, 0.17f), aa);
        fillRR(g, rc.x, rc.y, rc.w, rc.h, tabletCompact ? 12.f : 14.f, fill);
        if (aa > 0.01f) {
            gradG(g, rc.x + 1.f, rc.y + 1.f, rc.w - 2.f, rc.h - 2.f, tabletCompact ? 11.f : 13.f,
                  withA(acc, (int)(20 * aa)), withA(acc, 0));
            hGrad(g, rc.x + 14.f, rc.y + 1.2f, rc.w - 28.f, 1.2f, withA(acc, (int)(160 * aa)), withA(acc, 0));
        }
        fillRR(g, rc.x + 1.f, rc.y + rc.h * (0.5f - 0.2f * aa), 3.f, rc.h * 0.4f * aa, 1.5f, withA(acc, (int)(235 * aa)));

        float tsz = tabletCompact ? 30.f : 40.f;
        float tx = rc.x + (tabletCompact ? 8.f : 14.f), ty = rc.y + (h - tsz) * 0.5f - 1.2f * ha;
        gradG(g, tx, ty, tsz, tsz, tabletCompact ? 9.f : 12.f, tTop, tBot);
        gradG(g, tx + 1.f, ty + 1.f, tsz - 2.f, tsz - 2.f, tabletCompact ? 8.f : 11.f, rgb(0xFFFFFF, 42), rgb(0xFFFFFF, 0));
        drawSidebarGlyph(g, glyphKind, tx + tsz * 0.5f, ty + tsz * 0.5f, PUREW, (tabletCompact ? 16.5f : 21.f) + 2.f * ha);

        float tsz2 = tabletCompact ? 12.0f : 14.5f;
        float bd = tabletCompact ? 21.f : 28.f;
        float rightPad = showBadge ? (bd + (tabletCompact ? 12.f : 22.f)) : 10.f;
        float labelX = tx + tsz + (tabletCompact ? 8.f : 14.f);
        float labelMax = std::max(36.f, (rc.x + rc.w - rightPad) - labelX);
        drawT(g, clipT(g, title, SEMI, tsz2, labelMax), labelX,
              rc.y + (h - fh(g, SEMI, tsz2)) * 0.5f - 0.5f, SEMI, tsz2, PUREW);
        if (showBadge) {
            std::string bt = std::to_string(badge);
            float bx = rc.x + rc.w - bd - (tabletCompact ? 7.f : 14.f), by = rc.y + (h - bd) * 0.5f;
            fillRR(g, bx, by, bd, bd, bd * 0.5f, withA(acc, (int)(14 + 42 * aa)));
            strokeRR(g, bx, by, bd, bd, bd * 0.5f, 1.2f, withA(blendC(rgb(0x9AADC6), acc, aa), (int)(130 + 100 * aa)));
            drawC(g, bt, SDL_FRect{bx, by, bd, bd}, BOLD, tabletCompact ? 10.0f : 11.5f, blendC(rgb(0xB9C9E0), PUREW, aa));
        }
        addHit(g, rc, std::move(fn));
    };

    const bool tightH = (H < 640.f);
    float itemH = tabletCompact ? (tightH ? 50.f : 54.f) : (tightH ? 58.f : 66.f);
    float itemGap = tabletCompact ? (tightH ? 8.f : 10.f) : (tightH ? 10.f : 12.f);
    float ly = HH + (tabletCompact ? 34.f : (tightH ? 38.f : 44.f));
    drawOptionCard(0, ly, itemH, "Active Tests", CYAN, rgb(0x3ABCF7), rgb(0x2791C2), 7,
                   st.activeTab == HubTab::LiveTest, liveCount + roomCount, true, [] { openLiveTab(); });
    ly += itemH + itemGap;
    drawOptionCard(1, ly, itemH, "Create Live Test", rgb(0xF7B931), rgb(0xF7C048), rgb(0xE0A72D), 3,
                   st.activeTab == HubTab::CreateLiveTest, liveCount, true,
                   [] { openCreateTab(HubTab::CreateLiveTest); });
    ly += itemH + itemGap;
    drawOptionCard(2, ly, itemH, "Create Room", ROOMACC, rgb(0x5A96F7), rgb(0x2B6CD6), 4,
                   st.activeTab == HubTab::CreateRoom, roomCount, true,
                   [] { openCreateTab(HubTab::CreateRoom); });

    float quitH = tabletCompact ? (tightH ? 46.f : 52.f) : (tightH ? 54.f : 62.f);
    float quitY = H - (tightH ? 14.f : 20.f) - quitH;
    hGrad(g, l.leftX, quitY - (tightH ? 14.f : 20.f), l.leftW, 1.f, withA(rgb(0x6D90C7), 55), withA(rgb(0x6D90C7), 0));
    drawOptionCard(3, quitY, quitH, "Quit", RED, rgb(0xF76874), rgb(0xD02B39), 2, false, 0, false, [] { close(); });
}

}  // namespace

void setPhoneMode(bool isPhone) {
    S().phoneModeOverride = isPhone ? 1 : 0;
    OnlineTest::HostConfigUI::setPhoneMode(isPhone);
}

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const std::string& playerName,
          bool startOnCreateTab, bool startWithExistingPassage, bool startWithArTab) {
    HubState& st = S();
    g_hubWinForScale = win;
    st.win = win; st.ren = ren;
    st.fw = std::max(320, fw); st.fh = std::max(240, fh);
    OnlineTest::HostConfigUI::setPhoneMode(effectivePhoneMode(st, st.fw, st.fh));
    freeStageTrans(st);
    loadLogoTexture(st, ren);
    st.playerName = playerName.empty() ? ProfilePage::Embed::userName() : playerName;
    if (st.playerName.empty()) st.playerName = "Maestro";

    st.hubOpen = true;
    st.inRoomOverlay = false;
    st.viewingRemoteReview = false;
    st.nameModalOpen = false;
    st.nameModalT = 0.f;
    st.joinLoading = false;
    st.lobbyHasError = false;
    st.lobbyIsNetError = false;
    st.lobbyErrorMsg.clear();
    st.toastIsError = false;
    st.lobbyRefreshT = 0.f;
    st.mainGfx.scrollY = 0.f;
    st.mainGfx.tAnim = 0.f;
    OnlineTest::HostConfigUI::setCreateMode("room");
    st.activeTab = startOnCreateTab ? HubTab::CreateRoom : HubTab::LiveTest;

    FirebaseClient::initialize();
    FirebaseClient::ensureAnonymousAuthAsync({});
    wireBackendCallbacks();
    refreshLobby();

    if (st.activeTab == HubTab::CreateRoom) {
        Layout l = computeLayout(st.fw, st.fh);
        SDL_FRect cfg = configRectFor(l);
        OnlineTest::HostConfigUI::open(win, ren, st.playerName,
                                       (int)std::lround(cfg.w * l.sc),
                                       (int)std::lround(cfg.h * l.sc));
        if (startWithArTab) OnlineTest::HostConfigUI::setArMode(true);
        if (startWithExistingPassage) {
            if (startWithArTab) {
                ArTypingBank::refreshIfNeeded(false);
                const auto& firstAr = ArTypingBank::listFor("en");
                if (!firstAr.empty()) {
                    OnlineTest::HostConfigUI::setSelectedLibraryPassage("en", "ar", firstAr.front().title, firstAr.front().text);
                } else {
                    OnlineTest::HostConfigUI::setSelectedLibraryPassage("en", "ar", "", "");
                }
            } else {
                const auto& firstP = ParagraphBank::listFor("en", "standard");
                if (!firstP.empty()) {
                    OnlineTest::HostConfigUI::setSelectedLibraryPassage("en", "standard", firstP.front().topic, firstP.front().text);
                } else {
                    OnlineTest::HostConfigUI::setSelectedLibraryPassage("en", "standard", "", "");
                }
            }
        }
    } else {
        OnlineTest::HostConfigUI::close();
    }
}

void close() {
    HubState& st = S();
    if (!st.hubOpen) return;
    st.hubOpen = false;
    st.inRoomOverlay = false;
    st.viewingRemoteReview = false;
    st.nameModalOpen = false;
    st.joinLoading = false;
    st.lobbyHasError = false;
    st.lobbyIsNetError = false;
    st.lobbyErrorMsg.clear();
    st.toastIsError = false;
    st.liveRooms.clear();
    st.shownRoomIdx.clear();
    st.mainGfx.anim.clear();
    st.mainGfx.wCache.clear();
    st.mainGfx.hits.clear();
    st.mainGfx.hasActiveFinger = false;
    st.mainGfx.down = false;
    st.mainGfx.dragging = false;
    st.nameModalT = 0.f;
    freeStageTrans(st);
    OnlineTest::HostConfigUI::close();
    OnlineTest::RoomScreen::close();
    OnlineTest::ExamIntro::close();
    OnlineTest::BreakScreen::close();
    if (ExamTyping::Embed::isOpen()) ExamTyping::Embed::close();
    if (ReviewPage::Embed::isOpen()) ReviewPage::Embed::close();
    AnywhereOnlineTest::reset();
    if (st.logoTex) { SDL_DestroyTexture(st.logoTex); st.logoTex = nullptr; }
    st.logoLoadAttempted = false;
    if (st.win) SDL_StopTextInput(st.win);
}

bool isFullscreenOpen() { return S().hubOpen; }

void resetAssets() {
    if (S().logoTex) { SDL_DestroyTexture(S().logoTex); S().logoTex = nullptr; }
    S().logoLoadAttempted = false;
    freeStageTrans(S());
    freeGfx(S().mainGfx);
    OnlineTest::HostConfigUI::resetAssets();
    OnlineTest::RoomScreen::resetAssets();
    OnlineTest::ExamIntro::resetAssets();
    OnlineTest::BreakScreen::resetAssets();
    OnlineTest::Gfx::releaseIcons();
}

void openModeForTest(bool createTab, bool existingPassageTab) {
    HubState& st = S();
    open(st.win, st.ren, st.fw, st.fh, st.playerName, createTab, existingPassageTab);
}

void onEventFullscreen(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    HubState& st = S();
    if (!st.hubOpen) return;
    st.fw = fw; st.fh = fh;

    if (st.viewingRemoteReview && ReviewPage::Embed::isOpen()) {
        ReviewPage::Embed::onEvent(e, lx, ly, fw, fh);
        return;
    }
    if (ExamTyping::Embed::isOpen() && !ExamTyping::Embed::isEmbedded()) {
        ExamTyping::Embed::onEvent(e, lx, ly, fw, fh);
        return;
    }
    if (OnlineTest::BreakScreen::isOpen()) {
        OnlineTest::BreakScreen::onEvent(e, lx, ly, fw, fh);
        return;
    }
    if (OnlineTest::ExamIntro::isOpen()) {
        OnlineTest::ExamIntro::onEvent(e, lx, ly, fw, fh);
        return;
    }
    if (OnlineTest::RoomScreen::isOpen()) {
        OnlineTest::RoomScreen::onEvent(e, lx, ly, fw, fh);
        return;
    }

    if (st.nameModalOpen) {
        if (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_TEXT_INPUT) {
            handleNameModalKey(e);
            return;
        }
        if (e.type == SDL_EVENT_MOUSE_WHEEL) return;  // swallow wheel events behind modal
        float dummyScroll = 0.f;
        handlePointer(st.mainGfx, e, lx, ly, true, dummyScroll, 0.f);
        return;
    }

    if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE && !st.nameModalOpen) {
        if (OnlineTest::HostConfigUI::isOpen() && OnlineTest::HostConfigUI::escapePressed()) return;
        close();
        return;
    }

    if (!st.nameModalOpen &&
        (st.activeTab == HubTab::CreateRoom || st.activeTab == HubTab::CreateLiveTest) &&
        OnlineTest::HostConfigUI::isOpen() &&
        OnlineTest::HostConfigUI::isParaPopupFullscreen(fw, fh)) {
        OnlineTest::HostConfigUI::onEventFullscreenPopup(e, lx, ly, fw, fh);
        return;
    }

    Layout l = computeLayout(fw, fh);
    bool inMid = false;
    if (!st.nameModalOpen &&
        (st.activeTab == HubTab::CreateRoom || st.activeTab == HubTab::CreateLiveTest) &&
        OnlineTest::HostConfigUI::isOpen()) {
        SDL_FRect cfg = configRectFor(l);
        float midXpx = cfg.x * l.sc, midYpx = cfg.y * l.sc;
        int midWpx = (int)std::lround(cfg.w * l.sc), midHpx = (int)std::lround(cfg.h * l.sc);
        inMid = (lx >= midXpx && lx < midXpx + midWpx && ly >= midYpx && ly < midYpx + midHpx);
        OnlineTest::HostConfigUI::onEvent(e, lx - midXpx, ly - midYpx, inMid, midWpx, midHpx);
    }

    if (!inMid || st.mainGfx.down) {
        float maxS = std::max(0.f, st.mainGfx.contentH - std::max(80.f, l.stageH - 40.f));
        handlePointer(st.mainGfx, e, lx, ly, true, st.mainGfx.scrollY, maxS);
    }
}

bool stepAndDrawFullscreen(SDL_Renderer* ren, float dt, int fw, int fh) {
    HubState& st = S();
    if (!st.hubOpen || !ren) return false;
    if (!std::isfinite(dt) || dt < 0.f) dt = 0.016f;
    st.ren = ren; st.fw = fw; st.fh = fh;
    OnlineTest::HostConfigUI::setPhoneMode(effectivePhoneMode(st, fw, fh));
    if (!st.logoTex && !st.logoLoadAttempted) loadLogoTexture(st, ren);
    if (st.toastT > 0.f) st.toastT = std::max(0.f, st.toastT - dt);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    AnywhereOnlineTest::tick(dt);

    if (st.viewingRemoteReview && ReviewPage::Embed::isOpen()) {
        bool alive = ReviewPage::Embed::stepAndDraw(ren, dt, fw, fh);
        auto act = ReviewPage::Embed::consumeCloseAction();
        if (!alive || act != ReviewPage::CloseAction::None) {
            ReviewPage::Embed::close();
            st.viewingRemoteReview = false;
            OnlineTest::RoomScreen::open(st.win, st.ren, fw, fh, makeRoomOps());
            st.inRoomOverlay = true;
        }
        return true;
    }

    if (ExamTyping::Embed::isOpen() && !ExamTyping::Embed::isEmbedded()) {
        if (ExamTyping::Embed::isSpectator() && OnlineTest::RoomScreen::isOpen()) {
            // Spectating a candidate: keep live data flowing into the room state.
            const auto& ast = AnywhereOnlineTest::state();
            OnlineTest::RoomScreen::updateState(ast.room, ast.candidates, ast.myParticipantId,
                                                FirebaseClient::authUid(), ast.isHost,
                                                FirebaseClient::serverNowMs(), ast.statusBanner, ast.revision);
        }
        ExamTyping::Embed::stepAndDraw(ren, dt, fw, fh);
        return true;
    }

    if (OnlineTest::BreakScreen::isOpen()) return OnlineTest::BreakScreen::stepAndDraw(ren, dt, fw, fh);
    if (OnlineTest::ExamIntro::isOpen()) {
        OnlineTest::ExamIntro::stepAndDraw(ren, dt, fw, fh);
        return true;
    }

    if (OnlineTest::RoomScreen::isOpen()) {
        const auto& ast = AnywhereOnlineTest::state();
        OnlineTest::RoomScreen::updateState(ast.room, ast.candidates, ast.myParticipantId,
                                            FirebaseClient::authUid(), ast.isHost,
                                            FirebaseClient::serverNowMs(), ast.statusBanner, ast.revision);
        return OnlineTest::RoomScreen::stepAndDraw(ren, dt, fw, fh);
    }

    // Keep lobby / room badges fresh automatically on Active Tests (paused while on Create tabs).
    if (st.activeTab == HubTab::LiveTest) {
        st.lobbyRefreshT += dt;
        if (st.lobbyRefreshT >= 8.0f) {
            st.lobbyRefreshT = 0.f;
            refreshLobby(true);
        }
    }

    // Safety net: a Create tab with no config panel open (room console closed, host left,
    // room cancelled, ...) would render a blank stage. Always fall back to Active Tests.
    if ((st.activeTab == HubTab::CreateRoom || st.activeTab == HubTab::CreateLiveTest) &&
        !OnlineTest::HostConfigUI::isOpen()) {
        openLiveTab();
    }

    Layout l = computeLayout(fw, fh);
    PanelGfx& g = st.mainGfx;
    g.ren = ren;
    g.pxW = std::max(64, fw); g.pxH = std::max(64, fh);
    if (std::fabs(l.sc - g.sc) > 0.001f) { g.sc = l.sc; freeGfx(g); }
    else g.sc = l.sc;
    g.W = l.W; g.H = l.H;
    ++g.frame;
    g.tAnim += std::clamp(dt, 0.001f, 0.05f);
    g.dt = std::clamp(dt, 0.001f, 0.05f);
    g.amul = 1.f;
    g.hits.clear();
    g.hasClip = false;

    drawChromeLeftAndTop(g, l);

    // Cancel stage slide transition if output size changed mid-transition.
    const int stagePxW = std::max(64, (int)std::lround(l.stageW * l.sc));
    const int stagePxH = std::max(64, (int)std::lround(l.stageH * l.sc));
    if (st.stageTransT < 1.f && (stagePxW != st.stageTexW || stagePxH != st.stageTexH)) {
        st.stageTransT = 1.f;
    }
    const bool stageSliding = (!st.nameModalOpen && st.stageTransT < 1.f && st.stagePrevTex && st.stageCurTex &&
                               stagePxW == st.stageTexW && stagePxH == st.stageTexH);
    if (stageSliding) {
        st.stageTransT = std::min(1.f, st.stageTransT + g.dt / 0.25f);
        const float e = easeOut(st.stageTransT);
        renderCurrentStageToTex(st, l, st.stageCurTex, stagePxW, stagePxH);
        SDL_Rect stageClip{(int)std::lround(l.stageX * l.sc), (int)std::lround(l.stageY * l.sc),
                           stagePxW, stagePxH};
        SDL_SetRenderClipRect(ren, &stageClip);
        const float sx = (float)stageClip.x, sy = (float)stageClip.y;
        const float sw = (float)stageClip.w, sh = (float)stageClip.h;
        SDL_FRect outDst{sx - (float)st.stageTransDir * sw * e, sy, sw, sh};
        SDL_FRect inDst{sx + (float)st.stageTransDir * sw * (1.f - e), sy, sw, sh};
        SDL_SetTextureAlphaMod(st.stagePrevTex, 255);
        SDL_RenderTexture(ren, st.stagePrevTex, nullptr, &outDst);
        SDL_SetRenderDrawColor(ren, 5, 8, 17, (Uint8)std::lround(80.f * e));
        SDL_RenderFillRect(ren, &outDst);
        SDL_SetTextureAlphaMod(st.stageCurTex, 255);
        SDL_RenderTexture(ren, st.stageCurTex, nullptr, &inDst);
        SDL_SetRenderClipRect(ren, nullptr);
    } else if (st.activeTab == HubTab::LiveTest) {
        SDL_FRect ar = activeArenaRect(l);
        int cols = std::clamp((int)(ar.w / 340.f), 1, 4);
        drawCreatedRoomsBox(g, ar.x, ar.y, ar.w, ar.h, cols, 21.f, "all");
    }
    // Create tabs: config only (drawn in the sub-viewport below); no test cards here.

    // Join-by-name modal for a published Live Test (creator is not in the test)
    if (st.nameModalOpen) {
        st.nameModalT = std::min(1.f, st.nameModalT + g.dt / 0.18f);
        const float me = easeOut(st.nameModalT);
        g.hits.clear();  // block click-through to room cards / tabs underneath
        addHit(g, SDL_FRect{0.f, 0.f, g.W, g.H}, [] {});
        SDL_SetRenderDrawColor(ren, 0, 0, 0, (Uint8)std::lround(0.72f * 255.f * me));
        SDL_FRect fullR{0.f, 0.f, g.W * g.sc, g.H * g.sc};
        SDL_RenderFillRect(ren, &fullR);
        g.amul = me;
        float mw = std::min(g.W - 40.f, 440.f), mh = 236.f;
        float mx0 = (g.W - mw) * 0.5f, my0 = (g.H - mh) * 0.5f + (1.f - me) * 14.f;
        shadowRR(g, mx0, my0, mw, mh, 20.f, 12.f, 28.f, BLACK, 0.5f);
        fillRR(g, mx0, my0, mw, mh, 20.f, rgb(0x131C30, 250));
        strokeRR(g, mx0, my0, mw, mh, 20.f, 1.4f, withA(GOLD, 150));
        hGrad(g, mx0 + 24.f, my0 + 1.5f, mw - 48.f, 1.6f, withA(GOLD, 210), withA(GOLD, 0));
        float ix = mx0 + 22.f, iw = mw - 44.f;
        float bs = 36.f;
        radialGlow(g, ix + 18.f, my0 + 34.f, 28.f, withA(GOLD, 55));
        gradG(g, ix, my0 + 16.f, bs, bs, 11.f, rgb(0xF7C048), rgb(0xE0A72D));
        drawSidebarGlyph(g, 3, ix + 18.f, my0 + 34.f, PUREW, 20.f);
        drawT(g, "JOIN LIVE TEST", ix + 48.f, my0 + 14.f, BOLD, 15.f, PUREW);
        std::string who = st.pendingNameRoom.hostName.empty() ? "Host" : st.pendingNameRoom.hostName;
        std::string meta = "Host: " + who + "  ·  " + std::to_string(st.pendingNameRoom.settings.durationMin) + " min  ·  " +
                           (st.pendingNameRoom.settings.language == "hi" ? "Hindi" : "English");
        drawT(g, clipT(g, meta, MED, 11.5f, iw - 48.f), ix + 48.f, my0 + 35.f, MED, 11.5f, GREY);

        float fy = my0 + 66.f;
        drawT(g, "YOUR NAME", ix, fy, BOLD, 10.8f, GOLD);
        fy += 15.f;
        boxRR(g, ix, fy, iw, 40.f, 10.f, 1.4f, GOLD, rgb(0x0A0E18));
        std::string shownName = st.inName.empty() ? "Type your name..." : st.inName;
        float drawnW = drawT(g, clipT(g, shownName, st.inName.empty() ? REG : SEMI, 13.5f, iw - 24.f),
                             ix + 12.f, fy + 10.f, st.inName.empty() ? REG : SEMI, 13.5f,
                             st.inName.empty() ? rgb(0x5E7396) : PUREW);
        {
            float blink = 0.5f + 0.5f * std::sin(g.tAnim * 5.f);
            float caretX = std::clamp(ix + 12.f + (st.inName.empty() ? 0.f : drawnW + 2.f), ix + 10.f, ix + iw - 10.f);
            fillRR(g, caretX, fy + 10.f, 2.f, 20.f, 1.f, withA(GOLD, (int)(90 + 150 * blink)));
        }

        float by = my0 + mh - 58.f, bw2 = (iw - 12.f) * 0.5f;
        bool ch1 = ptIn(SDL_FRect{ix, by, bw2, 42.f}, g.mx, g.my);
        boxRR(g, ix, by, bw2, 42.f, 10.f, 1.f, withA(rgb(0x6E9AE0), ch1 ? 160 : 90), ch1 ? rgb(0x202B44) : rgb(0x151D30));
        drawC(g, "Cancel", SDL_FRect{ix, by, bw2, 42.f}, SEMI, 12.5f, WHITE);
        addHit(g, SDL_FRect{ix, by, bw2, 42.f}, [] {
            S().nameModalOpen = false;
            S().nameModalT = 0.f;
            if (S().win) SDL_StopTextInput(S().win);
        });
        SDL_FRect jb{ix + bw2 + 12.f, by, bw2, 42.f};
        bool ch2 = ptIn(jb, g.mx, g.my);
        fillRR(g, jb.x, jb.y, jb.w, jb.h, 11.f, ch2 ? rgb(0x28C78D) : rgb(0x24B47F));
        labelIconG(g, jb, "Join Test", BOLD, 12.5f, PUREW, OnlineTest::Gfx::IC_ARROW_RIGHT, 16.f, true, ch2 ? 3.f : 0.f);
        addHit(g, jb, [] { submitNameModal(); });
        g.amul = 1.f;
    } else {
        st.nameModalT = 0.f;
    }

    if (st.toastT > 0.f && !st.toast.empty()) {
        float ta = std::min(1.f, st.toastT * 2.5f);
        float maxTw = std::max(80.f, g.W - 24.f);
        std::string msg = clipT(g, st.toast, SEMI, 12.f, maxTw - 28.f);
        float tws = std::min(maxTw, tw(g, msg, SEMI, 12.f) + 28.f);
        float tx = (g.W - tws) * 0.5f, ty = g.H - 52.f;
        Color tc = st.toastIsError ? RED : CYAN;
        boxRR(g, tx, ty, tws, 32.f, 16.f, st.toastIsError ? 1.2f : 1.f, tc, st.toastIsError ? rgb(0x2A1016) : rgb(0x131B2E), ta);
        drawC(g, msg, SDL_FRect{tx, ty, tws, 32.f}, SEMI, 12.f, PUREW, ta);
    }

    // Sub-viewports (drawn after background & Left Chrome when Create Room active & modal closed)
    if (!stageSliding && !st.nameModalOpen &&
        (st.activeTab == HubTab::CreateRoom || st.activeTab == HubTab::CreateLiveTest) &&
        OnlineTest::HostConfigUI::isOpen()) {
        SDL_FRect cfg = configRectFor(l);
        SDL_Rect mv{(int)std::lround(cfg.x * l.sc), (int)std::lround(cfg.y * l.sc),
                    (int)std::lround(cfg.w * l.sc), (int)std::lround(cfg.h * l.sc)};
        SDL_SetRenderViewport(ren, &mv);
        OnlineTest::HostConfigUI::stepAndDraw(ren, dt, mv.w, mv.h, true);
        SDL_SetRenderViewport(ren, nullptr);
        SDL_SetRenderClipRect(ren, nullptr);
        if (OnlineTest::HostConfigUI::isParaPopupFullscreen(fw, fh)) {
            OnlineTest::HostConfigUI::stepAndDrawParaPopupFullscreen(ren, dt, fw, fh);
        }
    }

    return true;
}

}  // namespace OnlineTestHub
