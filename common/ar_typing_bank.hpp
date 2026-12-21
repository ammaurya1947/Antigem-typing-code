#pragma once

#include <cstdint>
#include <string>
#include <utility>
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

struct ArDaySnapshot {
    std::string date;            // YYYY-MM-DD (Asia/Kolkata)
    std::vector<ArPassage> en;
    std::vector<ArPassage> hi;
};

struct ArSnapshot {
    std::string todayDate;       // YYYY-MM-DD (Asia/Kolkata)
    std::string yesterdayDate;   // YYYY-MM-DD (Asia/Kolkata)
    ArDaySnapshot today;
    ArDaySnapshot yesterday;
    bool loading = false;
    bool loadedOnce = false;
    bool hasError = false;
    bool isNetworkError = false;
    std::string errorMessage;
    uint64_t revision = 1;
};

// Pure calendar IST helpers (UTC+05:30, leap-year / month-end / year-end safe).
std::pair<std::string, std::string> istTodayYesterdayForEpoch(int64_t utcEpochSec);
std::pair<std::string, std::string> currentIstTodayYesterday();

void refreshIfNeeded(bool force = false);
void parseSnapshotJson(const std::string& arDailyJson,
                       const std::string& todayIst,
                       const std::string& yesterdayIst);
void resetState();

const ArSnapshot& state();
const std::vector<ArPassage>& listFor(const std::string& language, bool isToday);
int countFor(const std::string& language, bool isToday);
int totalCount(const std::string& language);

}  // namespace ArTypingBank
