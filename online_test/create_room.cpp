#include "create_room.hpp"
#include "firebase_client.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace AnywhereOnlineTest {
namespace {

ActiveState g_st;
std::string g_roomEtag;
uint64_t g_sessionGen = 0;
bool g_pollInFlight = false;
bool g_hostHbInFlight = false;
bool g_partHbInFlight = false;
bool g_progInFlight = false;
bool g_progPending = false;
std::string g_progPendingRid;
std::string g_progPendingPid;
std::string g_progPendingPatch;
float g_pollT = 0.f;
float g_hbT = 0.f;
int64_t g_lastProgMs = 0;
size_t g_lastProgHash = 0;
int64_t g_lastClockSyncMs = 0;
int64_t g_lastHostOfflinePatchMs = 0;
std::string g_lastHostOfflinePatchRoom;
int64_t g_lastExpiredPatchMs = 0;
std::string g_lastExpiredPatchRoom;
int64_t g_lastCompletedPatchMs = 0;
std::string g_lastCompletedPatchRoom;
int g_pollFailCount = 0;
bool g_localOffline = false;
std::string g_lastNormalBanner;

std::string formatErr(const FirebaseClient::Response& r, const char* fallback, const char* offlineMsg) {
    if (r.isNetworkError) return offlineMsg;
    return r.error.empty() ? std::string(fallback) : r.error;
}

void markActionOffline() {
    g_localOffline = true;
    g_st.statusBanner = "No internet connection. Action could not be synced.";
    ++g_st.revision;
}

struct PendingResultRetry {
    float delaySec = 0.f;
    std::string rid;
    std::string key;
    std::string rJson;
    std::string pid;
    std::string partPatch;
    uint64_t gen = 0;
    int retriesLeft = 0;
};
std::vector<PendingResultRetry> g_resultRetries;

std::function<void(const OnlineTest::RoomInfo&, const OnlineTest::CandidateEntry&)> g_launchCb;

int safeLround(float v, float fallback = 0.f) {
    return (int)std::lround(std::isfinite(v) ? v : fallback);
}

int64_t steadyNowMs() {
    return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void maybeSyncServerClock() {
    const int64_t nowSteady = steadyNowMs();
    if (!FirebaseClient::serverOffsetSynced() || g_lastClockSyncMs == 0 ||
        nowSteady - g_lastClockSyncMs >= 600000LL) {
        g_lastClockSyncMs = nowSteady;
        FirebaseClient::syncServerTimeOffsetAsync({});
    }
}

std::string genId(const std::string& prefix) {
    static std::mt19937_64 rng((uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count() ^ 0xA119A71ULL);
    static const char* hx = "0123456789abcdef";
    std::string out = prefix;
    for (int i = 0; i < 12; ++i) out.push_back(hx[rng() & 0xF]);
    return out;
}

std::string qStr(const std::string& s) {
    return "\"" + FirebaseClient::jsonEscape(s) + "\"";
}

std::string trimSpaces(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string normNameKey(const std::string& s) {
    std::string t = trimSpaces(s);
    for (char& ch : t) {
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    }
    return t;
}

void resolveUniqueCandidateName(const std::string& roomJson,
                                const std::string& requestedRaw,
                                const std::string& excludePid,
                                std::string& outFinalName,
                                bool& outRenamed,
                                std::string& outRequestedClean) {
    std::string req = trimSpaces(requestedRaw);
    if (req.empty()) req = "Candidate";
    outRequestedClean = req;

    std::unordered_set<std::string> used;
    std::string pRaw = FirebaseClient::jsonGetRaw(roomJson, "participants");
    if (!pRaw.empty() && pRaw[0] == '{') {
        for (const auto& pe : FirebaseClient::parseJsonObjectEntries(pRaw)) {
            if (!excludePid.empty() && pe.key == excludePid) continue;
            std::string nm = normNameKey(FirebaseClient::jsonGetString(pe.rawJson, "name"));
            if (!nm.empty()) used.insert(std::move(nm));
        }
    }
    std::string rRaw = FirebaseClient::jsonGetRaw(roomJson, "results");
    if (!rRaw.empty() && rRaw[0] == '{') {
        for (const auto& re : FirebaseClient::parseJsonObjectEntries(rRaw)) {
            std::string rPid = FirebaseClient::jsonGetString(re.rawJson, "participantId");
            if (!excludePid.empty() && rPid == excludePid) continue;
            std::string nm = normNameKey(FirebaseClient::jsonGetString(re.rawJson, "name"));
            if (!nm.empty()) used.insert(std::move(nm));
        }
    }

    if (!used.count(normNameKey(req))) {
        outFinalName = req;
        outRenamed = false;
        return;
    }
    for (int n = 2; n < 10000; ++n) {
        std::string cand = req + " " + std::to_string(n);
        if (!used.count(normNameKey(cand))) {
            outFinalName = std::move(cand);
            outRenamed = true;
            return;
        }
    }
    outFinalName = req;
    outRenamed = false;
}

bool evaluateTimeouts(OnlineTest::RoomInfo& rm, std::vector<OnlineTest::CandidateEntry>& cands) {
    const bool synced = FirebaseClient::serverOffsetSynced();
    int64_t nowMs = FirebaseClient::serverNowMs();
    const bool clockOk = synced && nowMs > 1000000000000LL;
    bool changed = false;
    const int64_t nowSteady = steadyNowMs();

    // Two-step Host disconnect detection -> 5-minute pre-start expiry (Room mode only; Live Tests run unattended for 24h)
    if (clockOk && rm.settings.roomMode != "live" && rm.status != OnlineTest::RoomStatus::Completed && !rm.effectiveCompleted) {
        if (rm.hostConnected && rm.hostLastSeenMs > 0 && nowMs - rm.hostLastSeenMs > 12000LL && !g_st.isHost) {
            rm.hostConnected = false;
            if (rm.hostOfflineSinceMs <= 0) rm.hostOfflineSinceMs = rm.hostLastSeenMs + 12000LL;
            changed = true;
            if (g_lastHostOfflinePatchRoom != rm.roomId || g_lastHostOfflinePatchMs == 0 ||
                nowSteady - g_lastHostOfflinePatchMs >= 20000LL) {
                g_lastHostOfflinePatchRoom = rm.roomId;
                g_lastHostOfflinePatchMs = nowSteady;
                FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + rm.roomId,
                                               "{\"hostConnected\":false,\"hostOfflineSince\":" +
                                                   std::to_string((long long)rm.hostOfflineSinceMs) + "}",
                                               {});
            }
        }
        if (!rm.hostConnected && rm.status == OnlineTest::RoomStatus::Waiting &&
            rm.hostOfflineSinceMs > 0 && nowMs - rm.hostOfflineSinceMs >= 300000LL) {
            rm.status = OnlineTest::RoomStatus::Expired;
            changed = true;
            if (g_lastExpiredPatchRoom != rm.roomId || g_lastExpiredPatchMs == 0 ||
                nowSteady - g_lastExpiredPatchMs >= 20000LL) {
                g_lastExpiredPatchRoom = rm.roomId;
                g_lastExpiredPatchMs = nowSteady;
                FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + rm.roomId, "{\"status\":\"expired\"}", {});
            }
        }
    }
    for (auto& c : cands) {
        bool stale = clockOk && c.lastSeenMs > 0 && nowMs - c.lastSeenMs > 15000LL;
        if ((!c.connected || stale) &&
            c.status != OnlineTest::CandidateStatus::Completed &&
            c.status != OnlineTest::CandidateStatus::Disconnected) {
            c.status = OnlineTest::CandidateStatus::Disconnected;
            changed = true;
        }
    }
    return changed;
}

void parseRoomSnapshot(const std::string& roomId, const std::string& json, bool checkSelfRemoval = true) {
    OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(roomId, json);
    const bool synced = FirebaseClient::serverOffsetSynced();
    int64_t nowMs = FirebaseClient::serverNowMs();
    const bool clockOk = synced && nowMs > 1000000000000LL;

    std::vector<OnlineTest::CandidateEntry> cands;
    std::unordered_map<std::string, size_t> byAttempt, byPid;
    // Track raw server state before >15s transient disconnect marks status Disconnected locally.
    std::vector<std::pair<bool, OnlineTest::CandidateStatus>> rawPartState;

    std::string pRaw = FirebaseClient::jsonGetRaw(json, "participants");
    if (!pRaw.empty() && pRaw[0] == '{') {
        for (const auto& pe : FirebaseClient::parseJsonObjectEntries(pRaw)) {
            OnlineTest::CandidateEntry c = OnlineTest::parseCandidateJson(pe.key, pe.rawJson);
            c.sessionTotal = OnlineTest::sessionCount(rm.settings);
            rawPartState.emplace_back(c.connected, c.status);
            if (!c.connected || (clockOk && c.lastSeenMs > 0 && nowMs - c.lastSeenMs > 15000LL)) {
                if (c.status != OnlineTest::CandidateStatus::Completed) {
                    c.status = OnlineTest::CandidateStatus::Disconnected;
                }
            }
            byPid[c.participantId] = cands.size();
            if (!c.attemptId.empty()) byAttempt[c.attemptId] = cands.size();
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
                OnlineTest::CandidateEntry orphan;
                orphan.sessionTotal = OnlineTest::sessionCount(rm.settings);
                OnlineTest::mergeResultRecordIntoCandidate(re.key, re.rawJson, orphan);
                rawPartState.emplace_back(false, orphan.status);
                cands.push_back(std::move(orphan));
            }
        }
    }

    if (checkSelfRemoval && g_st.inRoom && !g_st.myParticipantId.empty() && !g_st.examFinished &&
        rm.status == OnlineTest::RoomStatus::Waiting) {
        if (!byPid.count(g_st.myParticipantId)) {
            ++g_sessionGen;
            g_st.inRoom = false;
            g_st.room = OnlineTest::RoomInfo{};
            g_st.candidates.clear();
            g_st.myParticipantId.clear();
            g_st.myAttemptId.clear();
            g_roomEtag.clear();
            g_pollInFlight = false;
            g_st.statusBanner = "You were removed from the room by the Host.";
            ++g_st.revision;
            return;
        }
    }

    rm.joinedCount = (int)cands.size();
    evaluateTimeouts(rm, cands);
    if (rm.status == OnlineTest::RoomStatus::Completed) {
        rm.effectiveCompleted = true;
    } else if (rm.settings.roomMode != "live" && rm.status == OnlineTest::RoomStatus::Running) {
        // Do NOT auto-complete solely due to a transient >15s disconnect; only when
        // timeElapsed (with synced server clock) or every participant explicitly Completed/Quit.
        int doneAll = 0, notFinished = 0;
        for (size_t i = 0; i < cands.size(); ++i) {
            const auto& c = cands[i];
            if (c.status == OnlineTest::CandidateStatus::Completed) {
                ++doneAll;
            } else {
                const bool rawConn = (i < rawPartState.size()) ? rawPartState[i].first : c.connected;
                const auto rawSt = (i < rawPartState.size()) ? rawPartState[i].second : c.status;
                const bool explicitlyQuit = (!rawConn && rawSt == OnlineTest::CandidateStatus::Disconnected);
                if (!explicitlyQuit) ++notFinished;
            }
        }
        bool allDone = (doneAll > 0 && notFinished == 0);
        bool timeElapsed = (clockOk && rm.startedAtMs > 0 &&
                            nowMs >= rm.startedAtMs + (int64_t)OnlineTest::totalTestSeconds(rm.settings) * 1000LL + 15000LL);
        if (allDone || timeElapsed) {
            rm.effectiveCompleted = true;
            if (g_st.isHost && !rm.roomId.empty()) {
                rm.status = OnlineTest::RoomStatus::Completed;
                const int64_t nowSteady = steadyNowMs();
                if (g_lastCompletedPatchRoom != rm.roomId || g_lastCompletedPatchMs == 0 ||
                    nowSteady - g_lastCompletedPatchMs >= 20000LL) {
                    g_lastCompletedPatchRoom = rm.roomId;
                    g_lastCompletedPatchMs = nowSteady;
                    FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + rm.roomId, "{\"status\":\"completed\"}", {});
                }
            }
        }
    }
    g_st.room = std::move(rm);
    g_st.candidates = std::move(cands);
    ++g_st.revision;

