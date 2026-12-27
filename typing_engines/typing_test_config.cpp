#include "typing_test_gfx.hpp"
#include "app_prefs.hpp"
#include "paragraph_bank.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace TypingTestGfx {
namespace {

const Color NAVY      = rgb(0x0F4C81);
const Color WHITE     = rgb(0xFFFFFF);
const Color BLACK     = rgb(0x000000);
const Color CARD_BG   = rgb(0xFFFFFF);
const Color CARD_BDR  = rgb(0x9EC3AE);

const int TIME_OPTIONS[8] = {2, 5, 10, 15, 20, 25, 30, 60};

struct WrappedToggle {
    float maxW = -1.f;
    float dpScale = -1.f;
    std::vector<std::string> lines;
};

struct ConfigUi {
    InputState in;
    Scroll scroll;
    std::vector<Hit> hits;
    bool hasClip = false;
    SDL_FRect hitClip{0, 0, 0, 0};
    float dt = 0.016f;
    float navH = 44.f;
    std::unordered_map<const bool*, float> toggleAnim;
    std::unordered_map<std::string, WrappedToggle> toggleWrapCache;
    CanvasState cs;
    bool hasFinger = false;
    SDL_FingerID activeFinger = 0;
    float scrollVel = 0.f;
    Uint64 lastMoveNs = 0;
};

ConfigUi& ui() {
    static ConfigUi u;
    return u;
}

void addHit(SDL_FRect r, std::function<void()> fn) {
    ConfigUi& u = ui();
    if (u.hasClip) r = intersectRect(r, u.hitClip);
    if (r.w <= 0.f || r.h <= 0.f) return;
    u.hits.push_back({r, std::move(fn)});
}

bool pressedRect(SDL_FRect r) {
    ConfigUi& u = ui();
    if (u.hasClip) r = intersectRect(r, u.hitClip);
    return u.in.down && !u.in.dragging && pointIn(r, u.in.downX, u.in.downY) && pointIn(r, u.in.mx, u.in.my);
}

void beginScroll(const SDL_FRect& vp) {
    ConfigUi& u = ui();
    u.scroll.y = std::clamp(u.scroll.y, 0.f, std::max(0.f, u.scroll.contentH - vp.h));
    setClipDp(u.cs, &vp);
    u.hasClip = true;
    u.hitClip = vp;
}

void endScroll() {
    ConfigUi& u = ui();
    setClipDp(u.cs, nullptr);
    u.hasClip = false;
}

float labelH() { return fontHeight(ui().cs, SEMI, 11.2f) + 6.f; }
float pillH() { return std::max(38.f, 14.f + fontHeight(ui().cs, SEMI, 12.5f)); }
float timePillH() { return std::max(36.f, 12.f + fontHeight(ui().cs, MED, 12.5f)); }
float timeGridH() { return 2.f * timePillH() + 6.f; }
const std::vector<std::string>& cachedToggleLines(const char* label, float maxW) {
    ConfigUi& u = ui();
    std::string key(label ? label : "");
    auto& ent = u.toggleWrapCache[key];
    if (std::fabs(ent.maxW - maxW) >= 0.5f || std::fabs(ent.dpScale - u.cs.dpScale) >= 0.01f) {
        ent.maxW = maxW;
        ent.dpScale = u.cs.dpScale;
        ent.lines = wrapText(u.cs, key, REG, 12.5f, maxW);
    }
    return ent.lines;
}

float measureToggleRowH(const char* label, float w) {
    ConfigUi& u = ui();
    float maxW = std::max(40.f, w - 44.f - 14.f);
    const auto& lines = cachedToggleLines(label, maxW);
    float lineH = fontHeight(u.cs, REG, 12.5f) + 1.f;
    float textH = std::max(1, (int)lines.size()) * lineH;
    return std::max(38.f, std::max(textH, 22.f) + 10.f);
}

void drawIOSToggle(float x, float y, float rowY, float rowW, float rowH, bool& value, std::function<void()> onToggle = nullptr) {
    ConfigUi& u = ui();
    const float TRACK_W = 44.f, TRACK_H = 22.f, THUMB_SIZE = 18.f, THUMB_OFF = 2.f;
    const float THUMB_ON = TRACK_W - THUMB_SIZE - THUMB_OFF;

    auto it = u.toggleAnim.find(&value);
    if (it == u.toggleAnim.end()) it = u.toggleAnim.emplace(&value, value ? 1.f : 0.f).first;
    float target = value ? 1.f : 0.f;
    it->second += (target - it->second) * std::min(1.f, u.dt * 16.f);
    if (std::fabs(target - it->second) < 0.005f) it->second = target;
    float a = it->second;

    Color off = rgb(0xCBD5E1), on = rgb(0x16A34A);
    Color track{
        (Uint8)(off.r + (on.r - off.r) * a),
        (Uint8)(off.g + (on.g - off.g) * a),
        (Uint8)(off.b + (on.b - off.b) * a),
        255
    };
    fillRR(u.cs, x, y, TRACK_W, TRACK_H, TRACK_H * 0.5f, track);
    float tx = x + THUMB_OFF + (THUMB_ON - THUMB_OFF) * a;
    float ty = y + (TRACK_H - THUMB_SIZE) * 0.5f;
    shadowRR(u.cs, tx, ty, THUMB_SIZE, THUMB_SIZE, THUMB_SIZE * 0.5f, 1.f, 2.5f, BLACK, 0.20f);
    fillRR(u.cs, tx, ty, THUMB_SIZE, THUMB_SIZE, THUMB_SIZE * 0.5f, WHITE);

    bool* vp = &value;
    addHit(SDL_FRect{rowW > 0.f ? (x + TRACK_W - rowW) : (x - 8.f), rowY, rowW > 0.f ? rowW : (TRACK_W + 16.f), rowH}, [vp, onToggle] {
        *vp = !*vp;
        if (onToggle) onToggle();
    });
}

void drawCardBg(float x, float y, float w, float h) {
    drawCard(ui().cs, x, y, w, h, 16.f, CARD_BG, CARD_BDR, 1.35f, BLACK, 0.20f, 8.f);
}

void drawSectionHeader(float x, float y, int iconKind, const char* txt) {
    ConfigUi& u = ui();
    float lh = fontHeight(u.cs, SEMI, 11.2f);
    drawLabelIcon(u.cs, iconKind, x + 7.f, y + lh * 0.5f, 7.f);
    drawText(u.cs, txt, x + 19.f, y, SEMI, 11.2f, rgb(0x334155));
}

void pillPair(float x, float y, float w, const char* a, const char* b, bool aActive, bool bActive,
              std::function<void()> onA, std::function<void()> onB) {
    ConfigUi& u = ui();
    float pw = (w - 10.f) * 0.5f, ph = pillH();
    auto drawOne = [&](float px, const char* label, bool active, std::function<void()> fn) {
        SDL_FRect r{px, y, pw, ph};
        float am = pressedRect(r) ? 0.84f : 1.f;
        fillRR(u.cs, px, y, pw, ph, 10.f, active ? NAVY : rgb(0xEAF0F6), am);
        strokeRR(u.cs, px, y, pw, ph, 10.f, 1.25f, active ? NAVY : rgb(0xB8C7D9), am);
        drawTextCentered(u.cs, label, r, SEMI, 13.f, active ? WHITE : rgb(0x0F2942), am);
        addHit(r, std::move(fn));
    };
    drawOne(x, a, aActive, std::move(onA));
    drawOne(x + pw + 10.f, b, bActive, std::move(onB));
}

void timeGrid(float x, float y, float w, int current, std::function<void(int)> onPick) {
    ConfigUi& u = ui();
    const float gap = 6.f;
    float pw = (w - 3.f * gap) / 4.f;
    float ph = timePillH();
    for (int i = 0; i < 8; ++i) {
        float px = x + (i % 4) * (pw + gap);
        float py = y + (i / 4) * (ph + gap);
        bool active = (TIME_OPTIONS[i] == current);
        SDL_FRect r{px, py, pw, ph};
        bool pr = pressedRect(r);
        float am = pr ? 0.84f : 1.f;
        if (active) {
            fillRR(u.cs, px, py, pw, ph, 9.f, NAVY, am);
            strokeRR(u.cs, px, py, pw, ph, 9.f, 1.25f, rgb(0x60A5FA), am);
        } else {
            bool hov = !u.in.dragging && pointIn(r, u.in.mx, u.in.my);
            fillRR(u.cs, px, py, pw, ph, 9.f, (pr || hov) ? rgb(0xDCE6F2) : rgb(0xEAF0F6), 1.f);
            strokeRR(u.cs, px, py, pw, ph, 9.f, 1.2f, rgb(0xC2D0E0), 1.f);
        }
        drawTextCentered(u.cs, std::to_string(TIME_OPTIONS[i]), r, active ? BOLD : SEMI, 13.f, active ? WHITE : rgb(0x0F2942), am);
        int v = TIME_OPTIONS[i];
        addHit(r, [onPick, v] { onPick(v); });
    }
}

float toggleRow(float x, float y, float w, const char* label, bool& value, std::function<void()> onToggle = nullptr) {
    ConfigUi& u = ui();
    float maxW = std::max(40.f, w - 44.f - 14.f);
    const auto& lines = cachedToggleLines(label, maxW);
    float lineH = fontHeight(u.cs, REG, 12.5f) + 1.f;
    float textH = std::max(1, (int)lines.size()) * lineH;
    float rh = std::max(38.f, std::max(textH, 22.f) + 10.f);
    float ty = y + (rh - textH) * 0.5f;
    for (const auto& ln : lines) {
        drawText(u.cs, ln, x, ty, REG, 12.5f, rgb(0x1E293B));
        ty += lineH;
    }
    drawIOSToggle(x + w - 44.f, y + (rh - 22.f) * 0.5f, y, w, rh, value, std::move(onToggle));
    return rh;
}

void saveConfigPrefs() {
    const auto& cfg = shared().cfg;
    if (cfg.source == "exam") return;
    AppPrefs::update([&](AppPrefs::State& s) {
        s.ttLanguage = (cfg.language == "hi") ? "hi" : "en";
        s.ttDifficulty = (cfg.difficulty == "advanced") ? "advanced" : "standard";
        s.ttDuration = cfg.duration;
        s.ttUseBackspace = cfg.useBackspace;
        s.ttHighlightRunning = cfg.highlightRunning;
        s.ttHighlightWrong = cfg.highlightWrong;
        s.ttColorWords = cfg.colorCorrect;
        s.ttTestMode = (cfg.testMode == "raw") ? "raw" : "custom";
    });
}

void triggerFilterSelection(const std::string& lang, const std::string& diff) {
    auto& st = shared();
    bool changed = (st.cfg.language != lang || st.cfg.difficulty != diff);
    st.cfg.language = lang;
    st.cfg.difficulty = diff;
    if (!st.singleColumnMode) st.paragraphOpen = true;
    if (changed) {
        st.cfg.selectedParagraphId.clear();
        notifyFilterChanged();
        saveConfigPrefs();
        const auto& items = ParagraphBank::listFor(lang, diff);
        std::string langName = (lang == "hi") ? "Hindi" : "English";
        std::string diffName = (diff == "advanced") ? "Advanced" : "Standard";
        pushToast(langName + " \xC2\xB7 " + diffName + " (" + std::to_string(items.size()) + " paragraphs)");
    }
}

}  // namespace

