#include "typing_backend.hpp"
#include "app_prefs.hpp"
#include "hindi_keymap.hpp"
#include "test_history_page.hpp"
#include "profile_page.hpp"
#include "paragraph_bank.hpp"

#include <SDL3/SDL.h>
#include <zlib.h>
#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace TypingBackend {
namespace {

constexpr uint32_t ARCHIVE_MAGIC = 0x544D5332u; // "TMS2"
constexpr int MAX_SAVED_SESSIONS = 120;
constexpr size_t MAX_PRACTICE_LOGS = 2000;

std::vector<SessionResult> g_sessions;
struct PracticeRec {
    int64_t epoch = 0;
    bool hindi = false;
    int durationSec = 0;
    int keys = 0;
    int correct = 0;
    int wrong = 0;
};
std::vector<PracticeRec> g_practiceLogs;
std::unordered_map<int64_t, std::string> g_dayKeyCache;
bool g_loaded = false;
uint64_t g_nextSessionId = 1;
RetryCallback g_retryCb;

const std::string& storeDir() {
    static const std::string d = []() -> std::string {
        char* pref = SDL_GetPrefPath("TypingMaestro", "Telemetry");
        if (!pref) return {};
        std::string res(pref);
        SDL_free(pref);
        return res;
    }();
    return d;
}

const std::string& sessionsPath() {
    static const std::string p = storeDir().empty() ? std::string() : (storeDir() + "sessions_v2.bin");
    return p;
}

const std::string& practiceLogPath() {
    static const std::string p = storeDir().empty() ? std::string() : (storeDir() + "practice_log.dat");
    return p;
}

bool saveFileAtomic(const std::string& path, const void* data, size_t size) {
    if (path.empty()) return false;
    std::string tmp = path + ".tmp";
    if (!SDL_SaveFile(tmp.c_str(), data, size)) return false;
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

void decodeUtf8Into(const std::string& s, std::u32string& out) {
    out.clear();
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
    size_t n = s.size(), i = 0;
    if (out.capacity() < n) out.reserve(n);
    while (i < n) {
        unsigned char c = p[i];
        uint32_t cp = 0;
        if (c < 0x80) { cp = c; i++; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < n && (p[i + 1] & 0xC0) == 0x80) {
            cp = ((c & 0x1F) << 6) | (p[i + 1] & 0x3F); i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n && (p[i + 1] & 0xC0) == 0x80 && (p[i + 2] & 0xC0) == 0x80) {
            cp = ((c & 0x0F) << 12) | ((p[i + 1] & 0x3F) << 6) | (p[i + 2] & 0x3F); i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n && (p[i + 1] & 0xC0) == 0x80 && (p[i + 2] & 0xC0) == 0x80 && (p[i + 3] & 0xC0) == 0x80) {
            cp = ((c & 0x07) << 18) | ((p[i + 1] & 0x3F) << 12) | ((p[i + 2] & 0x3F) << 6) | (p[i + 3] & 0x3F); i += 4;
        } else { i++; continue; }
        out.push_back((char32_t)cp);
    }
}

std::u32string utf8ToU32(const std::string& s) {
    std::u32string out;
    decodeUtf8Into(s, out);
    return out;
}

std::string cpToUtf8(char32_t cp) {
    char buf[4];
    size_t len = 0;
    if (cp < 0x80) {
        buf[len++] = (char)cp;
    } else if (cp < 0x800) {
        buf[len++] = (char)(0xC0 | (cp >> 6));
        buf[len++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        buf[len++] = (char)(0xE0 | (cp >> 12));
        buf[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[len++] = (char)(0x80 | (cp & 0x3F));
    } else {
        buf[len++] = (char)(0xF0 | (cp >> 18));
        buf[len++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[len++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[len++] = (char)(0x80 | (cp & 0x3F));
    }
    return std::string(buf, len);
}

std::string u32ToUtf8(const std::u32string& s) {
    std::string out;
    out.reserve(s.size() * 3);
    for (char32_t c : s) out += cpToUtf8(c);
    return out;
}

void popLastUtf8(std::string& s) {
    if (s.empty()) return;
    size_t i = s.size() - 1;
    while (i > 0 && ((unsigned char)s[i] & 0xC0u) == 0x80u) --i;
    s.resize(i);
}

std::string dayKey(int64_t epoch) {
    auto it = g_dayKeyCache.find(epoch);
    if (it != g_dayKeyCache.end()) return it->second;
    if (g_dayKeyCache.size() > 1024) g_dayKeyCache.clear();
    std::time_t tt = (std::time_t)epoch;
    std::tm tm{};
#if defined(_WIN32)
    if (localtime_s(&tm, &tt) != 0) tm = std::tm{};
#else
    if (localtime_r(&tt, &tm) == nullptr) tm = std::tm{};
#endif
    char b[24];
    std::snprintf(b, sizeof(b), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    std::string res(b);
    g_dayKeyCache.emplace(epoch, res);
    return res;
}

void compactPracticeLogs() {
    if (g_practiceLogs.size() <= 512) return;
    auto clampAdd = [](int dst, int src) -> int {
        int64_t sum = (int64_t)std::max(0, dst) + (int64_t)std::max(0, src);
        return (int)std::min<int64_t>(sum, INT_MAX);
    };
    std::unordered_map<std::string, size_t> bucket;
    bucket.reserve(g_practiceLogs.size());
    std::vector<PracticeRec> merged;
    merged.reserve(std::min(g_practiceLogs.size(), MAX_PRACTICE_LOGS));
    for (const PracticeRec& r : g_practiceLogs) {
        std::string key = dayKey(r.epoch);
        key.push_back(r.hindi ? '1' : '0');
        auto it = bucket.find(key);
        if (it == bucket.end()) {
            PracticeRec copy = r;
            copy.durationSec = std::max(0, copy.durationSec);
            copy.keys = std::max(0, copy.keys);
            copy.correct = std::max(0, copy.correct);
            copy.wrong = std::max(0, copy.wrong);
            bucket.emplace(std::move(key), merged.size());
            merged.push_back(copy);
        } else {
            PracticeRec& dst = merged[it->second];
            dst.epoch = std::max(dst.epoch, r.epoch);
            dst.durationSec = clampAdd(dst.durationSec, r.durationSec);
            dst.keys = clampAdd(dst.keys, r.keys);
            dst.correct = clampAdd(dst.correct, r.correct);
            dst.wrong = clampAdd(dst.wrong, r.wrong);
        }
    }
    if (merged.size() > MAX_PRACTICE_LOGS) {
        std::sort(merged.begin(), merged.end(), [](const PracticeRec& a, const PracticeRec& b) {
            return a.epoch < b.epoch;
        });
        merged.erase(merged.begin(), merged.begin() + (ptrdiff_t)(merged.size() - MAX_PRACTICE_LOGS));
    }
    g_practiceLogs = std::move(merged);
}

std::string formatDateStamp(int64_t epoch) {
    std::time_t tt = (std::time_t)epoch;
    std::tm tm{};
#if defined(_WIN32)
    if (localtime_s(&tm, &tt) != 0) tm = std::tm{};
#else
    if (localtime_r(&tt, &tm) == nullptr) tm = std::tm{};
#endif
    char b[32];
    std::snprintf(b, sizeof(b), "%02d/%02d  %02d:%02d", tm.tm_mday, tm.tm_mon + 1, tm.tm_hour, tm.tm_min);
    return b;
}

std::string computeRank(float netWpm, float acc) {
    if (acc >= 97.f && netWpm >= 65.f) return "S+";
    if (acc >= 95.f && netWpm >= 48.f) return "S";
    if (acc >= 92.f && netWpm >= 35.f) return "A+";
    if (acc >= 88.f && netWpm >= 25.f) return "A";
    if (acc >= 82.f && netWpm >= 16.f) return "B";
    if (acc >= 75.f) return "C";
    return "D";
}

// ---------- Binary Writer / Reader for full SessionResult archive ----------
struct BinOut {
    std::vector<uint8_t> buf;
    template <typename T> void pod(const T& v) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
        buf.insert(buf.end(), p, p + sizeof(T));
    }
    void str(const std::string& s) {
        uint32_t n = (uint32_t)s.size();
        pod(n);
        if (n > 0) buf.insert(buf.end(), s.begin(), s.end());
    }
    void strVec(const std::vector<std::string>& v) {
        uint32_t n = (uint32_t)v.size(); pod(n);
        for (const auto& s : v) str(s);
    }
    void pairVec(const std::vector<WordPair>& v) {
        uint32_t n = (uint32_t)v.size(); pod(n);
        for (const auto& p : v) { str(p.first); str(p.second); }
    }
};

struct BinIn {
    const uint8_t* p = nullptr;
    size_t n = 0, pos = 0;
    bool ok = true;
    template <typename T> void pod(T& v) {
        if (!ok || pos > n || sizeof(T) > n - pos) { ok = false; return; }
        std::memcpy(&v, p + pos, sizeof(T));
        pos += sizeof(T);
    }
    void str(std::string& s) {
        uint32_t len = 0; pod(len);
        if (!ok || len > (1u << 22) || pos > n || len > n - pos) { ok = false; return; }
        s.assign(reinterpret_cast<const char*>(p + pos), len);
        pos += len;
    }
    void strVec(std::vector<std::string>& v) {
        uint32_t len = 0; pod(len);
        if (!ok || len > 50000u || pos > n || (size_t)len > (n - pos) / sizeof(uint32_t)) { ok = false; return; }
        v.resize(len);
        for (uint32_t i = 0; i < len; ++i) { str(v[i]); if (!ok) return; }
    }
    void pairVec(std::vector<WordPair>& v) {
        uint32_t len = 0; pod(len);
        if (!ok || len > 50000u || pos > n || (size_t)len > (n - pos) / (2u * sizeof(uint32_t))) { ok = false; return; }
        v.resize(len);
        for (uint32_t i = 0; i < len; ++i) { str(v[i].first); str(v[i].second); if (!ok) return; }
    }
};

void writeSession(BinOut& b, const SessionResult& s) {
    b.pod(s.id);
    uint8_t kind = (uint8_t)s.kind; b.pod(kind);
    b.pod(s.timestampEpoch);
    b.str(s.modeTitle); b.str(s.tag); b.str(s.rank); b.str(s.badgeText);
    uint8_t bp = s.badgePositive ? 1 : 0; b.pod(bp);
    b.str(s.timeLabel); b.str(s.durShort); b.str(s.dateLabel);
    b.str(s.language); b.str(s.langCode); b.str(s.wpmDelta); b.pod(s.deltaVal);

    b.pod(s.netWpm); b.pod(s.rawWpm); b.pod(s.peakWpm);
    b.pod(s.accuracy); b.pod(s.consistency); b.pod(s.elapsedSec);
    b.pod(s.wordsTotal); b.pod(s.wordsCorrect); b.pod(s.wordsWrong);
    b.pod(s.keysTotal); b.pod(s.keysCorrect); b.pod(s.keysError);
    b.pod(s.backspaces); b.pod(s.extra); b.pod(s.missed);

    uint8_t ex = s.isExam ? 1 : 0; b.pod(ex);
    b.pod(s.examTargetKeystrokes);
    uint8_t exm = s.examTargetMet ? 1 : 0; b.pod(exm);

    b.strVec(s.bsDetails); b.strVec(s.extraDetails); b.strVec(s.missedDetails);

    int langIdx = (s.langCode == "HI") ? 1 : 0;
    b.pod(langIdx);
    for (int sh = 0; sh < 2; ++sh) {
        for (int r = 0; r < KeymapHeatmap::NUM_ROWS; ++r) {
            uint32_t cols = (uint32_t)s.keyGrid[sh].rows[r].size();
            b.pod(cols);
            for (uint32_t c = 0; c < cols; ++c) {
                const auto& ks = s.keyGrid[sh].rows[r][c];
                b.pod(ks.hits); b.pod(ks.errors); b.pod(ks.timeSec);
                if (c < 20) b.pairVec(s.keyWrongWords[sh][r][c]);
                else { std::vector<WordPair> empty; b.pairVec(empty); }
            }
        }
    }

    b.pod(s.left); b.pod(s.right);
    b.strVec(s.tlLabels);
    { uint32_t n = (uint32_t)s.tlNet.size(); b.pod(n); for (float v : s.tlNet) b.pod(v); }
    { uint32_t n = (uint32_t)s.tlRaw.size(); b.pod(n); for (float v : s.tlRaw) b.pod(v); }
    { uint32_t n = (uint32_t)s.tlErr.size(); b.pod(n); for (int v : s.tlErr) b.pod(v); }
    {
        uint32_t n = (uint32_t)s.tlWords.size(); b.pod(n);
        for (const auto& wv : s.tlWords) b.pairVec(wv);
    }
    {
        uint32_t n = (uint32_t)s.paragraph.size(); b.pod(n);
        for (const auto& pr : s.paragraph) { b.str(pr.typed); b.str(pr.expected); b.pod(pr.state); }
    }

    const AttemptConfig& rc = s.replayConfig;
    uint8_t rk = (uint8_t)rc.kind; b.pod(rk);
    b.str(rc.language); b.str(rc.difficulty); b.str(rc.topic);
    b.str(rc.examName); b.str(rc.subExamName);
    b.pod(rc.keystrokeTarget); b.pod(rc.durationMin);
    uint8_t flags = (rc.useBackspace ? 1 : 0) | (rc.backspaceWordLock ? 2 : 0)
                  | (rc.loopWords ? 4 : 0) | (rc.charStreamSkipMode ? 8 : 0)
                  | (rc.finishOnExactLastWord ? 16 : 0)
                  | (rc.highlightRunning ? 32 : 0) | (rc.highlightWrong ? 64 : 0)
                  | (rc.colorCorrect ? 128 : 0);
    b.pod(flags);
    uint8_t ccw = rc.colorWrong ? 1 : 0; b.pod(ccw);
    b.str(rc.paragraphText);
}

bool readSession(BinIn& b, SessionResult& s) {
    auto sanF = [](float& v) { if (!std::isfinite(v)) v = 0.f; };
    b.pod(s.id);
    uint8_t kind = 0; b.pod(kind);
    if (!b.ok || kind > (uint8_t)EngineKind::InstantSprint) return false;
    s.kind = (EngineKind)kind;
    b.pod(s.timestampEpoch);
    b.str(s.modeTitle); b.str(s.tag); b.str(s.rank); b.str(s.badgeText);
    uint8_t bp = 0; b.pod(bp); s.badgePositive = bp != 0;
    b.str(s.timeLabel); b.str(s.durShort); b.str(s.dateLabel);
    b.str(s.language); b.str(s.langCode); b.str(s.wpmDelta); b.pod(s.deltaVal);
    sanF(s.deltaVal);

    b.pod(s.netWpm); b.pod(s.rawWpm); b.pod(s.peakWpm);
    b.pod(s.accuracy); b.pod(s.consistency); b.pod(s.elapsedSec);
    sanF(s.netWpm); sanF(s.rawWpm); sanF(s.peakWpm);
    sanF(s.accuracy); sanF(s.consistency);
    b.pod(s.wordsTotal); b.pod(s.wordsCorrect); b.pod(s.wordsWrong);
    b.pod(s.keysTotal); b.pod(s.keysCorrect); b.pod(s.keysError);
    b.pod(s.backspaces); b.pod(s.extra); b.pod(s.missed);

    uint8_t ex = 0; b.pod(ex); s.isExam = ex != 0;
    b.pod(s.examTargetKeystrokes);
    uint8_t exm = 0; b.pod(exm); s.examTargetMet = exm != 0;

    b.strVec(s.bsDetails); b.strVec(s.extraDetails); b.strVec(s.missedDetails);
    if (!b.ok) return false;

    int langIdx = 0; b.pod(langIdx);
    langIdx = (langIdx == 1) ? 1 : 0;
    for (int sh = 0; sh < 2; ++sh) {
        s.keyGrid[sh].initForLayout(langIdx, sh);
        for (int r = 0; r < KeymapHeatmap::NUM_ROWS; ++r) {
            uint32_t cols = 0; b.pod(cols);
            if (!b.ok || cols > 32) return false;
            for (uint32_t c = 0; c < cols; ++c) {
                KeymapHeatmap::KeyStats ks;
                b.pod(ks.hits); b.pod(ks.errors); b.pod(ks.timeSec);
                std::vector<WordPair> ww;
                b.pairVec(ww);
                if (!b.ok) return false;
                if (!std::isfinite(ks.timeSec) || ks.timeSec < 0.0 || ks.timeSec >= 1e9) ks.timeSec = 0.0;
                ks.errors = std::min(ks.errors, ks.hits);
                if (c < s.keyGrid[sh].rows[r].size()) s.keyGrid[sh].rows[r][c] = ks;
                if (c < 20) s.keyWrongWords[sh][r][c] = std::move(ww);
            }
        }
    }

    b.pod(s.left); b.pod(s.right);
    sanF(s.left.wpm); sanF(s.left.acc); sanF(s.right.wpm); sanF(s.right.acc);
    b.strVec(s.tlLabels);
    {
        uint32_t n = 0; b.pod(n);
        if (!b.ok || n > 2000 || b.pos > b.n || (size_t)n > (b.n - b.pos) / sizeof(float)) return false;
        s.tlNet.resize(n);
        for (uint32_t i = 0; i < n; ++i) { b.pod(s.tlNet[i]); sanF(s.tlNet[i]); }
    }
    {
        uint32_t n = 0; b.pod(n);
        if (!b.ok || n > 2000 || b.pos > b.n || (size_t)n > (b.n - b.pos) / sizeof(float)) return false;
        s.tlRaw.resize(n);
        for (uint32_t i = 0; i < n; ++i) { b.pod(s.tlRaw[i]); sanF(s.tlRaw[i]); }
    }
    {
        uint32_t n = 0; b.pod(n);
        if (!b.ok || n > 2000 || b.pos > b.n || (size_t)n > (b.n - b.pos) / sizeof(int)) return false;
        s.tlErr.resize(n); for (uint32_t i = 0; i < n; ++i) b.pod(s.tlErr[i]);
    }
    {
        uint32_t n = 0; b.pod(n);
        if (!b.ok || n > 2000 || b.pos > b.n || (size_t)n > (b.n - b.pos) / sizeof(uint32_t)) return false;
        s.tlWords.resize(n);
        for (uint32_t i = 0; i < n; ++i) { b.pairVec(s.tlWords[i]); if (!b.ok) return false; }
    }
    {
        const size_t tlN = s.tlNet.size();
        s.tlLabels.resize(tlN);
        s.tlRaw.resize(tlN, 0.f);
        s.tlErr.resize(tlN, 0);
        s.tlWords.resize(tlN);
    }
    {
        uint32_t n = 0; b.pod(n);
        if (!b.ok || n > 100000 || b.pos > b.n || (size_t)n > (b.n - b.pos) / (2u * sizeof(uint32_t) + 1u)) return false;
        s.paragraph.resize(n);
        for (uint32_t i = 0; i < n; ++i) {
            b.str(s.paragraph[i].typed);
            b.str(s.paragraph[i].expected);
            b.pod(s.paragraph[i].state);
            if (!b.ok) return false;
        }
    }

    AttemptConfig& rc = s.replayConfig;
    uint8_t rk = 0; b.pod(rk);
    if (!b.ok || rk > (uint8_t)EngineKind::InstantSprint) return false;
    rc.kind = (EngineKind)rk;
    b.str(rc.language); b.str(rc.difficulty); b.str(rc.topic);
    b.str(rc.examName); b.str(rc.subExamName);
    b.pod(rc.keystrokeTarget); b.pod(rc.durationMin);
    uint8_t flags = 0; b.pod(flags);
    rc.useBackspace = (flags & 1) != 0;
    rc.backspaceWordLock = (flags & 2) != 0;
    rc.loopWords = (flags & 4) != 0;
    rc.charStreamSkipMode = (flags & 8) != 0;
    rc.finishOnExactLastWord = (flags & 16) != 0;
    rc.highlightRunning = (flags & 32) != 0;
    rc.highlightWrong = (flags & 64) != 0;
    rc.colorCorrect = (flags & 128) != 0;
    uint8_t ccw = 1; b.pod(ccw);
    rc.colorWrong = ccw != 0;
    b.str(rc.paragraphText);
    return b.ok;
}

void saveSessions() {
    const std::string& p = sessionsPath();
    if (p.empty()) return;
    BinOut b;
    b.pod(ARCHIVE_MAGIC);
    uint32_t cnt = (uint32_t)std::min<size_t>(g_sessions.size(), MAX_SAVED_SESSIONS);
    b.pod(cnt);
    for (uint32_t i = 0; i < cnt; ++i) writeSession(b, g_sessions[i]);
    saveFileAtomic(p, b.buf.data(), b.buf.size());
}

void savePracticeLog() {
    compactPracticeLogs();
    const std::string& p = practiceLogPath();
    if (p.empty()) return;
    std::ostringstream oss;
    oss << "# TM Practice Log v1\n";
    for (const PracticeRec& r : g_practiceLogs) {
        oss << (long long)r.epoch << ' ' << (r.hindi ? 1 : 0) << ' ' << r.durationSec << ' '
            << r.keys << ' ' << r.correct << ' ' << r.wrong << '\n';
    }
    std::string txt = oss.str();
    saveFileAtomic(p, txt.data(), txt.size());
}

void pushToTestHistoryUI() {
    std::vector<TestHistoryPage::Record> recs;
    recs.reserve(g_sessions.size());
    for (const SessionResult& s : g_sessions) {
        TestHistoryPage::Record rec;
        rec.sessionId = s.id;
        rec.mode = s.modeTitle;
        rec.wpm  = std::to_string((int)std::lround(s.netWpm));
        rec.acc  = (int)std::lround(s.accuracy);
        rec.dur  = s.durShort;
        rec.date = s.dateLabel;
        rec.lang = s.langCode;
        rec.tag  = s.tag;
        recs.push_back(std::move(rec));
    }
    TestHistoryPage::Embed::setRecords(std::move(recs));
}

void syncProfileTotals() {
    HomeStats hs = computeHomeStats(0, TimeRange::ALL);
    HomeStats hsHi = computeHomeStats(1, TimeRange::ALL);
    int bestWpm = std::max((int)std::lround(hs.peakWpm), (int)std::lround(hsHi.peakWpm));
    int totalTests = (int)g_sessions.size();
    float accAvg = 0.f;
    if (!g_sessions.empty()) {
        double sum = 0.0;
        for (const auto& s : g_sessions) sum += s.accuracy;
        accAvg = (float)(sum / g_sessions.size());
    }
    int streak = hs.streakDays;
    ProfilePage::Embed::syncFromHud("", bestWpm, (int)std::lround(accAvg), streak, totalTests);
}

void ensureLoaded() {
    if (!g_loaded) loadAllPersistent();
}

}  // namespace

// ============================================================================
//  Attempt implementation
// ============================================================================
void Attempt::init(const AttemptConfig& cfg, const std::vector<std::string>& initialWords) {
    cfg_ = cfg;
    origWords_ = initialWords;
    if (origWords_.empty()) origWords_.push_back("typing");
    maxSeconds_ = std::max(15, std::clamp(cfg.durationMin, 1, 180) * 60);
    reset();
}

void Attempt::reset() {
    words_ = origWords_;
    entered_.assign(words_.size(), std::string());
    wordState_.assign(words_.size(), 0);
    skippedCpPerWord_.assign(words_.size(), 0);
    preSkipEntered_.assign(words_.size(), std::string());

    cur_ = 0;
    started_ = false;
    finished_ = false;
    endedBySpace_ = false;
    liveError_ = false;
    startT_ = 0.0;
    endElapsed_ = 0.0;
    prevKeyT_ = 0.0;
    hasPrevKey_ = false;

    keysTotal_ = keysCorrect_ = keysError_ = 0;
    backspaces_ = bsMistake_ = bsWordsCleared_ = 0;
    correctChars_ = wrongChars_ = extraChars_ = missedChars_ = 0;
    correctWords_ = wrongWords_ = 0;

    int langIdx = (cfg_.language == "hi") ? 1 : 0;
    for (int sh = 0; sh < 2; ++sh) {
        keyGrid_[sh].initForLayout(langIdx, sh);
        for (int r = 0; r < KeymapHeatmap::NUM_ROWS; ++r)
            for (int c = 0; c < 20; ++c)
                keyWrongWords_[sh][r][c].clear();
    }
    extraDetails_.clear();
    missedDetails_.clear();
    events_.clear();

    leftHits_ = leftErr_ = 0;
    rightHits_ = rightErr_ = 0;
    leftTime_ = rightTime_ = 0.0;

    prefixCache_.clear();
    ++version_;
    recompute();
}

void Attempt::beginIfNeeded(double now) {
    if (!started_) {
        started_ = true;
        startT_ = now;
        prevKeyT_ = now;
        hasPrevKey_ = false;
    }
}

void Attempt::appendLoopPassIfNeeded() {
    if (!cfg_.loopWords || cur_ + 1 < words_.size()) return;
    words_.insert(words_.end(), origWords_.begin(), origWords_.end());
    entered_.resize(words_.size());
    wordState_.resize(words_.size(), 0);
    skippedCpPerWord_.resize(words_.size(), 0);
    preSkipEntered_.resize(words_.size());
}

void Attempt::recordCharKey(const std::string& expTok, const std::string& typedTok,
                            const std::string& wrongWordTyped, const std::string& wrongWordExp,
                            bool ok, double now) {
    bool hindi = (cfg_.language == "hi");
    double dt = hasPrevKey_ ? std::clamp(now - prevKeyT_, 0.04, 4.0) : 0.35;
    prevKeyT_ = now;
    hasPrevKey_ = true;

    const std::string& keyLookup = !expTok.empty() ? expTok : typedTok;
    KeymapHeatmap::recordKeystroke(keyGrid_, keyLookup, hindi, ok, dt);

    int r = -1, c = -1;
    bool sh = false;
    if (KeymapHeatmap::locateToken(keyLookup, hindi, r, c, sh)) {
        bool left = KeymapHeatmap::isLeftHandKey(r, c);
        if (left) {
            leftHits_++; if (!ok) leftErr_++; leftTime_ += dt;
        } else {
            rightHits_++; if (!ok) rightErr_++; rightTime_ += dt;
        }
        int sIdx = sh ? 1 : 0;
        if (!ok && r >= 0 && r < KeymapHeatmap::NUM_ROWS && c >= 0 && c < 20 && !wrongWordExp.empty()) {
            auto& ww = keyWrongWords_[sIdx][r][c];
            if (ww.size() < 4 && (ww.empty() || ww.back().second != wrongWordExp)) {
                ww.push_back({wrongWordTyped.empty() ? typedTok : wrongWordTyped, wrongWordExp});
            }
        }
    }
}

bool Attempt::typeToken(const std::string& utf8Tok, double now) {
    if (finished_ || words_.empty() || utf8Tok.empty()) return false;
    if (utf8Tok == " ") {
        if (cfg_.charStreamSkipMode) return spaceSkipWord(now);
        beginIfNeeded(now);
        keysTotal_++;
        bool wordEmpty = entered_[cur_].empty();
        bool okSpace = !wordEmpty;
        if (okSpace) keysCorrect_++;
        else keysError_++;
        if (cur_ + 1 >= words_.size() && !cfg_.loopWords) {
            endedBySpace_ = true;
            wordState_[cur_] = (entered_[cur_] == words_[cur_]) ? 1 : 2;
            recompute();
            events_.push_back({std::max(0.0, now - startT_), okSpace, true, cur_,
                               correctChars_ + wrongChars_ + extraChars_, correctChars_, keysError_});
            finish(now, false);
            return true;
        }
        if (cfg_.loopWords && cur_ + 1 >= words_.size()) appendLoopPassIfNeeded();
        cur_++;
        ++version_;
        recompute();
        events_.push_back({std::max(0.0, now - startT_), okSpace, true, cur_ > 0 ? cur_ - 1 : 0,
                           correctChars_ + wrongChars_ + extraChars_, correctChars_, keysError_});
        return true;
    }

    const std::string& target = words_[cur_];
    std::u32string uTgt = utf8ToU32(target);
    std::u32string uTok = utf8ToU32(utf8Tok);
    if (uTok.empty()) return false;
    std::u32string uCur = utf8ToU32(entered_[cur_]);

    const size_t maxOverflow = 12;
    bool changed = false;
    size_t pos = uCur.size();
    for (char32_t cp : uTok) {
        if (cp < 32 || cp == 127) continue;
        if (pos >= uTgt.size() + maxOverflow) break;
        beginIfNeeded(now);
        std::string chU8 = cpToUtf8(cp);
        std::string expU8 = (pos < uTgt.size()) ? cpToUtf8(uTgt[pos]) : std::string();

        entered_[cur_] += chU8;
        pos++;
        keysTotal_++;
        bool ok = (pos - 1 < uTgt.size() && uTgt[pos - 1] == cp);
        if (ok) {
            keysCorrect_++;
        } else {
            keysError_++;
            if (pos - 1 >= uTgt.size() && extraDetails_.size() < 6) {
                extraDetails_.push_back(entered_[cur_] + " (+" + chU8 + ")");
            } else if (pos - 1 < uTgt.size() && missedDetails_.size() < 6 && entered_[cur_].size() <= target.size()) {
                // Capture char substitution detail if helpful
            }
        }
        recordCharKey(expU8, chU8, entered_[cur_], target, ok, now);
        changed = true;
    }

    if (!changed) return false;
    ++version_;
    recompute();
    events_.push_back({std::max(0.0, now - startT_), !liveError_, false, cur_,
                       correctChars_ + wrongChars_ + extraChars_, correctChars_, keysError_});

    if (cfg_.finishOnExactLastWord && !cfg_.loopWords && cur_ + 1 == words_.size() &&
        pos >= uTgt.size()) {
        if (entered_[cur_] == target || cfg_.charStreamSkipMode) {
            finish(now, false);
        }
    }
    return true;
}

bool Attempt::spaceSkipWord(double now) {
    if (finished_ || words_.empty()) return false;
    std::u32string uTgt = utf8ToU32(words_[cur_]);
    std::u32string uCur = utf8ToU32(entered_[cur_]);
    beginIfNeeded(now);

    keysTotal_++;
    int skipCnt = (uCur.size() < uTgt.size()) ? (int)(uTgt.size() - uCur.size()) : 0;
    preSkipEntered_[cur_] = entered_[cur_];
    skippedCpPerWord_[cur_] = skipCnt;
    if (skipCnt == 0 && entered_[cur_] == words_[cur_]) keysCorrect_++;
    else {
        keysError_ += (skipCnt > 0 ? 1 : 0);
        if (skipCnt == 0) keysCorrect_++;
        if (skipCnt > 0 && missedDetails_.size() < 6) {
            std::string missedTail = u32ToUtf8(uTgt.substr(uCur.size()));
            missedDetails_.push_back((entered_[cur_].empty() ? std::string("(skip)") : entered_[cur_]) + " (-" + missedTail + ")");
        }
    }

    if (cur_ + 1 >= words_.size() && !cfg_.loopWords) {
        endedBySpace_ = true;
        recompute();
        events_.push_back({std::max(0.0, now - startT_), skipCnt == 0, true, cur_,
                           correctChars_ + wrongChars_ + extraChars_, correctChars_, keysError_});
        finish(now, false);
        return true;
    }
    if (cfg_.loopWords && cur_ + 1 >= words_.size()) appendLoopPassIfNeeded();
    cur_++;
    ++version_;
    recompute();
    events_.push_back({std::max(0.0, now - startT_), skipCnt == 0, true, cur_ > 0 ? cur_ - 1 : 0,
                       correctChars_ + wrongChars_ + extraChars_, correctChars_, keysError_});
    return true;
}

bool Attempt::backspace(double now) {
    (void)now;
    if (finished_ || words_.empty() || !cfg_.useBackspace) return false;
    bool hadLiveErr = liveError_;
    if (!entered_[cur_].empty()) {
        popLastUtf8(entered_[cur_]);
    } else if (!cfg_.backspaceWordLock && cur_ > 0) {
        cur_--;
        if (cfg_.charStreamSkipMode && skippedCpPerWord_[cur_] > 0) {
            entered_[cur_] = preSkipEntered_[cur_];
            skippedCpPerWord_[cur_] = 0;
        }
    } else {
        return false;
    }
    backspaces_++;
    if (hadLiveErr) bsMistake_++;
    if (cur_ == 0 && entered_[0].empty()) {
        started_ = false;
        hasPrevKey_ = false;
    }
    ++version_;
    recompute();
    return true;
}

bool Attempt::eraseWord(double now) {
    (void)now;
    if (finished_ || words_.empty() || !cfg_.useBackspace) return false;
    if (!entered_[cur_].empty()) {
        entered_[cur_].clear();
    } else if (!cfg_.backspaceWordLock && cur_ > 0) {
        cur_--;
        entered_[cur_].clear();
        skippedCpPerWord_[cur_] = 0;
    } else {
        return false;
    }
    backspaces_++;
    bsWordsCleared_++;
    if (cur_ == 0 && entered_[0].empty()) {
        started_ = false;
        hasPrevKey_ = false;
    }
    ++version_;
    recompute();
    return true;
}

void Attempt::finish(double now, bool timedOut) {
    if (finished_) return;
    if (started_) {
        double rawEl = now - startT_;
        endElapsed_ = timedOut ? (double)maxSeconds_ : std::clamp(rawEl, 0.1, (double)maxSeconds_);
    } else {
        endElapsed_ = timedOut ? (double)maxSeconds_ : 0.0;
    }
    finished_ = true;
    ++version_;
    recompute();
}

void Attempt::recompute() {
    const size_t n = words_.size();
    if (wordState_.size() != n) wordState_.resize(n, 0);
    liveError_ = false;

    PrefixCache& cache = prefixCache_;
    const size_t targetPrefix = std::min(cur_, n);
    bool cacheValid = (cache.prefixEnd <= targetPrefix) &&
                      (cache.prefixEnd == 0 ||
                       (cache.wordsSize <= n &&
                        !words_.empty() &&
                        entered_.size() >= n &&
                        words_[0] == cache.firstWord &&
                        entered_[0] == cache.firstEntered &&
                        words_[cache.prefixEnd - 1] == cache.lastWord &&
                        entered_[cache.prefixEnd - 1] == cache.lastEntered));

    if (!cacheValid) {
        cache.clear();
        wordState_.assign(n, 0);
    }

    while (cache.prefixEnd > targetPrefix && !cache.hist.empty()) {
        const WordContrib& wc = cache.hist.back();
        cache.ok -= wc.okWithSpace;
        cache.bad -= wc.bad;
        cache.extra -= wc.extra;
        cache.missed -= wc.missed;
        if (wc.correctWord) cache.correctWords--;
        else cache.wrongWords--;
        cache.hist.pop_back();
        cache.prefixEnd--;
        wordState_[cache.prefixEnd] = 0;
    }

    if (cache.prefixEnd > 0 &&
        (words_[cache.prefixEnd - 1] != cache.lastWord || entered_[cache.prefixEnd - 1] != cache.lastEntered)) {
        cache.clear();
        wordState_.assign(n, 0);
    }

    thread_local std::u32string ut, ue;
    auto evalWord = [&](size_t i, int& ok, int& bad, int& extra, bool& exact) {
        decodeUtf8Into(words_[i], ut);
        decodeUtf8Into(entered_[i], ue);
        size_t m = std::min(ut.size(), ue.size());
        ok = 0; bad = 0;
        for (size_t k = 0; k < m; ++k) {
            if (ut[k] == ue[k]) ++ok;
            else ++bad;
        }
        extra = ue.size() > ut.size() ? (int)(ue.size() - ut.size()) : 0;
        exact = (ue == ut);
    };

    while (cache.prefixEnd < targetPrefix) {
        size_t i = cache.prefixEnd;
        int ok = 0, bad = 0, extra = 0; bool exact = false;
        evalWord(i, ok, bad, extra, exact);
        int spaceOk = (!entered_[i].empty() && i + 1 < n) ? 1 : 0;
        int missed = (ue.size() < ut.size()) ? (int)(ut.size() - ue.size()) : 0;
        WordContrib wc{ok + spaceOk, bad, extra, missed, exact};
        cache.ok += wc.okWithSpace;
        cache.bad += wc.bad;
        cache.extra += wc.extra;
        cache.missed += wc.missed;
        if (exact) { wordState_[i] = 1; cache.correctWords++; }
        else { wordState_[i] = 2; cache.wrongWords++; }
        cache.hist.push_back(wc);
        cache.prefixEnd++;
        if (i == 0) { cache.firstWord = words_[0]; cache.firstEntered = entered_[0]; }
    }
    cache.wordsSize = n;
    if (cache.prefixEnd > 0) {
        cache.lastWord = words_[cache.prefixEnd - 1];
        cache.lastEntered = entered_[cache.prefixEnd - 1];
    }

    correctChars_ = cache.ok;
    wrongChars_ = cache.bad;
    extraChars_ = cache.extra;
    missedChars_ = cache.missed;
    correctWords_ = cache.correctWords;
    wrongWords_ = cache.wrongWords;

    if (cur_ < n) {
        int ok = 0, bad = 0, extra = 0; bool exact = false;
        evalWord(cur_, ok, bad, extra, exact);
        bool committed = finished_ && (endedBySpace_ || !entered_[cur_].empty());
        if (committed) {
            int spaceOk = (!entered_[cur_].empty() && cur_ + 1 < n) ? 1 : 0;
            correctChars_ += ok + spaceOk;
            wrongChars_ += bad;
            extraChars_ += extra;
            if (ue.size() < ut.size()) missedChars_ += (int)(ut.size() - ue.size());
            if (exact) { wordState_[cur_] = 1; correctWords_++; }
            else { wordState_[cur_] = 2; wrongWords_++; }
        } else {
            wordState_[cur_] = 0;
            correctChars_ += ok;
            wrongChars_ += bad;
            extraChars_ += extra;
            liveError_ = !ue.empty() && (bad > 0 || extra > 0);
        }
    }
}

double Attempt::elapsedSec(double now) const {
    if (!started_) return 0.0;
    if (finished_) return endElapsed_;
    return std::max(0.0, std::min(now - startT_, (double)maxSeconds_));
}

int Attempt::remainingSec(double now) const {
    if (!started_) return maxSeconds_;
    return std::max(0, maxSeconds_ - (int)std::floor(elapsedSec(now) + 1e-6));
}

float Attempt::progressFrac() const {
    if (words_.empty()) return 0.f;
    return std::clamp((float)cur_ / (float)words_.size(), 0.f, 1.f);
}

const std::string& Attempt::targetWord(size_t i) const {
    static const std::string empty;
    return i < words_.size() ? words_[i] : empty;
}
const std::string& Attempt::enteredWord(size_t i) const {
    static const std::string empty;
    return i < entered_.size() ? entered_[i] : empty;
}
uint8_t Attempt::wordState(size_t i) const {
    return i < wordState_.size() ? wordState_[i] : 0;
}

int Attempt::rawWpm(double now) const {
    double el = elapsedSec(now);
    int all = correctChars_ + wrongChars_ + extraChars_;
    if (all == 0 || el < 0.4) return 0;
    double m = std::max(el, 1.0) / 60.0;
    return std::max(0, (int)std::lround((all / 5.0) / m));
}

int Attempt::netWpm(double now) const {
    double el = elapsedSec(now);
    if (correctChars_ == 0 || el < 0.4) return 0;
    double m = std::max(el, 1.0) / 60.0;
    return std::max(0, (int)std::lround((correctChars_ / 5.0) / m));
}

int Attempt::peakWpm(double now) const {
    double el = elapsedSec(now);
    double mins = std::max(el, 1.0) / 60.0;
    int allTypedChars = correctChars_ + wrongChars_ + extraChars_;
    float maxRaw = (allTypedChars > 0 && el >= 0.4) ? (float)((allTypedChars / 5.0) / mins) : 0.f;
    float maxNet = (correctChars_ > 0 && el >= 0.4) ? (float)((correctChars_ / 5.0) / mins) : 0.f;

    if (!events_.empty() && el > 0.4) {
        double totalT = std::max(5.0, el);
        int bins = 6;
        double stepSec = 5.0;
        if (totalT <= 30.0) { stepSec = 5.0; bins = std::max(2, (int)std::ceil(totalT / stepSec)); }
        else if (totalT <= 70.0) { stepSec = 10.0; bins = std::max(3, (int)std::ceil(totalT / stepSec)); }
        else if (totalT <= 180.0) { stepSec = 15.0; bins = std::max(4, (int)std::ceil(totalT / stepSec)); }
        else if (totalT <= 360.0) { stepSec = 30.0; bins = std::max(4, (int)std::ceil(totalT / stepSec)); }
        else { stepSec = 60.0; bins = std::max(4, (int)std::ceil(totalT / stepSec)); }
        if (bins > 14) { bins = 14; stepSec = totalT / bins; }

        int prevEndOk = 0, prevEndAll = 0;
        float prevBNet = 0.f, prevBRaw = 0.f;
        size_t evIdx = 0;
        for (int b = 0; b < bins; ++b) {
            double bEnd = (b == bins - 1) ? totalT : (b + 1) * stepSec;
            double bStart = b * stepSec;
            double bDurMin = std::max(1.0, bEnd - bStart) / 60.0;
            while (evIdx < events_.size() && (events_[evIdx].tSec <= bEnd + 1e-4 || b == bins - 1)) {
                evIdx++;
            }
            int endOk = (evIdx > 0) ? events_[evIdx - 1].cumOk : prevEndOk;
            int endAll = (evIdx > 0) ? events_[evIdx - 1].cumTyped : prevEndAll;
            int dOk = std::max(0, endOk - prevEndOk);
            int dAll = std::max(0, endAll - prevEndAll);
            prevEndOk = endOk; prevEndAll = endAll;

            float bNet = (float)((dOk / 5.0) / bDurMin);
            float bRaw = (float)((dAll / 5.0) / bDurMin);
            if (b == bins - 1 && (bEnd - bStart) < stepSec * 0.45 && bins > 1) {
                bNet = 0.5f * bNet + 0.5f * prevBNet;
                bRaw = 0.5f * bRaw + 0.5f * prevBRaw;
            }
            bRaw = std::max(bRaw, bNet);
            prevBNet = bNet; prevBRaw = bRaw;
            maxNet = std::max(maxNet, bNet);
            maxRaw = std::max(maxRaw, bRaw);
        }
    }
    return (int)std::lround(std::max(maxRaw, maxNet));
}

int Attempt::accuracyPct() const {
    return (int)std::lround(accuracyExact());
}

float Attempt::accuracyExact() const {
    if (keysTotal_ <= 0) return 100.f;
    return std::clamp(100.f * (float)keysCorrect_ / (float)keysTotal_, 0.f, 100.f);
}

SessionResult Attempt::buildResult(double now, bool timedOut) const {
    ensureLoaded();
    SessionResult s;
    s.kind = cfg_.kind;
    s.timestampEpoch = (int64_t)std::time(nullptr);
    s.dateLabel = formatDateStamp(s.timestampEpoch);
    s.replayConfig = cfg_;

    bool hindi = (cfg_.language == "hi");
    s.language = hindi ? "Hindi (InScript)" : "English";
    s.langCode = hindi ? "HI" : "EN";
    s.isExam   = (cfg_.kind == EngineKind::Exam);
    s.examTargetKeystrokes = cfg_.keystrokeTarget;

    if (cfg_.kind == EngineKind::Raw) {
        s.modeTitle = hindi ? "Raw Typing Test (HI)" : "Raw Typing Test";
        s.tag = "Raw";
    } else if (cfg_.kind == EngineKind::Custom) {
        s.modeTitle = hindi ? "Custom Typing Test (HI)" : "Custom Typing Test";
        s.tag = "Custom";
    } else if (cfg_.kind == EngineKind::Exam) {
        std::string ex = cfg_.examName.empty() ? "Exam Practice" : cfg_.examName;
        if (!cfg_.subExamName.empty() && cfg_.subExamName != cfg_.examName) ex += " - " + cfg_.subExamName;
        s.modeTitle = ex;
        s.tag = "Exam";
    } else {
        s.modeTitle = hindi ? "Instant Sprint (HI)" : "Instant Sprint";
        s.tag = "Sprint";
    }

    double el = started_ ? (finished_ ? endElapsed_ : (timedOut ? (double)maxSeconds_ : std::min(now - startT_, (double)maxSeconds_)))
                         : (timedOut ? (double)maxSeconds_ : 0.0);
    s.elapsedSec = std::max(0, (int)std::lround(el));
    s.timeLabel  = formatTimeLabel(s.elapsedSec);
    s.durShort   = s.timeLabel;

    double mins = std::max(el, 1.0) / 60.0;
    int allTypedChars = correctChars_ + wrongChars_ + extraChars_;
    s.rawWpm   = (allTypedChars > 0 && el >= 0.4) ? (float)((allTypedChars / 5.0) / mins) : 0.f;
    s.netWpm   = (correctChars_ > 0 && el >= 0.4) ? (float)((correctChars_ / 5.0) / mins) : 0.f;
    s.accuracy = accuracyExact();

    s.wordsTotal   = correctWords_ + wrongWords_;
    s.wordsCorrect = correctWords_;
    s.wordsWrong   = wrongWords_;
    s.keysTotal    = keysTotal_;
    s.keysCorrect  = keysCorrect_;
    s.keysError    = keysError_;
    s.backspaces   = backspaces_;
    s.extra        = extraChars_;
    s.missed       = missedChars_;

    if (backspaces_ > 0) {
        s.bsDetails.push_back(std::to_string(bsMistake_) + " on mistakes");
        s.bsDetails.push_back(std::to_string(std::max(0, backspaces_ - bsMistake_)) + " on corrections");
        if (bsWordsCleared_ > 0) s.bsDetails.push_back(std::to_string(bsWordsCleared_) + " word clears");
    } else {
        s.bsDetails.push_back("0 backspaces used");
    }
    s.extraDetails  = extraDetails_.empty()  ? std::vector<std::string>{"No extra characters"} : extraDetails_;
    s.missedDetails = missedDetails_.empty() ? std::vector<std::string>{"No missed characters"} : missedDetails_;

    for (int sh = 0; sh < 2; ++sh) {
        s.keyGrid[sh] = keyGrid_[sh];
        for (int r = 0; r < KeymapHeatmap::NUM_ROWS; ++r)
            for (int c = 0; c < 20; ++c)
                s.keyWrongWords[sh][r][c] = keyWrongWords_[sh][r][c];
    }

    // Dual-hand stats
    uint64_t totalHandHits = leftHits_ + rightHits_;
    if (totalHandHits > 0) {
        s.left.load  = (int)std::lround(100.0 * leftHits_ / totalHandHits);
        s.right.load = 100 - s.left.load;
    } else {
        s.left.load = s.right.load = 50;
    }
    auto handWpm = [](uint64_t hits, uint64_t err, double t) -> float {
        if (hits == 0 || t <= 0.05) return 0.f;
        double ok = hits > err ? (double)(hits - err) : 0.0;
        return (float)std::clamp((ok / 5.0) / (t / 60.0), 0.0, 220.0);
    };
    auto handAcc = [](uint64_t hits, uint64_t err) -> float {
        if (hits == 0) return 100.f;
        double ok = hits > err ? (double)(hits - err) : 0.0;
        return (float)std::clamp(ok * 100.0 / hits, 0.0, 100.0);
    };
    s.left.wpm  = handWpm(leftHits_, leftErr_, leftTime_);
    s.left.acc  = handAcc(leftHits_, leftErr_);
    s.right.wpm = handWpm(rightHits_, rightErr_, rightTime_);
    s.right.acc = handAcc(rightHits_, rightErr_);

    // Paragraph breakdown (include attempted words)
    size_t wordLimit = std::min(words_.size(), entered_.size());
    bool curHasText = (cur_ < entered_.size()) && !entered_[cur_].empty();
    size_t paraLimit = std::min(wordLimit, cur_ + ((finished_ && curHasText) || endedBySpace_ ? 1 : 0));
    if (cur_ < wordLimit && curHasText && cur_ + 1 > paraLimit) paraLimit = cur_ + 1;
    for (size_t i = 0; i < paraLimit; ++i) {
        std::string typedStr = entered_[i].empty() ? std::string("(skip)") : entered_[i];
        uint8_t st = (i < wordState_.size()) ? wordState_[i] : 0;
        if (st == 0 && !entered_[i].empty()) st = (entered_[i] == words_[i]) ? 1 : 2;
        s.paragraph.push_back({typedStr, words_[i], st});
    }

    // Build velocity & mistakes timeline (2..12 intervals across actual elapsed time)
    double totalT = std::max(5.0, el);
    int bins = 6;
    double stepSec = 5.0;
    if (totalT <= 30.0) { stepSec = 5.0; bins = std::max(2, (int)std::ceil(totalT / stepSec)); }
    else if (totalT <= 70.0) { stepSec = 10.0; bins = std::max(3, (int)std::ceil(totalT / stepSec)); }
    else if (totalT <= 180.0) { stepSec = 15.0; bins = std::max(4, (int)std::ceil(totalT / stepSec)); }
    else if (totalT <= 360.0) { stepSec = 30.0; bins = std::max(4, (int)std::ceil(totalT / stepSec)); }
    else { stepSec = 60.0; bins = std::max(4, (int)std::ceil(totalT / stepSec)); }
    if (bins > 14) { bins = 14; stepSec = totalT / bins; }

    s.tlLabels.resize(bins);
    s.tlNet.assign(bins, s.netWpm);
    s.tlRaw.assign(bins, s.rawWpm);
    s.tlErr.assign(bins, 0);
    s.tlWords.resize(bins);

    if (!events_.empty() && el > 0.4) {
        int prevEndOk = 0, prevEndAll = 0, prevErr = 0;
        size_t evIdx = 0;
        for (int b = 0; b < bins; ++b) {
            double bEnd = (b == bins - 1) ? totalT : (b + 1) * stepSec;
            double bStart = b * stepSec;
            double bDurMin = std::max(1.0, bEnd - bStart) / 60.0;
            int lblSec = std::max(1, (int)std::lround(bEnd));
            s.tlLabels[b] = (lblSec >= 60 && lblSec % 60 == 0)
                            ? (std::to_string(lblSec / 60) + "m")
                            : (std::to_string(lblSec) + "s");

            std::unordered_set<size_t> errWordsSeen;
            while (evIdx < events_.size() && (events_[evIdx].tSec <= bEnd + 1e-4 || b == bins - 1)) {
                const auto& ev = events_[evIdx];
                if (!ev.ok && ev.wordIdx < s.paragraph.size()) errWordsSeen.insert(ev.wordIdx);
                evIdx++;
            }
            int endOk = (evIdx > 0) ? events_[evIdx - 1].cumOk : prevEndOk;
            int endAll = (evIdx > 0) ? events_[evIdx - 1].cumTyped : prevEndAll;
            int endErr = (evIdx > 0) ? events_[evIdx - 1].cumErr : prevErr;
            int dOk = std::max(0, endOk - prevEndOk);
            int dAll = std::max(0, endAll - prevEndAll);
            int dErr = std::max(0, endErr - prevErr);
            prevEndOk = endOk; prevEndAll = endAll; prevErr = endErr;

            float bNet = (float)((dOk / 5.0) / bDurMin);
            float bRaw = (float)((dAll / 5.0) / bDurMin);
            // Smooth sparse boundary tail on final short bucket
            if (b == bins - 1 && (bEnd - bStart) < stepSec * 0.45 && bins > 1) {
                bNet = 0.5f * bNet + 0.5f * s.tlNet[b - 1];
                bRaw = 0.5f * bRaw + 0.5f * s.tlRaw[b - 1];
            }
            s.tlNet[b] = bNet;
            s.tlRaw[b] = std::max(bRaw, bNet);
            s.tlErr[b] = dErr;
            for (size_t wi : errWordsSeen) {
                if (s.tlWords[b].size() < 4 && s.paragraph[wi].state == 2) {
                    s.tlWords[b].push_back({s.paragraph[wi].typed, s.paragraph[wi].expected});
                }
            }
        }
    } else {
        for (int b = 0; b < bins; ++b) {
            int lblSec = std::max(1, (int)std::lround((b + 1) * stepSec));
            s.tlLabels[b] = std::to_string(lblSec) + "s";
            s.tlNet[b] = 0.f;
            s.tlRaw[b] = 0.f;
        }
    }

    float maxRaw = s.rawWpm, maxNet = s.netWpm;
    for (float v : s.tlRaw) maxRaw = std::max(maxRaw, v);
    for (float v : s.tlNet) maxNet = std::max(maxNet, v);
    s.peakWpm = std::max(maxRaw, maxNet);

    // Consistency from coefficient of variation of interval speeds
    if (s.tlNet.size() >= 2) {
        double mean = 0.0;
        int active = 0;
        for (float v : s.tlNet) if (v > 0.5f) { mean += v; active++; }
        if (active >= 2) {
            mean /= active;
            double var = 0.0;
            for (float v : s.tlNet) if (v > 0.5f) { double d = v - mean; var += d * d; }
            double cv = std::sqrt(var / active) / std::max(1.0, mean);
            s.consistency = (float)std::clamp(100.0 * (1.0 - cv), 0.0, 100.0);
        } else {
            s.consistency = s.accuracy;
        }
    }

    // Compare vs prior average in same language
    double prevSum = 0.0; int prevCnt = 0;
    float bestPrior = -1.f;
    for (const auto& prev : g_sessions) {
        if (prev.langCode == s.langCode) {
            prevSum += prev.netWpm;
            prevCnt++;
            bestPrior = std::max(bestPrior, prev.netWpm);
        }
    }
    if (prevCnt > 0) {
        float avg = (float)(prevSum / prevCnt);
        float diff = s.netWpm - avg;
        s.deltaVal = diff;
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%+.1f wpm vs avg", diff);
        s.wpmDelta = buf;
    } else {
        s.deltaVal = 0.f;
        s.wpmDelta = "First Baseline";
    }

    s.rank = computeRank(s.netWpm, s.accuracy);
    if (s.isExam && s.examTargetKeystrokes > 0) {
        s.examTargetMet = (s.keysTotal >= s.examTargetKeystrokes && s.accuracy >= 90.f);
        s.badgeText     = s.examTargetMet ? "Target Met" : "Below Target";
        s.badgePositive = s.examTargetMet;
    } else if (s.netWpm > bestPrior && s.netWpm > 0.f) {
        s.badgeText     = "Personal Best";
        s.badgePositive = true;
    } else {
        s.badgeText     = s.accuracy >= 95.f ? "High Accuracy" : "Completed";
        s.badgePositive = s.accuracy >= 92.f;
    }
    return s;
}

// ============================================================================
//  Persistence & Telemetry Aggregation
// ============================================================================
void loadAllPersistent() {
    KeymapHeatmap::loadPersistent();
    g_sessions.clear();
    g_practiceLogs.clear();
    g_dayKeyCache.clear();
    g_nextSessionId = 1;
    g_loaded = true;

    const std::string& sp = sessionsPath();
    if (!sp.empty()) {
        size_t sz = 0;
        if (void* raw = SDL_LoadFile(sp.c_str(), &sz)) {
            BinIn b{static_cast<const uint8_t*>(raw), sz, 0, true};
            uint32_t magic = 0, cnt = 0;
            b.pod(magic);
            b.pod(cnt);
            if (b.ok && magic == ARCHIVE_MAGIC && cnt <= (uint32_t)MAX_SAVED_SESSIONS) {
                for (uint32_t i = 0; i < cnt; ++i) {
                    SessionResult sr;
                    if (!readSession(b, sr)) break;
                    if (sr.id < UINT64_MAX) g_nextSessionId = std::max(g_nextSessionId, sr.id + 1);
                    g_sessions.push_back(std::move(sr));
                }
            }
            SDL_free(raw);
        }
    }

    const std::string& pp = practiceLogPath();
    if (!pp.empty()) {
        size_t sz = 0;
        if (void* raw = SDL_LoadFile(pp.c_str(), &sz)) {
            std::string txt(static_cast<const char*>(raw), sz);
            SDL_free(raw);
            std::istringstream iss(txt);
            std::string line;
            while (std::getline(iss, line)) {
                if (g_practiceLogs.size() >= MAX_PRACTICE_LOGS * 2) break;
                if (line.empty() || line[0] == '#') continue;
                long long ep = 0; int hi = 0, dur = 0, ks = 0, ok = 0, er = 0;
                if (std::sscanf(line.c_str(), "%lld %d %d %d %d %d", &ep, &hi, &dur, &ks, &ok, &er) == 6) {
                    if (ep < 0) continue;
                    dur = std::clamp(dur, 0, 86400 * 365);
                    ks = std::max(0, ks);
                    ok = std::max(0, ok);
                    er = std::max(0, er);
                    g_practiceLogs.push_back({(int64_t)ep, hi != 0, dur, ks, ok, er});
                }
            }
            compactPracticeLogs();
        }
    }

    pushToTestHistoryUI();
    syncProfileTotals();
}

void resetAllPersistent() {
    g_sessions.clear();
    g_practiceLogs.clear();
    g_dayKeyCache.clear();
    g_nextSessionId = 1;
    g_loaded = true;
    KeymapHeatmap::resetPersistent();
    saveSessions();
    savePracticeLog();
    pushToTestHistoryUI();
    syncProfileTotals();
}

SessionResult commitSessionResult(const Attempt& att, double now, bool timedOut) {
    ensureLoaded();
    SessionResult s = att.buildResult(now, timedOut);
    s.id = (g_nextSessionId < UINT64_MAX) ? g_nextSessionId++ : UINT64_MAX;

    g_sessions.insert(g_sessions.begin(), s);
    if ((int)g_sessions.size() > MAX_SAVED_SESSIONS) g_sessions.resize(MAX_SAVED_SESSIONS);

    int langIdx = (s.langCode == "HI") ? 1 : 0;
    KeymapHeatmap::recordSessionGrids(langIdx, s.keyGrid);
    g_practiceLogs.push_back({s.timestampEpoch, langIdx == 1, s.elapsedSec, s.keysTotal, s.keysCorrect, s.keysError});

    saveSessions();
    savePracticeLog();
    pushToTestHistoryUI();
    syncProfileTotals();
    return s;
}

void recordLearnPractice(bool hindi,
                         double elapsedSec,
                         int correctCount,
                         int wrongCount,
                         const KeymapHeatmap::KeyGrid grids[2]) {
    ensureLoaded();
    int langIdx = hindi ? 1 : 0;
    KeymapHeatmap::recordSessionGrids(langIdx, grids);
    int64_t ep = (int64_t)std::time(nullptr);
    int dur = std::max(1, (int)std::lround(elapsedSec));
    g_practiceLogs.push_back({ep, hindi, dur, correctCount + wrongCount, correctCount, wrongCount});
    savePracticeLog();
    syncProfileTotals();
}

const SessionResult* findSessionById(uint64_t id) {
    ensureLoaded();
    for (const auto& s : g_sessions) if (s.id == id) return &s;
    return nullptr;
}

const std::vector<SessionResult>& allSavedSessions() {
    ensureLoaded();
    return g_sessions;
}

HomeStats computeHomeStats(int lang, TimeRange range) {
    ensureLoaded();
    HomeStats out;
    out.goalMin = 30;
    out.curveWpm8.assign(8, 0.f);
    out.curveAcc8.assign(8, 0.f);
    out.last20Wpm.assign(20, 0);
    out.last20Labels.assign(20, "");

    std::string targetLang = (lang == 1) ? "HI" : "EN";
    int64_t nowEp = (int64_t)std::time(nullptr);
    int64_t minEp = 0;
    if (range == TimeRange::D7)  minEp = nowEp - 7LL * 86400LL;
    if (range == TimeRange::D30) minEp = nowEp - 30LL * 86400LL;

    std::vector<const SessionResult*> filtered;
    std::vector<const SessionResult*> recentAll;
    for (const auto& s : g_sessions) {
        if (minEp > 0 && s.timestampEpoch < minEp) continue;
        recentAll.push_back(&s);
        if (s.langCode != targetLang) continue;
        filtered.push_back(&s);
    }

    // Progress graph: last 20 sessions across any language (independent of the selected language tab).
    {
        int takeAll = std::min((int)recentAll.size(), 20);
        for (int i = 0; i < takeAll; ++i) {
            int srcIdx = takeAll - 1 - i;
            out.last20Wpm[20 - takeAll + i] = std::max(1, (int)std::lround(recentAll[(size_t)srcIdx]->netWpm));
            out.last20Labels[20 - takeAll + i] = recentAll[(size_t)srcIdx]->modeTitle;
        }
    }

    std::string today = dayKey(nowEp);
    int64_t todaySec = 0, totalPracticeSec = 0;
    for (const auto& r : g_practiceLogs) {
        totalPracticeSec += std::max(0, r.durationSec);
        if (dayKey(r.epoch) == today) todaySec += std::max(0, r.durationSec);
    }
    out.todayMin   = (int)std::min<int64_t>(todaySec / 60, INT_MAX);
    out.totalHours = (float)((double)totalPracticeSec / 3600.0);

    std::vector<PracticeDay> cal = buildCalendar50();
    int st = 0;
    for (int i = (int)cal.size() - 1; i >= 0 && cal[i].done; --i) st++;
    out.streakDays = st;

    out.testCount = (int)filtered.size();
    if (!filtered.empty()) {
        double sumNet = 0.0, sumGross = 0.0, sumAcc = 0.0, sumCons = 0.0;
        double peak = 0.0;
        long long totalKs = 0, totalCorrectKs = 0, totalErrKs = 0, totalSec = 0;
        for (const SessionResult* s : filtered) {
            sumNet   += s->netWpm;
            sumGross += s->rawWpm;
            sumAcc   += s->accuracy;
            sumCons  += s->consistency;
            peak      = std::max(peak, (double)s->peakWpm);
            totalKs        += s->keysTotal;
            totalCorrectKs += s->keysCorrect;
            totalErrKs     += s->keysError;
            totalSec       += std::max(1, s->elapsedSec);
        }
        int n = (int)filtered.size();
        out.avgWpm      = (float)(sumNet / n);
        out.grossWpm    = (float)(sumGross / n);
        out.peakWpm     = (float)peak;
        out.avgAcc      = (float)(sumAcc / n);
        out.consistency = (int)std::lround(sumCons / n);
        out.totalKeys   = (int)std::min<long long>(totalKs, 99999999LL);
        out.kpm         = totalSec > 0 ? (int)std::lround((double)totalKs / ((double)totalSec / 60.0)) : 0;
        out.cleanPct    = totalKs > 0 ? (int)std::lround(100.0 * totalCorrectKs / totalKs) : 0;
        out.errorRate   = totalKs > 0 ? (float)(100.0 * totalErrKs / totalKs) : 0.f;

        // Resample up to 8 points oldest->newest across filtered sessions for WPM & Accuracy Curve
        int cTake = std::min(n, 8);
        for (int i = 0; i < 8; ++i) {
            if (n == 1) {
                out.curveWpm8[i] = filtered[0]->netWpm;
                out.curveAcc8[i] = filtered[0]->accuracy;
            } else {
                double t = (double)i / 7.0 * (double)(cTake - 1);
                int idxOldToNew = (int)std::lround(t);
                int src = cTake - 1 - std::clamp(idxOldToNew, 0, cTake - 1);
                out.curveWpm8[i] = filtered[(size_t)src]->netWpm;
                out.curveAcc8[i] = filtered[(size_t)src]->accuracy;
            }
        }
    }
    return out;
}

std::vector<PracticeDay> buildCalendar50() {
    ensureLoaded();
    std::unordered_set<std::string> activeDays;
    for (const auto& s : g_sessions) activeDays.insert(dayKey(s.timestampEpoch));
    for (const auto& r : g_practiceLogs) activeDays.insert(dayKey(r.epoch));

    std::time_t nowTt = std::time(nullptr);
    std::tm base{};
#if defined(_WIN32)
    if (localtime_s(&base, &nowTt) != 0) return {};
#else
    if (localtime_r(&nowTt, &base) == nullptr) return {};
#endif
    base.tm_hour = 12; base.tm_min = 0; base.tm_sec = 0; base.tm_isdst = -1;

    std::vector<PracticeDay> days;
    days.reserve(50);
    for (int i = 49; i >= 0; --i) {
        std::tm d = base;
        d.tm_mday -= i;
        if (std::mktime(&d) == (std::time_t)-1) continue;
        char k[24];
        std::snprintf(k, sizeof(k), "%04d-%02d-%02d", d.tm_year + 1900, d.tm_mon + 1, d.tm_mday);
        days.push_back({d.tm_mday, d.tm_mon, d.tm_year + 1900, activeDays.count(k) > 0});
    }
    return days;
}

void setGlobalRetryHandler(RetryCallback fn) { g_retryCb = std::move(fn); }
void triggerRetry(const AttemptConfig& cfg) { if (g_retryCb) g_retryCb(cfg); }

std::vector<std::string> splitWordsUtf8(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    for (unsigned char c : text) {
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            if (!cur.empty()) { out.push_back(std::move(cur)); cur.clear(); }
        } else {
            cur.push_back((char)c);
        }
    }
    if (!cur.empty()) out.push_back(std::move(cur));
    return out;
}

std::string normalizeParagraphText(const std::string& in) {
    static const struct { const char* from; size_t len; const char* to; } map[] = {
        {"\xE2\x80\x9C", 3, "\""}, {"\xE2\x80\x9D", 3, "\""}, {"\xE2\x80\x98", 3, "'"}, {"\xE2\x80\x99", 3, "'"},
        {"\xE2\x80\x93", 3, "-"},  {"\xE2\x80\x94", 3, "-"},  {"\xE2\x80\xA6", 3, "..."}, {"\xC2\xA0", 2, " "}
    };
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0xC2) {
            out.push_back(in[i++]);
            continue;
        }
        bool replaced = false;
        for (const auto& m : map) {
            if (in.compare(i, m.len, m.from, m.len) == 0) {
                out += m.to;
                i += m.len;
                replaced = true;
                break;
            }
        }
        if (!replaced) out.push_back(in[i++]);
    }
    return out;
}

std::string formatTimeLabel(int seconds) {
    int s = std::max(0, seconds);
    char b[24];
    std::snprintf(b, sizeof(b), "%d:%02d", s / 60, s % 60);
    return b;
}

namespace {
std::string b64EncodeBytes(const uint8_t* data, size_t len) {
    static const char* kTbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t b0 = data[i];
        uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
        uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
        uint32_t tri = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(tri >> 18) & 0x3F]);
        out.push_back(kTbl[(tri >> 12) & 0x3F]);
        out.push_back((i + 1 < len) ? kTbl[(tri >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < len) ? kTbl[tri & 0x3F] : '=');
    }
    return out;
}

bool b64DecodeBytes(const std::string& in, std::vector<uint8_t>& out) {
    static int T[256];
    static bool init = false;
    if (!init) {
        for (int& x : T) x = -1;
        for (int i = 0; i < 64; ++i)
            T[(unsigned char)"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"[i]] = i;
        init = true;
    }
    out.clear();
    out.reserve((in.size() * 3) / 4);
    uint32_t val = 0; int bits = -8;
    for (unsigned char c : in) {
        if (c == '=') break;
        int d = T[c];
        if (d < 0) continue;
        val = (val << 6) | (uint32_t)d;
        bits += 6;
        if (bits >= 0) {
            out.push_back((uint8_t)((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return !out.empty();
}
}  // namespace

std::string serializeSessionResultBlob(const SessionResult& s) {
    BinOut bo;
    writeSession(bo, s);
    if (bo.buf.empty() || bo.buf.size() > (8u << 20)) return {};
    uint32_t rawLen = (uint32_t)bo.buf.size();
    uLongf compCap = compressBound(rawLen);
    std::vector<uint8_t> comp(8 + compCap);
    comp[0] = 'T'; comp[1] = 'M'; comp[2] = 'Z'; comp[3] = '1';
    std::memcpy(comp.data() + 4, &rawLen, sizeof(rawLen));
    if (compress2(comp.data() + 8, &compCap, bo.buf.data(), rawLen, Z_BEST_SPEED) != Z_OK) {
        return {};
    }
    return b64EncodeBytes(comp.data(), 8 + compCap);
}

bool deserializeSessionResultBlob(const std::string& blob, SessionResult& out) {
    if (blob.empty()) return false;
    std::vector<uint8_t> comp;
    if (!b64DecodeBytes(blob, comp) || comp.size() < 9) return false;
    if (comp[0] != 'T' || comp[1] != 'M' || comp[2] != 'Z' || comp[3] != '1') return false;
    uint32_t rawLen = 0;
    std::memcpy(&rawLen, comp.data() + 4, sizeof(rawLen));
    if (rawLen == 0 || rawLen > (8u << 20)) return false;
    std::vector<uint8_t> raw(rawLen);
    uLongf destLen = rawLen;
    if (uncompress(raw.data(), &destLen, comp.data() + 8, (uLong)(comp.size() - 8)) != Z_OK) return false;
    BinIn bi{raw.data(), (size_t)destLen, 0, true};
    SessionResult parsed;
    if (!readSession(bi, parsed)) return false;
    out = std::move(parsed);
    return true;
}

}  // namespace TypingBackend

namespace AppPrefs {
namespace {

State g_prefs;
bool g_prefsLoaded = false;
std::string g_lastSavedText;

const std::string& prefsDir() {
    static const std::string d = []() -> std::string {
        char* pref = SDL_GetPrefPath("TypingMaestro", "Prefs");
        if (!pref) return {};
        std::string res(pref);
        SDL_free(pref);
        return res;
    }();
    return d;
}

const std::string& prefsPath() {
    static const std::string p = prefsDir().empty() ? std::string() : (prefsDir() + "app_prefs.cfg");
    return p;
}

std::string escStr(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') {}
        else if (c == ',') out += "\\c";
        else out.push_back(c);
    }
    return out;
}

std::string unescStr(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char n = s[++i];
            if (n == 'n') out.push_back('\n');
            else if (n == 'c') out.push_back(',');
            else out.push_back(n);
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

bool parseBoolVal(const std::string& v, bool def) {
    if (v == "1" || v == "true") return true;
    if (v == "0" || v == "false") return false;
    return def;
}

int parseIntVal(const std::string& v, int lo, int hi, int def) {
    if (v.empty()) return def;
    char* end = nullptr;
    long val = std::strtol(v.c_str(), &end, 10);
    if (end == v.c_str() || *end != '\0') return def;
    return (int)std::clamp<long>(val, lo, hi);
}

float parseFloatVal(const std::string& v, float lo, float hi, float def) {
    if (v.empty()) return def;
    char* end = nullptr;
    float val = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || *end != '\0' || !std::isfinite(val)) return def;
    return std::clamp(val, lo, hi);
}

std::string normLang(const std::string& v, const std::string& def = "en") {
    if (v == "hi") return "hi";
    if (v == "en") return "en";
    return def;
}

void writeHostPrefs(std::ostringstream& os, const char* prefix, const OnlineHostPrefs& hp) {
    os << prefix << "saved=" << (hp.saved ? 1 : 0) << "\n"
       << prefix << "lang=" << normLang(hp.language) << "\n"
       << prefix << "dur=" << std::clamp(hp.durationMin, 1, 20) << "\n"
       << prefix << "bs=" << (hp.useBackspace ? 1 : 0) << "\n"
       << prefix << "hl_run=" << (hp.highlightRunning ? 1 : 0) << "\n"
       << prefix << "hl_wrong=" << (hp.highlightWrong ? 1 : 0) << "\n"
       << prefix << "col=" << (hp.colorCorrect ? 1 : 0) << "\n"
       << prefix << "qual=" << (hp.qualifyEnabled ? 1 : 0) << "\n"
       << prefix << "target_wpm=" << std::clamp(hp.targetWpm, 0, 200) << "\n"
       << prefix << "s2=" << (hp.secondSessionEnabled ? 1 : 0) << "\n"
       << prefix << "break_sec=" << std::clamp(hp.breakSec, 5, 600) << "\n"
       << prefix << "lang2=" << normLang(hp.language2) << "\n"
       << prefix << "dur2=" << std::clamp(hp.durationMin2, 1, 20) << "\n"
       << prefix << "bs2=" << (hp.useBackspace2 ? 1 : 0) << "\n"
       << prefix << "hl_run2=" << (hp.highlightRunning2 ? 1 : 0) << "\n"
       << prefix << "hl_wrong2=" << (hp.highlightWrong2 ? 1 : 0) << "\n"
       << prefix << "col2=" << (hp.colorCorrect2 ? 1 : 0) << "\n";
}

bool parseHostPrefKey(const std::string& k, const std::string& v, const char* prefix, OnlineHostPrefs& hp) {
    const size_t plen = std::strlen(prefix);
    if (k.compare(0, plen, prefix) != 0) return false;
    std::string sub = k.substr(plen);
    if (sub == "saved") hp.saved = parseBoolVal(v, hp.saved);
    else if (sub == "lang") hp.language = normLang(v, hp.language);
    else if (sub == "dur") hp.durationMin = parseIntVal(v, 1, 20, hp.durationMin);
    else if (sub == "bs") hp.useBackspace = parseBoolVal(v, hp.useBackspace);
    else if (sub == "hl_run") hp.highlightRunning = parseBoolVal(v, hp.highlightRunning);
    else if (sub == "hl_wrong") hp.highlightWrong = parseBoolVal(v, hp.highlightWrong);
    else if (sub == "col") hp.colorCorrect = parseBoolVal(v, hp.colorCorrect);
    else if (sub == "qual") hp.qualifyEnabled = parseBoolVal(v, hp.qualifyEnabled);
    else if (sub == "target_wpm") hp.targetWpm = parseIntVal(v, 0, 200, hp.targetWpm);
    else if (sub == "s2") hp.secondSessionEnabled = parseBoolVal(v, hp.secondSessionEnabled);
    else if (sub == "break_sec") hp.breakSec = parseIntVal(v, 5, 600, hp.breakSec);
    else if (sub == "lang2") hp.language2 = normLang(v, hp.language2);
    else if (sub == "dur2") hp.durationMin2 = parseIntVal(v, 1, 20, hp.durationMin2);
    else if (sub == "bs2") hp.useBackspace2 = parseBoolVal(v, hp.useBackspace2);
    else if (sub == "hl_run2") hp.highlightRunning2 = parseBoolVal(v, hp.highlightRunning2);
    else if (sub == "hl_wrong2") hp.highlightWrong2 = parseBoolVal(v, hp.highlightWrong2);
    else if (sub == "col2") hp.colorCorrect2 = parseBoolVal(v, hp.colorCorrect2);
    return true;
}

std::string serializeState(const State& s) {
    std::ostringstream os;
    os << "version=1\n"
       << "home_lang=" << std::clamp(s.homeLang, 0, 1) << "\n"
       << "home_range=" << std::clamp(s.homeRange, 0, 2) << "\n"
       << "sprint_lang=" << std::clamp(s.sprintLang, 0, 1) << "\n"
       << "sprint_min=" << std::clamp(s.sprintMinutes, 1, 15) << "\n"
       << "tt_lang=" << normLang(s.ttLanguage) << "\n"
       << "tt_diff=" << (s.ttDifficulty == "advanced" ? "advanced" : "standard") << "\n"
       << "tt_dur=" << std::clamp(s.ttDuration, 1, 180) << "\n"
       << "tt_bs=" << (s.ttUseBackspace ? 1 : 0) << "\n"
       << "tt_hl_run=" << (s.ttHighlightRunning ? 1 : 0) << "\n"
       << "tt_hl_wrong=" << (s.ttHighlightWrong ? 1 : 0) << "\n"
       << "tt_col=" << (s.ttColorWords ? 1 : 0) << "\n"
       << "tt_mode=" << (s.ttTestMode == "raw" ? "raw" : "custom") << "\n"
       << "exam_saved=" << (s.examSaved ? 1 : 0) << "\n"
       << "exam_name=" << escStr(s.examName) << "\n"
       << "exam_sub=" << escStr(s.subExamName) << "\n"
       << "exam_idx=" << std::max(0, s.examIdx) << "\n"
       << "exam_sub_idx=" << std::max(0, s.subIdx) << "\n"
       << "exam_lang=" << normLang(s.examLanguage) << "\n"
       << "exam_diff=" << (s.examDifficulty == "ar" ? "ar" : (s.examDifficulty == "standard" ? "standard" : "advanced")) << "\n"
       << "exam_dur=" << std::clamp(s.examDuration, 1, 180) << "\n"
       << "exam_bs=" << (s.examUseBackspace ? 1 : 0) << "\n"
       << "exam_hl_run=" << (s.examHighlightRunning ? 1 : 0) << "\n"
       << "exam_hl_wrong=" << (s.examHighlightWrong ? 1 : 0) << "\n"
       << "exam_col=" << (s.examColorHighlight ? 1 : 0) << "\n"
       << "exam_cat=" << std::max(0, s.examCategory) << "\n"
       << "exam_exp=" << (s.examSettingsExpanded ? 1 : 0) << "\n"
       << "cc_nb=" << (s.ccNotebookTab ? 1 : 0) << "\n"
       << "cc_lang=" << normLang(s.ccLanguage) << "\n"
       << "cc_dur=" << std::clamp(s.ccDuration, 1, 180) << "\n"
       << "cc_bs=" << (s.ccUseBackspace ? 1 : 0) << "\n"
       << "cc_hl_run=" << (s.ccHighlightRunning ? 1 : 0) << "\n"
       << "cc_hl_wrong=" << (s.ccHighlightWrong ? 1 : 0) << "\n"
       << "cc_col=" << (s.ccColorHighlight ? 1 : 0) << "\n"
       << "cc_nb_lang=" << normLang(s.ccNbLanguage) << "\n"
       << "cc_nb_dur=" << std::clamp(s.ccNbDuration, 0, 180) << "\n"
       << "cc_nb_tgt_on=" << (s.ccNbTargetOn ? 1 : 0) << "\n"
       << "cc_nb_tgt_words=" << (s.ccNbTargetWords ? 1 : 0) << "\n"
       << "cc_nb_tgt_val=" << escStr(s.ccNbTargetStr) << "\n"
       << "cc_nb_bs=" << (s.ccNbBackspace ? 1 : 0) << "\n"
       << "cc_nb_hl=" << (s.ccNbHighlight ? 1 : 0) << "\n"
       << "eng_raw_fs=" << std::clamp(s.ttsRawFontSize, 18, 34) << "\n"
       << "eng_custom_fs=" << std::clamp(s.ttsCustomFontSize, 16, 40) << "\n"
       << "eng_exam_dp=" << std::clamp(s.examFontDp, 12.0f, 72.0f) << "\n"
       << "eng_exam_snd=" << (s.examSoundOn ? 1 : 0) << "\n"
       << "eng_exam_auto=" << (s.examAutoScroll ? 1 : 0) << "\n"
       << "eng_exam_focus=" << (s.examFocus ? 1 : 0) << "\n"
       << "eng_nb_fs=" << std::clamp(s.notebookFontSize, 14, 48) << "\n"
       << "learn_word=" << (s.learnWordMode ? 1 : 0) << "\n"
       << "learn_hi=" << (s.learnHindi ? 1 : 0) << "\n"
       << "learn_ch=" << std::max(0, s.learnChapter) << "\n"
       << "learn_guide=" << (s.learnFingerGuide ? 1 : 0) << "\n"
       << "learn_sets_saved=" << (s.learnWordSetsSaved ? 1 : 0) << "\n"
       << "learn_sets=";
    for (size_t i = 0; i < s.learnCheckedSets.size(); ++i) {
        if (i > 0) os << ',';
        os << escStr(s.learnCheckedSets[i]);
    }
    os << "\n";
    writeHostPrefs(os, "ol_room_", s.onlineRoom);
    writeHostPrefs(os, "ol_live_", s.onlineLive);
    return os.str();
}

void writePrefsAtomic(const std::string& content) {
    const std::string& p = prefsPath();
    if (p.empty() || content == g_lastSavedText) return;
    std::string tmp = p + ".tmp";
    if (!SDL_SaveFile(tmp.c_str(), content.data(), content.size())) return;
    if (std::rename(tmp.c_str(), p.c_str()) != 0) {
        std::remove(tmp.c_str());
        return;
    }
    g_lastSavedText = content;
}

}  // namespace

void load() {
    if (g_prefsLoaded) return;
    g_prefsLoaded = true;
    g_prefs = State{};
    const std::string& p = prefsPath();
    if (p.empty()) return;
    size_t sz = 0;
    void* raw = SDL_LoadFile(p.c_str(), &sz);
    if (!raw) return;
    std::string txt(static_cast<const char*>(raw), sz);
    SDL_free(raw);
    g_lastSavedText = txt;

    std::istringstream iss(txt);
    std::string line;
    while (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        if (k == "home_lang") g_prefs.homeLang = parseIntVal(v, 0, 1, g_prefs.homeLang);
        else if (k == "home_range") g_prefs.homeRange = parseIntVal(v, 0, 2, g_prefs.homeRange);
        else if (k == "sprint_lang") g_prefs.sprintLang = parseIntVal(v, 0, 1, g_prefs.sprintLang);
        else if (k == "sprint_min") g_prefs.sprintMinutes = parseIntVal(v, 1, 15, g_prefs.sprintMinutes);
        else if (k == "tt_lang") g_prefs.ttLanguage = normLang(v, g_prefs.ttLanguage);
        else if (k == "tt_diff") g_prefs.ttDifficulty = (v == "advanced" ? "advanced" : "standard");
        else if (k == "tt_dur") g_prefs.ttDuration = parseIntVal(v, 1, 180, g_prefs.ttDuration);
        else if (k == "tt_bs") g_prefs.ttUseBackspace = parseBoolVal(v, g_prefs.ttUseBackspace);
        else if (k == "tt_hl_run") g_prefs.ttHighlightRunning = parseBoolVal(v, g_prefs.ttHighlightRunning);
        else if (k == "tt_hl_wrong") g_prefs.ttHighlightWrong = parseBoolVal(v, g_prefs.ttHighlightWrong);
        else if (k == "tt_col") g_prefs.ttColorWords = parseBoolVal(v, g_prefs.ttColorWords);
        else if (k == "tt_mode") g_prefs.ttTestMode = (v == "raw" ? "raw" : "custom");
        else if (k == "exam_saved") g_prefs.examSaved = parseBoolVal(v, g_prefs.examSaved);
        else if (k == "exam_name") g_prefs.examName = unescStr(v);
        else if (k == "exam_sub") g_prefs.subExamName = unescStr(v);
        else if (k == "exam_idx") g_prefs.examIdx = parseIntVal(v, 0, 500, g_prefs.examIdx);
        else if (k == "exam_sub_idx") g_prefs.subIdx = parseIntVal(v, 0, 500, g_prefs.subIdx);
        else if (k == "exam_lang") g_prefs.examLanguage = normLang(v, g_prefs.examLanguage);
        else if (k == "exam_diff") {
            if (v == "ar") g_prefs.examDifficulty = "ar";
            else if (v == "standard") g_prefs.examDifficulty = "standard";
            else g_prefs.examDifficulty = "advanced";
        }
        else if (k == "exam_dur") g_prefs.examDuration = parseIntVal(v, 1, 180, g_prefs.examDuration);
        else if (k == "exam_bs") g_prefs.examUseBackspace = parseBoolVal(v, g_prefs.examUseBackspace);
        else if (k == "exam_hl_run") g_prefs.examHighlightRunning = parseBoolVal(v, g_prefs.examHighlightRunning);
        else if (k == "exam_hl_wrong") g_prefs.examHighlightWrong = parseBoolVal(v, g_prefs.examHighlightWrong);
        else if (k == "exam_col") g_prefs.examColorHighlight = parseBoolVal(v, g_prefs.examColorHighlight);
        else if (k == "exam_cat") g_prefs.examCategory = parseIntVal(v, 0, 50, g_prefs.examCategory);
        else if (k == "exam_exp") g_prefs.examSettingsExpanded = parseBoolVal(v, g_prefs.examSettingsExpanded);
        else if (k == "cc_nb") g_prefs.ccNotebookTab = parseBoolVal(v, g_prefs.ccNotebookTab);
        else if (k == "cc_lang") g_prefs.ccLanguage = normLang(v, g_prefs.ccLanguage);
        else if (k == "cc_dur") g_prefs.ccDuration = parseIntVal(v, 1, 180, g_prefs.ccDuration);
        else if (k == "cc_bs") g_prefs.ccUseBackspace = parseBoolVal(v, g_prefs.ccUseBackspace);
        else if (k == "cc_hl_run") g_prefs.ccHighlightRunning = parseBoolVal(v, g_prefs.ccHighlightRunning);
        else if (k == "cc_hl_wrong") g_prefs.ccHighlightWrong = parseBoolVal(v, g_prefs.ccHighlightWrong);
        else if (k == "cc_col") g_prefs.ccColorHighlight = parseBoolVal(v, g_prefs.ccColorHighlight);
        else if (k == "cc_nb_lang") g_prefs.ccNbLanguage = normLang(v, g_prefs.ccNbLanguage);
        else if (k == "cc_nb_dur") g_prefs.ccNbDuration = parseIntVal(v, 0, 180, g_prefs.ccNbDuration);
        else if (k == "cc_nb_tgt_on") g_prefs.ccNbTargetOn = parseBoolVal(v, g_prefs.ccNbTargetOn);
        else if (k == "cc_nb_tgt_words") g_prefs.ccNbTargetWords = parseBoolVal(v, g_prefs.ccNbTargetWords);
        else if (k == "cc_nb_tgt_val") {
            std::string digits;
            for (char ch : unescStr(v)) if (std::isdigit((unsigned char)ch) && digits.size() < 6) digits.push_back(ch);
            if (!digits.empty()) g_prefs.ccNbTargetStr = digits;
        }
        else if (k == "cc_nb_bs") g_prefs.ccNbBackspace = parseBoolVal(v, g_prefs.ccNbBackspace);
        else if (k == "cc_nb_hl") g_prefs.ccNbHighlight = parseBoolVal(v, g_prefs.ccNbHighlight);
        else if (k == "eng_raw_fs") g_prefs.ttsRawFontSize = parseIntVal(v, 18, 34, g_prefs.ttsRawFontSize);
        else if (k == "eng_custom_fs") g_prefs.ttsCustomFontSize = parseIntVal(v, 16, 40, g_prefs.ttsCustomFontSize);
        else if (k == "eng_exam_dp") g_prefs.examFontDp = parseFloatVal(v, 12.0f, 72.0f, g_prefs.examFontDp);
        else if (k == "eng_exam_snd") g_prefs.examSoundOn = parseBoolVal(v, g_prefs.examSoundOn);
        else if (k == "eng_exam_auto") g_prefs.examAutoScroll = parseBoolVal(v, g_prefs.examAutoScroll);
        else if (k == "eng_exam_focus") g_prefs.examFocus = parseBoolVal(v, g_prefs.examFocus);
        else if (k == "eng_nb_fs") g_prefs.notebookFontSize = parseIntVal(v, 14, 48, g_prefs.notebookFontSize);
        else if (k == "learn_word") g_prefs.learnWordMode = parseBoolVal(v, g_prefs.learnWordMode);
        else if (k == "learn_hi") g_prefs.learnHindi = parseBoolVal(v, g_prefs.learnHindi);
        else if (k == "learn_ch") g_prefs.learnChapter = parseIntVal(v, 0, 200, g_prefs.learnChapter);
        else if (k == "learn_guide") g_prefs.learnFingerGuide = parseBoolVal(v, g_prefs.learnFingerGuide);
        else if (k == "learn_sets_saved") g_prefs.learnWordSetsSaved = parseBoolVal(v, g_prefs.learnWordSetsSaved);
        else if (k == "learn_sets") {
            g_prefs.learnCheckedSets.clear();
            std::string cur;
            for (size_t i = 0; i < v.size(); ++i) {
                if (v[i] == ',') {
                    std::string item = unescStr(cur);
                    if (!item.empty()) g_prefs.learnCheckedSets.push_back(std::move(item));
                    cur.clear();
                } else {
                    cur.push_back(v[i]);
                }
            }
            if (!cur.empty()) {
                std::string item = unescStr(cur);
                if (!item.empty()) g_prefs.learnCheckedSets.push_back(std::move(item));
            }
        }
        else if (parseHostPrefKey(k, v, "ol_room_", g_prefs.onlineRoom)) {}
        else if (parseHostPrefKey(k, v, "ol_live_", g_prefs.onlineLive)) {}
    }
}

const State& get() {
    if (!g_prefsLoaded) load();
    return g_prefs;
}

void save() {
    if (!g_prefsLoaded) load();
    writePrefsAtomic(serializeState(g_prefs));
}

void update(const std::function<void(State&)>& fn) {
    if (!g_prefsLoaded) load();
    if (fn) fn(g_prefs);
    writePrefsAtomic(serializeState(g_prefs));
}

}  // namespace AppPrefs
