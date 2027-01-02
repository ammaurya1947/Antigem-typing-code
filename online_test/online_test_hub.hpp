#pragma once

#include <SDL3/SDL.h>
#include <string>

namespace OnlineTestHub {

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const std::string& playerName,
          bool startOnCreateTab = false, bool startWithExistingPassage = false,
          bool startWithArTab = false);
void setPhoneMode(bool isPhone);
void close();
bool isFullscreenOpen();
void resetAssets();

void onEventFullscreen(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDrawFullscreen(SDL_Renderer* ren, float dt, int fw, int fh);

// Test / CLI helpers
void openModeForTest(bool createTab, bool existingPassageTab = false);

}  // namespace OnlineTestHub
