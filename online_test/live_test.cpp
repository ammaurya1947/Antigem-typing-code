#include "live_test.hpp"
#include "firebase_client.hpp"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>
#include <unordered_map>

namespace LabOnlineTest {
namespace {

ActiveState g_st;
std::string g_roomEtag;
bool g_pollInFlight = false;
float g_pollT = 0.f;
float g_hbT = 0.f;
std::function<void(const OnlineTest::RoomInfo&, const OnlineTest::CandidateEntry&)> g_launchCb;
std::function<void(const OnlineTest::RoomInfo&)> g_nextStudentCb;

std::string genId(const std::string& prefix) {
    static std::mt19937_64 rng((uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count() ^ 0x1AB0743ULL);
    static const char* hx = "0123456789abcdef";
    std::string out = prefix;
    for (int i = 0; i < 12; ++i) out.push_back(hx[rng() & 0xF]);
    return out;
}

std::string qStr(const std::string& s) {
    return "\"" + FirebaseClient::jsonEscape(s) + "\"";
}

std::string labPrefPath() {
    char* pref = SDL_GetPrefPath("TypingMaestro", "OnlineLab");
    if (!pref) return {};
    std::string p = std::string(pref) + "lab_id.txt";
    SDL_free(pref);
    return p;
}

std::string roomPath(const std::string& labId, const std::string& roomId) {
    return "LabTests/" + sanitizeLabId(labId) + "/rooms/" + roomId;
}

void parseRoomSnapshot(const std::string& labId, const std::string& roomId, const std::string& json) {
    OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(roomId, json, OnlineTest::ModeKind::ComputerLab);
    rm.labId = sanitizeLabId(labId);
    int64_t nowMs = FirebaseClient::serverNowMs();

    // Host/Teacher connection & 5-minute pre-start expiry check (two-step persistent state for RTDB rules)
    if (rm.hostConnected && rm.hostLastSeenMs > 0 && nowMs > 1000000000000LL) {
        if (nowMs - rm.hostLastSeenMs > 12000LL && !g_st.isTeacher) {
            rm.hostConnected = false;
            if (rm.hostOfflineSinceMs <= 0) rm.hostOfflineSinceMs = rm.hostLastSeenMs + 12000LL;
            FirebaseClient::rtdbPatchAsync(roomPath(labId, roomId),
                                           "{\"hostConnected\":false,\"hostOfflineSince\":" +
                                               std::to_string((long long)rm.hostOfflineSinceMs) + "}",
                                           {});
        }
    }
    if (!rm.hostConnected && rm.status == OnlineTest::RoomStatus::Waiting && rm.hostOfflineSinceMs > 0 && nowMs > 1000000000000LL) {
        if (nowMs - rm.hostOfflineSinceMs >= 300000LL) {
            rm.status = OnlineTest::RoomStatus::Expired;
            FirebaseClient::rtdbPatchAsync(roomPath(labId, roomId), "{\"status\":\"expired\"}", {});
        }
    }

    // Parse active participants & preserved multi-student attempt results
    std::vector<OnlineTest::CandidateEntry> cands;
    std::unordered_map<std::string, size_t> byAttempt, byPid;

    std::string pRaw = FirebaseClient::jsonGetRaw(json, "participants");
    if (!pRaw.empty() && pRaw[0] == '{') {
        for (const auto& pe : FirebaseClient::parseJsonObjectEntries(pRaw)) {
            OnlineTest::CandidateEntry c = OnlineTest::parseCandidateJson(pe.key, pe.rawJson);
            if (!c.connected || (c.lastSeenMs > 0 && nowMs > 1000000000000LL && nowMs - c.lastSeenMs > 15000LL)) {
                if (c.status != OnlineTest::CandidateStatus::Completed) {
                    c.status = OnlineTest::CandidateStatus::Disconnected;
                }
            }
            if (c.participantId == g_st.myParticipantId) g_st.myBatchId = c.batchId;
            byPid[c.participantId] = cands.size();
            byAttempt[c.attemptId] = cands.size();
            cands.push_back(std::move(c));
        }
    }

    std::string rRaw = FirebaseClient::jsonGetRaw(json, "results");
    if (!rRaw.empty() && rRaw[0] == '{') {
        for (const auto& re : FirebaseClient::parseJsonObjectEntries(rRaw)) {
            std::string pid = FirebaseClient::jsonGetString(re.rawJson, "participantId");
            size_t idx = (size_t)-1;
            auto ita = byAttempt.find(re.key);
            if (ita != byAttempt.end()) idx = ita->second;
            else if (!pid.empty() && byPid.count(pid)) idx = byPid[pid];
            if (idx < cands.size()) {
                OnlineTest::mergeResultRecordIntoCandidate(re.key, re.rawJson, cands[idx]);
            } else {
                // Preserved attempt from a prior student on shared PC / earlier batch!
                OnlineTest::CandidateEntry hist;
                OnlineTest::mergeResultRecordIntoCandidate(re.key, re.rawJson, hist);
                cands.push_back(std::move(hist));
            }
        }
    }

    if (g_st.inRoom && !g_st.isTeacher && !g_st.myParticipantId.empty() && !g_st.examFinished &&
        rm.status == OnlineTest::RoomStatus::Waiting) {
        if (!byPid.count(g_st.myParticipantId)) {
            g_st.statusBanner = "You were removed from the examination by the Teacher.";
            g_st.inRoom = false;
            return;
        }
    }

    rm.joinedCount = (int)cands.size();
    g_st.room = std::move(rm);
    g_st.candidates = std::move(cands);

    if (g_st.room.status == OnlineTest::RoomStatus::Cancelled) {
        g_st.statusBanner = "Examination cancelled by Teacher.";
    } else if (g_st.room.status == OnlineTest::RoomStatus::Expired) {
        g_st.statusBanner = "Examination expired due to Teacher disconnect timeout.";
    } else {
        g_st.statusBanner.clear();
    }

    // Determine whether THIS student's batch has started!
    if (g_st.inRoom && !g_st.isTeacher && !g_st.launchPending && !g_st.examFinished &&
        !g_st.myParticipantId.empty()) {
        bool batchRunning = false;
        int64_t batchStartMs = g_st.room.startedAtMs;
        if (!g_st.room.batches.empty()) {
            for (const auto& b : g_st.room.batches) {
                if (b.batchId == g_st.myBatchId && b.status == OnlineTest::RoomStatus::Running && b.startedAtMs > 0) {
                    batchRunning = true;
                    batchStartMs = b.startedAtMs;
                    break;
                }
            }
        } else if (g_st.room.status == OnlineTest::RoomStatus::Running && g_st.room.startedAtMs > 0) {
            batchRunning = true;
        }

        if (batchRunning && batchStartMs > 0) {
            for (const auto& me : g_st.candidates) {
                if (me.participantId == g_st.myParticipantId && me.status != OnlineTest::CandidateStatus::Completed) {
                    OnlineTest::RoomInfo launchRm = g_st.room;
                    launchRm.startedAtMs = batchStartMs;
                    g_st.launchPending = true;
                    if (g_launchCb) g_launchCb(launchRm, me);
                    break;
                }
            }
        }
    }
}

void pollRoomNow() {
    if (!g_st.inRoom || g_st.room.roomId.empty() || g_pollInFlight) return;
    g_pollInFlight = true;
    std::string lid = g_st.room.labId, rid = g_st.room.roomId;
    FirebaseClient::rtdbGetWithEtagAsync(roomPath(lid, rid), g_roomEtag, [lid, rid](const FirebaseClient::Response& r) {
        g_pollInFlight = false;
        if (!g_st.inRoom || g_st.room.roomId != rid || !r.ok) return;
        if (r.notModified) return;
        g_roomEtag = r.etag;
        if (r.body.empty() || r.body == "null") {
            g_st.statusBanner = "Examination no longer exists.";
            g_st.room.status = OnlineTest::RoomStatus::Expired;
            return;
        }
        parseRoomSnapshot(lid, rid, r.body);
    });
}

void sendHeartbeat() {
    if (!g_st.inRoom || g_st.room.roomId.empty()) return;
    std::string base = roomPath(g_st.room.labId, g_st.room.roomId);
    if (g_st.isTeacher) {
        FirebaseClient::rtdbPatchAsync(base, "{\"hostConnected\":true,\"hostOfflineSince\":0,\"hostLastSeen\":{\".sv\":\"timestamp\"}}", {});
    } else if (!g_st.myParticipantId.empty() && !g_st.examFinished) {
        FirebaseClient::rtdbPatchAsync(base + "/participants/" + g_st.myParticipantId,
                                       "{\"connected\":true,\"lastSeen\":{\".sv\":\"timestamp\"}}", {});
    }
}

}  // namespace

std::string sanitizeLabId(const std::string& raw) {
    std::string out;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '-' || c == '_') out.push_back((char)std::toupper(c));
    }
    return out.empty() ? "LAB-101" : out;
}

