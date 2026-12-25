#pragma once
#include <SDL3/SDL.h>
#include <string>

namespace TypingRace {
namespace Embed {

void open(SDL_Window* win, SDL_Renderer* rd, int fw, int fh, const std::string& playerName = "");
void setPlayerName(const std::string& name);
std::string playerName();
bool consumeNameEdited(std::string& outName);
void close();
bool isOpen();
bool isActiveRaceTyping();
void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* rd, float dt, int fw, int fh);
void resetAssets();

}  // namespace Embed
}  // namespace TypingRace