    if (g_st.room.status == OnlineTest::RoomStatus::Cancelled) {
        g_st.statusBanner = (g_st.room.settings.roomMode == "live")
                                ? "Live Test was ended by Creator."
                                : "Room was cancelled by Host.";
    } else if (g_st.room.status == OnlineTest::RoomStatus::Expired) {
        g_st.statusBanner = "Room expired due to Host inactivity timeout.";
    } else if (!g_st.nameAdjustedMsg.empty() && g_st.room.status == OnlineTest::RoomStatus::Waiting) {
        g_st.statusBanner = g_st.nameAdjustedMsg;
    } else {
        g_st.statusBanner.clear();
    }
    g_lastNormalBanner = g_st.statusBanner;

    if (g_st.inRoom && !g_st.myParticipantId.empty() && !g_st.launchPending && !g_st.examFinished && !g_st.flowStarted &&
        g_st.room.status == OnlineTest::RoomStatus::Running && !g_st.room.effectiveCompleted && g_st.room.startedAtMs > 0) {
        for (const auto& me : g_st.candidates) {
            if (me.participantId == g_st.myParticipantId && me.status != OnlineTest::CandidateStatus::Completed) {
                const int total = OnlineTest::sessionCount(g_st.room.settings);
                g_st.flowStarted = true;
                g_st.launchPending = true;
                g_st.currentSession = std::clamp(OnlineTest::sessionsFinished(me), 0, std::max(0, total - 1));
                // Live tests run on the candidate's own clock: Session N starts "now" for them.
                if (g_st.room.settings.roomMode == "live") {
                    int64_t off = 0;
                    for (int i = 0; i < g_st.currentSession; ++i)
                        off += ((int64_t)OnlineTest::sessionDurationMin(g_st.room.settings, i) * 60 + g_st.room.settings.breakSec) * 1000LL;
                    g_st.sessionBaseMs = FirebaseClient::serverNowMs() - off;
                }
                if (g_launchCb) g_launchCb(g_st.room, me);
                break;
            }
        }
    }
}