std::string savedLabId() {
    std::string p = labPrefPath();
    if (!p.empty()) {
        std::ifstream f(p);
        std::string s;
        if (f.is_open() && std::getline(f, s)) {
            s = sanitizeLabId(s);
            if (!s.empty()) return s;
        }
    }
    return "LAB-101";
}

void saveLabId(const std::string& labId) {
    std::string clean = sanitizeLabId(labId);
    std::string p = labPrefPath();
    if (!p.empty()) {
        std::ofstream f(p, std::ios::trunc);
        if (f.is_open()) f << clean << "\n";
    }
}

void reset() {
    g_st = ActiveState{};
    g_roomEtag.clear();
    g_pollInFlight = false;
    g_pollT = 0.f;
    g_hbT = 0.f;
}

void setExamLaunchCallback(std::function<void(const OnlineTest::RoomInfo&, const OnlineTest::CandidateEntry&)> fn) {
    g_launchCb = std::move(fn);
}

void setNextStudentCallback(std::function<void(const OnlineTest::RoomInfo&)> fn) {
    g_nextStudentCb = std::move(fn);
}

const ActiveState& state() { return g_st; }

void tick(float dt) {
    if (!g_st.inRoom) return;
    g_pollT += dt;
    g_hbT += dt;
    if (g_pollT >= 1.25f) {
        g_pollT = 0.f;
        pollRoomNow();
    }
    if (g_hbT >= 3.5f) {
        g_hbT = 0.f;
        sendHeartbeat();
    }
}

