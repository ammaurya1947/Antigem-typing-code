#pragma once

#include "typing_test_setup.hpp"

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace TypingTestGfx {

struct Color {
    Uint8 r = 0, g = 0, b = 0, a = 255;
};

constexpr Color rgb(Uint32 hex, Uint8 a = 255) {
    return Color{(Uint8)((hex >> 16) & 0xFF), (Uint8)((hex >> 8) & 0xFF), (Uint8)(hex & 0xFF), a};
}

constexpr Color withA(Color c, Uint8 a) {
    return Color{c.r, c.g, c.b, a};
}

enum Wt { REG = 0, MED = 1, SEMI = 2, BOLD = 3 };

struct CanvasState {
    SDL_Renderer* ren = nullptr;
    int pxW = 420;
    int pxH = 680;
    float dpScale = 1.f;
    float W = 420.f;
    float H = 680.f;
};

struct Hit {
    SDL_FRect r;
    std::function<void()> fn;
};

struct Scroll {
    float y = 0.f;
    float contentH = 0.f;
};

struct InputState {
    float mx = -1e5f;
    float my = -1e5f;
    float downX = -1e5f;
    float downY = -1e5f;
    bool down = false;
    bool dragging = false;
    bool seenFinger = false;
};

struct RuntimeShared {
    TypingTestSetup::ConfigState cfg;
    bool configOpen = false;
    bool examOpen = false;
    bool paragraphOpen = false;
    bool singleColumnMode = false;
    uint64_t filterSeq = 1;
    float paragraphPulseT = 0.f;
    std::string pendingToast;
    TypingTestSetup::StartHandler startHandler;
};

RuntimeShared& shared();
void pushToast(const std::string& msg);
void notifyFilterChanged();

void beginFrame(SDL_Renderer* ren, int pw, int ph, float refW, float refH, CanvasState& cs);
float fontHeight(const CanvasState& cs, Wt wt, float dpSize);
float textWidth(const CanvasState& cs, const std::string& s, Wt wt, float dpSize);
float drawText(const CanvasState& cs, const std::string& s, float x, float y, Wt wt, float dpSize, Color c, float alpha = 1.f);
void drawTextCentered(const CanvasState& cs, const std::string& s, SDL_FRect r, Wt wt, float dpSize, Color c, float alpha = 1.f);

std::vector<std::string> wrapText(const CanvasState& cs, const std::string& text, Wt wt, float dpSize, float maxW);
std::string ellipsize(const CanvasState& cs, std::string s, Wt wt, float dpSize, float maxW, bool forceDots = false);

void drawGradient(const CanvasState& cs, Color top, Color bot);
void drawGlow(const CanvasState& cs, float cx, float cy, float radDp, Color c, float alpha);
void fillRR(const CanvasState& cs, float x, float y, float w, float h, float rad, Color c, float alpha = 1.f);
void strokeRR(const CanvasState& cs, float x, float y, float w, float h, float rad, float bw, Color c, float alpha = 1.f);
void shadowRR(const CanvasState& cs, float x, float y, float w, float h, float rad, float offY, float spread, Color c, float alpha);
void drawCard(const CanvasState& cs, float x, float y, float w, float h, float rad, Color fill, Color border, float bw, Color shadowCol, float shadowAlpha, float spread = 10.f);
void fillCircle(const CanvasState& cs, float cx, float cy, float rad, Color c, float alpha = 1.f);
void strokeCircle(const CanvasState& cs, float cx, float cy, float rad, float bw, Color c, float alpha = 1.f);
void drawArrowRight(const CanvasState& cs, float x, float cy, float sizeDp, float bw, Color c, float alpha = 1.f);
void drawChevronLeft(const CanvasState& cs, float cx, float cy, float sizeDp, float bw, Color c, float alpha = 1.f);
void drawLabelIcon(const CanvasState& cs, int kind, float cx, float cy, float radDp);
void drawFooterPanel(const CanvasState& cs, float y, float h, Color bg, Color topBorder);

void setClipDp(const CanvasState& cs, const SDL_FRect* vp);
bool pointIn(const SDL_FRect& r, float x, float y);
SDL_FRect intersectRect(const SDL_FRect& a, const SDL_FRect& b);

void clearCaches();

// Separate per-panel render hooks called by TypingTestSetup facade in typing_test_gfx.cpp
void onConfigEvent(const SDL_Event& e, float lx, float ly, bool inside, int mw, int mh);
void onParagraphEvent(const SDL_Event& e, float lx, float ly, bool inside, int rw, int rh);
bool drawConfigPanel(SDL_Renderer* ren, float dt, int mw, int mh);
bool drawParagraphPanel(SDL_Renderer* ren, float dt, int rw, int rh);
void resetConfigUi();
void resetParagraphUi();

}  // namespace TypingTestGfx