void onConfigEvent(const SDL_Event& e, float lx, float ly, bool inside, int mw, int mh) {
    ConfigUi& u = ui();
    if (u.cs.dpScale <= 0.f) u.cs.dpScale = 1.f;
    (void)mw; (void)mh;

    if (e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_UP || e.type == SDL_EVENT_FINGER_MOTION) {
        u.in.seenFinger = true;
    }
    if (u.in.seenFinger &&
        ((e.type == SDL_EVENT_MOUSE_MOTION && e.motion.which == SDL_TOUCH_MOUSEID) ||
         ((e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP) && e.button.which == SDL_TOUCH_MOUSEID))) {
        return;
    }

    float dx = lx / u.cs.dpScale;
    float dy = ly / u.cs.dpScale;

    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            if (!e.key.repeat && (e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK)) {
                TypingTestSetup::close();
                pushToast("Returned to Home");
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (u.in.down && !u.hasFinger) {
                if (!u.in.dragging && std::hypot(dx - u.in.downX, dy - u.in.downY) > 8.f) u.in.dragging = true;
                if (u.in.dragging) {
                    float ddy = dy - u.in.my;
                    u.scroll.y -= ddy;
                    Uint64 ts = e.motion.timestamp;
                    float dts = (u.lastMoveNs && ts > u.lastMoveNs) ? (float)(ts - u.lastMoveNs) / 1e9f : 0.f;
                    if (dts > 0.0005f) u.scrollVel = 0.5f * u.scrollVel + 0.5f * std::clamp(-ddy / dts, -6000.f, 6000.f);
                    u.lastMoveNs = ts;
                }
            }
            u.in.mx = dx;
            u.in.my = dy;
            break;
        case SDL_EVENT_FINGER_MOTION:
            if (!u.hasFinger || e.tfinger.fingerID != u.activeFinger) break;
            if (u.in.down) {
                if (!u.in.dragging && std::hypot(dx - u.in.downX, dy - u.in.downY) > 8.f) u.in.dragging = true;
                if (u.in.dragging) {
                    float ddy = dy - u.in.my;
                    u.scroll.y -= ddy;
                    Uint64 ts = e.tfinger.timestamp;
                    float dts = (u.lastMoveNs && ts > u.lastMoveNs) ? (float)(ts - u.lastMoveNs) / 1e9f : 0.f;
                    if (dts > 0.0005f) u.scrollVel = 0.5f * u.scrollVel + 0.5f * std::clamp(-ddy / dts, -6000.f, 6000.f);
                    u.lastMoveNs = ts;
                }
            }
            u.in.mx = dx;
            u.in.my = dy;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button != SDL_BUTTON_LEFT || !inside || u.hasFinger) break;
            u.in.mx = u.in.downX = dx;
            u.in.my = u.in.downY = dy;
            u.in.down = true;
            u.in.dragging = false;
            u.scrollVel = 0.f;
            u.lastMoveNs = 0;
            break;
        case SDL_EVENT_FINGER_DOWN:
            if (!inside || u.hasFinger) break;
            u.hasFinger = true;
            u.activeFinger = e.tfinger.fingerID;
            u.in.mx = u.in.downX = dx;
            u.in.my = u.in.downY = dy;
            u.in.down = true;
            u.in.dragging = false;
            u.scrollVel = 0.f;
            u.lastMoveNs = 0;
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            u.in.mx = dx;
            u.in.my = dy;
            {
                Uint64 now = SDL_GetTicksNS();
                if (u.in.dragging && (!u.lastMoveNs || (now > u.lastMoveNs && now - u.lastMoveNs > 80000000ULL))) u.scrollVel = 0.f;
            }
            if (u.in.down && !u.in.dragging && inside) {
                for (size_t i = u.hits.size(); i-- > 0;) {
                    if (pointIn(u.hits[i].r, dx, dy)) {
                        auto fn = u.hits[i].fn;
                        u.in.down = false;
                        u.in.dragging = false;
                        u.scrollVel = 0.f;
                        fn();
                        return;
                    }
                }
            }
            u.in.down = false;
            u.in.dragging = false;
            break;
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            if (!u.hasFinger || e.tfinger.fingerID != u.activeFinger) break;
            u.hasFinger = false;
            {
                Uint64 now = SDL_GetTicksNS();
                if (e.type == SDL_EVENT_FINGER_CANCELED ||
                    (u.in.dragging && (!u.lastMoveNs || (now > u.lastMoveNs && now - u.lastMoveNs > 80000000ULL)))) {
                    u.scrollVel = 0.f;
                }
            }
            if (e.type == SDL_EVENT_FINGER_UP && u.in.down && !u.in.dragging && inside) {
                for (size_t i = u.hits.size(); i-- > 0;) {
                    if (pointIn(u.hits[i].r, dx, dy)) {
                        auto fn = u.hits[i].fn;
                        u.in.down = false;
                        u.in.dragging = false;
                        u.in.mx = u.in.my = -1e5f;
                        u.scrollVel = 0.f;
                        fn();
                        return;
                    }
                }
            }
            u.in.down = false;
            u.in.dragging = false;
            u.in.mx = u.in.my = -1e5f;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (inside) {
                float wy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.f : 1.f);
                u.scroll.y -= wy * 38.f;
                u.scrollVel = 0.f;
            }
            break;
        default:
            break;
    }
}