void fetchLabRooms(const std::string& labId,
                   std::function<void(bool ok, const std::vector<OnlineTest::RoomInfo>&, const std::string& err)> cb) {
    std::string lid = sanitizeLabId(labId);
    saveLabId(lid);
    FirebaseClient::syncServerTimeOffsetAsync({});
    FirebaseClient::rtdbGetAsync("LabTests/" + lid + "/rooms", [lid, cb = std::move(cb)](const FirebaseClient::Response& r) {
        std::vector<OnlineTest::RoomInfo> list;
        if (!r.ok) {
            if (cb) cb(false, list, r.error.empty() ? "Failed to fetch Lab lobby" : r.error);
            return;
        }
        int64_t nowMs = FirebaseClient::serverNowMs();
        if (!r.body.empty() && r.body != "null") {
            for (const auto& e : FirebaseClient::parseJsonObjectEntries(r.body)) {
                OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(e.key, e.rawJson, OnlineTest::ModeKind::ComputerLab);
                rm.labId = lid;
                if (rm.status == OnlineTest::RoomStatus::Cancelled || rm.status == OnlineTest::RoomStatus::Expired) continue;
                if (rm.createdAtMs > 0 && nowMs > 1000000000000LL && nowMs - rm.createdAtMs > 48LL * 3600LL * 1000LL) continue;
                list.push_back(std::move(rm));
            }
        }
        std::sort(list.begin(), list.end(), [](const OnlineTest::RoomInfo& a, const OnlineTest::RoomInfo& b) {
            return a.createdAtMs > b.createdAtMs;
        });
        if (cb) cb(true, list, "");
    });
}

