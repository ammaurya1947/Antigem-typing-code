#pragma once

#include "typing_backend.hpp"
#include <SDL3/SDL.h>
#include <cstdint>
#include <functional>
#include <string>

namespace ExamTyping {

// Live data pushed into a spectator session every frame (read-only view of another candidate).
struct SpectatorFeed {
    std::string typed;      // completed words + current partial word (space separated)
    int wpm = 0;
    int acc = 100;
    float progressPct = 0.f;
};

struct Config {
    std::string language = "en";         // "en" | "hi"
    std::string difficulty = "standard"; // "standard" | "advanced"
    int durationMin = 10;
    bool useBackspace = true;
    bool backspaceWordLock = false;
    bool highlightRunning = true;
    bool highlightWrong = true;
    bool colorCorrect = true;
    bool colorWrong = true;
    std::string playerName = "User";
    std::string examName = "SSC";
    std::string subExamName = "CGL";
    int keystrokeTarget = 0;
    std::string topic;
    std::string paragraphText;
    std::string initialToast;

    // Optional Online Test Synchronization & Live Progress Bridge
    bool onlineMode = false;
    int  errorLimit = 0; // 0 = unlimited
    int64_t onlineStartEpochMs = 0;
    std::function<int64_t()> serverNowMsFn;
    std::function<void(int netWpm, int accPct, float progressPct, int keysTotal, int keysErr, int wordsOk, const std::string& liveTyped)> onOnlineProgress;
    std::function<void(const TypingBackend::SessionResult& sr, bool timedOut, const std::string& reason)> onOnlineFinish;
    std::function<void()> onOnlineQuit;

    // Spectator mode only: polled every frame. Return false to end the spectator session.
    std::function<bool(SpectatorFeed&)> spectatorFeed;
};

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Config& cfg);
void close();
bool isOpen();

// Read-only live view of another candidate: identical exam screen, typing disabled,
// text/WPM/accuracy come from cfg.spectatorFeed. "Back" (or Esc) ends it.
void openSpectator(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Config& cfg);
// Same as openSpectator(), but rendered inside the caller's current viewport
// (used by the RoomScreen split view instead of taking over the whole window).
void openSpectatorEmbedded(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Config& cfg);
bool isSpectator();
bool isEmbedded();            // true while an embedded spectator preview is open
bool spectatorQuitByUser();   // true if the last spectator session was ended by Back/Esc
void closeSpectator();        // closes only if the open session is a spectator one

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* rd, float dt, int fw, int fh);
void resetAssets();

}  // namespace Embed

}  // namespace ExamTyping