void pollRoomNow() {
    if (!g_st.inRoom || g_st.room.roomId.empty() || g_pollInFlight) return;
    g_pollInFlight = true;
    const uint64_t gen = g_sessionGen;
    std::string rid = g_st.room.roomId;
    FirebaseClient::rtdbGetWithEtagAsync("AnywhereTests/rooms/" + rid, g_roomEtag, [rid, gen](const FirebaseClient::Response& r) {
        if (gen != g_sessionGen) return;
        g_pollInFlight = false;
        if (!g_st.inRoom || g_st.room.roomId != rid) return;
        if (!r.ok) {
            if (r.isNetworkError) {
                ++g_pollFailCount;
                if (g_pollFailCount >= 2 && !g_localOffline) {
                    g_localOffline = true;
                    g_st.statusBanner = "No internet connection. Reconnecting...";
                    ++g_st.revision;
                }
            }
            return;
        }
        g_pollFailCount = 0;
        if (g_localOffline) {
            g_localOffline = false;
            g_st.statusBanner = g_lastNormalBanner;
            ++g_st.revision;
        }
        if (r.notModified) {
            if (evaluateTimeouts(g_st.room, g_st.candidates)) ++g_st.revision;
            if (g_st.room.status == OnlineTest::RoomStatus::Expired) {
                g_st.statusBanner = "Room expired due to Host inactivity timeout.";
            }
            return;
        }
        g_roomEtag = r.etag;
        if (r.body.empty() || r.body == "null") {
            g_st.statusBanner = "Room no longer exists.";
            g_st.room.status = OnlineTest::RoomStatus::Expired;
            ++g_st.revision;
            return;
        }
        parseRoomSnapshot(rid, r.body, true);
    });
}

void sendHeartbeat() {
    if (!g_st.inRoom || g_st.room.roomId.empty()) return;
    if (g_st.room.status == OnlineTest::RoomStatus::Completed || g_st.room.effectiveCompleted) return;
    const uint64_t gen = g_sessionGen;
    std::string base = "AnywhereTests/rooms/" + g_st.room.roomId;
    if (g_st.isHost) {
        if (g_st.room.settings.roomMode != "live" && !g_hostHbInFlight) {
            g_hostHbInFlight = true;
            FirebaseClient::rtdbPatchAsync(
                base, "{\"hostConnected\":true,\"hostOfflineSince\":0,\"hostLastSeen\":{\".sv\":\"timestamp\"}}",
                [gen](const FirebaseClient::Response&) {
                    if (gen == g_sessionGen) g_hostHbInFlight = false;
                });
        }
        if (!g_st.myParticipantId.empty() && !g_st.examFinished && !g_partHbInFlight) {
            g_partHbInFlight = true;
            FirebaseClient::rtdbPatchAsync(
                base + "/participants/" + g_st.myParticipantId,
                "{\"connected\":true,\"lastSeen\":{\".sv\":\"timestamp\"}}",
                [gen](const FirebaseClient::Response&) {
                    if (gen == g_sessionGen) g_partHbInFlight = false;
                });
        }
    } else if (!g_st.myParticipantId.empty() && !g_st.examFinished && !g_partHbInFlight) {
        g_partHbInFlight = true;
        FirebaseClient::rtdbPatchAsync(
            base + "/participants/" + g_st.myParticipantId,
            "{\"connected\":true,\"lastSeen\":{\".sv\":\"timestamp\"}}",
            [gen](const FirebaseClient::Response&) {
                if (gen == g_sessionGen) g_partHbInFlight = false;
            });
    }
}

void putResultWithRetry(const std::string& rid, const std::string& key, const std::string& rJson,
                        const std::string& pid, const std::string& partPatch, uint64_t gen, int retriesLeft);

void dispatchLiveProgressPatch(const std::string& rid, const std::string& pid, const std::string& patch, uint64_t gen) {
    g_progInFlight = true;
    FirebaseClient::rtdbPatchAsync(
        "AnywhereTests/rooms/" + rid + "/participants/" + pid, patch,
        [gen](const FirebaseClient::Response&) {
            if (gen != g_sessionGen) return;
            g_progInFlight = false;
            if (g_progPending && g_st.inRoom && !g_st.examFinished) {
                g_progPending = false;
                std::string nRid = std::move(g_progPendingRid);
                std::string nPid = std::move(g_progPendingPid);
                std::string nPatch = std::move(g_progPendingPatch);
                g_progPendingRid.clear();
                g_progPendingPid.clear();
                g_progPendingPatch.clear();
                dispatchLiveProgressPatch(nRid, nPid, nPatch, gen);
            }
        });
}

}  // namespace

void reset() {
    ++g_sessionGen;
    g_st = ActiveState{};
    g_roomEtag.clear();
    g_pollInFlight = false;
    g_hostHbInFlight = false;
    g_partHbInFlight = false;
    g_progInFlight = false;
    g_progPending = false;
    g_progPendingRid.clear();
    g_progPendingPid.clear();
    g_progPendingPatch.clear();
    g_pollT = 0.f;
    g_hbT = 0.f;
    g_lastProgMs = 0;
    g_lastProgHash = 0;
    g_lastHostOfflinePatchMs = 0;
    g_lastHostOfflinePatchRoom.clear();
    g_lastExpiredPatchMs = 0;
    g_lastExpiredPatchRoom.clear();
    g_lastCompletedPatchMs = 0;
    g_lastCompletedPatchRoom.clear();
    g_pollFailCount = 0;
    g_localOffline = false;
    g_lastNormalBanner.clear();
    g_resultRetries.clear();
}

void setExamLaunchCallback(std::function<void(const OnlineTest::RoomInfo&, const OnlineTest::CandidateEntry&)> fn) {
    g_launchCb = std::move(fn);
}

const ActiveState& state() { return g_st; }

int totalSessions() { return OnlineTest::sessionCount(g_st.room.settings); }

int64_t sessionStartMs(int idx) {
    const auto& ts = g_st.room.settings;
    int64_t off = 0;
    for (int i = 0; i < idx; ++i) off += ((int64_t)OnlineTest::sessionDurationMin(ts, i) * 60 + ts.breakSec) * 1000LL;
    const int64_t base = (ts.roomMode == "live") ? g_st.sessionBaseMs : g_st.room.startedAtMs;
    return base + off;
}

void setPersonalStartNow() { g_st.sessionBaseMs = FirebaseClient::serverNowMs(); }

bool hasNextSession() { return g_st.currentSession + 1 < totalSessions(); }

void startNextSessionNow() {
    if (!hasNextSession() || g_st.room.settings.roomMode != "live") return;
    const auto& ts = g_st.room.settings;
    int64_t off = 0;
    for (int i = 0; i <= g_st.currentSession; ++i) off += ((int64_t)OnlineTest::sessionDurationMin(ts, i) * 60 + ts.breakSec) * 1000LL;
    g_st.sessionBaseMs = FirebaseClient::serverNowMs() - off;
}

void advanceToNextSession() {
    if (!hasNextSession()) return;
    ++g_st.currentSession;
    g_st.launchPending = true;
}

