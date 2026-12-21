#pragma once

#include "online_test_common.hpp"
#include <functional>
#include <string>
#include <vector>

namespace LabOnlineTest {

struct ActiveState {
    bool inRoom = false;
    bool isTeacher = false;
    bool launchPending = false;
    bool examFinished = false;
    OnlineTest::RoomInfo room;
    std::vector<OnlineTest::CandidateEntry> candidates;
    std::string myParticipantId;
    std::string myAttemptId;
    std::string myBatchId = "b1";
    std::string myName;
    std::string statusBanner;
};

void reset();
void tick(float dt);

// Lab pairing stored on local PC (never used as Candidate ID)
std::string savedLabId();
void saveLabId(const std::string& labId);
std::string sanitizeLabId(const std::string& raw);

// Lab Lobby & Creation
void fetchLabRooms(const std::string& labId,
                   std::function<void(bool ok, const std::vector<OnlineTest::RoomInfo>&, const std::string& err)> cb);
void createLabRoom(const OnlineTest::HostCreateDraft& draft,
                   const std::string& teacherName,
                   std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb);
void joinLabRoom(const std::string& labId,
                 const std::string& roomId,
                 const std::string& studentName,
                 const std::string& preferredBatchId,
                 std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb);
void openTeacherRoom(const std::string& labId,
                     const std::string& roomId,
                     const std::string& teacherName,
                     std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb);

// Room & Batch Admin Controls
void leaveRoom();
void prepareNextStudentSession(); // Keeps previous student's results saved; clears active handle for next student
void toggleReady();
void startActiveBatchExam();
void selectActiveBatch(const std::string& batchId);
void addBatch(const std::string& name);
void assignCandidateBatch(const std::string& pid, const std::string& batchId);
void removeCandidate(const std::string& pid);
void cancelRoom();
void updatePreTestSettings(const OnlineTest::TestSettings& ts);

// Typing Engine Hooks
void notifyExamLaunched();
void sendLiveProgress(int netWpm, int accPct, float progressPct, int keysErr);
void submitFinalResult(const TypingBackend::SessionResult& sr, const std::string& finishReason);
void markExamQuit();

const ActiveState& state();
void setExamLaunchCallback(std::function<void(const OnlineTest::RoomInfo&, const OnlineTest::CandidateEntry&)> fn);
void setNextStudentCallback(std::function<void(const OnlineTest::RoomInfo&)> fn);

}  // namespace LabOnlineTest
