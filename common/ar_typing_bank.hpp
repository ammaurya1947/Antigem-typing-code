#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ArTypingBank {

struct ArPassage {
    std::string id;
    std::string title;
    std::string text;
    std::string preview;
    std::string difficultyCode;  // "E" | "M" | "H"
    std::string difficultyLabel; // "Easy" | "Moderate" | "Hard"
    std::string category;
    std::string passageDate;     // YYYY-MM-DD (Asia/Kolkata)
    std::string language;        // "en" | "hi"
    int wordCount = 0;
    int charCount = 0;
};

struct ArSnapshot {
    std::vector<ArPassage> en;
    std::vector<ArPassage> hi;
    std::vector<std::string> activeDates;
    bool loading = false;
    bool loadedOnce = false;
    bool hasError = false;
    bool isNetworkError = false;
    std::string errorMessage;
    uint64_t revision = 1;
};

// Pure calendar IST helpers (UTC+05:30, leap-year / month-end / year-end safe).
// Returns eligible 4-day window starting 7 days ago: [today-7d, today-8d, today-9d, today-10d].
std::vector<std::string> istWindowDatesForEpoch(int64_t utcEpochSec);
std::vector<std::string> currentIstWindowDates();

void refreshIfNeeded(bool force = false);
void parseSnapshotJson(const std::string& arDailyJson);
void resetState();

const ArSnapshot& state();
const std::vector<ArPassage>& listFor(const std::string& language);
int countFor(const std::string& language);

}  // namespace ArTypingBank
