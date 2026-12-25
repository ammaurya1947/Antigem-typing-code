#pragma once
#include <SDL3/SDL.h>
#include <string>

namespace InstantSprint {
namespace Embed {

void open(SDL_Window* win, SDL_Renderer* rd, int fw, int fh, const std::string& playerName = "");
void openDirect(SDL_Window* win, SDL_Renderer* rd, int fw, int fh, int lang, int durationMin);
void setUserName(const std::string& name);
void close();
bool isOpen();
bool isActiveTyping();
void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* rd, float dt, int fw, int fh);
void resetAssets();

}  // namespace Embed
}  // namespace InstantSprint
