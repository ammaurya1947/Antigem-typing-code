#include "ar_typing_bank.hpp"
#include "firebase_client.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdio>
#include <ctime>
#include <unordered_set>

namespace ArTypingBank {
namespace {

ArSnapshot g_snap;
int64_t g_lastFetchMs = 0;
bool g_authFailedOffline = false;
uint64_t g_reqGen = 0;
uint64_t g_loadingStartMs = 0;

bool isLeapYear(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

int daysInMonth(int y, int m) {
    static const int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && isLeapYear(y)) return 29;
    return kDays[std::clamp(m, 1, 12) - 1];
}

std::string shiftDateDays(int y, int m, int d, int deltaBackDays) {
    for (int i = 0; i < deltaBackDays; ++i) {
        --d;
        if (d < 1) {
            --m;
            if (m < 1) {
                m = 12;
                --y;
            }
            d = daysInMonth(y, m);
        }
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
    return std::string(buf);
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
    while (cut > 0 && cut < text.size() && ((unsigned char)text[cut] & 0xC0) == 0x80) --cut;
    return text.substr(0, cut) + "...";
}

bool isIsoDateKey(const std::string& k) {
    if (k.size() != 10 || k[4] != '-' || k[7] != '-') return false;
    for (size_t i = 0; i < k.size(); ++i) {
        if (i == 4 || i == 7) continue;
        if (!std::isdigit((unsigned char)k[i])) return false;
    }
    return true;
}

void appendLangBucket(const std::string& langObjRaw,
                      const std::string& langCode,
                      const std::string& dateIso,
                      std::unordered_set<std::string>& seenIds,
                      std::vector<ArPassage>& out) {
    if (langObjRaw.empty() || langObjRaw == "null" || langObjRaw[0] != '{') return;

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
            p.wordCount = (int)std::clamp<long long>(FirebaseClient::jsonGetInt(sl.rawJson, "wordCount", 0), 0LL, (long long)INT_MAX);
            if (p.wordCount <= 0) p.wordCount = countWordsUtf8(p.text);
            p.charCount = (int)std::clamp<long long>(FirebaseClient::jsonGetInt(sl.rawJson, "charCount", 0), 0LL, (long long)INT_MAX);
            if (p.charCount <= 0) p.charCount = countCharsUtf8(p.text);
            p.preview = makePreview(p.text);
            out.push_back(std::move(p));
        }
    }
}

}  // namespace

std::vector<std::string> istWindowDatesForEpoch(int64_t utcEpochSec) {
    time_t istSec = (time_t)(utcEpochSec + 19800LL); // UTC + 05:30 fixed offset (IST has no DST)
    std::tm tmIst{};
#if defined(_WIN32)
    if (gmtime_s(&tmIst, &istSec) != 0) return {};
#else
    if (gmtime_r(&istSec, &tmIst) == nullptr) return {};
#endif
    int y = tmIst.tm_year + 1900;
    int m = tmIst.tm_mon + 1;
    int d = tmIst.tm_mday;

    std::vector<std::string> out;
    out.reserve(6);
    for (int lag = 7; lag <= 12; ++lag) {
        out.push_back(shiftDateDays(y, m, d, lag));
    }
    return out;
}

std::vector<std::string> currentIstWindowDates() {
    int64_t nowMs = FirebaseClient::serverNowMs();
    int64_t sec = (nowMs > 1000000000000LL) ? (nowMs / 1000LL) : (int64_t)std::time(nullptr);
    return istWindowDatesForEpoch(sec);
}

