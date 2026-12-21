#pragma once
#include <SDL3/SDL.h>

namespace TypingSpace {
void hubInvalidate();
void hubPrepare(SDL_Renderer* rdr, int nW, int nH);
void hubRender(int iw, int ih, float Sp, int steps);

void enterEmbed(SDL_Renderer* rd, int pw, int ph);
void leaveEmbed();
void onEventEmbed(const SDL_Event& e, int lx, int ly, bool inside);
bool stepAndDrawEmbed(float rawDt, int pw, int ph);
}  // namespace TypingSpace