bool drawConfigPanel(SDL_Renderer* ren, float dt, int mw, int mh) {
    ConfigUi& u = ui();
    auto& st = shared();
    if (!st.configOpen) return false;

    u.dt = std::min(0.1f, std::max(0.001f, dt));
    if (!(u.in.down && u.in.dragging)) {
        if (std::fabs(u.scrollVel) > 20.f) {
            u.scroll.y += u.scrollVel * u.dt;
            u.scrollVel *= std::exp(-4.f * u.dt);
        } else {
            u.scrollVel = 0.f;
        }
    }
    beginFrame(ren, mw, mh, 430.f, 660.f, u.cs);
    u.hits.clear();
    u.hasClip = false;

    const float W = u.cs.W, H = u.cs.H;
    drawGradient(u.cs, rgb(0x0D8247), rgb(0x063E21));
    drawGlow(u.cs, W * 0.90f, 55.f, 180.f, WHITE, 0.08f);
    drawGlow(u.cs, W * 0.10f, H * 0.65f, 200.f, rgb(0x3FCB7E), 0.10f);

    // Header bar matching reference: back chevron + centered "Customize Your Typing Test"
    const float navTop = 7.f;
    const float rowH = std::max(40.f, fontHeight(u.cs, SEMI, 15.f) + 8.f);
    {
        SDL_FRect backHit{6.f, navTop, 44.f, rowH};
        float am = pressedRect(backHit) ? 0.65f : 1.f;
        drawChevronLeft(u.cs, backHit.x + 18.f, backHit.y + rowH * 0.5f, 11.f, 2.2f, WHITE, am);
        addHit(backHit, [] {
            TypingTestSetup::close();
            pushToast("Returned to Home");
        });
        float hdrAvail = std::max(60.f, W - 104.f);
        std::string hdrTxt = ellipsize(u.cs, "Customize Your Typing Test", SEMI, 15.f, hdrAvail);
        drawTextCentered(u.cs, hdrTxt, SDL_FRect{52.f, navTop, hdrAvail, rowH}, SEMI, 15.f, WHITE);
        u.navH = navTop + rowH + 4.f;
    }

    const bool singleCol = st.singleColumnMode;
    const float btnH = 26.f + fontHeight(u.cs, BOLD, 14.f);
    const float footH = singleCol ? (10.f + btnH + 12.f) : 0.f;
    SDL_FRect vp{0.f, u.navH, W, std::max(80.f, H - u.navH - footH)};

    beginScroll(vp);
    float origin = vp.y - u.scroll.y;
    float y = origin + 2.f;
    const float cw = std::min(W - 32.f, 490.f);
    const float cx = (W - cw) * 0.5f;
    const float ix = cx + 14.f;
    const float iw = cw - 28.f;
    const float lblH = labelH();
    const float gap = 8.f;

    // 1. Language card
    {
        float h = 10.f + lblH + pillH() + 10.f;
        drawCardBg(cx, y, cw, h);
        drawSectionHeader(ix, y + 9.f, 0, "LANGUAGE");
        pillPair(ix, y + 10.f + lblH, iw, "English", "Hindi",
                 st.cfg.language == "en", st.cfg.language == "hi",
                 [&st] { triggerFilterSelection("en", st.cfg.difficulty); },
                 [&st] { triggerFilterSelection("hi", st.cfg.difficulty); });
        y += h + gap;
    }

    // 2. Difficulty card
    {
        float h = 10.f + lblH + pillH() + 10.f;
        drawCardBg(cx, y, cw, h);
        drawSectionHeader(ix, y + 9.f, 1, "DIFFICULTY");
        pillPair(ix, y + 10.f + lblH, iw, "Standard", "Advanced",
                 st.cfg.difficulty == "standard", st.cfg.difficulty == "advanced",
                 [&st] { triggerFilterSelection(st.cfg.language, "standard"); },
                 [&st] { triggerFilterSelection(st.cfg.language, "advanced"); });
        y += h + gap;
    }

    // 3. Time Duration card (frameless unselected numbers, navy rounded pill for selected)
    {
        float h = 10.f + lblH + timeGridH() + 10.f;
        drawCardBg(cx, y, cw, h);
        drawSectionHeader(ix, y + 9.f, 2, "TIME DURATION (MINUTES)");
        timeGrid(ix, y + 10.f + lblH, iw, st.cfg.duration, [&st](int v) {
            st.cfg.duration = v;
            saveConfigPrefs();
        });
        y += h + gap;
    }

    // 4. Backspace card
    {
        float rh0 = measureToggleRowH("Use Backspace", iw);
        float h = 10.f + lblH + rh0 + 8.f;
        drawCardBg(cx, y, cw, h);
        drawSectionHeader(ix, y + 9.f, 3, "BACKSPACE");
        toggleRow(ix, y + 10.f + lblH, iw, "Use Backspace", st.cfg.useBackspace, [] { saveConfigPrefs(); });
        y += h + gap;
    }

    // 5. Word Highlight card (3 exact rows matching design)
    {
        const char* l0 = "Highlight current word";
        const char* l1 = "Highlight wrong word (while typing)";
        const char* l2 = "Highlight correct/wrong word (typed)";
        float h = 10.f + lblH + measureToggleRowH(l0, iw) + measureToggleRowH(l1, iw) + measureToggleRowH(l2, iw) + 8.f;
        drawCardBg(cx, y, cw, h);
        drawSectionHeader(ix, y + 9.f, 4, "WORD HIGHLIGHT");
        float ty = y + 10.f + lblH;
        ty += toggleRow(ix, ty, iw, l0, st.cfg.highlightRunning, [] { saveConfigPrefs(); });
        ty += toggleRow(ix, ty, iw, l1, st.cfg.highlightWrong, [] { saveConfigPrefs(); });
        toggleRow(ix, ty, iw, l2, st.cfg.colorCorrect, [&st] {
            st.cfg.colorWrong = st.cfg.colorCorrect;
            saveConfigPrefs();
        });
        y += h + 10.f;
    }

    u.scroll.contentH = (y - origin);
    if (u.scroll.y <= 0.f || u.scroll.y >= std::max(0.f, u.scroll.contentH - vp.h)) u.scrollVel = 0.f;
    endScroll();

    if (u.scroll.contentH > vp.h + 1.f) {
        float maxS = u.scroll.contentH - vp.h;
        float th = std::max(28.f, vp.h * vp.h / u.scroll.contentH);
        float sy = vp.y + 4.f + std::clamp(u.scroll.y / maxS, 0.f, 1.f) * (vp.h - 8.f - th);
        fillRR(u.cs, W - 5.5f, sy, 3.f, th, 1.5f, rgb(0xFFFFFF, 96));
    }

    if (singleCol) {
        drawFooterPanel(u.cs, H - footH, footH, rgb(0x064223), rgb(0xFFFFFF, 58));
        SDL_FRect b{cx, H - footH + 10.f, cw, btnH};
        bool pr = pressedRect(b);
        float am = pr ? 0.88f : 1.f;
        SDL_FRect d = b;
        if (pr) { d.x += b.w * 0.01f; d.y += b.h * 0.01f; d.w *= 0.98f; d.h *= 0.98f; }
        shadowRR(u.cs, d.x, d.y, d.w, d.h, 13.f, 3.f, 8.f, BLACK, 0.28f);
        fillRR(u.cs, d.x, d.y, d.w, d.h, 13.f, rgb(0xFACC15), am);
        strokeRR(u.cs, d.x, d.y, d.w, d.h, 13.f, 1.25f, rgb(0xFEF08A), am);
        const std::string lbl = "Select Paragraph";
        float tw = textWidth(u.cs, lbl, BOLD, 14.f), aw = 14.f, gap2 = 8.f;
        float sx = d.x + (d.w - (tw + gap2 + aw)) * 0.5f;
        float th = fontHeight(u.cs, BOLD, 14.f);
        Color fg = rgb(0x1A1A1A);
        drawText(u.cs, lbl, sx, d.y + (d.h - th) * 0.5f, BOLD, 14.f, fg, am);
        drawArrowRight(u.cs, sx + tw + gap2 + aw * 0.5f, d.y + d.h * 0.5f, 11.f, 2.f, fg, am);
        addHit(b, [&st] {
            st.paragraphOpen = true;
            st.paragraphPulseT = 1.f;
        });
    }

    return st.configOpen;
}

void resetConfigUi() {
    ConfigUi& u = ui();
    u.hits.clear();
    u.toggleAnim.clear();
    u.toggleWrapCache.clear();
    u.in.down = false;
    u.in.dragging = false;
    u.in.seenFinger = false;
    u.hasFinger = false;
    u.scrollVel = 0.f;
    u.lastMoveNs = 0;
}

}  // namespace TypingTestGfx