void tick(float dt) {
    if (!std::isfinite(dt) || dt < 0.f) dt = 0.f;
    if (!g_resultRetries.empty()) {
        std::vector<PendingResultRetry> due;
        for (size_t i = 0; i < g_resultRetries.size();) {
            g_resultRetries[i].delaySec -= dt;
            if (g_resultRetries[i].delaySec <= 0.f) {
                due.push_back(std::move(g_resultRetries[i]));
                g_resultRetries.erase(g_resultRetries.begin() + (ptrdiff_t)i);
            } else {
                ++i;
            }
        }
        for (const auto& rt : due) {
            if (rt.gen == g_sessionGen && g_st.inRoom) {
                putResultWithRetry(rt.rid, rt.key, rt.rJson, rt.pid, rt.partPatch, rt.gen, rt.retriesLeft);
            }
        }
    }
    if (!g_st.inRoom) return;
    g_pollT += dt;
    g_hbT += dt;
    // While a candidate is typing (or on a break) the room only needs occasional syncing:
    // live progress goes OUT, and the heavy room snapshot is not needed every second.
    float pollIv = 1.25f;
    if (!g_st.isHost && g_st.launchPending) pollIv = 6.f;
    else if (!g_st.isHost && g_st.flowStarted && !g_st.examFinished) pollIv = 3.f;
    if (g_pollT >= pollIv) {
        g_pollT = 0.f;
        pollRoomNow();
    }
    if (g_hbT >= 3.5f) {
        g_hbT = 0.f;
        sendHeartbeat();
    }
}

void fetchLiveRooms(std::function<void(bool ok, const std::vector<OnlineTest::RoomInfo>&, const std::string& err)> cb) {
    static constexpr const char* kOfflineLobby = "No internet connection. Please check your connection and retry.";
    auto runFetch = [cb]() {
        FirebaseClient::ensureAnonymousAuthAsync([cb](bool authOk, const std::string& uid, const std::string&) {
            if (!authOk && FirebaseClient::authIsNetworkError()) {
                if (cb) cb(false, {}, kOfflineLobby);
                return;
            }
            std::string myUid = !uid.empty() ? uid : FirebaseClient::authUid();
            FirebaseClient::rtdbGetAsync("AnywhereTests/rooms", [cb, myUid](const FirebaseClient::Response& r) {
                std::vector<OnlineTest::RoomInfo> list;
                if (!r.ok) {
                    if (cb) cb(false, list, formatErr(r, "Could not fetch live tests", kOfflineLobby));
                    return;
                }
                const bool synced = FirebaseClient::serverOffsetSynced();
                int64_t nowMs = FirebaseClient::serverNowMs();
                const bool clockOk = synced && nowMs > 1000000000000LL;
                if (!r.body.empty() && r.body != "null") {
                    for (const auto& e : FirebaseClient::parseJsonObjectEntries(r.body)) {
                        OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(e.key, e.rawJson);
                        if (rm.status == OnlineTest::RoomStatus::Cancelled || rm.status == OnlineTest::RoomStatus::Expired) continue;
                        if (clockOk && rm.createdAtMs > 0 && nowMs - rm.createdAtMs > 24LL * 3600LL * 1000LL) continue;
                        OnlineTest::analyzeRoomMembership(e.rawJson, myUid, clockOk ? nowMs : 0, rm);
                        if (rm.settings.roomMode != "live") {
                            if (clockOk && rm.status == OnlineTest::RoomStatus::Waiting &&
                                rm.hostLastSeenMs > 0 && nowMs - rm.hostLastSeenMs > 312000LL) {
                                continue;
                            }
                            if (!rm.iJoined && rm.status != OnlineTest::RoomStatus::Waiting) {
                                continue;
                            }
                        }
                        list.push_back(std::move(rm));
                    }
                }
                std::sort(list.begin(), list.end(), [](const OnlineTest::RoomInfo& a, const OnlineTest::RoomInfo& b) {
                    return a.createdAtMs > b.createdAtMs;
                });
                if (cb) cb(true, list, "");
            });
        });
    };
    if (!FirebaseClient::serverOffsetSynced()) {
        g_lastClockSyncMs = steadyNowMs();
        FirebaseClient::syncServerTimeOffsetAsync([runFetch, cb](bool ok, int64_t) {
            if (!ok && FirebaseClient::clockSyncNetworkError()) {
                if (cb) cb(false, {}, kOfflineLobby);
                return;
            }
            runFetch();
        });
    } else {
        maybeSyncServerClock();
        runFetch();
    }
}

void createRoom(const OnlineTest::HostCreateDraft& draft,
                const std::string& hostName,
                std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb) {
    static constexpr const char* kOfflineCreate = "No internet connection. Please connect to create a test.";
    maybeSyncServerClock();
    const uint64_t reqGen = g_sessionGen;
    FirebaseClient::ensureAnonymousAuthAsync([=](bool authOk, const std::string& uid, const std::string&) {
        if (reqGen != g_sessionGen) return;
        if (!authOk && FirebaseClient::authIsNetworkError()) {
            if (cb) cb(false, {}, kOfflineCreate);
            return;
        }
        std::string myUid = !uid.empty() ? uid : FirebaseClient::authUid();
        std::string rid = genId("ar_");
        OnlineTest::RoomInfo rm;
        rm.roomId = rid;
        rm.ownerId = myUid;
        rm.hostName = hostName.empty() ? "Host" : hostName;
        rm.settings = draft.settings;
        rm.hostConnected = true;

        // Broadcast "Live Test": published instantly, the creator does NOT join it.
        // Invite "Room": host waits in the console and also joins as participant.
        // Every room is open — anyone can join freely from Active Tests.
        bool liveTest = (draft.settings.roomMode == "live");
        rm.status = liveTest ? OnlineTest::RoomStatus::Running
                             : OnlineTest::RoomStatus::Waiting;
        if (liveTest) rm.startedAtMs = FirebaseClient::serverNowMs();

        std::string rJson = OnlineTest::roomToJson(rm);
        FirebaseClient::rtdbPutAsync("AnywhereTests/rooms/" + rid, rJson, [=](const FirebaseClient::Response& rr) {
            if (reqGen != g_sessionGen) return;
            if (!rr.ok) {
                if (cb) cb(false, {}, formatErr(rr, "Failed to create test", kOfflineCreate));
                return;
            }
            if (liveTest) {
                // Creator stays out of participants and opens the Live Test Analysis Dashboard directly.
                ++g_sessionGen;
                g_st = ActiveState{};
                g_st.inRoom = true;
                g_st.isHost = true;
                g_st.examFinished = true;
                g_st.flowStarted = true;
                g_st.myName = rm.hostName;
                g_st.room = rm;
                g_st.room.isCreator = true;
                g_roomEtag.clear();
                g_pollInFlight = false;
                g_pollT = 0.f;
                g_hbT = 0.f;
                sendHeartbeat();
                if (cb) cb(true, g_st.room, "");
                return;
            }

            // Add host as a real participant so the host takes the test too.
            std::string pid = genId("p_"), aid = genId("att_");
            OnlineTest::CandidateEntry host;
            host.participantId = pid;
            host.attemptId = aid;
            host.authUid = myUid;
            host.name = rm.hostName;
            host.status = OnlineTest::CandidateStatus::Waiting;
            host.connected = true;
            host.ready = false;
            FirebaseClient::rtdbPutAsync("AnywhereTests/rooms/" + rid + "/participants/" + pid,
                                         OnlineTest::candidateToJson(host), [=](const FirebaseClient::Response& pr) {
                if (reqGen != g_sessionGen) return;
                if (!pr.ok) {
                    if (cb) cb(false, {}, formatErr(pr, "Failed to add host participant", kOfflineCreate));
                    return;
                }
                ++g_sessionGen;
                g_st = ActiveState{};
                g_st.inRoom = true;
                g_st.isHost = true;
                g_st.myName = rm.hostName;
                g_st.myParticipantId = pid;
                g_st.myAttemptId = aid;
                g_st.room = rm;
                g_st.room.joinedCount = 1;
                g_roomEtag.clear();
                g_pollInFlight = false;
                g_pollT = 0.f;
                g_hbT = 0.f;
                g_st.candidates.push_back(host);
                sendHeartbeat();
                if (cb) cb(true, g_st.room, "");
            });
        });
    });
}

