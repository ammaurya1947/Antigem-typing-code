#pragma once

#include "typing_backend.hpp"
#include <SDL3/SDL.h>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace OnlineTest {

enum class RoomStatus { Waiting = 0, Running = 1, Completed = 2, Cancelled = 3, Expired = 4 };
enum class CandidateStatus { Waiting = 0, Ready = 1, Typing = 2, Completed = 3, Disconnected = 4, Break = 5 };

struct TestSettings {
    std::string language = "en";         // "en" | "hi"
    std::string difficulty = "standard"; // "standard" | "advanced"
    int durationMin = 2;                 // 1..20 minutes (slider)
    int targetWpm = 30;                  // qualification: minimum net WPM (0 = no target)
    int targetAccuracy = 85;             // qualification: minimum accuracy % (0 = no target)
    bool useBackspace = true;
    bool backspaceWordLock = false;
    bool highlightRunning = true;        // Highlight current word
    bool highlightWrong = true;          // Highlight wrong word (while typing)
    bool colorCorrect = true;            // Highlight correct/wrong word (typed)
    bool colorWrong = true;
    int maxParticipants = 200;           // Internal cap (not shown in config UI)
    int errorLimit = 0;                  // 0 = unlimited (removed from config UI)
    std::string roomMode = "room";       // "live" = broadcast test (creator does not join) | "room" = host + invite
    bool passageIsCustom = true;
    std::string passageTopic = "Custom Text";
    std::string passageText;

    // ---- Test identity + optional back-to-back second session (Live Test) ----
    std::string testName;                // shown to candidates; empty => host name
    bool secondSessionEnabled = false;   // Session 2 runs right after Session 1 (+ breakSec)
    int breakSec = 30;                   // pause between Session 1 and Session 2
    int durationMin2 = 2;                // Session 2 duration (1..20 minutes)
    bool passageIsCustom2 = true;
    std::string passageTopic2 = "Custom Text";
    std::string passageText2;

    // Session 2 has its own language + typing rules (Session 1 uses the classic fields above)
    std::string language2 = "en";
    bool useBackspace2 = true;
    bool backspaceWordLock2 = false;
    bool highlightRunning2 = true;
    bool highlightWrong2 = true;
    bool colorCorrect2 = true;
    bool colorWrong2 = true;
};

struct SessionRules {
    bool useBackspace = true, backspaceWordLock = false;
    bool highlightRunning = true, highlightWrong = true, colorCorrect = true, colorWrong = true;
};
SessionRules sessionRules(const TestSettings& ts, int idx);
const std::string& sessionLanguage(const TestSettings& ts, int idx);

// Session helpers (idx is 0-based). Session 1 uses the classic fields, Session 2 the "*2" fields.
int sessionCount(const TestSettings& ts);                       // 1 or 2
int sessionDurationMin(const TestSettings& ts, int idx);
const std::string& sessionPassageText(const TestSettings& ts, int idx);
const std::string& sessionPassageTopic(const TestSettings& ts, int idx);
int totalTestSeconds(const TestSettings& ts);                   // all sessions + breaks
std::string displayTestName(const TestSettings& ts, const std::string& hostName);

struct RoomInfo {
    std::string roomId;
    std::string ownerId;
    std::string hostName;
    RoomStatus status = RoomStatus::Waiting;
    bool hostConnected = true;
    int64_t hostLastSeenMs = 0;
    int64_t hostOfflineSinceMs = 0;
    int64_t startedAtMs = 0;
    int64_t createdAtMs = 0;
    TestSettings settings;
    int joinedCount = 0;

    // Client-derived lobby/session metadata (not persisted to RTDB)
    bool isCreator = false;
    bool iJoined = false;
    bool iCompleted = false;
    bool effectiveCompleted = false;
    std::string myParticipantId;
};

struct SessionScore {
    bool done = false;
    float netWpm = 0.f, rawWpm = 0.f, accuracy = 100.f;
    int keysTotal = 0, keysCorrect = 0, keysError = 0;
    int wordsCorrect = 0, wordsWrong = 0, elapsedSec = 0;
    std::string finishReason;
    std::string reviewBlob;
};

struct CandidateEntry {
    std::string participantId;
    std::string attemptId;
    std::string authUid;
    std::string name;
    CandidateStatus status = CandidateStatus::Waiting;
    bool ready = false;
    bool connected = true;
    int64_t lastSeenMs = 0;
    int64_t joinedAtMs = 0;

