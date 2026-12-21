#pragma once

#include <SDL3/SDL.h>
#include <functional>
#include <string>

namespace TypingTestSession {

enum class Mode { Custom, Raw };

struct Config {
    std::string language = "en";         // "en" | "hi"
    std::string difficulty = "standard"; // "standard" | "advanced"
    int durationMin = 2;
    bool useBackspace = true;
    bool highlightRunning = true;
    bool highlightWrong = true;
    bool colorCorrect = true;
    bool colorWrong = true;
    std::string playerName;
    std::string topic;
    std::string paragraphText;
};

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, Mode mode, const Config& cfg);
void close();
bool isOpen();
Mode mode();
void switchMode();
void setModeChangedHandler(std::function<void(Mode)> fn);
void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh);
void resetAssets();

}  // namespace TypingTestSession
