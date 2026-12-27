#pragma once

#include "keymap_heatmap.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace TypingBackend {

enum class EngineKind { Raw = 0, Custom = 1, Exam = 2, InstantSprint = 3 };
enum class TimeRange  { D7 = 0, D30 = 1, ALL = 2 };

using WordPair = std::pair<std::string, std::string>;

struct WordRec {
    std::string typed;
    std::string expected;
    uint8_t state = 0; // 0 = pending/unattempted, 1 = correct, 2 = wrong
};

struct HandStat {
    int   load = 50;   // % share of hand keystrokes
    float wpm  = 0.f;
    float acc  = 100.f;
};

struct AttemptConfig {
    EngineKind  kind = EngineKind::Raw;
    std::string language = "en";         // "en" | "hi"
    std::string difficulty = "standard"; // "standard" | "advanced"
    std::string topic;
    std::string paragraphText;
    std::string examName;
    std::string subExamName;
    int         keystrokeTarget = 0;
    int         durationMin = 2;
    bool        useBackspace = true;
    bool        backspaceWordLock = false;
    bool        loopWords = false;
    bool        charStreamSkipMode = false;     // true for InstantSprint (Space skips remainder of word)
    bool        finishOnExactLastWord = false;  // true for all finite test engines (Custom/Exam/Sprint); Raw loops instead
    bool        highlightRunning = true;
    bool        highlightWrong = true;
    bool        colorCorrect = true;
    bool        colorWrong = true;
};

struct KeyEventRec {
    double      tSec      = 0.0;
    bool        ok        = true;
    bool        spaceKey  = false;
    size_t      wordIdx   = 0;
    int         cumTyped  = 0;
    int         cumOk     = 0;
    int         cumErr    = 0;
};

struct SessionResult {
    uint64_t    id = 0;
    EngineKind  kind = EngineKind::Raw;
    int64_t     timestampEpoch = 0;

    std::string modeTitle;    // e.g. "Custom Typing Test", "SSC - CGL", "Instant Sprint"
    std::string tag;          // "Raw", "Custom", "Exam", "Sprint"
    std::string rank = "B";
    std::string badgeText;    // e.g. "Personal Best!", "Target Met"
    bool        badgePositive = false;
    std::string timeLabel;    // e.g. "2:00" or "45s"
    std::string durShort;     // e.g. "02:00"
    std::string dateLabel;    // e.g. "15/12  20:45"
    std::string language = "English";
    std::string langCode = "EN";
    std::string wpmDelta = "First Run";
    float       deltaVal = 0.0f;

    float       netWpm = 0.f;
    float       rawWpm = 0.f;
    float       peakWpm = 0.f;
    float       accuracy = 100.f;
    float       consistency = 100.f;
    int         elapsedSec = 0;

    int         wordsTotal = 0;
    int         wordsCorrect = 0;
    int         wordsWrong = 0;
    int         keysTotal = 0;
    int         keysCorrect = 0;
    int         keysError = 0;
    int         backspaces = 0;
    int         extra = 0;
    int         missed = 0;

    bool        isExam = false;
    int         examTargetKeystrokes = 0;
    bool        examTargetMet = false;

    std::vector<std::string> bsDetails;
    std::vector<std::string> extraDetails;
    std::vector<std::string> missedDetails;

    KeymapHeatmap::KeyGrid keyGrid[2]; // [0] Normal, [1] Shifted
    std::vector<WordPair>  keyWrongWords[2][KeymapHeatmap::NUM_ROWS][20];
    HandStat               left;
    HandStat               right;

    std::vector<std::string>           tlLabels;
    std::vector<float>                 tlNet;
    std::vector<float>                 tlRaw;
    std::vector<int>                   tlErr;
    std::vector<std::vector<WordPair>> tlWords;
    std::vector<WordRec>               paragraph;

    AttemptConfig replayConfig;
};

// Unified typing attempt engine shared by Raw, Custom, Exam, and Instant Sprint.
class Attempt {
public:
    void init(const AttemptConfig& cfg, const std::vector<std::string>& initialWords);
    void reset();

    bool typeToken(const std::string& utf8Tok, double now);
    bool spaceSkipWord(double now);       // InstantSprint: Space commits/skips remainder of current word
    bool backspace(double now);
    bool eraseWord(double now);
    void finish(double now, bool timedOut);

    bool   started() const { return started_; }
    bool   finished() const { return finished_; }
    double elapsedSec(double now) const;
    int    remainingSec(double now) const;
    float  progressFrac() const;

    size_t curWord() const { return cur_; }
    size_t wordCount() const { return words_.size(); }
    const std::string& targetWord(size_t i) const;
    const std::string& enteredWord(size_t i) const;
    uint8_t wordState(size_t i) const;
    bool liveError() const { return liveError_; }
    unsigned version() const { return version_; }

    // Standardized WPM & Telemetry metrics
    int netWpm(double now) const;
    int rawWpm(double now) const;
    int peakWpm(double now) const;
    int accuracyPct() const;
    float accuracyExact() const;

    int keystrokes() const { return keysTotal_; }
    int keysCorrect() const { return keysCorrect_; }
    int keysError() const { return keysError_; }
    int backspaces() const { return backspaces_; }
    int correctChars() const { return correctChars_; }
    int wrongChars() const { return wrongChars_; }
    int extraChars() const { return extraChars_; }
    int missedChars() const { return missedChars_; }
    int correctWords() const { return correctWords_; }
    int wrongWords() const { return wrongWords_; }
    int maxSeconds() const { return maxSeconds_; }

