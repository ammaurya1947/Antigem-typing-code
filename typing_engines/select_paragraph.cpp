#include "typing_test_gfx.hpp"
#include "ar_typing_bank.hpp"
#include "paragraph_bank.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace TypingTestGfx {
namespace {

const Color NAVY            = rgb(0x1A5276);
const Color SELECTED_BG     = rgb(0xE8F4FD);
const Color SELECTED_BORDER = rgb(0x3498DB);
const Color YELLOW          = rgb(0xF1C40F);
const Color WHITE           = rgb(0xFFFFFF);
const Color BLACK           = rgb(0x000000);
const Color FOOTER_BG       = rgb(0x166438);
const Color META_COL        = rgb(0x64748B);

constexpr float CARD_OFF    = 9.f;
constexpr float BADGE_R     = 8.f;
constexpr float BADGE_GAP   = 6.f;
constexpr float BADGE_TXT   = 11.2f;
constexpr float HEAD_TXT    = 11.5f;
constexpr float PREVIEW_TXT = 12.5f;
constexpr float META_TXT    = 10.5f;
constexpr float HEAD_GAP    = 2.f;
constexpr float PREVIEW_GAP = 2.5f;

struct CachedCardLayout {
    bool wrapped = false;
    std::vector<std::string> lines;
    std::string ellipTopic;
    std::string ellipLeftMeta;
    std::string ellipRightMeta;
    float badgeW = 16.f;
    float rightMetaW = 0.f;
    int cachedAttempts = -1;
    float cardH = 100.f;
};

struct CachedArLayout {
    bool wrapped = false;
    std::string ellipTitle;
    float titleW = 0.f;
    float cardH = 38.f;
};

struct ParaUi {
    InputState in;
    Scroll scroll;
    std::vector<Hit> hits;
    bool hasClip = false;
    SDL_FRect hitClip{0, 0, 0, 0};
    CanvasState cs;
    uint64_t cachedSeq = 0;
    uint64_t cachedArRev = 0;
    std::string cachedArLang;
    float cachedW = -1.f;
    float cachedScale = -1.f;
    std::vector<CachedCardLayout> cardCache;
    std::vector<CachedArLayout> arCache;
    bool hasFinger = false;
    SDL_FingerID activeFinger = 0;
    float scrollVel = 0.f;
    Uint64 lastMoveNs = 0;
};

ParaUi& pui() {
    static ParaUi u;
    return u;
}

void addHit(SDL_FRect r, std::function<void()> fn) {
    ParaUi& u = pui();
    if (u.hasClip) r = intersectRect(r, u.hitClip);
    if (r.w <= 0.f || r.h <= 0.f) return;
    u.hits.push_back({r, std::move(fn)});
}

bool pressedRect(SDL_FRect r) {
    ParaUi& u = pui();
    if (u.hasClip) r = intersectRect(r, u.hitClip);
    return u.in.down && !u.in.dragging && pointIn(r, u.in.downX, u.in.downY) && pointIn(r, u.in.mx, u.in.my);
}

void beginScroll(const SDL_FRect& vp) {
    ParaUi& u = pui();
    u.scroll.y = std::clamp(u.scroll.y, 0.f, std::max(0.f, u.scroll.contentH - vp.h));
    setClipDp(u.cs, &vp);
    u.hasClip = true;
    u.hitClip = vp;
}

void endScroll() {
    ParaUi& u = pui();
    setClipDp(u.cs, nullptr);
    u.hasClip = false;
}

void ensureCardWrapped(CachedCardLayout& lay, const ParagraphBank::ParagraphItem& p, size_t idx,
                       float previewW, float headRowH, float previewLineH, float metaH) {
    ParaUi& u = pui();
    if (!lay.wrapped) {
        const std::string num = std::to_string(idx + 1);
        lay.badgeW = std::max(BADGE_R * 2.f, textWidth(u.cs, num, SEMI, BADGE_TXT) + 9.f);
        const float wrapW = std::max(40.f, previewW - (lay.badgeW + BADGE_GAP));
        std::vector<std::string> lines = wrapText(u.cs, p.preview.empty() ? p.text : p.preview, MED, PREVIEW_TXT, wrapW);
        if (lines.size() > 2) {
            lines.resize(2);
            lines[1] = ellipsize(u.cs, lines[1], MED, PREVIEW_TXT, wrapW, true);
        }
        float contentH = headRowH + HEAD_GAP + lines.size() * previewLineH + PREVIEW_GAP + metaH;
        lay.cardH = 2.f * CARD_OFF + contentH;
        lay.lines = std::move(lines);
        lay.ellipTopic = p.topic.empty() ? std::string() : ellipsize(u.cs, p.topic, SEMI, HEAD_TXT, wrapW);
        lay.cachedAttempts = -1;
        lay.wrapped = true;
    }
    if (lay.cachedAttempts != p.attempts) {
        lay.cachedAttempts = p.attempts;
        std::string leftMeta = std::to_string(p.keystrokes) + " keystrokes \xE2\x80\xA2 " +
                               std::to_string(p.words) + " words";
        std::string rightMeta = "Attempts : " + std::to_string(p.attempts);
        float rwMeta = textWidth(u.cs, rightMeta, REG, META_TXT);
        if (rwMeta > previewW) {
            rightMeta = ellipsize(u.cs, rightMeta, REG, META_TXT, std::max(20.f, previewW));
            rwMeta = textWidth(u.cs, rightMeta, REG, META_TXT);
        }
        float maxLeftW = std::max(0.f, previewW - rwMeta - 8.f);
        if (maxLeftW > 12.f) {
            if (textWidth(u.cs, leftMeta, REG, META_TXT) > maxLeftW) {
                leftMeta = ellipsize(u.cs, leftMeta, REG, META_TXT, maxLeftW);
            }
            lay.ellipLeftMeta = std::move(leftMeta);
        } else {
            lay.ellipLeftMeta.clear();
        }
        lay.ellipRightMeta = std::move(rightMeta);
        lay.rightMetaW = rwMeta;
    }
}

void rebuildCardLayouts(const std::vector<ParagraphBank::ParagraphItem>& items, float previewW) {
    ParaUi& u = pui();
    auto& st = shared();
    if (u.cachedSeq == st.filterSeq && std::fabs(u.cachedW - previewW) < 0.5f &&
        std::fabs(u.cachedScale - u.cs.dpScale) < 0.01f && u.cardCache.size() == items.size()) {
        return;
    }
    if (u.cachedSeq != st.filterSeq) {
        u.scroll.y = 0.f;
    }
    u.cachedSeq = st.filterSeq;
    u.cachedArRev = 0;
    u.cachedW = previewW;
    u.cachedScale = u.cs.dpScale;
    u.cardCache.clear();
    u.cardCache.resize(items.size());

    const float previewLineH = std::max(15.5f, fontHeight(u.cs, MED, PREVIEW_TXT) + 1.f);
    const float headRowH = std::max(BADGE_R * 2.f, fontHeight(u.cs, SEMI, HEAD_TXT));
    const float metaH = fontHeight(u.cs, REG, META_TXT);
    const float estH = 2.f * CARD_OFF + (headRowH + HEAD_GAP + 2.f * previewLineH + PREVIEW_GAP + metaH);
    for (size_t i = 0; i < items.size(); ++i) {
        u.cardCache[i].cardH = estH;
    }
}

void rebuildArLayouts(const std::vector<ArTypingBank::ArPassage>& items, float previewW,
                      uint64_t arRev, const std::string& lang) {
    ParaUi& u = pui();
    if (u.cachedArRev == arRev && u.cachedArLang == lang &&
        std::fabs(u.cachedW - previewW) < 0.5f && std::fabs(u.cachedScale - u.cs.dpScale) < 0.01f &&
        u.arCache.size() == items.size()) {
        return;
    }
    if (u.cachedArLang != lang) {
        u.scroll.y = 0.f;
    }
    u.cachedArRev = arRev;
    u.cachedArLang = lang;
    u.cachedSeq = 0;
    u.cachedW = previewW;
    u.cachedScale = u.cs.dpScale;
    u.arCache.clear();
    u.arCache.resize(items.size());

    const float rowH = std::max(38.f, fontHeight(u.cs, REG, 12.5f) + 18.f);
    for (size_t i = 0; i < items.size(); ++i) {
        u.arCache[i].cardH = rowH;
    }
}

void launchArPassage(const ArTypingBank::ArPassage& p) {
    auto& st = shared();
    st.cfg.selectedParagraphId = p.id;
    st.cfg.selectedParagraphTopic = p.title.empty() ? p.id : p.title;
    std::string lang = (st.cfg.language == "hi") ? "Hindi" : "English";
    pushToast("Starting AR (" + p.difficultyCode + "): " + st.cfg.selectedParagraphTopic + " (" + lang + ", " +
              std::to_string(st.cfg.duration) + "m)");
    ParagraphBank::recordAttempt("ar_" + p.id);
    TypingTestSetup::requestStart(p.text);
}

void handleArStartClick() {
    auto& st = shared();
    const auto& arSnap = ArTypingBank::state();
    if (arSnap.hasError && arSnap.isNetworkError) {
        pushToast("No internet connection. Please connect to load AR Typing passages.");
        return;
    }
    const auto& items = ArTypingBank::listFor(st.cfg.language);
    if (items.empty()) {
        pushToast(arSnap.isNetworkError ? "No internet connection. Please connect to load AR Typing passages."
                                        : "No AR passages available");
        return;
    }
    const ArTypingBank::ArPassage* chosen = nullptr;
    if (!st.cfg.selectedParagraphId.empty()) {
        for (const auto& it : items) {
            if (it.id == st.cfg.selectedParagraphId) { chosen = &it; break; }
        }
    }
    if (!chosen) {
        chosen = &items[(size_t)SDL_rand((Sint32)items.size())];
    }
    launchArPassage(*chosen);
}

void handleStartClick(const std::vector<ParagraphBank::ParagraphItem>& items) {
    if (items.empty()) {
        pushToast("No paragraphs available for this filter");
        return;
    }
    auto& st = shared();
    const ParagraphBank::ParagraphItem* chosen = nullptr;
    if (!st.cfg.selectedParagraphId.empty()) {
        for (const auto& it : items) {
            if (it.id == st.cfg.selectedParagraphId) { chosen = &it; break; }
        }
    }
    if (!chosen) {
        chosen = &items[(size_t)SDL_rand((Sint32)items.size())];
        st.cfg.selectedParagraphId = chosen->id;
    }
    std::string label = chosen->topic.empty() ? chosen->id : chosen->topic;
    st.cfg.selectedParagraphTopic = label;
    std::string lang = (st.cfg.language == "hi") ? "Hindi" : "English";
    std::string diff = (st.cfg.difficulty == "ar") ? "AR" : ((st.cfg.difficulty == "advanced") ? "Advanced" : "Standard");
    pushToast("Starting " + label + " (" + lang + " · " + diff + ", " +
              std::to_string(st.cfg.duration) + "m)");
    ParagraphBank::recordAttempt(chosen->id);
    TypingTestSetup::requestStart(chosen->text);
}

}  // namespace

