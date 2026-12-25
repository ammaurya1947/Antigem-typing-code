#pragma once

#include <SDL3/SDL.h>
#include <string>

namespace NotebookSession {

struct Config {
    std::string language = "en";     // "en" | "hi"
    int  durationMin = 15;           // 0 = No limit (count-up)
    bool targetEnabled = false;
    bool targetWords = true;         // true = words target, false = keystrokes target
    int  targetValue = 250;
    bool useBackspace = true;
    bool highlightRunning = true;
};

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Config& cfg);
void close();
bool isOpen();
bool isActiveTyping();

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh);
void resetAssets();

// Test helpers
Config activeConfig();
void injectTextForTest(const std::string& utf8, double dtPerStep = 0.08);
void finishForTest(const std::string& reason = "Test Complete!");
bool inResultForTest();

}  // namespace Embed
}  // namespace NotebookSession