    SessionResult buildResult(double now, bool timedOut) const;

private:
    AttemptConfig cfg_;
    std::vector<std::string> origWords_;
    std::vector<std::string> words_;
    std::vector<std::string> entered_;
    std::vector<uint8_t>     wordState_;
    std::vector<int>         skippedCpPerWord_;   // used by Sprint skip-word-on-Space
    std::vector<std::string> preSkipEntered_;     // restored if user backspaces across Space in Sprint

    size_t  cur_ = 0;
    unsigned version_ = 1;
    bool    started_ = false;
    bool    finished_ = false;
    bool    endedBySpace_ = false;
    bool    liveError_ = false;
    int     maxSeconds_ = 120;
    double  startT_ = 0.0;
    double  endElapsed_ = 0.0;
    double  prevKeyT_ = 0.0;
    bool    hasPrevKey_ = false;

    int keysTotal_ = 0;
    int keysCorrect_ = 0;
    int keysError_ = 0;
    int backspaces_ = 0;
    int bsMistake_ = 0;
    int bsWordsCleared_ = 0;

    int correctChars_ = 0;
    int wrongChars_ = 0;
    int extraChars_ = 0;
    int missedChars_ = 0;
    int correctWords_ = 0;
    int wrongWords_ = 0;

    KeymapHeatmap::KeyGrid keyGrid_[2];
    std::vector<WordPair>  keyWrongWords_[2][KeymapHeatmap::NUM_ROWS][20];
    std::vector<std::string> extraDetails_;
    std::vector<std::string> missedDetails_;
    std::vector<KeyEventRec> events_;

    uint64_t leftHits_ = 0, leftErr_ = 0;
    double   leftTime_ = 0.0;
    uint64_t rightHits_ = 0, rightErr_ = 0;
    double   rightTime_ = 0.0;

    struct WordContrib {
        int okWithSpace = 0;
        int bad = 0;
        int extra = 0;
        int missed = 0;
        bool correctWord = false;
    };
    struct PrefixCache {
        size_t wordsSize = 0;
        size_t prefixEnd = 0;
        std::string firstWord, firstEntered;
        std::string lastWord, lastEntered;
        int ok = 0, bad = 0, extra = 0, missed = 0, correctWords = 0, wrongWords = 0;
        std::vector<WordContrib> hist;
        void clear() {
            wordsSize = 0;
            prefixEnd = 0;
            firstWord.clear(); firstEntered.clear();
            lastWord.clear(); lastEntered.clear();
            ok = bad = extra = missed = correctWords = wrongWords = 0;
            hist.clear();
        }
    };
    PrefixCache prefixCache_;

    void beginIfNeeded(double now);
    void appendLoopPassIfNeeded();
    void recompute();
    void recordCharKey(const std::string& expTok, const std::string& typedTok,
                       const std::string& wrongWordTyped, const std::string& wrongWordExp,
                       bool ok, double now);
};

// Telemetry & History Persistence
struct HomeStats {
    float avgWpm      = 0.f;
    float peakWpm     = 0.f;
    int   totalKeys   = 0;
    int   kpm         = 0;
    int   cleanPct    = 0;
    float avgAcc      = 0.f;
    float grossWpm    = 0.f;
    int   consistency = 0;
    float errorRate   = 0.f;
    int   testCount   = 0;

    int   todayMin    = 0;
    int   goalMin     = 30;
    float totalHours  = 0.f;
    int   streakDays  = 0;

    std::vector<float> curveWpm8;   // 8 normalized points (WPM 0..maxScale or raw values)
    std::vector<float> curveAcc8;   // 8 accuracy % points
    std::vector<int>   last20Wpm;   // up to 20 recent session WPM bars (0 = none)
    std::vector<std::string> last20Labels;
};

struct PracticeDay {
    int  day = 1;
    int  month = 0;
    int  year = 2026;
    bool done = false;
};

void loadAllPersistent();
void resetAllPersistent(); // clears telemetry & history cleanly back to 0

// Record a finished typing test session (saves snapshot, updates KeymapHeatmap, TestHistoryPage, HomeStats, Profile).
SessionResult commitSessionResult(const Attempt& att, double now, bool timedOut);

// Record a finished Learn Typing drill (updates KeymapHeatmap, daily goal/hours/streak, Profile).
void recordLearnPractice(bool hindi,
                         double elapsedSec,
                         int correctCount,
                         int wrongCount,
                         const KeymapHeatmap::KeyGrid grids[2]);

// Lookup archived session by ID (for History / Recent Tests "Review >").
const SessionResult* findSessionById(uint64_t id);
const std::vector<SessionResult>& allSavedSessions();

// Dynamic telemetry aggregated cleanly from real user sessions (0 when fresh).
HomeStats computeHomeStats(int lang /*0=EN, 1=HI*/, TimeRange range);
std::vector<PracticeDay> buildCalendar50();

// Global retry dispatcher registered by HUD / launcher so "Retry" on ReviewPage relaunches any mode.
using RetryCallback = std::function<void(const AttemptConfig&)>;
void setGlobalRetryHandler(RetryCallback fn);
void triggerRetry(const AttemptConfig& cfg);

// Helpers
std::vector<std::string> splitWordsUtf8(const std::string& text);
std::string normalizeParagraphText(const std::string& in);
std::string formatTimeLabel(int seconds);
std::string serializeSessionResultBlob(const SessionResult& s);
bool        deserializeSessionResultBlob(const std::string& blob, SessionResult& out);

}  // namespace TypingBackend
