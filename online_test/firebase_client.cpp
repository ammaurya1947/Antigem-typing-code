#include "firebase_client.hpp"

#include <SDL3/SDL.h>
#include <curl/curl.h>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <utility>

namespace FirebaseClient {
namespace {

std::mutex gCfgMtx;
Config gConfig{
    "AIzaSyDW7Q48NdAdTLhc8E5iTrteeI7fmEPwnI8",
    "typing-maestro-antigem.firebaseapp.com",
    "https://typing-maestro-antigem-default-rtdb.firebaseio.com",
    "typing-maestro-antigem",
    "typing-maestro-antigem.firebasestorage.app",
    "140219220662",
    "1:140219220662:web:2f3434ce3565607b2adc17",
    ""
};
std::string gAuthBaseOverride; // empty -> production googleapis URLs

std::once_flag gCurlInitOnce;
std::atomic<bool> gShuttingDown{false};
std::atomic<int> gActiveWorkers{0};

std::mutex gAuthMtx;
std::string gUid;
std::string gFallbackUid;
std::string gIdToken;
std::string gRefreshToken;
std::string gAuthErr;
int64_t     gTokenExpiryEpochSec = 0;
bool        gAuthLoaded = false;
bool        gUsingRealAuth = false;
bool        gAuthInFlight = false;

std::atomic<int64_t> gServerOffsetMs{0};
std::atomic<bool> gServerOffsetSynced{false};

struct PendingResult {
    Callback cb;
    Response resp;
};
struct PendingVoidCb {
    std::function<void()> fn;
};
std::mutex gDoneMtx;
std::vector<PendingResult> gDone;
std::vector<PendingVoidCb> gVoidDone;

void enqueueMain(std::function<void()> fn) {
    if (!fn || gShuttingDown.load()) return;
    std::lock_guard<std::mutex> lk(gDoneMtx);
    gVoidDone.push_back(PendingVoidCb{std::move(fn)});
}

size_t writeBodyCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

size_t headerLineCb(char* buffer, size_t size, size_t nitems, void* userdata) {
    size_t total = size * nitems;
    auto* etagOut = static_cast<std::string*>(userdata);
    std::string line(buffer, total);
    if (line.size() > 5) {
        std::string low = line.substr(0, 5);
        for (char& c : low) c = (char)std::tolower((unsigned char)c);
        if (low == "etag:") {
            std::string v = line.substr(5);
            while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
            while (!v.empty() && (v.back() == '\r' || v.back() == '\n' || v.back() == ' ')) v.pop_back();
            *etagOut = v;
        }
    }
    return total;
}

std::string randomHex(size_t n) {
    static std::mt19937_64 rng((uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count() ^
                               (uint64_t)(uintptr_t)&rng);
    static const char* hx = "0123456789abcdef";
    std::string out;
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) out.push_back(hx[rng() & 0xF]);
    return out;
}

std::string authCachePath() {
    char* pref = SDL_GetPrefPath("TypingMaestro", "Auth");
    if (!pref) return {};
    std::string p = std::string(pref) + "anon_auth.dat";
    SDL_free(pref);
    return p;
}

void loadCachedAuthLocked(const std::string& projectId) {
    if (gAuthLoaded) return;
    gAuthLoaded = true;
    std::string p = authCachePath();
    std::string cachedProject;
    if (!p.empty()) {
        std::ifstream f(p);
        if (f.is_open()) {
            std::getline(f, gFallbackUid);
            std::getline(f, gUid);
            std::getline(f, gRefreshToken);
            std::getline(f, cachedProject);
        }
    }
    // Discard cached UID/refresh token when shifting to a different Firebase project.
    bool projectChanged = (!cachedProject.empty() || !gUid.empty() || !gRefreshToken.empty()) &&
                          (cachedProject != projectId);
    if (projectChanged) {
        gUid.clear();
        gRefreshToken.clear();
    }
    if (gFallbackUid.empty()) {
        gFallbackUid = "tm_" + randomHex(20);
    }
    if ((projectChanged || cachedProject.empty()) && !p.empty()) {
        std::ofstream f(p, std::ios::trunc);
        if (f.is_open()) f << gFallbackUid << "\n" << gUid << "\n" << gRefreshToken << "\n" << projectId << "\n";
    }
}

void saveCachedAuthLocked(const std::string& projectId) {
    std::string p = authCachePath();
    if (p.empty()) return;
    std::ofstream f(p, std::ios::trunc);
    if (f.is_open()) {
        f << gFallbackUid << "\n" << gUid << "\n" << gRefreshToken << "\n" << projectId << "\n";
    }
}

Response performRawHttp(const char* method, const std::string& url, const std::string& payload,
                        const std::string& reqEtag, bool wantsEtag, bool formUrlEncoded = false) {
    initialize();
    Response r;
    CURL* curl = curl_easy_init();
    if (!curl) {
        r.error = "Failed to initialize HTTP client";
        return r;
    }

    struct curl_slist* headers = nullptr;
    if (formUrlEncoded) {
        headers = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");
    } else {
        headers = curl_slist_append(headers, "Content-Type: application/json");
    }
    headers = curl_slist_append(headers, "Accept: application/json");
    if (wantsEtag) {
        headers = curl_slist_append(headers, "X-Firebase-ETag: true");
    }
    if (!reqEtag.empty()) {
        std::string h = "If-None-Match: " + reqEtag;
        headers = curl_slist_append(headers, h.c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeBodyCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &r.body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, headerLineCb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &r.etag);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    std::string mStr(method);
    if (mStr != "GET" && mStr != "DELETE" &&
        (!payload.empty() || mStr == "POST" || mStr == "PUT" || mStr == "PATCH")) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(payload.size()));
    }

    CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &r.httpCode);
    if (rc != CURLE_OK) {
        r.ok = false;
        r.error = curl_easy_strerror(rc);
    } else if (r.httpCode == 304) {
        r.ok = true;
        r.notModified = true;
    } else if (r.httpCode >= 200 && r.httpCode < 300) {
        r.ok = true;
    } else {
        r.ok = false;
        std::string apiErr = jsonGetString(r.body, "error");
        if (apiErr.empty()) {
            std::string errObj = jsonGetRaw(r.body, "error");
            if (!errObj.empty() && errObj[0] == '{') apiErr = jsonGetString(errObj, "message");
        }
        if (!apiErr.empty()) r.error = "HTTP " + std::to_string(r.httpCode) + ": " + apiErr;
        else r.error = "HTTP " + std::to_string(r.httpCode);
    }

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return r;
}

std::string urlEncodeParam(const std::string& v) {
    static const char* hx = "0123456789ABCDEF";
    std::string out;
    out.reserve(v.size());
    for (unsigned char c : v) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out.push_back((char)c);
        else {
            out.push_back('%');
            out.push_back(hx[(c >> 4) & 0xF]);
            out.push_back(hx[c & 0xF]);
        }
    }
    return out;
}

bool refreshOrSignUpSync() {
    Config cfg = config();
    std::string baseOverride;
    {
        std::lock_guard<std::mutex> lk(gCfgMtx);
        baseOverride = gAuthBaseOverride;
    }
    std::string curTok, curRef, curUid;
    int64_t exp = 0;
    {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        loadCachedAuthLocked(cfg.projectId);
        curTok = gIdToken;
        curRef = gRefreshToken;
        curUid = gUid;
        exp = gTokenExpiryEpochSec;
    }
    int64_t nowSec = localEpochMs() / 1000;
    if (!curTok.empty() && !curUid.empty() && exp > nowSec + 120) {
        return true;
    }

    // Try refreshing existing refreshToken first
    if (!curRef.empty() && !cfg.apiKey.empty()) {
        std::string refreshUrl = baseOverride.empty()
            ? ("https://securetoken.googleapis.com/v1/token?key=" + cfg.apiKey)
            : (baseOverride + "/v1/token?key=" + cfg.apiKey);
        std::string body = "grant_type=refresh_token&refresh_token=" + urlEncodeParam(curRef);
        Response rr = performRawHttp("POST", refreshUrl, body, "", false, true);
        if (rr.ok) {
            std::string tok = jsonGetString(rr.body, "id_token");
            if (tok.empty()) tok = jsonGetString(rr.body, "idToken");
            std::string ref = jsonGetString(rr.body, "refresh_token");
            if (ref.empty()) ref = jsonGetString(rr.body, "refreshToken");
            std::string uid = jsonGetString(rr.body, "user_id");
            if (uid.empty()) uid = jsonGetString(rr.body, "localId");
            int64_t expiresIn = std::max(300LL, jsonGetInt(rr.body, "expires_in", 3600));
            if (!tok.empty() && !uid.empty()) {
                std::lock_guard<std::mutex> lk(gAuthMtx);
                gIdToken = tok;
                if (!ref.empty()) gRefreshToken = ref;
                gUid = uid;
                gTokenExpiryEpochSec = localEpochMs() / 1000 + expiresIn;
                gUsingRealAuth = true;
                gAuthErr.clear();
                saveCachedAuthLocked(cfg.projectId);
                return true;
            }
        }
    }

    // Fresh Anonymous Sign-Up via Firebase Identity Toolkit REST API
    std::string signUpUrl = baseOverride.empty()
        ? ("https://identitytoolkit.googleapis.com/v1/accounts:signUp?key=" + cfg.apiKey)
        : (baseOverride + "/v1/accounts:signUp?key=" + cfg.apiKey);
    Response rs = performRawHttp("POST", signUpUrl, "{\"returnSecureToken\":true}", "", false, false);
    if (rs.ok) {
        std::string tok = jsonGetString(rs.body, "idToken");
        std::string ref = jsonGetString(rs.body, "refreshToken");
        std::string uid = jsonGetString(rs.body, "localId");
        int64_t expiresIn = std::max(300LL, jsonGetInt(rs.body, "expiresIn", 3600));
        if (!tok.empty() && !uid.empty()) {
            std::lock_guard<std::mutex> lk(gAuthMtx);
            gIdToken = tok;
            gRefreshToken = ref;
            gUid = uid;
            gTokenExpiryEpochSec = localEpochMs() / 1000 + expiresIn;
            gUsingRealAuth = true;
            gAuthErr.clear();
            saveCachedAuthLocked(cfg.projectId);
            return true;
        }
    }

    {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        loadCachedAuthLocked(cfg.projectId);
        gUsingRealAuth = false;
        gAuthErr = rs.error.empty() ? "Anonymous auth unavailable" : rs.error;
    }
    return false;
}

