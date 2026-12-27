#pragma once

#include <SDL3/SDL.h>
#include <functional>
#include <string>

namespace CustomTypingConfig {

struct OwnTextLaunch {
    std::string text;
    std::string language = "en"; // "en" | "hi"
    int durationMin = 2;
    bool useBackspace = true;
    bool highlightRunning = true;
    bool highlightWrong = true;
    bool colorCorrect = true;
    bool colorWrong = true;
};

struct NotebookLaunch {
    std::string language = "en"; // "en" | "hi"
    int durationMin = 15;        // 0 = no limit (count-up)
    bool targetEnabled = false;
    bool targetWords = true;     // true = words, false = keystrokes
    int targetValue = 250;
    bool useBackspace = true;
    bool highlightRunning = true;
};

using OwnTextHandler  = std::function<void(const OwnTextLaunch&)>;
using NotebookHandler = std::function<void(const NotebookLaunch&)>;

void open(SDL_Window* win, SDL_Renderer* ren, int midW, int midH);
void close();
bool isOpen();
void resetAssets();
void setSingleColumnMode(bool single);

void setStartOwnTextHandler(OwnTextHandler fn);
void setStartNotebookHandler(NotebookHandler fn);

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int midW, int midH);
bool stepAndDraw(SDL_Renderer* ren, float dt, int midW, int midH);

// Test/telemetry helpers
void setOwnTextForTest(const std::string& text, const std::string& lang = "en", int dur = 2);
void selectTabForTest(bool notebook);

}  // namespace CustomTypingConfig