void joinRoomById(const std::string& roomId,
                  const std::string& candidateName,
                  std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb) {
    static constexpr const char* kOfflineJoin = "No internet connection. Please connect to join this test.";
    maybeSyncServerClock();
    const uint64_t reqGen = g_sessionGen;
    FirebaseClient::ensureAnonymousAuthAsync([=](bool authOk, const std::string& uid, const std::string&) {
        if (reqGen != g_sessionGen) return;
        if (!authOk && FirebaseClient::authIsNetworkError()) {
            if (cb) cb(false, {}, kOfflineJoin);
            return;
        }
        FirebaseClient::rtdbGetAsync("AnywhereTests/rooms/" + roomId, [=](const FirebaseClient::Response& r) {
            if (reqGen != g_sessionGen) return;
            if (!r.ok || r.body.empty() || r.body == "null") {
                if (cb) cb(false, {}, r.ok ? "Live test not found or expired" : formatErr(r, "Live test not found or expired", kOfflineJoin));
                return;
            }
            OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(roomId, r.body);
            const bool clockOk = FirebaseClient::serverOffsetSynced() && FirebaseClient::serverNowMs() > 1000000000000LL;
            int64_t nowMs = FirebaseClient::serverNowMs();
            if (clockOk && rm.createdAtMs > 0 && nowMs - rm.createdAtMs > 24LL * 3600LL * 1000LL) {
                if (cb) cb(false, {}, "Test has expired (older than 24 hours)");
                return;
            }
            if (rm.status == OnlineTest::RoomStatus::Cancelled || rm.status == OnlineTest::RoomStatus::Expired) {
                if (cb) cb(false, {}, std::string("Room is ") + OnlineTest::roomStatusLabel(rm.status));
                return;
            }
            std::string myUid = !uid.empty() ? uid : FirebaseClient::authUid();
            const bool isLive = (rm.settings.roomMode == "live");
            if (isLive && !rm.ownerId.empty() && rm.ownerId == myUid) {
                if (cb) cb(false, {}, "Creators cannot join their own Live Test. Open Analysis instead.");
                return;
            }
            bool ownerReconnect = (!isLive && !rm.ownerId.empty() && rm.ownerId == myUid);

            if (ownerReconnect) {
                ++g_sessionGen;
                g_st = ActiveState{};
                g_st.inRoom = true;
                g_st.isHost = true;
                g_st.myName = rm.hostName;
                g_st.room = rm;
                g_roomEtag.clear();
                g_pollInFlight = false;
                g_pollT = 0.f;
                g_hbT = 0.f;
                parseRoomSnapshot(roomId, r.body, false);
                for (const auto& c : g_st.candidates) {
                    if (!myUid.empty() && c.authUid == myUid) {
                        g_st.myParticipantId = c.participantId;
                        g_st.myAttemptId = c.attemptId;
                        g_st.myName = c.name;
                        const int total = OnlineTest::sessionCount(g_st.room.settings);
                        g_st.currentSession = std::clamp(OnlineTest::sessionsFinished(c), 0, std::max(0, total - 1));
                        if (c.status == OnlineTest::CandidateStatus::Completed || g_st.room.effectiveCompleted) {
                            g_st.examFinished = true;
                            g_st.flowStarted = true;
                        }
                        break;
                    }
                }
                if (g_st.room.status == OnlineTest::RoomStatus::Running && !g_st.examFinished &&
                    !g_st.room.effectiveCompleted && g_st.room.startedAtMs > 0 && !g_st.myParticipantId.empty() &&
                    !g_st.flowStarted) {
                    for (const auto& me : g_st.candidates) {
                        if (me.participantId == g_st.myParticipantId) {
                            const int total = OnlineTest::sessionCount(g_st.room.settings);
                            g_st.currentSession = std::clamp(OnlineTest::sessionsFinished(me), 0, std::max(0, total - 1));
                            g_st.flowStarted = true;
                            g_st.launchPending = true;
                            if (g_launchCb) g_launchCb(g_st.room, me);
                            break;
                        }
                    }
                }
                sendHeartbeat();
                if (cb) cb(true, g_st.room, "");
                return;
            }

            std::string existingPid, existingAid, existingName;
            bool alreadyDone = false;
            int cnt = 0;
            if (!isLive) {
                // Room mode: 1 participant slot per device (supports reconnect while Waiting/Running).
                std::string pRaw = FirebaseClient::jsonGetRaw(r.body, "participants");
                if (!pRaw.empty() && pRaw[0] == '{') {
                    auto entries = FirebaseClient::parseJsonObjectEntries(pRaw);
                    cnt = (int)entries.size();
                    for (const auto& pe : entries) {
                        if (!myUid.empty() && FirebaseClient::jsonGetString(pe.rawJson, "authUid") == myUid) {
                            existingPid = pe.key;
                            existingAid = FirebaseClient::jsonGetString(pe.rawJson, "attemptId", pe.key);
                            existingName = FirebaseClient::jsonGetString(pe.rawJson, "name");
                            if (FirebaseClient::jsonGetString(pe.rawJson, "status") == "Completed") alreadyDone = true;
                            break;
                        }
                    }
                }
                if (alreadyDone) {
                    if (cb) cb(false, {}, "You have already completed this test");
                    return;
                }
                if (existingPid.empty()) {
                    if (rm.status != OnlineTest::RoomStatus::Waiting) {
                        if (cb) cb(false, {}, "Test already started or ended");
                        return;
                    }
                    if (rm.settings.maxParticipants > 0 && cnt >= rm.settings.maxParticipants) {
                        if (cb) cb(false, {}, "Room is full (" + std::to_string(cnt) + "/" + std::to_string(rm.settings.maxParticipants) + ")");
                        return;
                    }
                } else if (rm.status != OnlineTest::RoomStatus::Waiting &&
                           (rm.status != OnlineTest::RoomStatus::Running || rm.effectiveCompleted)) {
                    if (cb) cb(false, {}, "Test has already ended");
                    return;
                }
            } else {
                // Live Test: anyone (including sequential users on the same system) can join freely by name.
                if (rm.status != OnlineTest::RoomStatus::Waiting && rm.status != OnlineTest::RoomStatus::Running) {
                    if (cb) cb(false, {}, "Live test is no longer active");
                    return;
                }
            }

            std::string pid = existingPid.empty() ? genId("p_") : existingPid;
            std::string aid = existingAid.empty() ? genId("att_") : existingAid;
            std::string candName;
            bool renamed = false;
            std::string reqClean;
            if (!existingPid.empty() && !trimSpaces(existingName).empty()) {
                candName = trimSpaces(existingName);
                reqClean = candName;
            } else {
                resolveUniqueCandidateName(r.body, candidateName, existingPid, candName, renamed, reqClean);
            }
            std::string renamedMsg = renamed
                ? ("Name \"" + reqClean + "\" already exists — joined as \"" + candName + "\"")
                : std::string();

            OnlineTest::CandidateEntry ce;
            ce.participantId = pid;
            ce.attemptId = aid;
            ce.authUid = myUid;
            ce.name = candName;
            ce.status = OnlineTest::CandidateStatus::Waiting;
            ce.connected = true;

            auto bodyPtr = std::make_shared<std::string>(r.body);
            auto onJoinResp = [reqGen, cb, pid, aid, candName, renamed, reqClean, renamedMsg, rm, ce, roomId, bodyPtr](const FirebaseClient::Response& pr) {
                if (reqGen != g_sessionGen) return;
                if (!pr.ok) {
                    if (cb) cb(false, {}, formatErr(pr, "Failed to join live test", kOfflineJoin));
                    return;
                }
                ++g_sessionGen;
                g_st = ActiveState{};
                g_st.inRoom = true;
                g_st.isHost = false;
                g_st.examFinished = false;
                g_st.myParticipantId = pid;
                g_st.myAttemptId = aid;
                g_st.myName = candName;
                g_st.nameAdjusted = renamed;
                g_st.requestedName = reqClean;
                g_st.nameAdjustedMsg = renamedMsg;
                g_st.room = rm;
                g_roomEtag.clear();
                g_pollInFlight = false;
                g_pollT = 0.f;
                g_hbT = 0.f;
                parseRoomSnapshot(roomId, *bodyPtr, false);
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
            };
            const std::string partPath = "AnywhereTests/rooms/" + roomId + "/participants/" + pid;
            if (!existingPid.empty()) {
                // Non-host reconnect: PATCH only connected/lastSeen so existing status/ready/progress are preserved.
                FirebaseClient::rtdbPatchAsync(partPath,
                                               "{\"connected\":true,\"lastSeen\":{\".sv\":\"timestamp\"}}",
                                               std::move(onJoinResp));
            } else {
                FirebaseClient::rtdbPutAsync(partPath,
                                             OnlineTest::candidateToJson(ce),
                                             std::move(onJoinResp));
            }
        });
    });
}