void createLabRoom(const OnlineTest::HostCreateDraft& draft,
                   const std::string& teacherName,
                   std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb) {
    std::string lid = sanitizeLabId(draft.labId);
    saveLabId(lid);
    FirebaseClient::syncServerTimeOffsetAsync({});
    FirebaseClient::ensureAnonymousAuthAsync([=](bool, const std::string& uid, const std::string&) {
        std::string myUid = !uid.empty() ? uid : FirebaseClient::authUid();
        std::string rid = genId("lr_");
        OnlineTest::RoomInfo rm;
        rm.mode = OnlineTest::ModeKind::ComputerLab;
        rm.roomId = rid;
        rm.labId = lid;
        rm.ownerId = myUid;
        rm.hostName = teacherName.empty() ? "Teacher" : teacherName;
        rm.status = OnlineTest::RoomStatus::Waiting;
        rm.hostConnected = true;
        rm.settings = draft.settings;
        rm.activeBatchId = "b1";

        int nBatches = draft.settings.batchesEnabled ? std::clamp(draft.settings.initialBatches, 1, 12) : 1;
        for (int i = 1; i <= nBatches; ++i) {
            OnlineTest::BatchInfo b;
            b.batchId = "b" + std::to_string(i);
            b.name = "Batch " + std::to_string(i);
            b.status = OnlineTest::RoomStatus::Waiting;
            rm.batches.push_back(std::move(b));
        }

        std::string metaJson = "{\"labId\":" + qStr(lid) + ",\"creatorUid\":" + qStr(myUid) +
                               ",\"teacherName\":" + qStr(rm.hostName) + ",\"updatedAt\":{\".sv\":\"timestamp\"}}";
        FirebaseClient::rtdbPatchAsync("LabTests/" + lid + "/meta", metaJson, {});

        std::string rJson = OnlineTest::roomToJson(rm, true);
        FirebaseClient::rtdbPutAsync(roomPath(lid, rid), rJson, [=](const FirebaseClient::Response& rr) {
            if (!rr.ok) {
                if (cb) cb(false, {}, rr.error.empty() ? "Failed to publish Lab examination" : rr.error);
                return;
            }
            g_st = ActiveState{};
            g_st.inRoom = true;
            g_st.isTeacher = true;
            g_st.myName = rm.hostName;
            g_st.room = rm;
            g_roomEtag.clear();
            g_pollT = 0.f;
            g_hbT = 0.f;
            if (cb) cb(true, g_st.room, "");
        });
    });
}

void openTeacherRoom(const std::string& labId,
                     const std::string& roomId,
                     const std::string& teacherName,
                     std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb) {
    std::string lid = sanitizeLabId(labId);
    FirebaseClient::syncServerTimeOffsetAsync({});
    FirebaseClient::ensureAnonymousAuthAsync([=](bool, const std::string& uid, const std::string&) {
        FirebaseClient::rtdbGetAsync(roomPath(lid, roomId), [=](const FirebaseClient::Response& r) {
            if (!r.ok || r.body.empty() || r.body == "null") {
                if (cb) cb(false, {}, r.error.empty() ? "Lab examination not found" : r.error);
                return;
            }
            OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(roomId, r.body, OnlineTest::ModeKind::ComputerLab);
            rm.labId = lid;
            std::string myUid = !uid.empty() ? uid : FirebaseClient::authUid();
            if (rm.ownerId != myUid) {
                if (cb) cb(false, {}, "Teacher permission belongs to room creator only");
                return;
            }
            g_st = ActiveState{};
            g_st.inRoom = true;
            g_st.isTeacher = true;
            g_st.myName = teacherName.empty() ? rm.hostName : teacherName;
            g_st.room = rm;
            g_roomEtag.clear();
            parseRoomSnapshot(lid, roomId, r.body);
            sendHeartbeat();
            if (cb) cb(true, g_st.room, "");
        });
    });
}

