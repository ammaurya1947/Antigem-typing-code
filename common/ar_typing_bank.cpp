#include "ar_typing_bank.hpp"
#include "firebase_client.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <unordered_set>

namespace ArTypingBank {
namespace {

ArSnapshot g_snap;
int64_t g_lastFetchMs = 0;
bool g_authFailedOffline = false;

bool isLeapYear(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

int daysInMonth(int y, int m) {
    static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && isLeapYear(y)) return 29;
    return kDays[std::clamp(m, 1, 12) - 1];
}

int countWordsUtf8(const std::string& s) {
    int n = 0;
    bool inWord = false;
    for (unsigned char c : s) {
        if (std::isspace(c)) {
            inWord = false;
        } else if (!inWord) {
            inWord = true;
            ++n;
        }
    }
    return n;
}

int countCharsUtf8(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++n;
    }
    return n;
}

std::string makePreview(const std::string& text) {
    if (text.size() <= 140) return text;
    size_t cut = 136;
    while (cut < text.size() && ((unsigned char)text[cut] & 0xC0) == 0x80) --cut;
    return text.substr(0, cut) + "...";
}

void parseLangBucket(const std::string& langObjRaw,
                     const std::string& langCode,
                     const std::string& dateIso,
                     std::vector<ArPassage>& out) {
    out.clear();
    if (langObjRaw.empty() || langObjRaw == "null" || langObjRaw[0] != '{') return;

    std::unordered_set<std::string> seenIds;
    static const char* kBuckets[3] = {"easy", "medium", "hard"};
    static const char* kCodes[3] = {"E", "M", "H"};
    static const char* kLabels[3] = {"Easy", "Moderate", "Hard"};

    for (int bi = 0; bi < 3; ++bi) {
        std::string bRaw = FirebaseClient::jsonGetRaw(langObjRaw, kBuckets[bi]);
        if (bRaw.empty() || bRaw == "null" || bRaw[0] != '{') continue;
        auto slots = FirebaseClient::parseJsonObjectEntries(bRaw);
        std::sort(slots.begin(), slots.end(), [](const auto& a, const auto& b) { return a.key < b.key; });

        for (const auto& sl : slots) {
            if (sl.rawJson.empty() || sl.rawJson[0] != '{') continue;
            ArPassage p;
            p.id = FirebaseClient::jsonGetString(sl.rawJson, "id");
            p.title = FirebaseClient::jsonGetString(sl.rawJson, "title");
            p.text = FirebaseClient::jsonGetString(sl.rawJson, "text");
            if (p.id.empty() || p.text.empty() || seenIds.count(p.id)) continue;
            seenIds.insert(p.id);

            std::string dc = FirebaseClient::jsonGetString(sl.rawJson, "difficulty", kCodes[bi]);
            if (dc != "E" && dc != "M" && dc != "H") dc = kCodes[bi];
            p.difficultyCode = dc;
            p.difficultyLabel = FirebaseClient::jsonGetString(sl.rawJson, "difficultyLabel", kLabels[bi]);
            p.category = FirebaseClient::jsonGetString(sl.rawJson, "category");
            p.passageDate = FirebaseClient::jsonGetString(sl.rawJson, "passageDate", dateIso);
            p.language = langCode;
            p.wordCount = (int)FirebaseClient::jsonGetInt(sl.rawJson, "wordCount", 0);
            if (p.wordCount <= 0) p.wordCount = countWordsUtf8(p.text);
            p.charCount = (int)FirebaseClient::jsonGetInt(sl.rawJson, "charCount", 0);
            if (p.charCount <= 0) p.charCount = countCharsUtf8(p.text);
            p.preview = makePreview(p.text);
            out.push_back(std::move(p));
        }
    }
}

void parseDayNode(const std::string& dayRaw, const std::string& expectedDate, ArDaySnapshot& dst) {
    dst = ArDaySnapshot{};
    dst.date = expectedDate;
    if (dayRaw.empty() || dayRaw == "null" || dayRaw[0] != '{') return;
    parseLangBucket(FirebaseClient::jsonGetRaw(dayRaw, "en"), "en", expectedDate, dst.en);
    parseLangBucket(FirebaseClient::jsonGetRaw(dayRaw, "hi"), "hi", expectedDate, dst.hi);
}

}  // namespace