    float liveWpm = 0.f;
    float liveAcc = 100.f;
    float liveProgressPct = 0.f;
    int liveErrors = 0;
    std::string liveTyped;             // live typed text (completed words + current partial word)

    float netWpm = 0.f;
    float rawWpm = 0.f;
    float accuracy = 100.f;
    float score = 0.f;
    int keysTotal = 0;
    int keysCorrect = 0;
    int keysError = 0;
    int wordsCorrect = 0;
    int wordsWrong = 0;
    int elapsedSec = 0;
    std::string finishReason;
    std::string reviewBlob;               // review blob of the first finished session
    bool hasReview = false;

    // Multi-session support (netWpm/accuracy/... above are averages / sums over finished sessions)
    SessionScore sess[2];
    int sessionTotal = 1;                 // sessions in this test
    int liveSession = 1;                  // 1-based session the candidate is currently on
};

struct HostCreateDraft {
    TestSettings settings;
};

// ---------------------------------------------------------------------------
// Gfx: shared crisp rendering helpers (anti-aliased vector icons + gradients)
// ---------------------------------------------------------------------------
namespace Gfx {
enum Icon {
    IC_GRID = 0, IC_RADIO, IC_USERS, IC_USER, IC_POWER, IC_PLUS, IC_ARROW_RIGHT, IC_REFRESH,
    IC_LOCK, IC_KEYBOARD, IC_CLIPBOARD, IC_X, IC_CHECK, IC_GLOBE, IC_TIMER, IC_CLOCK,
    IC_DELETE, IC_TYPE, IC_TARGET, IC_GAUGE, IC_PENCIL, IC_TEXT, IC_KEY, IC_CHEVRON_RIGHT,
    IC_COUNT
};
// Draws icon centred at (cxPx, cyPx) in renderer pixels, sizePx square, tinted. angleDeg rotates.
void drawIcon(SDL_Renderer* ren, int icon, float cxPx, float cyPx, float sizePx,
              Uint8 r, Uint8 g, Uint8 b, Uint8 a = 255, float strokeUnits = 2.f, float angleDeg = 0.f);
// One UI scale for every screen: follows the display density, not the window size.
// minW/minH = smallest logical canvas the calling layout needs; scale shrinks only to fit that.
float uiScale(SDL_Window* win, int areaPxW, int areaPxH, float minW, float minH);
void releaseIcons();   // call when the renderer is reset / destroyed
// Vertical-gradient rounded rectangle (pixel coordinates).
void gradRoundedPx(SDL_Renderer* ren, float x, float y, float w, float h, float radius,
                   Uint8 r0, Uint8 g0, Uint8 b0, Uint8 a0,
                   Uint8 r1, Uint8 g1, Uint8 b1, Uint8 a1);
}  // namespace Gfx

// Utilities & Codecs
const char* roomStatusLabel(RoomStatus s);
RoomStatus parseRoomStatus(const std::string& s);
const char* candidateStatusLabel(CandidateStatus s);
CandidateStatus parseCandidateStatus(const std::string& s);

float computeCompositeScore(float netWpm, float acc);
bool hasQualifyTargets(const TestSettings& ts);
bool qualifiesTest(const TestSettings& ts, float netWpm, float acc);
void sortLeaderboard(std::vector<CandidateEntry>& list);

std::string settingsToJson(const TestSettings& ts);
TestSettings parseSettingsJson(const std::string& raw);
std::string roomToJson(const RoomInfo& r);
RoomInfo parseRoomJson(const std::string& roomId, const std::string& raw);
void analyzeRoomMembership(const std::string& rawRoomJson, const std::string& myUid, int64_t nowMs, RoomInfo& rm);
std::string candidateToJson(const CandidateEntry& c);
CandidateEntry parseCandidateJson(const std::string& pid, const std::string& raw);
std::string resultRecordToJson(const CandidateEntry& c, const TypingBackend::SessionResult& sr, int sessionIdx = 0);
void mergeResultRecordIntoCandidate(const std::string& attemptId, const std::string& raw, CandidateEntry& c);
int sessionsFinished(const CandidateEntry& c);