void openRoomForReview(const std::string& roomId,
                       std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb) {
    static constexpr const char* kOfflineReview = "No internet connection. Please connect to view review.";
    maybeSyncServerClock();
    const uint64_t reqGen = g_sessionGen;
    FirebaseClient::ensureAnonymousAuthAsync([=](bool authOk, const std::string& uid, const std::string&) {
        if (reqGen != g_sessionGen) return;
        if (!authOk && FirebaseClient::authIsNetworkError()) {
            if (cb) cb(false, {}, kOfflineReview);
            return;
        }
        FirebaseClient::rtdbGetAsync("AnywhereTests/rooms/" + roomId, [=](const FirebaseClient::Response& r) {
            if (reqGen != g_sessionGen) return;
            if (!r.ok || r.body.empty() || r.body == "null") {
                if (cb) cb(false, {}, r.ok ? "Room not found or expired" : formatErr(r, "Room not found or expired", kOfflineReview));
                return;
            }
            OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(roomId, r.body);
            int64_t nowMs = FirebaseClient::serverNowMs();
            const bool clockOk = FirebaseClient::serverOffsetSynced() && nowMs > 1000000000000LL;
            if (clockOk && rm.createdAtMs > 0 && nowMs - rm.createdAtMs > 24LL * 3600LL * 1000LL) {
                if (cb) cb(false, {}, "Room has expired (older than 24 hours)");
                return;
            }
            if (rm.status == OnlineTest::RoomStatus::Cancelled || rm.status == OnlineTest::RoomStatus::Expired) {
                if (cb) cb(false, {}, std::string("Room is ") + OnlineTest::roomStatusLabel(rm.status));
                return;
            }
            std::string myUid = !uid.empty() ? uid : FirebaseClient::authUid();
            OnlineTest::analyzeRoomMembership(r.body, myUid, clockOk ? nowMs : 0, rm);
            if (!rm.iJoined) {
                if (cb) cb(false, {}, "Only participants who joined this room can review it");
                return;
            }
            ++g_sessionGen;
            g_st = ActiveState{};
            g_st.inRoom = true;
            g_st.isHost = (!rm.ownerId.empty() && rm.ownerId == myUid);
            g_st.examFinished = true;
            g_st.flowStarted = true;
            g_st.room = rm;
            g_roomEtag = r.etag;
            g_pollInFlight = false;
            g_pollT = 0.f;
            g_hbT = 0.f;
            parseRoomSnapshot(roomId, r.body, false);
            for (const auto& c : g_st.candidates) {
                if (!myUid.empty() && c.authUid == myUid) {
                    if (g_st.myParticipantId.empty() || c.status == OnlineTest::CandidateStatus::Completed || c.hasReview) {
                        g_st.myParticipantId = c.participantId;
                        g_st.myAttemptId = c.attemptId;
                        g_st.myName = c.name;
                    }
                }
            }
            if (cb) cb(true, g_st.room, "");
        });
    });
}

void openLiveAnalysis(const std::string& roomId,
                      std::function<void(bool ok, const OnlineTest::RoomInfo&, const std::string& err)> cb) {
    static constexpr const char* kOfflineAnalysis = "No internet connection. Please connect to view live analysis.";
    maybeSyncServerClock();
    const uint64_t reqGen = g_sessionGen;
    FirebaseClient::ensureAnonymousAuthAsync([=](bool authOk, const std::string& uid, const std::string&) {
        if (reqGen != g_sessionGen) return;
        if (!authOk && FirebaseClient::authIsNetworkError()) {
            if (cb) cb(false, {}, kOfflineAnalysis);
            return;
        }
        FirebaseClient::rtdbGetAsync("AnywhereTests/rooms/" + roomId, [=](const FirebaseClient::Response& r) {
            if (reqGen != g_sessionGen) return;
            if (!r.ok || r.body.empty() || r.body == "null") {
                if (cb) cb(false, {}, r.ok ? "Live test not found or expired" : formatErr(r, "Live test not found or expired", kOfflineAnalysis));
                return;
            }
            OnlineTest::RoomInfo rm = OnlineTest::parseRoomJson(roomId, r.body);
            int64_t nowMs = FirebaseClient::serverNowMs();
            const bool clockOk = FirebaseClient::serverOffsetSynced() && nowMs > 1000000000000LL;
            if (clockOk && rm.createdAtMs > 0 && nowMs - rm.createdAtMs > 24LL * 3600LL * 1000LL) {
                if (cb) cb(false, {}, "Live test has expired (older than 24 hours)");
                return;
            }
            if (rm.status == OnlineTest::RoomStatus::Cancelled || rm.status == OnlineTest::RoomStatus::Expired) {
                if (cb) cb(false, {}, std::string("Live test is ") + OnlineTest::roomStatusLabel(rm.status));
                return;
            }
            std::string myUid = !uid.empty() ? uid : FirebaseClient::authUid();
            if (rm.settings.roomMode != "live" || rm.ownerId.empty() || rm.ownerId != myUid) {
                if (cb) cb(false, {}, "Analysis dashboard is only available to the Live Test creator");
                return;
            }
            rm.isCreator = true;
            ++g_sessionGen;
            g_st = ActiveState{};
            g_st.inRoom = true;
            g_st.isHost = true;
            g_st.examFinished = true;
            g_st.flowStarted = true;
            g_st.myName = rm.hostName;
            g_st.room = rm;
            g_roomEtag = r.etag;
            g_pollInFlight = false;
            g_pollT = 0.f;
            g_hbT = 0.f;
            parseRoomSnapshot(roomId, r.body, false);
            sendHeartbeat();
            if (cb) cb(true, g_st.room, "");
        });
    });
}