void joinLabRoom(const std::string& labId,
                 const std::string& roomId,
                 const std::string& studentName,
                 const std::string& preferredBatchId,
                 std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb) {
    std::string lid = sanitizeLabId(labId);
    saveLabId(lid);
    FirebaseClient::syncServerTimeOffsetAsync({});
    FirebaseClient::ensureAnonymousAuthAsync([=](bool, const std::string& uid, const std::string&) {
        FirebaseClient::rtdbGetAsync(roomPath(lid, roomId), [=](const FirebaseClient::Response& r) {
            if (!r.ok || r.body.empty() || r.body == "null") {
                if (cb) cb(false, {}, r.error.empty() ? "Lab examination not found" : r.error);
                return;
            }
            OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(roomId, r.body, OnlineTest::ModeKind::ComputerLab);
            rm.labId = lid;
            if (rm.status == OnlineTest::RoomStatus::Cancelled || rm.status == OnlineTest::RoomStatus::Expired) {
                if (cb) cb(false, {}, std::string("Examination is ") + OnlineTest::roomStatusLabel(rm.status));
                return;
            }
            // All rooms are public.

            // Pick target batch (preferred if Waiting, else active Waiting batch)
            std::string bid = preferredBatchId.empty() ? rm.activeBatchId : preferredBatchId;
            if (bid.empty()) bid = "b1";
            bool batchWaiting = (rm.status == OnlineTest::RoomStatus::Waiting);
            for (const auto& b : rm.batches) {
                if (b.batchId == bid) batchWaiting = (b.status == OnlineTest::RoomStatus::Waiting);
            }
            if (!batchWaiting && rm.status != OnlineTest::RoomStatus::Completed) {
                // Allow joining next waiting batch if multi-batch, otherwise allow viewing leaderboard if completed
                bool foundWait = false;
                for (const auto& b : rm.batches) {
                    if (b.status == OnlineTest::RoomStatus::Waiting) { bid = b.batchId; foundWait = true; break; }
                }
                if (!foundWait && rm.status != OnlineTest::RoomStatus::Waiting) {
                    if (cb) cb(false, {}, "All batches in this exam have already started");
                    return;
                }
            }

            // Capacity check for active waiting participants
            std::string pRaw = FirebaseClient::jsonGetRaw(r.body, "participants");
            int activeCnt = pRaw.empty() || pRaw[0] != '{' ? 0 : (int)FirebaseClient::parseJsonObjectEntries(pRaw).size();
            if (activeCnt >= rm.settings.maxParticipants) {
                if (cb) cb(false, {}, "Room capacity reached (" + std::to_string(activeCnt) + "/" + std::to_string(rm.settings.maxParticipants) + ")");
                return;
            }

            // CRITICAL Prompt 2 rule: Every student sitting at this PC gets a brand new participantId + attemptId!
            std::string pid = genId("lp_");
            std::string aid = genId("la_");
            std::string myUid = !uid.empty() ? uid : FirebaseClient::authUid();
            std::string sName = studentName.empty() ? "Student" : studentName;

            OnlineTest::CandidateEntry ce;
            ce.participantId = pid;
            ce.attemptId = aid;
            ce.authUid = myUid;
            ce.name = sName;
            ce.batchId = bid;
            ce.status = OnlineTest::CandidateStatus::Waiting;
            ce.connected = true;

            FirebaseClient::rtdbPutAsync(roomPath(lid, roomId) + "/participants/" + pid,
                                         OnlineTest::candidateToJson(ce),
                                         [=](const FirebaseClient::Response& pr) {
                if (!pr.ok) {
                    if (cb) cb(false, {}, pr.error.empty() ? "Failed to join Lab test" : pr.error);
                    return;
                }
                g_st = ActiveState{};
                g_st.inRoom = true;
                g_st.isTeacher = false;
                g_st.myAttemptId = aid;
                g_st.myBatchId = bid;
                g_st.myName = sName;
                g_st.room = rm;
                g_roomEtag.clear();
                g_pollInFlight = false;
                g_pollT = 0.f;
                g_hbT = 0.f;
                // Parse initial snapshot before binding myParticipantId because r.body precedes rtdbPut(pid)
                parseRoomSnapshot(lid, roomId, r.body);
                g_st.myParticipantId = pid;
                bool hasMe = false;
                for (const auto& c : g_st.candidates) {
                    if (c.participantId == pid) { hasMe = true; break; }
                }
                if (!hasMe) {
                    g_st.candidates.push_back(ce);
                    g_st.room.joinedCount = (int)g_st.candidates.size();
                }
                pollRoomNow();
                if (cb) cb(true, g_st.room, "");
            });
        });
    });
}

void leaveRoom() {
    if (!g_st.inRoom || g_st.room.roomId.empty()) { reset(); return; }
    std::string base = roomPath(g_st.room.labId, g_st.room.roomId);
    if (g_st.isTeacher) {
        if (g_st.room.status == OnlineTest::RoomStatus::Waiting) {
            FirebaseClient::rtdbPatchAsync(base, "{\"hostConnected\":false,\"hostOfflineSince\":{\".sv\":\"timestamp\"}}", {});
        } else {
            FirebaseClient::rtdbPatchAsync(base, "{\"hostConnected\":false}", {});
        }
    } else if (!g_st.myParticipantId.empty() && !g_st.examFinished) {
        FirebaseClient::rtdbPatchAsync(base + "/participants/" + g_st.myParticipantId,
                                       "{\"connected\":false,\"status\":\"Disconnected\",\"lastSeen\":{\".sv\":\"timestamp\"}}", {});
    }
    reset();
}

