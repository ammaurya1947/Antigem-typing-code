#pragma once
#include <SDL3/SDL.h>
#include <string>

namespace TypingArcade {
namespace Embed {
void open(SDL_Renderer* rd, int pw, int ph, int fw, int fh, const std::string& playerName = "");
void setUserName(const std::string& name);
void close();
bool isOpen();
bool inHub();
bool inFullscreenGame();
void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph, int fw, int fh);
bool stepAndDraw(SDL_Renderer* rd, float dt, int pw, int ph);
void resetAssets();
}  // namespace Embed
}  // namespace TypingArcade