std::string buildRtdbUrl(const std::string& path) {
    Config cfg = config();
    std::string base = cfg.databaseURL;
    while (!base.empty() && base.back() == '/') base.pop_back();

    std::string p = path;
    while (!p.empty() && p.front() == '/') p.erase(p.begin());

    std::string query;
    size_t qpos = p.find('?');
    if (qpos != std::string::npos) {
        query = p.substr(qpos);
        p = p.substr(0, qpos);
    }
    while (!p.empty() && p.back() == '/') p.pop_back();

    std::string full = base + "/" + p;
    if (full.size() < 5 || full.compare(full.size() - 5, 5, ".json") != 0)
        full += ".json";

    std::string tok;
    {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        tok = gIdToken;
    }
    if (!tok.empty() && query.find("auth=") == std::string::npos) {
        query += (query.empty() ? "?auth=" : "&auth=") + urlEncodeParam(tok);
    }
    return full + query;
}

Response performHttp(const char* method, const std::string& path, const std::string& payload,
                     const std::string& reqEtag = "", bool wantsEtag = false) {
    // Refresh anonymous token if nearing expiration
    {
        bool needRefresh = false;
        const std::string proj = config().projectId;
        {
            std::lock_guard<std::mutex> lk(gAuthMtx);
            loadCachedAuthLocked(proj);
            int64_t nowSec = localEpochMs() / 1000;
            if (!gIdToken.empty() && gTokenExpiryEpochSec <= nowSec + 60) needRefresh = true;
        }
        if (needRefresh) refreshOrSignUpSync();
    }
    Response r = performRawHttp(method, buildRtdbUrl(path), payload, reqEtag, wantsEtag, false);
    if (!r.ok && r.httpCode == 401) {
        if (refreshOrSignUpSync()) {
            r = performRawHttp(method, buildRtdbUrl(path), payload, reqEtag, wantsEtag, false);
        }
    }
    return r;
}