void prepareNextStudentSession() {
    if (!g_st.inRoom) return;
    OnlineTest::RoomInfo keepRoom = g_st.room;
    std::string base = roomPath(g_st.room.labId, g_st.room.roomId);
    if (!g_st.isTeacher && !g_st.myParticipantId.empty() && !g_st.examFinished) {
        FirebaseClient::rtdbPatchAsync(base + "/participants/" + g_st.myParticipantId,
                                       "{\"connected\":false,\"status\":\"Disconnected\",\"lastSeen\":{\".sv\":\"timestamp\"}}", {});
    }
    // Keep previous student's results saved intact in RTDB; reset local identity cleanly for next student!
    reset();
    if (g_nextStudentCb) g_nextStudentCb(keepRoom);
}

void toggleReady() {
    if (!g_st.inRoom || g_st.isTeacher || g_st.myParticipantId.empty()) return;
    bool cur = false;
    for (const auto& c : g_st.candidates) if (c.participantId == g_st.myParticipantId) cur = c.ready;
    bool next = !cur;
    std::string p = "{\"ready\":" + std::string(next ? "true" : "false") +
                    ",\"status\":" + qStr(next ? "Ready" : "Waiting") +
                    ",\"lastSeen\":{\".sv\":\"timestamp\"}}";
    FirebaseClient::rtdbPatchAsync(roomPath(g_st.room.labId, g_st.room.roomId) + "/participants/" + g_st.myParticipantId,
                                   p, [](const FirebaseClient::Response&) { pollRoomNow(); });
}

void selectActiveBatch(const std::string& batchId) {
    if (!g_st.inRoom || !g_st.isTeacher || batchId.empty()) return;
    g_st.room.activeBatchId = batchId;
    FirebaseClient::rtdbPatchAsync(roomPath(g_st.room.labId, g_st.room.roomId),
                                   "{\"activeBatchId\":" + qStr(batchId) + "}",
                                   [](const FirebaseClient::Response&) { pollRoomNow(); });
}

void addBatch(const std::string& name) {
    if (!g_st.inRoom || !g_st.isTeacher) return;
    int idx = (int)g_st.room.batches.size() + 1;
    std::string bid = "b" + std::to_string(idx);
    std::string bName = name.empty() ? ("Batch " + std::to_string(idx)) : name;
    std::string bJson = "{\"batchId\":" + qStr(bid) + ",\"name\":" + qStr(bName) + ",\"status\":\"waiting\",\"startedAt\":0}";
    FirebaseClient::rtdbPutAsync(roomPath(g_st.room.labId, g_st.room.roomId) + "/batches/" + bid, bJson,
                                 [](const FirebaseClient::Response&) { pollRoomNow(); });
}

void assignCandidateBatch(const std::string& pid, const std::string& batchId) {
    if (!g_st.inRoom || !g_st.isTeacher || pid.empty() || batchId.empty()) return;
    FirebaseClient::rtdbPatchAsync(roomPath(g_st.room.labId, g_st.room.roomId) + "/participants/" + pid,
                                   "{\"batchId\":" + qStr(batchId) + "}",
                                   [](const FirebaseClient::Response&) { pollRoomNow(); });
}

void startActiveBatchExam() {
    if (!g_st.inRoom || !g_st.isTeacher) return;
    std::string base = roomPath(g_st.room.labId, g_st.room.roomId);
    std::string bid = g_st.room.activeBatchId.empty() ? "b1" : g_st.room.activeBatchId;
    FirebaseClient::rtdbPatchAsync(base + "/batches/" + bid,
                                   "{\"status\":\"running\",\"startedAt\":{\".sv\":\"timestamp\"}}",
                                   [base](const FirebaseClient::Response&) {
        FirebaseClient::rtdbPatchAsync(base,
                                       "{\"status\":\"running\",\"startedAt\":{\".sv\":\"timestamp\"},\"hostLastSeen\":{\".sv\":\"timestamp\"}}",
                                       [](const FirebaseClient::Response&) { pollRoomNow(); });
    });
}

