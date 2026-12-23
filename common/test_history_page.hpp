#pragma once

#include <SDL3/SDL.h>
#include <cstdint>
#include <string>
#include <vector>

namespace TestHistoryPage {

struct Record {
    uint64_t    sessionId = 0;
    std::string mode;
    std::string wpm;
    int acc = 0;
    std::string dur;
    std::string date;
    std::string lang = "EN";
    std::string tag = "Raw";
};

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int pw, int ph);
void close();
bool isOpen();

// Prepend a new completed session record (kept at top of history & Recent Tests).
void addRecord(const Record& rec);
void setRecords(std::vector<Record> recs);
void clearRecords();
const std::vector<Record>& records();

// Returns selected sessionId once if user tapped a card's Review button, else 0.
uint64_t consumeReviewSessionId();
std::string consumeReviewRequest();

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph);
bool stepAndDraw(SDL_Renderer* ren, float dt, int pw, int ph);
void resetAssets();

}  // namespace Embed
}  // namespace TestHistoryPage