void onParagraphEvent(const SDL_Event& e, float lx, float ly, bool inside, int rw, int rh) {
    ParaUi& u = pui();
    if (u.cs.dpScale <= 0.f) u.cs.dpScale = 1.f;
    (void)rw; (void)rh;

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
                if (shared().singleColumnMode) shared().paragraphOpen = false;
                else TypingTestSetup::close();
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
                u.scroll.y -= wy * 44.f;
                u.scrollVel = 0.f;
            }
            break;
        default:
            break;
    }
}

bool drawParagraphPanel(SDL_Renderer* ren, float dt, int rw, int rh) {
    ParaUi& u = pui();
    auto& st = shared();
    if ((!st.configOpen && !st.examOpen) || !st.paragraphOpen) return false;

    if (st.paragraphPulseT > 0.f) {
        st.paragraphPulseT = std::max(0.f, st.paragraphPulseT - dt * 2.f);
    }

    float clampedDt = std::clamp(dt, 0.0005f, 0.05f);
    if (!(u.in.down && u.in.dragging)) {
        if (std::fabs(u.scrollVel) > 20.f) {
            u.scroll.y += u.scrollVel * clampedDt;
            u.scrollVel *= std::exp(-4.f * clampedDt);
        } else {
            u.scrollVel = 0.f;
        }
    }

    beginFrame(ren, rw, rh, 430.f, 660.f, u.cs);
    u.hits.clear();
    u.hasClip = false;

    const float W = u.cs.W, H = u.cs.H;
    drawGradient(u.cs, rgb(0x0D8247), rgb(0x063E21));
    drawGlow(u.cs, W * 0.85f, 45.f, 160.f, WHITE, 0.08f);
    if (st.paragraphPulseT > 0.01f) {
        drawGlow(u.cs, W * 0.5f, H * 0.4f, 260.f, YELLOW, 0.12f * st.paragraphPulseT);
    }

    const bool isArMode = (st.cfg.source == "exam" && st.cfg.difficulty == "ar");
    if (isArMode) {
        ArTypingBank::refreshIfNeeded(false);
    }
    static const std::vector<ArTypingBank::ArPassage> kEmptyAr;
    static const std::vector<ParagraphBank::ParagraphItem> kEmptyItems;
    const auto& arSnap = ArTypingBank::state();
    const auto& arItems = isArMode ? ArTypingBank::listFor(st.cfg.language) : kEmptyAr;
    const int arTotCnt = isArMode ? ArTypingBank::countFor(st.cfg.language) : 0;
    const auto& items = isArMode ? kEmptyItems : ParagraphBank::listFor(st.cfg.language, st.cfg.difficulty);

    const bool singleCol = st.singleColumnMode;
    // Header (aligned with mid Config header; back button when shown full-screen on Phone)
    const float pillH = std::max(28.f, 14.f + fontHeight(u.cs, SEMI, 11.5f));
    const float rowH = std::max(38.f, fontHeight(u.cs, BOLD, 15.5f) + 10.f);
    const float headerTop = 10.f;
    {
        float titleX = 16.f;
        if (singleCol) {
            SDL_FRect backHit{6.f, headerTop, 42.f, std::max(rowH, 42.f)};
            float am = pressedRect(backHit) ? 0.65f : 1.f;
            drawChevronLeft(u.cs, backHit.x + 18.f, headerTop + rowH * 0.5f, 11.f, 2.2f, WHITE, am);
            addHit(backHit, [&st] { st.paragraphOpen = false; });
            titleX = 46.f;
        }

        std::string fLbl;
        if (isArMode) {
            fLbl = std::string(st.cfg.language == "hi" ? "HI \xC2\xB7 AR" : "EN \xC2\xB7 AR") +
                   " (" + std::to_string(arTotCnt) + ")";
        } else {
            fLbl = std::string(st.cfg.language == "hi" ? "HI" : "EN") + " \xC2\xB7 " +
                   (st.cfg.difficulty == "advanced" ? "Adv" : "Std") + " (" + std::to_string(items.size()) + ")";
        }
        float fw = textWidth(u.cs, fLbl, SEMI, 11.5f) + 22.f;
        SDL_FRect fp{W - 16.f - fw, headerTop + (rowH - pillH) * 0.5f, fw, pillH};
        fillRR(u.cs, fp.x, fp.y, fp.w, fp.h, fp.h * 0.5f, rgb(0xFFFFFF, 48));
        strokeRR(u.cs, fp.x, fp.y, fp.w, fp.h, fp.h * 0.5f, 1.f, rgb(0xFFFFFF, 82));
        drawTextCentered(u.cs, fLbl, fp, SEMI, 11.5f, WHITE);

        float rightLimit = fp.x - 8.f;
        std::string hdrTitle = ellipsize(u.cs, isArMode ? "AR Typing Passages" : "Select Paragraph", BOLD, 15.5f, std::max(40.f, rightLimit - titleX));
        drawText(u.cs, hdrTitle, titleX,
                 headerTop + (rowH - fontHeight(u.cs, BOLD, 15.5f)) * 0.5f, BOLD, 15.5f, WHITE);
    }
    float headerH = headerTop + rowH + 6.f;

    const float cardW = std::min(W - 32.f, 490.f);
    const float cardX = (W - cardW) * 0.5f;

    const float btnH = 26.f + fontHeight(u.cs, BOLD, 14.f);
    const float footH = 10.f + btnH + 12.f;

    SDL_FRect arBox{cardX, headerH + 2.f, cardW, std::max(88.f, H - (headerH + 2.f) - footH - 8.f)};
    SDL_FRect vp = isArMode
        ? SDL_FRect{arBox.x + 4.f, arBox.y + 5.f, arBox.w - 8.f, std::max(50.f, arBox.h - 10.f)}
        : SDL_FRect{0.f, headerH, W, std::max(80.f, H - headerH - footH)};

    const float off = CARD_OFF;
    const float previewW = std::max(80.f, cardW - 2.f * off);
    if (isArMode) {
        rebuildArLayouts(arItems, previewW, arSnap.revision, st.cfg.language);
        drawCard(u.cs, arBox.x, arBox.y, arBox.w, arBox.h, 10.f, WHITE, rgb(0xD8E0E8), 1.1f, BLACK, 0.12f, 8.f);
    } else {
        rebuildCardLayouts(items, previewW);
    }

    float totalH = 4.f;
    if (isArMode) {
        if (arItems.empty() || (arSnap.hasError && arSnap.isNetworkError)) totalH = vp.h;
        else for (const auto& c : u.arCache) totalH += c.cardH + 2.f;
        totalH += 4.f;
    } else {
        for (const auto& c : u.cardCache) totalH += c.cardH + 10.f;
    }
    u.scroll.contentH = totalH;

    beginScroll(vp);
    float y = vp.y - u.scroll.y + 4.f;
    const float previewLineH = std::max(15.5f, fontHeight(u.cs, MED, PREVIEW_TXT) + 1.f);
    const float headRowH = std::max(BADGE_R * 2.f, fontHeight(u.cs, SEMI, HEAD_TXT));
    const float metaH = fontHeight(u.cs, REG, META_TXT);

    if (isArMode) {
        const float boxInX = arBox.x + 5.f;
        const float boxInW = arBox.w - 18.f; // leaves clean room for internal thin scrollbar
        if (arSnap.hasError && (arSnap.isNetworkError || arItems.empty())) {
            std::string subMsg = arSnap.isNetworkError
                ? "Connect to the internet to load AR Typing passages."
                : arSnap.errorMessage;
            float errWrapW = std::max(60.f, arBox.w - 30.f);
            std::vector<std::string> errLines = wrapText(u.cs, subMsg, REG, 11.f, errWrapW);
            if (errLines.size() > 4) {
                errLines.resize(4);
                errLines[3] = ellipsize(u.cs, errLines[3], REG, 11.f, errWrapW, true);
            }
            float errLineH = fontHeight(u.cs, REG, 11.f) + 2.f;
            float blockH = 28.f + (float)errLines.size() * errLineH + 14.f + 40.f;
            float cyErr = arBox.y + std::max(16.f, (arBox.h - blockH) * 0.42f);
            std::string errTitle = ellipsize(u.cs, arSnap.isNetworkError ? "No Internet Connection" : "Unable to Load AR Passages",
                                             BOLD, 14.f, std::max(60.f, arBox.w - 28.f));
            drawTextCentered(u.cs, errTitle, SDL_FRect{arBox.x + 14.f, cyErr, arBox.w - 28.f, 24.f}, BOLD, 14.f, rgb(0xB91C1C));
            float lyErr = cyErr + 28.f;
            for (const auto& ln : errLines) {
                drawTextCentered(u.cs, ln, SDL_FRect{arBox.x + 15.f, lyErr, arBox.w - 30.f, errLineH}, REG, 11.f, META_COL);
                lyErr += errLineH;
            }
            SDL_FRect rbtn{arBox.x + (arBox.w - 118.f) * 0.5f, lyErr + 14.f, 118.f, 40.f};
            fillRR(u.cs, rbtn.x, rbtn.y, rbtn.w, rbtn.h, 8.f, NAVY);
            drawTextCentered(u.cs, "Retry", rbtn, BOLD, 12.f, WHITE);
            addHit(rbtn, [] { ArTypingBank::refreshIfNeeded(true); });
        } else if (arSnap.loading && arItems.empty()) {
            drawTextCentered(u.cs, "Loading AR Typing passages...", arBox, SEMI, 13.f, NAVY);
        } else if (arItems.empty()) {
            float cyEmp = arBox.y + std::max(16.f, (arBox.h - 86.f) * 0.42f);
            drawTextCentered(u.cs, "No AR passages available right now",
                             SDL_FRect{arBox.x + 12.f, cyEmp, arBox.w - 24.f, 24.f}, SEMI, 12.5f, META_COL);
            SDL_FRect rbtn{arBox.x + (arBox.w - 118.f) * 0.5f, cyEmp + 36.f, 118.f, 40.f};
            fillRR(u.cs, rbtn.x, rbtn.y, rbtn.w, rbtn.h, 8.f, NAVY);
            drawTextCentered(u.cs, "Refresh", rbtn, BOLD, 12.f, WHITE);
            addHit(rbtn, [] { ArTypingBank::refreshIfNeeded(true); });
        } else {

        const float titleSz = 12.5f;
        const float titleH = fontHeight(u.cs, REG, titleSz);
        for (size_t i = 0; i < arItems.size(); ++i) {
            const auto& para = arItems[i];
            auto& ac = u.arCache[i];
            float rowH = ac.cardH;

            if (y + rowH < vp.y - 10.f) { y += rowH + 2.f; continue; }
            if (y > vp.y + vp.h + 10.f) break;

            bool isSelected = (st.cfg.selectedParagraphId == para.id);
            SDL_FRect rowRect{boxInX, y, boxInW, rowH};
            bool hovered = !u.in.dragging && !u.hasFinger && pointIn(rowRect, u.in.mx, u.in.my);
            if (isSelected) {
                fillRR(u.cs, rowRect.x, rowRect.y, rowRect.w, rowRect.h, 6.f, rgb(0xEDF1F5));
            } else if (hovered) {
                fillRR(u.cs, rowRect.x, rowRect.y, rowRect.w, rowRect.h, 6.f, rgb(0xF6F8FA));
            }

            // Outlined [E] / [M] / [H] badge immediately next to the title text (matching AR Typing list)
            std::string code = para.difficultyCode.empty() ? "M" : para.difficultyCode;
            Color dFg = rgb(0xC94A4A), dBg = rgb(0xFFF5F5), dRim = rgb(0xDC6B6B);
            if (code == "E")      { dFg = rgb(0x2E8B57); dBg = rgb(0xF4FBF7); dRim = rgb(0x56B67F); }
            else if (code == "M") { dFg = rgb(0xC98212); dBg = rgb(0xFFFDF5); dRim = rgb(0xE5A93C); }

            const float diffW = 25.f, diffH = 19.f, badgeGap = 8.f;
            const float titleX = rowRect.x + 11.f;
            const float maxTitleW = std::max(40.f, (rowRect.x + rowRect.w - 8.f) - titleX - badgeGap - diffW);
            if (!ac.wrapped) {
                ac.ellipTitle = ellipsize(u.cs, para.title, REG, titleSz, maxTitleW);
                ac.titleW = textWidth(u.cs, ac.ellipTitle, REG, titleSz);
                ac.wrapped = true;
            }
            drawText(u.cs, ac.ellipTitle, titleX, y + (rowH - titleH) * 0.5f, REG, titleSz, rgb(0x1E293B));

            float diffX = titleX + ac.titleW + badgeGap;
            float diffY = y + (rowH - diffH) * 0.5f;
            fillRR(u.cs, diffX, diffY, diffW, diffH, 5.5f, dBg);
            strokeRR(u.cs, diffX, diffY, diffW, diffH, 5.5f, 1.1f, dRim);
            drawTextCentered(u.cs, code, SDL_FRect{diffX, diffY - 0.5f, diffW, diffH}, SEMI, 11.4f, dFg);

            std::string pid = para.id;
            addHit(rowRect, [&st, pid] {
                st.cfg.selectedParagraphId = (st.cfg.selectedParagraphId == pid) ? std::string() : pid;
            });

            y += rowH + 2.f;
        }
        }
    } else {
        if (items.empty()) {
            float eh = 96.f;
            drawCard(u.cs, cardX, y + 8.f, cardW, eh, 15.f, WHITE, rgb(0xE2E8F0), 1.f, BLACK, 0.12f, 10.f);
            drawTextCentered(u.cs, "No paragraphs found", SDL_FRect{cardX, y + 8.f, cardW, eh}, SEMI, 13.5f, META_COL);
        }

        for (size_t i = 0; i < items.size(); ++i) {
            const auto& para = items[i];
            auto& lay = u.cardCache[i];
            float h = lay.cardH;

            if (y + h < vp.y - 30.f) { y += h + 10.f; continue; }
            if (y > vp.y + vp.h + 30.f) break;

            ensureCardWrapped(lay, para, i, previewW, headRowH, previewLineH, metaH);
            h = lay.cardH;

            bool isSelected = (st.cfg.selectedParagraphId == para.id);
            Color borderCol = isSelected ? SELECTED_BORDER : rgb(0xE5EAE8);
            Color fillCol = isSelected ? SELECTED_BG : WHITE;
            Color shadCol = isSelected ? SELECTED_BORDER : BLACK;
            float shadAlpha = isSelected ? 0.25f : 0.12f;
            drawCard(u.cs, cardX, y, cardW, h, 15.f, fillCol, borderCol, isSelected ? 1.6f : 1.f, shadCol, shadAlpha, isSelected ? 11.f : 9.f);

            float cx = cardX + off, cy = y + off;
            std::string num = std::to_string(i + 1);
            float badgeH = BADGE_R * 2.f;
            float badgeW = lay.badgeW;
            float badgeY = cy + (headRowH - badgeH) * 0.5f;
            Color badgeFill = isSelected ? rgb(0xD4E8F7) : rgb(0xEAF2F8);
            Color badgeBorder = isSelected ? SELECTED_BORDER : rgb(0xC8DAE8);
            Color badgeText = isSelected ? NAVY : rgb(0x3E6480);
            fillRR(u.cs, cx, badgeY, badgeW, badgeH, badgeH * 0.5f, badgeFill);
            strokeRR(u.cs, cx, badgeY, badgeW, badgeH, badgeH * 0.5f, isSelected ? 1.3f : 1.f, badgeBorder);
            drawTextCentered(u.cs, num, SDL_FRect{cx, badgeY, badgeW, badgeH}, SEMI, BADGE_TXT, badgeText);

            const float contentX = cx + badgeW + BADGE_GAP;
            float tx = contentX;
            if (!lay.ellipTopic.empty()) {
                float th = fontHeight(u.cs, SEMI, HEAD_TXT);
                drawText(u.cs, lay.ellipTopic, contentX, cy + (headRowH - th) * 0.5f, SEMI, HEAD_TXT, isSelected ? NAVY : rgb(0x0F172A));
            }

            float ty = cy + headRowH + HEAD_GAP;
            for (size_t l = 0; l < lay.lines.size(); ++l) {
                drawText(u.cs, lay.lines[l], tx, ty + l * previewLineH, MED, PREVIEW_TXT, rgb(0x334155));
            }
            ty += lay.lines.size() * previewLineH + PREVIEW_GAP;

            if (!lay.ellipLeftMeta.empty()) {
                drawText(u.cs, lay.ellipLeftMeta, cx, ty, REG, META_TXT, META_COL);
            }
            drawText(u.cs, lay.ellipRightMeta, cx + previewW - lay.rightMetaW, ty, REG, META_TXT, META_COL);

            std::string id = para.id;
            addHit(SDL_FRect{cardX, y, cardW, h}, [&st, id] {
                st.cfg.selectedParagraphId = (st.cfg.selectedParagraphId == id) ? std::string() : id;
            });
            y += h + 10.f;
        }
    }
    if (!isArMode) {
        float newTotal = 4.f;
        for (const auto& c : u.cardCache) newTotal += c.cardH + 10.f;
        u.scroll.contentH = newTotal;
    }
    endScroll();

    if (u.scroll.y <= 0.f || u.scroll.y >= std::max(0.f, u.scroll.contentH - vp.h)) u.scrollVel = 0.f;
    // Scrollbar indicator
    if (isArMode) {
        if (u.scroll.contentH > vp.h + 1.f) {
            float sbX = arBox.x + arBox.w - 8.f;
            float sbTop = arBox.y + 8.f, sbH = std::max(24.f, arBox.h - 16.f);
            float maxS = u.scroll.contentH - vp.h;
            float th = std::max(28.f, sbH * vp.h / u.scroll.contentH);
            float sy = sbTop + std::clamp(u.scroll.y / maxS, 0.f, 1.f) * (sbH - th);
            fillRR(u.cs, sbX, sbTop, 4.f, sbH, 2.f, rgb(0xF1F5F9));
            fillRR(u.cs, sbX, sy, 4.f, th, 2.f, rgb(0xCBD5E1));
        }
        strokeRR(u.cs, arBox.x, arBox.y, arBox.w, arBox.h, 10.f, 1.1f, rgb(0xD8E0E8));
    } else if (u.scroll.contentH > vp.h + 1.f) {
        float maxS = u.scroll.contentH - vp.h;
        float th = std::max(28.f, vp.h * vp.h / u.scroll.contentH);
        float sy = vp.y + 4.f + std::clamp(u.scroll.y / maxS, 0.f, 1.f) * (vp.h - 8.f - th);
        fillRR(u.cs, W - 6.f, sy, 3.2f, th, 1.6f, rgb(0xFFFFFF, 96));
    }

    // Sticky footer CTA (Navy random / Yellow Start Test on selection)
    bool hasSelection = false;
    if (!st.cfg.selectedParagraphId.empty()) {
        if (isArMode) {
            if (!(arSnap.hasError && arSnap.isNetworkError)) {
                for (const auto& it : arItems) {
                    if (it.id == st.cfg.selectedParagraphId) { hasSelection = true; break; }
                }
            }
        } else {
            for (const auto& it : items) {
                if (it.id == st.cfg.selectedParagraphId) { hasSelection = true; break; }
            }
        }
    }
    drawFooterPanel(u.cs, H - footH, footH, FOOTER_BG, rgb(0xFFFFFF, 42));
    SDL_FRect b{cardX, H - footH + 10.f, cardW, btnH};
    bool pr = pressedRect(b);
    float am = pr ? 0.88f : 1.f;
    SDL_FRect d = b;
    if (pr) {
        d.x += b.w * 0.01f; d.y += b.h * 0.01f; d.w *= 0.98f; d.h *= 0.98f;
    }
    shadowRR(u.cs, d.x, d.y, d.w, d.h, 13.f, 3.f, 8.f, BLACK, 0.24f);
    fillRR(u.cs, d.x, d.y, d.w, d.h, 13.f, hasSelection ? YELLOW : NAVY, am);
    if (hasSelection) {
        const std::string lbl = (st.cfg.source == "exam") ? "Start Exam" : "Start Test";
        float tw = textWidth(u.cs, lbl, BOLD, 14.f), aw = 14.f, gap = 8.f;
        float sx = d.x + (d.w - (tw + gap + aw)) * 0.5f;
        float th = fontHeight(u.cs, BOLD, 14.f);
        Color fg = rgb(0x1A1A1A);
        drawText(u.cs, lbl, sx, d.y + (d.h - th) * 0.5f, BOLD, 14.f, fg, am);
        drawArrowRight(u.cs, sx + tw + gap + aw * 0.5f, d.y + d.h * 0.5f, 11.f, 2.f, fg, am);
    } else {
        drawTextCentered(u.cs, "Start with Random Paragraph", d, BOLD, 14.f, WHITE, am);
    }
    addHit(b, [isArMode, &items] {
        if (isArMode) handleArStartClick();
        else handleStartClick(items);
    });

    return (st.configOpen || st.examOpen) && st.paragraphOpen;
}

void resetParagraphUi() {
    ParaUi& u = pui();
    u.hits.clear();
    u.cardCache.clear();
    u.arCache.clear();
    u.cachedW = -1.f;
    u.cachedScale = -1.f;
    u.cachedSeq = 0;
    u.cachedArRev = 0;
    u.cachedArLang.clear();
    u.in.down = false;
    u.in.dragging = false;
    u.in.seenFinger = false;
    u.hasFinger = false;
    u.scrollVel = 0.f;
    u.lastMoveNs = 0;
}

}  // namespace TypingTestGfx