std::pair<std::string, std::string> istTodayYesterdayForEpoch(int64_t utcEpochSec) {
    time_t istSec = (time_t)(utcEpochSec + 19800LL); // UTC + 05:30 fixed offset (IST has no DST)
    std::tm tmIst{};
    gmtime_r(&istSec, &tmIst);
    int y = tmIst.tm_year + 1900;
    int m = tmIst.tm_mon + 1;
    int d = tmIst.tm_mday;

    char bufT[16], bufY[16];
    std::snprintf(bufT, sizeof(bufT), "%04d-%02d-%02d", y, m, d);

    int yy = y, ym = m, yd = d - 1;
    if (yd < 1) {
        --ym;
        if (ym < 1) {
            ym = 12;
            --yy;
        }
        yd = daysInMonth(yy, ym);
    }
    std::snprintf(bufY, sizeof(bufY), "%04d-%02d-%02d", yy, ym, yd);
    return {std::string(bufT), std::string(bufY)};
}

std::pair<std::string, std::string> currentIstTodayYesterday() {
    int64_t nowMs = FirebaseClient::serverNowMs();
    int64_t sec = (nowMs > 1000000000000LL) ? (nowMs / 1000LL) : (int64_t)std::time(nullptr);
    return istTodayYesterdayForEpoch(sec);
}

void parseSnapshotJson(const std::string& arDailyJson,
                       const std::string& todayIst,
                       const std::string& yesterdayIst) {
    g_snap.todayDate = todayIst;
    g_snap.yesterdayDate = yesterdayIst;
    g_snap.today = ArDaySnapshot{todayIst, {}, {}};
    g_snap.yesterday = ArDaySnapshot{yesterdayIst, {}, {}};

    if (!arDailyJson.empty() && arDailyJson != "null" && arDailyJson[0] == '{') {
        std::string datesRaw = FirebaseClient::jsonGetRaw(arDailyJson, "dates");
        if (datesRaw.empty() || datesRaw[0] != '{') datesRaw = arDailyJson;
        if (!datesRaw.empty() && datesRaw[0] == '{') {
            parseDayNode(FirebaseClient::jsonGetRaw(datesRaw, todayIst), todayIst, g_snap.today);
            parseDayNode(FirebaseClient::jsonGetRaw(datesRaw, yesterdayIst), yesterdayIst, g_snap.yesterday);
        }
    }
    g_snap.loadedOnce = true;
    g_snap.revision++;
}

void refreshIfNeeded(bool force) {
    auto dates = currentIstTodayYesterday();
    int64_t nowMs = FirebaseClient::localEpochMs();
    bool dateChanged = (g_snap.todayDate != dates.first || g_snap.yesterdayDate != dates.second);

    if (g_snap.loading) return;
    if (!force && !dateChanged && g_lastFetchMs > 0 && (g_snap.loadedOnce || g_snap.hasError) &&
        (nowMs - g_lastFetchMs) < 60000LL) {
        return;
    }

    g_snap.todayDate = dates.first;
    g_snap.yesterdayDate = dates.second;
    g_snap.today.date = dates.first;
    g_snap.yesterday.date = dates.second;
    g_snap.loading = true;
    g_snap.hasError = false;
    g_snap.isNetworkError = false;
    g_snap.errorMessage.clear();
    g_authFailedOffline = false;

    FirebaseClient::initialize();
    FirebaseClient::ensureAnonymousAuthAsync([](bool authOk, const std::string&, const std::string&) {
        g_authFailedOffline = !authOk && !FirebaseClient::usingRealFirebaseAuth();
        FirebaseClient::syncServerTimeOffsetAsync({});
        FirebaseClient::rtdbGetAsync("arTypingDaily", [](const FirebaseClient::Response& r) {
            g_snap.loading = false;
            g_lastFetchMs = FirebaseClient::localEpochMs();
            if (!r.ok) {
                g_snap.hasError = true;
                g_snap.isNetworkError = (r.httpCode == 0) || g_authFailedOffline;
                if (g_snap.isNetworkError) {
                    g_snap.errorMessage = "No internet connection. Please connect to load AR Typing passages.";
                } else {
                    g_snap.errorMessage = r.error.empty() ? "Failed to fetch AR Typing passages." : r.error;
                }
                g_snap.revision++;
                return;
            }
            auto curDates = currentIstTodayYesterday();
            g_snap.hasError = false;
            g_snap.isNetworkError = false;
            g_snap.errorMessage.clear();
            parseSnapshotJson(r.body, curDates.first, curDates.second);
        });
    });
}

void resetState() {
    g_snap = ArSnapshot{};
    g_lastFetchMs = 0;
    g_authFailedOffline = false;
}

const ArSnapshot& state() { return g_snap; }

const std::vector<ArPassage>& listFor(const std::string& language, bool isToday) {
    const ArDaySnapshot& day = isToday ? g_snap.today : g_snap.yesterday;
    return (language == "hi") ? day.hi : day.en;
}

int countFor(const std::string& language, bool isToday) {
    return (int)listFor(language, isToday).size();
}

int totalCount(const std::string& language) {
    return countFor(language, true) + countFor(language, false);
}

}  // namespace ArTypingBank
