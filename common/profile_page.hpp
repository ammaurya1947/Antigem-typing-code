#pragma once

#include <SDL3/SDL.h>
#include <string>

namespace ProfilePage {
namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int midW, int midH, int rightW, int rightH);
void prefetch(SDL_Window* win, SDL_Renderer* ren);
void close();
bool isOpen();

bool isRightOpen();
void closeRight();
void openRightMessages();
void openRightFeedback();
void openRightPrivacy();
void openRightBadges();
void clearFocus();

bool isMessagesOpen();
void setMessagesOpen(bool open);
void closeMessages();

void syncFromHud(const std::string& name, int bestWpm, int accuracy, int streak, int tests);
std::string userName();
bool hasSavedUserName();
void setUserName(const std::string& name);
bool maestroMode();
int unreadCount();

void onEventMid(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph);
void onEventRight(const SDL_Event& e, float lx, float ly, bool inside, int rw, int rh);

bool stepAndDrawMid(SDL_Renderer* ren, float dt, int pw, int ph);
bool stepAndDrawRight(SDL_Renderer* ren, float dt, int rw, int rh);

void resetAssets();

}  // namespace Embed
}  // namespace ProfilePage
