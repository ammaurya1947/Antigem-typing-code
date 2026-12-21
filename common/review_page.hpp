#pragma once

#include "typing_backend.hpp"
#include <SDL3/SDL.h>

namespace ReviewPage {

enum class CloseAction {
    None = 0,
    BackToHome = 1,
    Retry = 2
};

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh,
          const TypingBackend::SessionResult& result,
          bool allowRetry = true, bool embedded = false, int oxPx = 0, int oyPx = 0);
void close();
bool isOpen();

void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh);
void resetAssets();

CloseAction consumeCloseAction();
const TypingBackend::SessionResult& session();

}  // namespace Embed
}  // namespace ReviewPage