void leaveRoom() {
    if (!g_st.inRoom || g_st.room.roomId.empty()) { reset(); return; }
    std::string base = "AnywhereTests/rooms/" + g_st.room.roomId;
    if (g_st.room.status != OnlineTest::RoomStatus::Completed &&
        g_st.room.status != OnlineTest::RoomStatus::Cancelled &&
        g_st.room.status != OnlineTest::RoomStatus::Expired &&
        !g_st.room.effectiveCompleted) {
        if (g_st.isHost) {
            if (g_st.room.status == OnlineTest::RoomStatus::Waiting) {
                FirebaseClient::rtdbPatchAsync(base, "{\"hostConnected\":false,\"hostOfflineSince\":{\".sv\":\"timestamp\"}}", {});
            } else {
                FirebaseClient::rtdbPatchAsync(base, "{\"hostConnected\":false}", {});
            }
        } else if (!g_st.myParticipantId.empty() && !g_st.examFinished) {
            if (g_st.room.status == OnlineTest::RoomStatus::Waiting) {
                FirebaseClient::rtdbDeleteAsync(base + "/participants/" + g_st.myParticipantId, {});
            } else {
                FirebaseClient::rtdbPatchAsync(base + "/participants/" + g_st.myParticipantId,
                                               "{\"connected\":false,\"status\":\"Disconnected\",\"lastSeen\":{\".sv\":\"timestamp\"}}", {});
            }
        }
    }
    reset();
}

void toggleReady() {
    if (!g_st.inRoom || g_st.isHost || g_st.myParticipantId.empty() || g_st.room.status != OnlineTest::RoomStatus::Waiting) return;
    bool cur = false;
    for (const auto& c : g_st.candidates) if (c.participantId == g_st.myParticipantId) cur = c.ready;
    bool next = !cur;
    std::string p = "{\"ready\":" + std::string(next ? "true" : "false") +
                    ",\"status\":" + qStr(next ? "Ready" : "Waiting") +
                    ",\"lastSeen\":{\".sv\":\"timestamp\"}}";
    const uint64_t gen = g_sessionGen;
    FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + g_st.room.roomId + "/participants/" + g_st.myParticipantId,
                                   p, [gen](const FirebaseClient::Response& r) {
        if (gen != g_sessionGen) return;
        if (!r.ok && r.isNetworkError) markActionOffline();
        else pollRoomNow();
    });
}

void startExam() {
    if (!g_st.inRoom || !g_st.isHost || g_st.room.status != OnlineTest::RoomStatus::Waiting) return;
    std::string rid = g_st.room.roomId;
    const uint64_t gen = g_sessionGen;
    FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + rid,
                                   "{\"status\":\"running\",\"startedAt\":{\".sv\":\"timestamp\"},\"hostLastSeen\":{\".sv\":\"timestamp\"}}",
                                   [gen](const FirebaseClient::Response& r) {
        if (gen != g_sessionGen) return;
        if (!r.ok && r.isNetworkError) markActionOffline();
        else pollRoomNow();
    });
}

void removeCandidate(const std::string& pid) {
    if (!g_st.inRoom || !g_st.isHost || pid.empty() || g_st.room.status != OnlineTest::RoomStatus::Waiting) return;
    const uint64_t gen = g_sessionGen;
    FirebaseClient::rtdbDeleteAsync("AnywhereTests/rooms/" + g_st.room.roomId + "/participants/" + pid,
                                    [gen](const FirebaseClient::Response& r) {
        if (gen != g_sessionGen) return;
        if (!r.ok && r.isNetworkError) markActionOffline();
        else pollRoomNow();
    });
}

void cancelRoom(std::function<void()> onDone) {
    if (!g_st.inRoom || !g_st.isHost) {
        if (onDone) onDone();
        return;
    }
    const uint64_t gen = g_sessionGen;
    std::string rid = g_st.room.roomId;
    FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + rid, "{\"status\":\"cancelled\"}",
                                   [gen, rid, onDone = std::move(onDone)](const FirebaseClient::Response& r) {
        if (gen == g_sessionGen && g_st.inRoom && g_st.room.roomId == rid) {
            if (r.ok) {
                g_st.room.status = OnlineTest::RoomStatus::Cancelled;
                g_st.statusBanner = (g_st.room.settings.roomMode == "live")
                                        ? "Live Test ended by Creator."
                                        : "Room cancelled by Host.";
                g_lastNormalBanner = g_st.statusBanner;
            } else if (r.isNetworkError) {
                g_localOffline = true;
                g_st.statusBanner = "No internet connection. Failed to cancel room.";
            } else {
                g_st.statusBanner = "Failed to cancel room (" + (r.error.empty() ? "network error" : r.error) + ").";
            }
            ++g_st.revision;
        }
        if (onDone) onDone();
    });
}

void updatePreTestSettings(const OnlineTest::TestSettings& ts) {
    if (!g_st.inRoom || !g_st.isHost || g_st.room.status != OnlineTest::RoomStatus::Waiting) return;
    g_st.room.settings = ts;
    const uint64_t gen = g_sessionGen;
    FirebaseClient::rtdbPutAsync("AnywhereTests/rooms/" + g_st.room.roomId + "/testSettings",
                                 OnlineTest::settingsToJson(ts),
                                 [gen](const FirebaseClient::Response& r) {
        if (gen != g_sessionGen) return;
        if (!r.ok && r.isNetworkError) markActionOffline();
        else pollRoomNow();
    });
}

void notifyExamLaunched() {
    if (!g_st.inRoom || g_st.myParticipantId.empty()) return;
    FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + g_st.room.roomId + "/participants/" + g_st.myParticipantId,
                                   "{\"status\":\"Typing\",\"connected\":true,\"liveWpm\":0,\"liveAcc\":100,"
                                   "\"liveSession\":" + std::to_string(g_st.currentSession + 1) + ","
                                   "\"liveProgressPct\":0,\"liveErrors\":0,\"liveTyped\":\"\","
                                   "\"lastSeen\":{\".sv\":\"timestamp\"}}", {});
}

