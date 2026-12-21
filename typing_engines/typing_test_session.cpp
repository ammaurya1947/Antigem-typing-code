#include "typing_test_session.hpp"

#include <algorithm>

namespace TTS {
static bool sSwitchPending = false;
void requestSwitchMode() { sSwitchPending = true; }

namespace Raw {
void initSession(SDL_Window* win, SDL_Renderer* rd, int fw, int fh,
                 int durationMin, bool useBackspace, bool hlRunning,
                 bool hlWrong, bool clCorrect, bool clWrong,
                 const std::string& language, const std::string& topic,
                 const std::string& playerName, const std::string& text);
void close();
bool isOpen();
void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* rd, float dt, int fw, int fh);
void resetAssets();
}  // namespace Raw

namespace Custom {
void initSession(SDL_Window* win, SDL_Renderer* rd, int fw, int fh,
                 int durationMin, bool useBackspace, bool hlRunning,
                 bool hlWrong, bool clCorrect, bool clWrong,
                 const std::string& language, const std::string& topic,
                 const std::string& playerName, const std::string& text);
void close();
bool isOpen();
void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* rd, float dt, int fw, int fh);
void resetAssets();
}  // namespace Custom
}  // namespace TTS

namespace TypingTestSession {

static bool sOpen = false;
static Mode sMode = Mode::Custom;
static SDL_Window* sWin = nullptr;
static SDL_Renderer* sRen = nullptr;
static int sFw = 1280;
static int sFh = 720;
static Config sCfg;
static std::function<void(Mode)> sModeChanged;

static bool openMode(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, Mode md, const Config& cfg) {
    if (md == Mode::Raw) {
        TTS::Raw::initSession(win, ren, fw, fh, cfg.durationMin, cfg.useBackspace,
                              cfg.highlightRunning, cfg.highlightWrong,
                              cfg.colorCorrect, cfg.colorWrong,
                              cfg.language, cfg.topic, cfg.playerName, cfg.paragraphText);
        return TTS::Raw::isOpen();
    } else {
        TTS::Custom::initSession(win, ren, fw, fh, cfg.durationMin, cfg.useBackspace,
                                 cfg.highlightRunning, cfg.highlightWrong,
                                 cfg.colorCorrect, cfg.colorWrong,
                                 cfg.language, cfg.topic, cfg.playerName, cfg.paragraphText);
        return TTS::Custom::isOpen();
    }
}

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, Mode md, const Config& cfg) {
    if (sOpen) close();
    TTS::sSwitchPending = false;
    sWin = win;
    sRen = ren;
    sFw = std::max(64, fw);
    sFh = std::max(64, fh);
    sCfg = cfg;
    sMode = md;
    sOpen = openMode(sWin, sRen, sFw, sFh, sMode, sCfg);
    if (sOpen && sModeChanged) sModeChanged(sMode);
}

void close() {
    TTS::sSwitchPending = false;
    if (!sOpen) return;
    if (sMode == Mode::Raw) TTS::Raw::close();
    else TTS::Custom::close();
    sOpen = false;
}

bool isOpen() { return sOpen; }
Mode mode() { return sMode; }

void setModeChangedHandler(std::function<void(Mode)> fn) {
    sModeChanged = std::move(fn);
}

void switchMode() {
    if (!sOpen) return;
    TTS::sSwitchPending = false;
    if (sMode == Mode::Raw) TTS::Raw::close();
    else TTS::Custom::close();
    sMode = (sMode == Mode::Raw) ? Mode::Custom : Mode::Raw;
    sOpen = openMode(sWin, sRen, sFw, sFh, sMode, sCfg);
    if (sOpen && sModeChanged) sModeChanged(sMode);
}

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh) {
    if (!sOpen) return;
    sFw = std::max(64, fw);
    sFh = std::max(64, fh);
    if (sMode == Mode::Raw) TTS::Raw::onEvent(e, lx, ly, sFw, sFh);
    else TTS::Custom::onEvent(e, lx, ly, sFw, sFh);
}

bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh) {
    if (!sOpen) return false;
    sRen = ren;
    sFw = std::max(64, fw);
    sFh = std::max(64, fh);
    if (TTS::sSwitchPending) {
        switchMode();
        if (!sOpen) return false;
    }
    bool alive = (sMode == Mode::Raw) ? TTS::Raw::stepAndDraw(ren, dt, sFw, sFh)
                                      : TTS::Custom::stepAndDraw(ren, dt, sFw, sFh);
    if (TTS::sSwitchPending) {
        switchMode();
        if (!sOpen) return false;
        alive = (sMode == Mode::Raw) ? TTS::Raw::stepAndDraw(ren, 0.001f, sFw, sFh)
                                     : TTS::Custom::stepAndDraw(ren, 0.001f, sFw, sFh);
    }
    if (!alive) sOpen = false;
    return alive;
}

void resetAssets() {
    if (!sOpen) return;
    if (sMode == Mode::Raw) TTS::Raw::resetAssets();
    else TTS::Custom::resetAssets();
}

}  // namespace TypingTestSession