void spawnAsync(const char* method, const std::string& path, const std::string& payload,
                const std::string& reqEtag, bool wantsEtag, Callback cb) {
    if (gShuttingDown.load()) return;
    std::string m = method;
    gActiveWorkers.fetch_add(1);
    std::thread([m, path, payload, reqEtag, wantsEtag, cb = std::move(cb)]() mutable {
        Response resp = performHttp(m.c_str(), path, payload, reqEtag, wantsEtag);
        if (!gShuttingDown.load() && cb) {
            std::lock_guard<std::mutex> lk(gDoneMtx);
            gDone.push_back(PendingResult{std::move(cb), std::move(resp)});
        }
        gActiveWorkers.fetch_sub(1);
    }).detach();
}

size_t skipWs(const std::string& s, size_t i) {
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    return i;
}

bool readJsonString(const std::string& s, size_t& i, std::string& out) {
    out.clear();
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    while (i < s.size()) {
        char c = s[i++];
        if (c == '"') return true;
        if (c == '\\' && i < s.size()) {
            char e = s[i++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                    if (i + 4 <= s.size()) {
                        unsigned cp = static_cast<unsigned>(std::strtoul(s.substr(i, 4).c_str(), nullptr, 16));
                        i += 4;
                        if (cp < 0x80) out.push_back(static_cast<char>(cp));
                        else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                    }
                    break;
                default: out.push_back(e); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

size_t skipJsonValue(const std::string& s, size_t i) {
    i = skipWs(s, i);
    if (i >= s.size()) return i;
    if (s[i] == '"') {
        std::string tmp;
        readJsonString(s, i, tmp);
        return i;
    }
    if (s[i] == '{' || s[i] == '[') {
        char openCh = s[i], closeCh = (openCh == '{') ? '}' : ']';
        int depth = 1;
        ++i;
        while (i < s.size() && depth > 0) {
            if (s[i] == '"') {
                std::string tmp;
                readJsonString(s, i, tmp);
            } else {
                if (s[i] == openCh) ++depth;
                else if (s[i] == closeCh) --depth;
                ++i;
            }
        }
        return i;
    }
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']' &&
           !std::isspace(static_cast<unsigned char>(s[i]))) {
        ++i;
    }
    return i;
}

}  // namespace

void initialize() {
    std::call_once(gCurlInitOnce, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        if (const char* envUrl = std::getenv("TM_FIREBASE_DB_URL")) {
            if (*envUrl) setDatabaseUrl(envUrl);
        }
        if (const char* envAuth = std::getenv("TM_FIREBASE_AUTH_URL")) {
            if (*envAuth) setAuthEndpointBase(envAuth);
        }
        const std::string proj = config().projectId;
        std::lock_guard<std::mutex> lk(gAuthMtx);
        loadCachedAuthLocked(proj);
    });
    gShuttingDown.store(false);
}

void shutdown() {
    gShuttingDown.store(true);
    for (int waitMs = 0; gActiveWorkers.load() > 0 && waitMs < 1000; waitMs += 10) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::lock_guard<std::mutex> lk(gDoneMtx);
    gDone.clear();
    gVoidDone.clear();
}

Config config() {
    std::lock_guard<std::mutex> lk(gCfgMtx);
    return gConfig;
}

void setDatabaseUrl(const std::string& url) {
    std::lock_guard<std::mutex> lk(gCfgMtx);
    gConfig.databaseURL = url;
}

void setAuthEndpointBase(const std::string& url) {
    std::lock_guard<std::mutex> lk(gCfgMtx);
    gAuthBaseOverride = url;
    std::lock_guard<std::mutex> alk(gAuthMtx);
    gIdToken.clear();
    gRefreshToken.clear();
    gTokenExpiryEpochSec = 0;
}

int64_t localEpochMs() {
    return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

bool serverOffsetSynced() { return gServerOffsetSynced.load(); }
int64_t serverOffsetMs() { return gServerOffsetMs.load(); }
int64_t serverNowMs() { return localEpochMs() + gServerOffsetMs.load(); }

bool authReady() {
    const std::string proj = config().projectId;
    std::lock_guard<std::mutex> lk(gAuthMtx);
    loadCachedAuthLocked(proj);
    return !gUid.empty() || !gFallbackUid.empty();
}

bool usingRealFirebaseAuth() {
    std::lock_guard<std::mutex> lk(gAuthMtx);
    return gUsingRealAuth && !gIdToken.empty();
}

std::string authUid() {
    const std::string proj = config().projectId;
    std::lock_guard<std::mutex> lk(gAuthMtx);
    loadCachedAuthLocked(proj);
    return !gUid.empty() ? gUid : gFallbackUid;
}

std::string authToken() {
    std::lock_guard<std::mutex> lk(gAuthMtx);
    return gIdToken;
}

std::string authError() {
    std::lock_guard<std::mutex> lk(gAuthMtx);
    return gAuthErr;
}

bool ensureAnonymousAuthSync() {
    initialize();
    return refreshOrSignUpSync();
}

void ensureAnonymousAuthAsync(std::function<void(bool ok, const std::string& uid, const std::string& err)> cb) {
    initialize();
    {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        if (gAuthInFlight && !cb) return;
        gAuthInFlight = true;
    }
    if (gShuttingDown.load()) return;
    gActiveWorkers.fetch_add(1);
    std::thread([cb = std::move(cb)]() mutable {
        bool ok = refreshOrSignUpSync();
        std::string uid = authUid();
        std::string err = authError();
        {
            std::lock_guard<std::mutex> lk(gAuthMtx);
            gAuthInFlight = false;
        }
        if (cb) enqueueMain([cb = std::move(cb), ok, uid, err]() { cb(ok, uid, err); });
        gActiveWorkers.fetch_sub(1);
    }).detach();
}

void syncServerTimeOffsetAsync(std::function<void(bool ok, int64_t offsetMs)> cb) {
    initialize();
    if (gShuttingDown.load()) return;
    gActiveWorkers.fetch_add(1);
    std::thread([cb = std::move(cb)]() mutable {
        std::string uid = authUid();
        int64_t t0 = localEpochMs();
        Response r = performHttp("PUT", "clockPing/" + uid, "{\"ts\":{\".sv\":\"timestamp\"}}");
        int64_t t1 = localEpochMs();
        bool ok = false;
        int64_t off = gServerOffsetMs.load();
        if (r.ok) {
            int64_t srv = (int64_t)jsonGetInt(r.body, "ts", 0);
            if (srv > 1000000000000LL) {
                int64_t mid = t0 + (t1 - t0) / 2;
                off = srv - mid;
                gServerOffsetMs.store(off);
                gServerOffsetSynced.store(true);
                ok = true;
            }
        }
        if (cb) enqueueMain([cb = std::move(cb), ok, off]() { cb(ok, off); });
        gActiveWorkers.fetch_sub(1);
    }).detach();
}

Response rtdbGet(const std::string& path) { return performHttp("GET", path, ""); }
Response rtdbGetWithEtag(const std::string& path, const std::string& etag) { return performHttp("GET", path, "", etag, true); }
Response rtdbPush(const std::string& path, const std::string& jsonPayload) { return performHttp("POST", path, jsonPayload); }
Response rtdbPut(const std::string& path, const std::string& jsonPayload) { return performHttp("PUT", path, jsonPayload); }
Response rtdbPatch(const std::string& path, const std::string& jsonPayload) { return performHttp("PATCH", path, jsonPayload); }
Response rtdbDelete(const std::string& path) { return performHttp("DELETE", path, ""); }

void rtdbGetAsync(const std::string& path, Callback cb) { spawnAsync("GET", path, "", "", false, std::move(cb)); }
void rtdbGetWithEtagAsync(const std::string& path, const std::string& etag, Callback cb) { spawnAsync("GET", path, "", etag, true, std::move(cb)); }
void rtdbPushAsync(const std::string& path, const std::string& jsonPayload, Callback cb) { spawnAsync("POST", path, jsonPayload, "", false, std::move(cb)); }
void rtdbPutAsync(const std::string& path, const std::string& jsonPayload, Callback cb) { spawnAsync("PUT", path, jsonPayload, "", false, std::move(cb)); }
void rtdbPatchAsync(const std::string& path, const std::string& jsonPayload, Callback cb) { spawnAsync("PATCH", path, jsonPayload, "", false, std::move(cb)); }
void rtdbDeleteAsync(const std::string& path, Callback cb) { spawnAsync("DELETE", path, "", "", false, std::move(cb)); }

void pollCallbacks() {
    std::vector<PendingResult> ready;
    std::vector<PendingVoidCb> vready;
    {
        std::lock_guard<std::mutex> lk(gDoneMtx);
        if (!gDone.empty()) ready.swap(gDone);
        if (!gVoidDone.empty()) vready.swap(gVoidDone);
    }
    for (auto& item : ready) {
        if (item.cb) item.cb(item.resp);
    }
    for (auto& v : vready) {
        if (v.fn) v.fn();
    }
}

std::vector<JsonEntry> parseJsonObjectEntries(const std::string& jsonObj) {
    std::vector<JsonEntry> entries;
    size_t i = skipWs(jsonObj, 0);
    if (i >= jsonObj.size() || jsonObj[i] != '{') return entries;
    ++i;
    while (i < jsonObj.size()) {
        i = skipWs(jsonObj, i);
        if (i >= jsonObj.size() || jsonObj[i] == '}') break;
        std::string key;
        if (!readJsonString(jsonObj, i, key)) break;
        i = skipWs(jsonObj, i);
        if (i >= jsonObj.size() || jsonObj[i] != ':') break;
        ++i;
        size_t valStart = skipWs(jsonObj, i);
        size_t valEnd = skipJsonValue(jsonObj, valStart);
        entries.push_back(JsonEntry{std::move(key), jsonObj.substr(valStart, valEnd - valStart)});
        i = skipWs(jsonObj, valEnd);
        if (i < jsonObj.size() && jsonObj[i] == ',') ++i;
    }
    return entries;
}

std::vector<std::string> parseJsonArrayItems(const std::string& jsonArr) {
    std::vector<std::string> items;
    size_t i = skipWs(jsonArr, 0);
    if (i >= jsonArr.size() || jsonArr[i] != '[') return items;
    ++i;
    while (i < jsonArr.size()) {
        i = skipWs(jsonArr, i);
        if (i >= jsonArr.size() || jsonArr[i] == ']') break;
        size_t valStart = i;
        size_t valEnd = skipJsonValue(jsonArr, valStart);
        items.push_back(jsonArr.substr(valStart, valEnd - valStart));
        i = skipWs(jsonArr, valEnd);
        if (i < jsonArr.size() && jsonArr[i] == ',') ++i;
    }
    return items;
}

std::string jsonGetRaw(const std::string& jsonObj, const std::string& key) {
    for (const auto& e : parseJsonObjectEntries(jsonObj)) {
        if (e.key == key) return e.rawJson;
    }
    return {};
}

std::string jsonGetString(const std::string& jsonObj, const std::string& key, const std::string& def) {
    for (const auto& e : parseJsonObjectEntries(jsonObj)) {
        if (e.key != key) continue;
        size_t i = 0;
        std::string val;
        if (readJsonString(e.rawJson, i, val)) return val;
    }
    return def;
}

bool jsonGetBool(const std::string& jsonObj, const std::string& key, bool def) {
    for (const auto& e : parseJsonObjectEntries(jsonObj)) {
        if (e.key != key) continue;
        if (e.rawJson == "true") return true;
        if (e.rawJson == "false") return false;
    }
    return def;
}

long long jsonGetInt(const std::string& jsonObj, const std::string& key, long long def) {
    for (const auto& e : parseJsonObjectEntries(jsonObj)) {
        if (e.key != key || e.rawJson.empty()) continue;
        if (e.rawJson[0] == '-' || std::isdigit(static_cast<unsigned char>(e.rawJson[0])))
            return std::atoll(e.rawJson.c_str());
    }
    return def;
}

double jsonGetDouble(const std::string& jsonObj, const std::string& key, double def) {
    for (const auto& e : parseJsonObjectEntries(jsonObj)) {
        if (e.key != key || e.rawJson.empty()) continue;
        if (e.rawJson[0] == '-' || std::isdigit(static_cast<unsigned char>(e.rawJson[0])))
            return std::atof(e.rawJson.c_str());
    }
    return def;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
                break;
        }
    }
    return out;
}

}  // namespace FirebaseClient