void parseSnapshotJson(const std::string& arDailyJson) {
    g_snap.en.clear();
    g_snap.hi.clear();
    g_snap.activeDates.clear();

    if (!arDailyJson.empty() && arDailyJson != "null" && arDailyJson[0] == '{') {
        std::string datesRaw = FirebaseClient::jsonGetRaw(arDailyJson, "dates");
        if (datesRaw.empty() || datesRaw[0] != '{') datesRaw = arDailyJson;
        if (!datesRaw.empty() && datesRaw[0] == '{') {
            auto entries = FirebaseClient::parseJsonObjectEntries(datesRaw);
            // Sort ISO dates descending (newest active dates first) while preserving older fallback data cleanly.
            std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
                return a.key > b.key;
            });

            std::unordered_set<std::string> seenEn, seenHi;
            for (const auto& ent : entries) {
                if (!isIsoDateKey(ent.key) || ent.rawJson.empty() || ent.rawJson[0] != '{') continue;
                size_t beforeEn = g_snap.en.size(), beforeHi = g_snap.hi.size();
                appendLangBucket(FirebaseClient::jsonGetRaw(ent.rawJson, "en"), "en", ent.key, seenEn, g_snap.en);
                appendLangBucket(FirebaseClient::jsonGetRaw(ent.rawJson, "hi"), "hi", ent.key, seenHi, g_snap.hi);
                if (g_snap.en.size() > beforeEn || g_snap.hi.size() > beforeHi) {
                    g_snap.activeDates.push_back(ent.key);
                }
            }
        }
    }
    g_snap.loadedOnce = true;
    g_snap.revision++;
}

void refreshIfNeeded(bool force) {
    int64_t nowMs = FirebaseClient::localEpochMs();
    uint64_t nowTicks = SDL_GetTicks();
    if (g_snap.loading) {
        if (nowTicks - g_loadingStartMs < 20000u) return;
        g_snap.loading = false;
    }
    if (!force && g_lastFetchMs > 0 && (g_snap.loadedOnce || g_snap.hasError) &&
        (nowMs - g_lastFetchMs) < 60000LL) {
        return;
    }

    uint64_t gen = ++g_reqGen;
    g_loadingStartMs = nowTicks;
    g_snap.loading = true;
    g_snap.hasError = false;
    g_snap.isNetworkError = false;
    g_snap.errorMessage.clear();
    g_authFailedOffline = false;

    FirebaseClient::initialize();
    FirebaseClient::ensureAnonymousAuthAsync([gen](bool authOk, const std::string&, const std::string&) {
        if (gen != g_reqGen) return;
        if (!authOk && FirebaseClient::authIsNetworkError()) {
            g_authFailedOffline = true;
            g_snap.loading = false;
            g_lastFetchMs = FirebaseClient::localEpochMs();
            g_snap.hasError = true;
            g_snap.isNetworkError = true;
            g_snap.errorMessage = "No internet connection. Please connect to load AR Typing passages.";
            g_snap.revision++;
            return;
        }
        g_authFailedOffline = !authOk && !FirebaseClient::usingRealFirebaseAuth();
        FirebaseClient::syncServerTimeOffsetAsync({});
        FirebaseClient::rtdbGetAsync("arTypingDaily", [gen](const FirebaseClient::Response& r) {
            if (gen != g_reqGen) return;
            if (!r.ok && r.error == "Request superseded") return;
            g_snap.loading = false;
            g_lastFetchMs = FirebaseClient::localEpochMs();
            if (!r.ok) {
                g_snap.hasError = true;
                g_snap.isNetworkError = r.isNetworkError || (r.httpCode == 0 && r.error != "HTTP client shutting down" &&
                                                             r.error != "HTTP response exceeded size limit") || g_authFailedOffline;
                if (g_snap.isNetworkError) {
                    g_snap.errorMessage = "No internet connection. Please connect to load AR Typing passages.";
                } else {
                    g_snap.errorMessage = r.error.empty() ? "Failed to fetch AR Typing passages." : r.error;
                }
                g_snap.revision++;
                return;
            }
            g_snap.hasError = false;
            g_snap.isNetworkError = false;
            g_snap.errorMessage.clear();
            parseSnapshotJson(r.body);
        });
    });
}

void resetState() {
    ++g_reqGen;
    g_loadingStartMs = 0;
    g_snap = ArSnapshot{};
    g_lastFetchMs = 0;
    g_authFailedOffline = false;
}

const ArSnapshot& state() { return g_snap; }

const std::vector<ArPassage>& listFor(const std::string& language) {
    return (language == "hi") ? g_snap.hi : g_snap.en;
}

int countFor(const std::string& language) {
    return (int)listFor(language).size();
}

}  // namespace ArTypingBank
