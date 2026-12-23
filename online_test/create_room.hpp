#pragma once

#include "online_test_common.hpp"
#include <functional>
#include <string>
#include <vector>

namespace AnywhereOnlineTest {

struct ActiveState {
    bool inRoom = false;
    bool isHost = false;
    bool launchPending = false;
    bool examFinished = false;
    OnlineTest::RoomInfo room;
    std::vector<OnlineTest::CandidateEntry> candidates;
    std::string myParticipantId;
    std::string myAttemptId;
    std::string myName;
    std::string statusBanner;
    bool nameAdjusted = false;
    std::string requestedName;
    std::string nameAdjustedMsg;

    // Multi-session + change tracking
    bool flowStarted = false;        // exam launched for this candidate (prevents duplicate launches)
    int currentSession = 0;          // 0-based session the local candidate is on
    int64_t sessionBaseMs = 0;       // server time at which Session 1 starts for the local candidate
    uint64_t revision = 0;           // bumped whenever room/candidates are re-parsed
};

void reset();
void tick(float dt);

// Lobby actions (all rooms are open — anyone can join freely)
void fetchLiveRooms(std::function<void(bool ok, const std::vector<OnlineTest::RoomInfo>&, const std::string& err)> cb);
void createRoom(const OnlineTest::HostCreateDraft& draft,
                const std::string& hostName,
                std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb);
void joinRoomById(const std::string& roomId,
                  const std::string& candidateName,
                  std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb);
void openRoomForReview(const std::string& roomId,
                       std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb);
void openLiveAnalysis(const std::string& roomId,
                      std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb);

// Room actions
void leaveRoom();
void toggleReady();
void startExam();
void removeCandidate(const std::string& pid);
void cancelRoom(std::function<void()> onDone = {});
void updatePreTestSettings(const OnlineTest::TestSettings& ts);

// Typing engine live & final sync hooks
void notifyExamLaunched();
void sendLiveProgress(int netWpm, int accPct, float progressPct, int keysErr, const std::string& liveTyped = std::string());
void submitFinalResult(const TypingBackend::SessionResult& sr, const std::string& finishReason);
void markExamQuit();

// Multi-session helpers (local candidate)
int totalSessions();                                  // 1 or 2
int64_t sessionStartMs(int sessionIdx);               // server-time start of session idx for the local candidate
void setPersonalStartNow();                           // live tests: candidate-local clock starts now
bool hasNextSession();                                // current session finished and another one follows
void startNextSessionNow();                           // live tests: skip the remaining break
void advanceToNextSession();                          // moves currentSession forward and marks Typing-ready

const ActiveState& state();
void setExamLaunchCallback(std::function<void(const OnlineTest::RoomInfo&, const OnlineTest::CandidateEntry&)> fn);

}  // namespace AnywhereOnlineTest
