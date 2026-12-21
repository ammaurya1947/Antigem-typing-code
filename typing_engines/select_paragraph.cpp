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
constexpr float BADGE_TXT   = 10.f;
constexpr float HEAD_TXT    = 11.5f;
constexpr float PREVIEW_TXT = 12.5f;
constexpr float META_TXT    = 10.5f;
constexpr float HEAD_GAP    = 2.f;
constexpr float PREVIEW_GAP = 2.5f;

struct CachedCardLayout {
    std::vector<std::string> lines;
    float cardH = 100.f;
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
    bool cachedArToday = true;
    std::string cachedArLang;
    float cachedW = -1.f;
    std::vector<CachedCardLayout> cardCache;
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

void rebuildCardLayouts(const std::vector<ParagraphBank::ParagraphItem>& items, float previewW) {
    ParaUi& u = pui();
    auto& st = shared();
    if (u.cachedSeq == st.filterSeq && std::fabs(u.cachedW - previewW) < 0.5f && u.cardCache.size() == items.size()) {
        return;
    }
    if (u.cachedSeq != st.filterSeq) {
        u.scroll.y = 0.f;
    }
    u.cachedSeq = st.filterSeq;
    u.cachedW = previewW;
    u.cardCache.clear();
    u.cardCache.resize(items.size());

    const float previewLineH = std::max(15.5f, fontHeight(u.cs, MED, PREVIEW_TXT) + 1.f);
    const float headRowH = std::max(BADGE_R * 2.f, fontHeight(u.cs, SEMI, HEAD_TXT));
    const float metaH = fontHeight(u.cs, REG, META_TXT);
    const float off = CARD_OFF;

    for (size_t i = 0; i < items.size(); ++i) {
        const auto& p = items[i];
        std::vector<std::string> lines = wrapText(u.cs, p.preview.empty() ? p.text : p.preview, MED, PREVIEW_TXT, previewW);
        if (lines.size() > 2) {
            lines.resize(2);
            lines[1] = ellipsize(u.cs, lines[1], MED, PREVIEW_TXT, previewW, true);
        }
        float contentH = headRowH + HEAD_GAP + lines.size() * previewLineH + PREVIEW_GAP + metaH;
        u.cardCache[i].cardH = 2.f * off + contentH;
        u.cardCache[i].lines = std::move(lines);
    }
}

void rebuildArLayouts(const std::vector<ArTypingBank::ArPassage>& items, float previewW,
                      uint64_t arRev, bool arToday, const std::string& lang) {
    ParaUi& u = pui();
    if (u.cachedArRev == arRev && u.cachedArToday == arToday && u.cachedArLang == lang &&
        std::fabs(u.cachedW - previewW) < 0.5f && u.cardCache.size() == items.size()) {
        return;
    }
    if (u.cachedArToday != arToday || u.cachedArLang != lang) {
        u.scroll.y = 0.f;
    }
    u.cachedArRev = arRev;
    u.cachedArToday = arToday;
    u.cachedArLang = lang;
    u.cachedW = previewW;
    u.cardCache.clear();
    u.cardCache.resize(items.size());

    const float previewLineH = std::max(15.5f, fontHeight(u.cs, MED, PREVIEW_TXT) + 1.f);
    const float headRowH = std::max(BADGE_R * 2.f, fontHeight(u.cs, SEMI, HEAD_TXT));
    const float metaH = std::max(24.f, fontHeight(u.cs, REG, META_TXT) + 10.f);
    const float off = CARD_OFF;

    for (size_t i = 0; i < items.size(); ++i) {
        const auto& p = items[i];
        std::vector<std::string> lines = wrapText(u.cs, p.preview.empty() ? p.text : p.preview, MED, PREVIEW_TXT, previewW);
        if (lines.size() > 2) {
            lines.resize(2);
            lines[1] = ellipsize(u.cs, lines[1], MED, PREVIEW_TXT, previewW, true);
        }
        float contentH = headRowH + HEAD_GAP + lines.size() * previewLineH + PREVIEW_GAP + 4.f + metaH;
        u.cardCache[i].cardH = 2.f * off + contentH;
        u.cardCache[i].lines = std::move(lines);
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
    const auto& items = ArTypingBank::listFor(st.cfg.language, st.arToday);
    if (items.empty()) {
        pushToast("No AR passages available for this date");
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
            if (inside) u.scroll.y -= e.wheel.y * 44.f;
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

    beginFrame(ren, rw, rh, 430.f, 660.f, u.cs);
    u.hits.clear();
    u.hasClip = false;

    const float W = u.cs.W, H = u.cs.H;
    drawGradient(u.cs, rgb(0x27AE60), rgb(0x145A32));
    drawGlow(u.cs, W * 0.85f, 45.f, 180.f, WHITE, 0.11f);
    if (st.paragraphPulseT > 0.01f) {
        drawGlow(u.cs, W * 0.5f, H * 0.4f, 260.f, YELLOW, 0.12f * st.paragraphPulseT);
    }

    const bool isArMode = (st.cfg.source == "exam" && st.cfg.difficulty == "ar");
    if (isArMode) {
        ArTypingBank::refreshIfNeeded(false);
    }
    const auto& arSnap = ArTypingBank::state();
    const auto& arItems = ArTypingBank::listFor(st.cfg.language, st.arToday);
    const int arTodayCnt = ArTypingBank::countFor(st.cfg.language, true);
    const int arYestCnt = ArTypingBank::countFor(st.cfg.language, false);
    const int arTotCnt = arTodayCnt + arYestCnt;
    const auto& items = ParagraphBank::listFor(st.cfg.language, st.cfg.difficulty);

    // Header (aligned with mid Config header)
    const float pillH = 14.f + fontHeight(u.cs, SEMI, 11.5f);
    const float rowH = std::max(32.f, fontHeight(u.cs, BOLD, 15.5f) + 10.f);
    const float headerTop = 10.f;
    {
        drawText(u.cs, isArMode ? "AR Typing Passages" : "Select Paragraph", 16.f,
                 headerTop + (rowH - fontHeight(u.cs, BOLD, 15.5f)) * 0.5f, BOLD, 15.5f, WHITE);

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
    }
    float headerH = headerTop + rowH + 6.f;

    const float cardW = std::min(W - 32.f, 490.f);
    const float cardX = (W - cardW) * 0.5f;

    if (isArMode) {
        const float tgY = headerH + 2.f, tgH = 38.f;
        const float refW = 66.f, tw2 = (cardW - refW - 14.f) * 0.5f;

        auto drawDayTab = [&](float tx, bool active, const std::string& title, const std::string& dtStr, int cnt, bool val) {
            Color bg = active ? YELLOW : rgb(0xFFFFFF, 34);
            Color fg = active ? rgb(0x0F172A) : WHITE;
            Color subFg = active ? rgb(0x1E3A8A) : rgb(0xDCFCE7);
            fillRR(u.cs, tx, tgY, tw2, tgH, 11.f, bg);
            strokeRR(u.cs, tx, tgY, tw2, tgH, 11.f, 1.f, active ? YELLOW : rgb(0xFFFFFF, 72));
            std::string topL = title + " (" + std::to_string(cnt) + ")";
            drawTextCentered(u.cs, topL, SDL_FRect{tx, tgY + 3.f, tw2, 16.f}, BOLD, 11.f, fg);
            drawTextCentered(u.cs, dtStr, SDL_FRect{tx, tgY + 19.f, tw2, 14.f}, MED, 9.5f, subFg);
            addHit(SDL_FRect{tx, tgY, tw2, tgH}, [&st, val] {
                if (st.arToday != val) {
                    st.arToday = val;
                    st.cfg.selectedParagraphId.clear();
                }
            });
        };

        std::string tDate = arSnap.todayDate.empty() ? ArTypingBank::currentIstTodayYesterday().first : arSnap.todayDate;
        std::string yDate = arSnap.yesterdayDate.empty() ? ArTypingBank::currentIstTodayYesterday().second : arSnap.yesterdayDate;
        drawDayTab(cardX, st.arToday, "TODAY", tDate, arTodayCnt, true);
        drawDayTab(cardX + tw2 + 7.f, !st.arToday, "YESTERDAY", yDate, arYestCnt, false);

        float rx = cardX + 2.f * tw2 + 14.f;
        fillRR(u.cs, rx, tgY, refW, tgH, 11.f, rgb(0xFFFFFF, 38));
        strokeRR(u.cs, rx, tgY, refW, tgH, 11.f, 1.f, rgb(0xFFFFFF, 80));
        drawTextCentered(u.cs, arSnap.loading ? "Sync" : "Sync", SDL_FRect{rx, tgY, refW, tgH}, SEMI, 11.f, WHITE);
        addHit(SDL_FRect{rx, tgY, refW, tgH}, [] { ArTypingBank::refreshIfNeeded(true); });

        std::string cntLine = "Today: " + std::to_string(arTodayCnt) + "  \xC2\xB7  Yesterday: " +
                              std::to_string(arYestCnt) + "  \xC2\xB7  Total: " + std::to_string(arTotCnt) + "  (IST)";
        drawTextCentered(u.cs, cntLine, SDL_FRect{cardX, tgY + tgH + 4.f, cardW, 18.f}, SEMI, 10.5f, rgb(0xE2F7EC));
        headerH = tgY + tgH + 26.f;
    }

    const float btnH = 26.f + fontHeight(u.cs, BOLD, 14.f);
    const float footH = 10.f + btnH + 12.f;
    SDL_FRect vp{0.f, headerH, W, std::max(80.f, H - headerH - footH)};

    const float off = CARD_OFF;
    const float previewW = std::max(80.f, cardW - 2.f * off);
    if (isArMode) {
        rebuildArLayouts(arItems, previewW, arSnap.revision, st.arToday, st.cfg.language);
    } else {
        rebuildCardLayouts(items, previewW);
    }

    float totalH = 4.f;
    if (isArMode && arItems.empty()) totalH = 150.f;
    else for (const auto& c : u.cardCache) totalH += c.cardH + 10.f;
    u.scroll.contentH = totalH;

    beginScroll(vp);
    float y = vp.y - u.scroll.y + 4.f;
    const float previewLineH = std::max(15.5f, fontHeight(u.cs, MED, PREVIEW_TXT) + 1.f);
    const float headRowH = std::max(BADGE_R * 2.f, fontHeight(u.cs, SEMI, HEAD_TXT));

    if (isArMode) {
        if (arSnap.hasError && (arSnap.isNetworkError || arItems.empty())) {
            float eh = 134.f;
            drawCard(u.cs, cardX, y + 6.f, cardW, eh, 15.f, WHITE, rgb(0xFCA5A5), 1.4f, BLACK, 0.14f, 10.f);
            drawTextCentered(u.cs, arSnap.isNetworkError ? "No Internet Connection" : "Unable to Load AR Passages",
                             SDL_FRect{cardX + 12.f, y + 18.f, cardW - 24.f, 24.f}, BOLD, 14.f, rgb(0xB91C1C));
            std::string subMsg = arSnap.isNetworkError
                ? "Connect to the internet to fetch Today & Yesterday AR Typing passages."
                : arSnap.errorMessage;
            drawTextCentered(u.cs, ellipsize(u.cs, subMsg, REG, 11.f, cardW - 28.f),
                             SDL_FRect{cardX + 14.f, y + 46.f, cardW - 28.f, 24.f}, REG, 11.f, META_COL);
            SDL_FRect rbtn{cardX + (cardW - 120.f) * 0.5f, y + 82.f, 120.f, 36.f};
            fillRR(u.cs, rbtn.x, rbtn.y, rbtn.w, rbtn.h, 10.f, NAVY);
            drawTextCentered(u.cs, "Retry", rbtn, BOLD, 12.5f, WHITE);
            addHit(rbtn, [] { ArTypingBank::refreshIfNeeded(true); });
        } else if (arSnap.loading && arItems.empty()) {
            float eh = 96.f;
            drawCard(u.cs, cardX, y + 8.f, cardW, eh, 15.f, WHITE, rgb(0xE2E8F0), 1.f, BLACK, 0.12f, 10.f);
            drawTextCentered(u.cs, "Loading AR Typing passages...", SDL_FRect{cardX, y + 8.f, cardW, eh}, SEMI, 13.5f, NAVY);
        } else if (arItems.empty()) {
            float eh = 116.f;
            drawCard(u.cs, cardX, y + 8.f, cardW, eh, 15.f, WHITE, rgb(0xE2E8F0), 1.f, BLACK, 0.12f, 10.f);
            drawTextCentered(u.cs, "No AR passages available for this date",
                             SDL_FRect{cardX + 10.f, y + 22.f, cardW - 20.f, 24.f}, SEMI, 13.f, META_COL);
            SDL_FRect rbtn{cardX + (cardW - 120.f) * 0.5f, y + 64.f, 120.f, 34.f};
            fillRR(u.cs, rbtn.x, rbtn.y, rbtn.w, rbtn.h, 9.f, NAVY);
            drawTextCentered(u.cs, "Refresh", rbtn, BOLD, 12.f, WHITE);
            addHit(rbtn, [] { ArTypingBank::refreshIfNeeded(true); });
        }

        for (size_t i = 0; i < arItems.size(); ++i) {
            const auto& para = arItems[i];
            const auto& lay = u.cardCache[i];
            float h = lay.cardH;

            if (y + h < vp.y - 30.f) { y += h + 10.f; continue; }
            if (y > vp.y + vp.h + 30.f) break;

            bool isSelected = (st.cfg.selectedParagraphId == para.id);
            Color borderCol = isSelected ? SELECTED_BORDER : rgb(0xE5EAE8);
            Color fillCol = isSelected ? SELECTED_BG : WHITE;
            Color shadCol = isSelected ? SELECTED_BORDER : BLACK;
            drawCard(u.cs, cardX, y, cardW, h, 15.f, fillCol, borderCol, isSelected ? 1.6f : 1.f,
                     shadCol, isSelected ? 0.25f : 0.12f, isSelected ? 11.f : 9.f);

            float cx = cardX + off, cy = y + off;
            float badgeCx = cx + BADGE_R, badgeCy = cy + headRowH * 0.5f;
            fillCircle(u.cs, badgeCx, badgeCy, BADGE_R, isSelected ? rgb(0xD4E8F7) : rgb(0xEAF2F8));
            strokeCircle(u.cs, badgeCx, badgeCy, BADGE_R, isSelected ? 1.3f : 1.f, isSelected ? SELECTED_BORDER : rgb(0xC8DAE8));
            drawTextCentered(u.cs, std::to_string(i + 1),
                             SDL_FRect{badgeCx - BADGE_R, badgeCy - BADGE_R, BADGE_R * 2.f, BADGE_R * 2.f},
                             SEMI, BADGE_TXT, isSelected ? NAVY : rgb(0x3E6480));

            // Outlined [E] / [M] / [H] badge on right matching AR Typing style
            const float diffW = 24.f, diffH = 19.f;
            Color dFg = rgb(0xB91C1C), dBg = rgb(0xFEE2E2), dRim = rgb(0xEF4444);
            if (para.difficultyCode == "E")      { dFg = rgb(0x15803D); dBg = rgb(0xDCFCE7); dRim = rgb(0x22C55E); }
            else if (para.difficultyCode == "M"){ dFg = rgb(0xB45309); dBg = rgb(0xFEF3C7); dRim = rgb(0xF59E0B); }
            float diffX = cx + previewW - diffW;
            float diffY = cy + (headRowH - diffH) * 0.5f;
            fillRR(u.cs, diffX, diffY, diffW, diffH, 6.f, dBg);
            strokeRR(u.cs, diffX, diffY, diffW, diffH, 6.f, 1.1f, dRim);
            drawTextCentered(u.cs, para.difficultyCode, SDL_FRect{diffX, diffY, diffW, diffH}, BOLD, 10.5f, dFg);

            float hx = cx + BADGE_R * 2.f + BADGE_GAP;
            float hw = std::max(40.f, diffX - hx - 8.f);
            std::string top = ellipsize(u.cs, para.title, SEMI, HEAD_TXT, hw);
            float th = fontHeight(u.cs, SEMI, HEAD_TXT);
            drawText(u.cs, top, hx, cy + (headRowH - th) * 0.5f, SEMI, HEAD_TXT, isSelected ? NAVY : rgb(0x0F172A));

            float ty = cy + headRowH + HEAD_GAP;
            for (size_t l = 0; l < lay.lines.size(); ++l) {
                drawText(u.cs, lay.lines[l], cx, ty + l * previewLineH, MED, PREVIEW_TXT, rgb(0x334155));
            }
            ty += lay.lines.size() * previewLineH + PREVIEW_GAP + 4.f;

            // Card click selects paragraph (registered before Start Practice button hit)
            std::string pid = para.id;
            addHit(SDL_FRect{cardX, y, cardW, h}, [&st, pid] {
                st.cfg.selectedParagraphId = (st.cfg.selectedParagraphId == pid) ? std::string() : pid;
            });

            std::string leftMeta = std::to_string(para.wordCount) + " words \xE2\x80\xA2 " + para.difficultyLabel;
            float spW = 104.f, spH = 24.f;
            float spX = cx + previewW - spW, spY = ty - 2.f;
            float metaMaxW = std::max(40.f, spX - cx - 8.f);
            drawText(u.cs, ellipsize(u.cs, leftMeta, REG, META_TXT, metaMaxW), cx, ty + 3.f, REG, META_TXT, META_COL);

            fillRR(u.cs, spX, spY, spW, spH, 8.f, NAVY);
            drawTextCentered(u.cs, "Start Practice", SDL_FRect{spX, spY, spW, spH}, BOLD, 10.5f, WHITE);
            ArTypingBank::ArPassage pcopy = para;
            addHit(SDL_FRect{spX, spY, spW, spH}, [pcopy] { launchArPassage(pcopy); });

            y += h + 10.f;
        }
    } else {
        if (items.empty()) {
            float eh = 96.f;
            drawCard(u.cs, cardX, y + 8.f, cardW, eh, 15.f, WHITE, rgb(0xE2E8F0), 1.f, BLACK, 0.12f, 10.f);
            drawTextCentered(u.cs, "No paragraphs found", SDL_FRect{cardX, y + 8.f, cardW, eh}, SEMI, 13.5f, META_COL);
        }

        for (size_t i = 0; i < items.size(); ++i) {
            const auto& para = items[i];
            const auto& lay = u.cardCache[i];
            float h = lay.cardH;

            if (y + h < vp.y - 30.f) { y += h + 10.f; continue; }
            if (y > vp.y + vp.h + 30.f) break;

            bool isSelected = (st.cfg.selectedParagraphId == para.id);
            Color borderCol = isSelected ? SELECTED_BORDER : rgb(0xE5EAE8);
            Color fillCol = isSelected ? SELECTED_BG : WHITE;
            Color shadCol = isSelected ? SELECTED_BORDER : BLACK;
            float shadAlpha = isSelected ? 0.25f : 0.12f;
            drawCard(u.cs, cardX, y, cardW, h, 15.f, fillCol, borderCol, isSelected ? 1.6f : 1.f, shadCol, shadAlpha, isSelected ? 11.f : 9.f);

            float cx = cardX + off, cy = y + off;
            float badgeCx = cx + BADGE_R;
            float badgeCy = cy + headRowH * 0.5f;
            Color badgeFill = isSelected ? rgb(0xD4E8F7) : rgb(0xEAF2F8);
            Color badgeBorder = isSelected ? SELECTED_BORDER : rgb(0xC8DAE8);
            Color badgeText = isSelected ? NAVY : rgb(0x3E6480);
            fillCircle(u.cs, badgeCx, badgeCy, BADGE_R, badgeFill);
            strokeCircle(u.cs, badgeCx, badgeCy, BADGE_R, isSelected ? 1.3f : 1.f, badgeBorder);
            std::string num = std::to_string(i + 1);
            drawTextCentered(u.cs, num, SDL_FRect{badgeCx - BADGE_R, badgeCy - BADGE_R, BADGE_R * 2.f, BADGE_R * 2.f},
                             SEMI, BADGE_TXT, badgeText);

            float tx = cx;
            if (!para.topic.empty()) {
                float hx = cx + BADGE_R * 2.f + BADGE_GAP;
                float hw = std::max(40.f, previewW - (BADGE_R * 2.f + BADGE_GAP));
                std::string top = ellipsize(u.cs, para.topic, SEMI, HEAD_TXT, hw);
                float th = fontHeight(u.cs, SEMI, HEAD_TXT);
                drawText(u.cs, top, hx, cy + (headRowH - th) * 0.5f, SEMI, HEAD_TXT, isSelected ? NAVY : rgb(0x0F172A));
            }

            float ty = cy + headRowH + HEAD_GAP;
            for (size_t l = 0; l < lay.lines.size(); ++l) {
                drawText(u.cs, lay.lines[l], tx, ty + l * previewLineH, MED, PREVIEW_TXT, rgb(0x334155));
            }
            ty += lay.lines.size() * previewLineH + PREVIEW_GAP;

            std::string leftMeta = std::to_string(para.keystrokes) + " keystrokes \xE2\x80\xA2 " +
                                   std::to_string(para.words) + " words";
            std::string rightMeta = "Attempts : " + std::to_string(para.attempts);
            float rwMeta = textWidth(u.cs, rightMeta, REG, META_TXT);
            float maxLeftW = previewW - rwMeta - 8.f;
            if (maxLeftW > 0.f && textWidth(u.cs, leftMeta, REG, META_TXT) > maxLeftW) {
                leftMeta = ellipsize(u.cs, leftMeta, REG, META_TXT, maxLeftW);
            }
            drawText(u.cs, leftMeta, cx, ty, REG, META_TXT, META_COL);
            drawText(u.cs, rightMeta, cx + previewW - rwMeta, ty, REG, META_TXT, META_COL);

            std::string id = para.id;
            addHit(SDL_FRect{cardX, y, cardW, h}, [&st, id] {
                st.cfg.selectedParagraphId = (st.cfg.selectedParagraphId == id) ? std::string() : id;
            });
            y += h + 10.f;
        }
    }
    endScroll();

    // Scrollbar indicator
    if (u.scroll.contentH > vp.h + 1.f) {
        float maxS = u.scroll.contentH - vp.h;
        float th = std::max(28.f, vp.h * vp.h / u.scroll.contentH);
        float sy = vp.y + 4.f + std::clamp(u.scroll.y / maxS, 0.f, 1.f) * (vp.h - 8.f - th);
        fillRR(u.cs, W - 6.f, sy, 3.2f, th, 1.6f, rgb(0xFFFFFF, 96));
    }

    // Sticky footer CTA (Navy random / Yellow Start Test on selection)
    bool hasSelection = false;
    if (!st.cfg.selectedParagraphId.empty()) {
        if (isArMode) {
            for (const auto& it : arItems) {
                if (it.id == st.cfg.selectedParagraphId) { hasSelection = true; break; }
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
    u.cachedW = -1.f;
}

}  // namespace TypingTestGfx