void sendLiveProgress(int netWpm, int accPct, float progressPct, int keysErr, const std::string& liveTyped) {
    if (!g_st.inRoom || g_st.myParticipantId.empty() || g_st.examFinished) return;
    const int64_t nowT = steadyNowMs();
    if (g_lastProgMs != 0 && nowT - g_lastProgMs < 700) return;  // throttle FIRST before hashing/copying
    size_t len = liveTyped.size();
    if (len > 6000) {
        len = 6000;
        while (len > 0 && ((unsigned char)liveTyped[len] & 0xC0) == 0x80) --len;
    }
    const std::string_view slice(liveTyped.data(), len);
    const size_t hsh = std::hash<std::string_view>{}(slice) ^
                       ((size_t)netWpm * 31u + (size_t)accPct * 131u + (size_t)keysErr * 7u);
    if (hsh == g_lastProgHash) return;  // nothing changed
    g_lastProgMs = nowT;
    g_lastProgHash = hsh;
    const float safePct = std::isfinite(progressPct) ? std::clamp(progressPct, 0.f, 1.f) : 0.f;
    std::string typed(slice);
    std::string patch = "{\"status\":\"Typing\",\"liveWpm\":" + std::to_string(netWpm) +
                        ",\"liveAcc\":" + std::to_string(accPct) +
                        ",\"liveProgressPct\":" + std::to_string(safeLround(safePct * 100.f)) +
                        ",\"liveErrors\":" + std::to_string(keysErr) +
                        ",\"liveTyped\":" + "\"" + FirebaseClient::jsonEscape(typed) + "\"" +
                        ",\"lastSeen\":{\".sv\":\"timestamp\"}}";
    if (g_progInFlight) {
        g_progPending = true;
        g_progPendingRid = g_st.room.roomId;
        g_progPendingPid = g_st.myParticipantId;
        g_progPendingPatch = std::move(patch);
        return;
    }
    dispatchLiveProgressPatch(g_st.room.roomId, g_st.myParticipantId, patch, g_sessionGen);
}

namespace {
void patchParticipantAfterResult(const std::string& rid, const std::string& pid,
                                 const std::string& partPatch, uint64_t gen) {
    // Chain participants/ PATCH only after results/ PUT succeeds (or is verified server-side).
    FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + rid + "/participants/" + pid, partPatch,
                                   [gen](const FirebaseClient::Response& pr) {
        if (gen != g_sessionGen) return;
        if (!pr.ok) {
            if (pr.isNetworkError) {
                g_localOffline = true;
                g_st.statusBanner = "Saved result, but no internet connection for status update.";
            } else {
                g_st.statusBanner = "Saved result, but status update failed (" +
                                    (pr.error.empty() ? "network error" : pr.error) + ").";
            }
            ++g_st.revision;
        }
        pollRoomNow();
    });
}

void reportResultSaveError(uint64_t gen, const std::string& err) {
    if (gen != g_sessionGen) return;
    if (err.find("No internet") != std::string::npos) {
        g_localOffline = true;
        g_st.statusBanner = "No internet connection. Failed to save test result.";
    } else {
        g_st.statusBanner = "Failed to save test result (" + (err.empty() ? "network error" : err) + ").";
    }
    ++g_st.revision;
}

void scheduleResultRetry(const std::string& rid, const std::string& key, const std::string& rJson,
                         const std::string& pid, const std::string& partPatch, uint64_t gen, int retriesLeft) {
    PendingResultRetry rt;
    rt.delaySec = (retriesLeft >= 2) ? 0.8f : 1.8f;
    rt.rid = rid;
    rt.key = key;
    rt.rJson = rJson;
    rt.pid = pid;
    rt.partPatch = partPatch;
    rt.gen = gen;
    rt.retriesLeft = retriesLeft - 1;
    g_resultRetries.push_back(std::move(rt));
}

void putResultWithRetry(const std::string& rid, const std::string& key, const std::string& rJson,
                        const std::string& pid, const std::string& partPatch, uint64_t gen, int retriesLeft) {
    FirebaseClient::rtdbPutAsync("AnywhereTests/rooms/" + rid + "/results/" + key, rJson,
                                 [rid, key, rJson, pid, partPatch, gen, retriesLeft](const FirebaseClient::Response& rr) {
        if (gen != g_sessionGen) return;
        if (!rr.ok) {
            if (rr.httpCode == 401 || rr.httpCode == 403) {
                // PUT #1 may have already succeeded server-side (write-once rules reject overwrites with 401/403).
                std::string putErr = rr.error;
                FirebaseClient::rtdbGetAsync("AnywhereTests/rooms/" + rid + "/results/" + key,
                                             [rid, key, rJson, pid, partPatch, gen, retriesLeft, putErr](const FirebaseClient::Response& gr) {
                    if (gen != g_sessionGen) return;
                    if (gr.ok && !gr.body.empty() && gr.body != "null") {
                        patchParticipantAfterResult(rid, pid, partPatch, gen);
                        return;
                    }
                    if (retriesLeft > 0) {
                        scheduleResultRetry(rid, key, rJson, pid, partPatch, gen, retriesLeft);
                    } else {
                        reportResultSaveError(gen, putErr);
                    }
                });
                return;
            }
            if (retriesLeft > 0) {
                scheduleResultRetry(rid, key, rJson, pid, partPatch, gen, retriesLeft);
            } else {
                reportResultSaveError(gen, rr.error);
            }
            return;
        }
        patchParticipantAfterResult(rid, pid, partPatch, gen);
    });
}
}  // namespace

void submitFinalResult(const TypingBackend::SessionResult& sr, const std::string& finishReason) {
    if (!g_st.inRoom || g_st.myParticipantId.empty()) return;
    const int total = OnlineTest::sessionCount(g_st.room.settings);
    const int idx = std::clamp(g_st.currentSession, 0, total - 1);
    const bool last = (idx + 1 >= total);
    g_st.launchPending = false;
    if (last) g_st.examFinished = true;
    g_lastProgHash = 0;
    g_lastProgMs = 0;
    g_progPending = false;
    g_progPendingRid.clear();
    g_progPendingPid.clear();
    g_progPendingPatch.clear();
    const uint64_t gen = g_sessionGen;
    std::string rid = g_st.room.roomId, pid = g_st.myParticipantId, aid = g_st.myAttemptId;
    OnlineTest::CandidateEntry ce;
    ce.participantId = pid;
    ce.attemptId = aid;
    ce.authUid = FirebaseClient::authUid();
    ce.name = g_st.myName;
    ce.finishReason = finishReason;

    const std::string key = (idx == 0) ? aid : aid + "_s" + std::to_string(idx + 1);
    std::string rJson = OnlineTest::resultRecordToJson(ce, sr, idx);
    std::string partPatch = std::string("{\"status\":\"") + (last ? "Completed" : "Break") +
                            "\",\"liveWpm\":" + std::to_string(safeLround(sr.netWpm)) +
                            ",\"liveAcc\":" + std::to_string(safeLround(sr.accuracy)) +
                            ",\"liveProgressPct\":100,\"liveErrors\":" + std::to_string(sr.keysError) +
                            ",\"liveTyped\":\"\",\"lastSeen\":{\".sv\":\"timestamp\"}}";
    putResultWithRetry(rid, key, rJson, pid, partPatch, gen, 2);
}

void markExamQuit() {
    if (!g_st.inRoom || g_st.myParticipantId.empty()) return;
    g_st.launchPending = false;
    g_st.flowStarted = true;
    g_st.examFinished = true;
    FirebaseClient::rtdbPatchAsync("AnywhereTests/rooms/" + g_st.room.roomId + "/participants/" + g_st.myParticipantId,
                                   "{\"connected\":false,\"status\":\"Disconnected\",\"liveTyped\":\"\",\"lastSeen\":{\".sv\":\"timestamp\"}}", {});
}

}  // namespace AnywhereOnlineTest
