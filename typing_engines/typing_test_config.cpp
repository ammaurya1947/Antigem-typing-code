#include "typing_test_gfx.hpp"
#include "paragraph_bank.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace TypingTestGfx {
namespace {

const Color NAVY      = rgb(0x1A5276);
const Color WHITE     = rgb(0xFFFFFF);
const Color BLACK     = rgb(0x000000);
const Color CARD_BG   = rgb(0xFFFFFF);
const Color CARD_BDR  = rgb(0xDCE6E0);

const int TIME_OPTIONS[8] = {2, 5, 10, 15, 20, 25, 30, 60};

struct ConfigUi {
    InputState in;
    Scroll scroll;
    std::vector<Hit> hits;
    bool hasClip = false;
    SDL_FRect hitClip{0, 0, 0, 0};
    float dt = 0.016f;
    float navH = 44.f;
    std::unordered_map<const bool*, float> toggleAnim;
    CanvasState cs;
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

float labelH() { return fontHeight(ui().cs, SEMI, 10.f) + 6.f; }
float pillH() { return 12.f + fontHeight(ui().cs, SEMI, 12.5f); }
float timePillH() { return 10.f + fontHeight(ui().cs, MED, 12.5f); }
float timeGridH() { return 2.f * timePillH() + 6.f; }
float toggleRowH() { return std::max(fontHeight(ui().cs, REG, 12.5f), 21.f) + 6.f; }
float toggleBlockH(int n) { return n * toggleRowH(); }

void drawIOSToggle(float x, float y, bool& value, std::function<void()> onToggle = nullptr) {
    ConfigUi& u = ui();
    const float TRACK_W = 44.f, TRACK_H = 22.f, THUMB_SIZE = 18.f, THUMB_OFF = 2.f;
    const float THUMB_ON = TRACK_W - THUMB_SIZE - THUMB_OFF;

    auto it = u.toggleAnim.find(&value);
    if (it == u.toggleAnim.end()) it = u.toggleAnim.emplace(&value, value ? 1.f : 0.f).first;
    float target = value ? 1.f : 0.f;
    it->second += (target - it->second) * std::min(1.f, u.dt * 16.f);
    if (std::fabs(target - it->second) < 0.005f) it->second = target;
    float a = it->second;

    Color off = rgb(0xE2E5EC), on = rgb(0x2ECC71);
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
    addHit(SDL_FRect{x - 8.f, y - 6.f, TRACK_W + 16.f, TRACK_H + 12.f}, [vp, onToggle] {
        *vp = !*vp;
        if (onToggle) onToggle();
    });
}

void drawCardBg(float x, float y, float w, float h) {
    drawCard(ui().cs, x, y, w, h, 16.f, CARD_BG, CARD_BDR, 1.f, BLACK, 0.14f, 10.f);
}

void drawSectionHeader(float x, float y, int iconKind, const char* txt) {
    ConfigUi& u = ui();
    float lh = fontHeight(u.cs, SEMI, 10.5f);
    drawLabelIcon(u.cs, iconKind, x + 6.5f, y + lh * 0.5f, 6.f);
    drawText(u.cs, txt, x + 18.f, y, SEMI, 10.5f, rgb(0x7A828C));
}

void pillPair(float x, float y, float w, const char* a, const char* b, bool aActive, bool bActive,
              std::function<void()> onA, std::function<void()> onB) {
    ConfigUi& u = ui();
    float pw = (w - 10.f) * 0.5f, ph = pillH();
    auto drawOne = [&](float px, const char* label, bool active, std::function<void()> fn) {
        SDL_FRect r{px, y, pw, ph};
        float am = pressedRect(r) ? 0.84f : 1.f;
        fillRR(u.cs, px, y, pw, ph, 10.f, active ? NAVY : rgb(0xF1F3F6), am);
        strokeRR(u.cs, px, y, pw, ph, 10.f, 1.f, active ? NAVY : rgb(0xE2E6EC), am);
        drawTextCentered(u.cs, label, r, SEMI, 13.f, active ? WHITE : NAVY, am);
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
        } else if (pr || (!u.in.dragging && pointIn(r, u.in.mx, u.in.my))) {
            fillRR(u.cs, px, py, pw, ph, 9.f, rgb(0xF1F5F9), 1.f);
        }
        drawTextCentered(u.cs, std::to_string(TIME_OPTIONS[i]), r, active ? BOLD : MED, 13.f, active ? WHITE : NAVY, am);
        int v = TIME_OPTIONS[i];
        addHit(r, [onPick, v] { onPick(v); });
    }
}

float toggleRow(float x, float y, float w, const char* label, bool& value, std::function<void()> onToggle = nullptr) {
    ConfigUi& u = ui();
    float rh = toggleRowH(), content = rh - 6.f;
    drawText(u.cs, label, x, y + 3.f + (content - fontHeight(u.cs, REG, 12.5f)) * 0.5f, REG, 12.5f, rgb(0x1E293B));
    drawIOSToggle(x + w - 44.f, y + 3.f + (content - 22.f) * 0.5f, value, std::move(onToggle));
    return rh;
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
        case SDL_EVENT_FINGER_MOTION:
            if (u.in.down) {
                if (!u.in.dragging && std::hypot(dx - u.in.downX, dy - u.in.downY) > 8.f) u.in.dragging = true;
                if (u.in.dragging) u.scroll.y -= (dy - u.in.my);
            }
            u.in.mx = dx;
            u.in.my = dy;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button != SDL_BUTTON_LEFT || !inside) break;
            u.in.mx = u.in.downX = dx;
            u.in.my = u.in.downY = dy;
            u.in.down = true;
            u.in.dragging = false;
            break;
        case SDL_EVENT_FINGER_DOWN:
            if (!inside) break;
            u.in.mx = u.in.downX = dx;
            u.in.my = u.in.downY = dy;
            u.in.down = true;
            u.in.dragging = false;
            break;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT) break;
            u.in.mx = dx;
            u.in.my = dy;
            if (u.in.down && !u.in.dragging && inside) {
                for (size_t i = u.hits.size(); i-- > 0;) {
                    if (pointIn(u.hits[i].r, dx, dy)) {
                        auto fn = u.hits[i].fn;
                        u.in.down = false;
                        u.in.dragging = false;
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
            u.in.mx = dx;
            u.in.my = dy;
            if (e.type == SDL_EVENT_FINGER_UP && u.in.down && !u.in.dragging && inside) {
                for (size_t i = u.hits.size(); i-- > 0;) {
                    if (pointIn(u.hits[i].r, dx, dy)) {
                        auto fn = u.hits[i].fn;
                        u.in.down = false;
                        u.in.dragging = false;
                        fn();
                        return;
                    }
                }
            }
            u.in.down = false;
            u.in.dragging = false;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (inside) u.scroll.y -= e.wheel.y * 38.f;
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
    beginFrame(ren, mw, mh, 430.f, 660.f, u.cs);
    u.hits.clear();
    u.hasClip = false;

    const float W = u.cs.W, H = u.cs.H;
    drawGradient(u.cs, rgb(0x27AE60), rgb(0x145A32));
    drawGlow(u.cs, W * 0.90f, 55.f, 220.f, WHITE, 0.12f);
    drawGlow(u.cs, W * 0.10f, H * 0.65f, 240.f, rgb(0x3FCB7E), 0.14f);

    // Header bar matching reference: back chevron + centered "Customize Your Typing Test"
    const float navTop = 7.f;
    const float rowH = std::max(28.f, fontHeight(u.cs, SEMI, 15.f) + 8.f);
    {
        SDL_FRect backHit{12.f, navTop, 36.f, rowH};
        float am = pressedRect(backHit) ? 0.65f : 1.f;
        drawChevronLeft(u.cs, backHit.x + 14.f, backHit.y + rowH * 0.5f, 11.f, 2.2f, WHITE, am);
        addHit(backHit, [] {
            TypingTestSetup::close();
            pushToast("Returned to Home");
        });
        drawTextCentered(u.cs, "Customize Your Typing Test", SDL_FRect{48.f, navTop, std::max(100.f, W - 96.f), rowH}, SEMI, 15.f, WHITE);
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
        timeGrid(ix, y + 10.f + lblH, iw, st.cfg.duration, [&st](int v) { st.cfg.duration = v; });
        y += h + gap;
    }

    // 4. Backspace card
    {
        float h = 10.f + lblH + toggleRowH() + 8.f;
        drawCardBg(cx, y, cw, h);
        drawSectionHeader(ix, y + 9.f, 3, "BACKSPACE");
        toggleRow(ix, y + 10.f + lblH, iw, "Use Backspace", st.cfg.useBackspace);
        y += h + gap;
    }

    // 5. Word Highlight card (3 exact rows matching design)
    {
        float h = 10.f + lblH + toggleBlockH(3) + 8.f;
        drawCardBg(cx, y, cw, h);
        drawSectionHeader(ix, y + 9.f, 4, "WORD HIGHLIGHT");
        float ty = y + 10.f + lblH;
        ty += toggleRow(ix, ty, iw, "Highlight current word", st.cfg.highlightRunning);
        ty += toggleRow(ix, ty, iw, "Highlight wrong word (while typing)", st.cfg.highlightWrong);
        toggleRow(ix, ty, iw, "Highlight correct/wrong word (typed)", st.cfg.colorCorrect, [&st] {
            st.cfg.colorWrong = st.cfg.colorCorrect;
        });
        y += h + 10.f;
    }

    u.scroll.contentH = (y - origin);
    endScroll();

    if (u.scroll.contentH > vp.h + 1.f) {
        float maxS = u.scroll.contentH - vp.h;
        float th = std::max(28.f, vp.h * vp.h / u.scroll.contentH);
        float sy = vp.y + 4.f + std::clamp(u.scroll.y / maxS, 0.f, 1.f) * (vp.h - 8.f - th);
        fillRR(u.cs, W - 5.5f, sy, 3.f, th, 1.5f, rgb(0xFFFFFF, 96));
    }

    if (singleCol) {
        drawFooterPanel(u.cs, H - footH, footH, rgb(0x166438), rgb(0xFFFFFF, 42));
        SDL_FRect b{cx, H - footH + 10.f, cw, btnH};
        bool pr = pressedRect(b);
        float am = pr ? 0.88f : 1.f;
        SDL_FRect d = b;
        if (pr) { d.x += b.w * 0.01f; d.y += b.h * 0.01f; d.w *= 0.98f; d.h *= 0.98f; }
        shadowRR(u.cs, d.x, d.y, d.w, d.h, 13.f, 3.f, 8.f, BLACK, 0.24f);
        fillRR(u.cs, d.x, d.y, d.w, d.h, 13.f, rgb(0xF1C40F), am);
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
}

}  // namespace TypingTestGfx