void removeCandidate(const std::string& pid) {
    if (!g_st.inRoom || !g_st.isTeacher || pid.empty()) return;
    FirebaseClient::rtdbDeleteAsync(roomPath(g_st.room.labId, g_st.room.roomId) + "/participants/" + pid,
                                    [](const FirebaseClient::Response&) { pollRoomNow(); });
}

void cancelRoom() {
    if (!g_st.inRoom || !g_st.isTeacher) return;
    FirebaseClient::rtdbPatchAsync(roomPath(g_st.room.labId, g_st.room.roomId), "{\"status\":\"cancelled\"}", {});
    g_st.room.status = OnlineTest::RoomStatus::Cancelled;
    g_st.statusBanner = "Examination cancelled by Teacher.";
}

void updatePreTestSettings(const OnlineTest::TestSettings& ts) {
    if (!g_st.inRoom || !g_st.isTeacher || g_st.room.status != OnlineTest::RoomStatus::Waiting) return;
    g_st.room.settings = ts;
    FirebaseClient::rtdbPutAsync(roomPath(g_st.room.labId, g_st.room.roomId) + "/testSettings",
                                 OnlineTest::settingsToJson(ts),
                                 [](const FirebaseClient::Response&) { pollRoomNow(); });
}

void notifyExamLaunched() {
    if (!g_st.inRoom || g_st.myParticipantId.empty()) return;
    FirebaseClient::rtdbPatchAsync(roomPath(g_st.room.labId, g_st.room.roomId) + "/participants/" + g_st.myParticipantId,
                                   "{\"status\":\"Typing\",\"connected\":true,\"lastSeen\":{\".sv\":\"timestamp\"}}", {});
}

void sendLiveProgress(int netWpm, int accPct, float progressPct, int keysErr) {
    if (!g_st.inRoom || g_st.myParticipantId.empty() || g_st.examFinished) return;
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "{\"status\":\"Typing\",\"liveWpm\":%d,\"liveAcc\":%d,\"liveProgressPct\":%d,\"liveErrors\":%d,\"lastSeen\":{\".sv\":\"timestamp\"}}",
                  netWpm, accPct, (int)std::lround(std::clamp(progressPct, 0.f, 1.f) * 100.f), keysErr);
    FirebaseClient::rtdbPatchAsync(roomPath(g_st.room.labId, g_st.room.roomId) + "/participants/" + g_st.myParticipantId, buf, {});
}

void submitFinalResult(const TypingBackend::SessionResult& sr, const std::string& finishReason) {
    if (!g_st.inRoom || g_st.myParticipantId.empty()) return;
    g_st.examFinished = true;
    g_st.launchPending = false;
    std::string base = roomPath(g_st.room.labId, g_st.room.roomId);
    OnlineTest::CandidateEntry ce;
    ce.participantId = g_st.myParticipantId;
    ce.attemptId = g_st.myAttemptId;
    ce.authUid = FirebaseClient::authUid();
    ce.name = g_st.myName;
    ce.batchId = g_st.myBatchId;
    ce.finishReason = finishReason;

    std::string rJson = OnlineTest::resultRecordToJson(ce, sr);
    FirebaseClient::rtdbPutAsync(base + "/results/" + g_st.myAttemptId, rJson,
                                 [](const FirebaseClient::Response&) { pollRoomNow(); });

    char pbuf[220];
    std::snprintf(pbuf, sizeof(pbuf),
                  "{\"status\":\"Completed\",\"liveWpm\":%.1f,\"liveAcc\":%.1f,\"liveProgressPct\":100,\"liveErrors\":%d,\"lastSeen\":{\".sv\":\"timestamp\"}}",
                  sr.netWpm, sr.accuracy, sr.keysError);
    FirebaseClient::rtdbPatchAsync(base + "/participants/" + g_st.myParticipantId, pbuf, {});
}

void markExamQuit() {
    if (!g_st.inRoom || g_st.myParticipantId.empty() || g_st.examFinished) return;
    g_st.launchPending = false;
    FirebaseClient::rtdbPatchAsync(roomPath(g_st.room.labId, g_st.room.roomId) + "/participants/" + g_st.myParticipantId,
                                   "{\"status\":\"Disconnected\",\"connected\":false,\"lastSeen\":{\".sv\":\"timestamp\"}}", {});
}

}  // namespace LabOnlineTest