// Host Custom Config Panel (Fullscreen Create Room config Matching Custom Typing Test Own Text + Existing Passage)
namespace HostConfigUI {
void open(SDL_Window* win, SDL_Renderer* ren, const std::string& hostName, int areaW, int areaH);
void close();
void setCreateMode(const std::string& mode);   // "live" | "room"
std::string createMode();
void setPhoneMode(bool isPhone);
bool isOpen();
void resetAssets();
bool wantsRightParagraphPanel();   // legacy: always false (passage picker is now an in-page popup)
void setSelectedLibraryPassage(const std::string& lang, const std::string& diff,
                               const std::string& topic, const std::string& text);
int currentSession();                 // session tab being edited (0 / 1)
std::string currentPassageTopic();    // topic of the passage picked for that session
std::string currentLanguage();
std::string currentDifficulty();
bool isArMode();
void setArMode(bool ar);

void setBackHandler(std::function<void()> fn);
void setPublishHandler(std::function<void(const HostCreateDraft&)> fn);
void showExternalError(const std::string& msg);
void setPublishedBusy(bool busy);
bool escapePressed();                           // closes popup first; returns true when it consumed ESC
bool isParaPopupFullscreen(int fw, int fh);     // phone passage popup covers the full window

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int areaW, int areaH);
void onEventFullscreenPopup(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* ren, float dt, int areaW, int areaH, bool embeddedInHub = true);
void stepAndDrawParaPopupFullscreen(SDL_Renderer* ren, float dt, int fw, int fh);
}  // namespace HostConfigUI

// Exam-style pre-test screen (instructions + full test details + "I'm ready" checkbox).
// Used when someone enrols in a published Live Test (no waiting room).
namespace ExamIntro {
struct Ops {
    std::function<void(const std::string& candidateName)> onStart;
    std::function<void()> onBack;
};
void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const RoomInfo& room,
          const std::string& defaultName, const Ops& ops);
void close();
bool isOpen();
void resetAssets();
void setBusy(bool busy);
void showError(const std::string& msg);
void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh);
}  // namespace ExamIntro

// Break screen shown between Session 1 and Session 2.
namespace BreakScreen {
struct Info {
    std::string testName;
    int finishedSession = 1;            // 1-based
    int totalSessions = 2;
    float netWpm = 0.f, rawWpm = 0.f, accuracy = 0.f;
    int errors = 0;
    int nextDurationMin = 2;
    int nextWords = 0;
    std::string nextTopic;
    int64_t nextStartEpochMs = 0;       // server time when the next session begins
    bool canSkip = false;               // live tests: candidate may start early
    int targetWpm = 0, targetAccuracy = 0;
};
void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const Info& info,
          std::function<int64_t()> serverNowFn,
          std::function<void(bool skipped)> onGo,
          std::function<void()> onLeave);
void close();
bool isOpen();
void resetAssets();
void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh);
}  // namespace BreakScreen

// Unified Room Ops Bridge
struct RoomBackendOps {
    std::function<void()> onLeaveOrExit;
    std::function<void()> onToggleReady;
    std::function<void()> onStartExam;
    std::function<void(const std::string& pid)> onRemoveCandidate;
    std::function<void()> onCancelRoom;
    std::function<void(const TestSettings&)> onUpdatePreTestSettings;
    std::function<void(const CandidateEntry&)> onOpenCandidateReview;
};

// Fullscreen Room Console (Merged Live Monitor + Ranked Leaderboard; zero PINs / IDs)
namespace RoomScreen {
void open(SDL_Window* win, SDL_Renderer* ren, int fw, int fh, const RoomBackendOps& ops);
void close();
bool isOpen();
void resetAssets();
// revision != 0 lets the screen skip re-copying/re-sorting candidates when nothing changed.
void updateState(const RoomInfo& room,
                 const std::vector<CandidateEntry>& candidates,
                 const std::string& myParticipantId,
                 const std::string& myAuthUid,
                 bool isHost,
                 int64_t syncedServerNowMs,
                 const std::string& statusBanner,
                 uint64_t revision = 0);
void showToast(const std::string& msg, float durationSec = 2.6f);
void onEvent(const SDL_Event& e, float lx, float ly, int fw, int fh);
bool stepAndDraw(SDL_Renderer* ren, float dt, int fw, int fh);
void openParticipantView(const std::string& participantId);
void closeParticipantView();
bool isParticipantViewOpen();
}  // namespace RoomScreen

}  // namespace OnlineTest
