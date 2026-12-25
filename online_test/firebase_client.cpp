#include "firebase_client.hpp"

#include <SDL3/SDL.h>
#include <curl/curl.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace FirebaseClient {
namespace {

constexpr size_t kWorkerCount = 3;
constexpr size_t kMaxHttpBodyBytes = 12u * 1024u * 1024u;  // 12 MB safety cap
constexpr size_t kMaxHeaderEtagBytes = 512u;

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
std::string gAuthBaseOverride;  // empty -> production googleapis URLs

std::once_flag gCurlInitOnce;
std::once_flag gCaBundleOnce;
std::string gCaBundlePath;
std::mutex gShareMtx;
CURLSH* gCurlShare = nullptr;
std::mutex gShareLockMtx[CURL_LOCK_DATA_LAST + 1];

std::atomic<bool> gShuttingDown{false};

std::mutex gPoolMtx;
std::condition_variable gPoolCv;
std::deque<std::function<void(CURL*)>> gJobs;
std::vector<std::thread> gWorkers;
bool gPoolStarted = false;

using AuthCb = std::function<void(bool ok, const std::string& uid, const std::string& err)>;

std::mutex gAuthMtx;
std::string gUid;
std::string gFallbackUid;
std::string gEffectiveUid;
std::string gIdToken;
std::string gRefreshToken;
std::string gAuthErr;
int64_t     gTokenExpiryEpochSec = 0;
bool        gAuthLoaded = false;
bool        gUsingRealAuth = false;
bool        gAuthInFlight = false;
std::vector<AuthCb> gAuthWaiters;
std::atomic<uint64_t> gUidVersion{0};
std::atomic<bool> gAuthReadyAtomic{false};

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

void curlShareLockCb(CURL*, curl_lock_data data, curl_lock_access, void*) {
    if (data >= 0 && data <= CURL_LOCK_DATA_LAST) {
        gShareLockMtx[data].lock();
    }
}

void curlShareUnlockCb(CURL*, curl_lock_data data, void*) {
    if (data >= 0 && data <= CURL_LOCK_DATA_LAST) {
        gShareLockMtx[data].unlock();
    }
}

void ensureCurlGlobals() {
    std::call_once(gCurlInitOnce, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        {
            std::lock_guard<std::mutex> slk(gShareMtx);
            gCurlShare = curl_share_init();
            if (gCurlShare) {
                curl_share_setopt(gCurlShare, CURLSHOPT_LOCKFUNC, curlShareLockCb);
                curl_share_setopt(gCurlShare, CURLSHOPT_UNLOCKFUNC, curlShareUnlockCb);
                curl_share_setopt(gCurlShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
                curl_share_setopt(gCurlShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
                curl_share_setopt(gCurlShare, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
            }
        }
        if (const char* envUrl = std::getenv("TM_FIREBASE_DB_URL")) {
            if (*envUrl) setDatabaseUrl(envUrl);
        }
        if (const char* envAuth = std::getenv("TM_FIREBASE_AUTH_URL")) {
            if (*envAuth) setAuthEndpointBase(envAuth);
        }
    });
}

// Android's /system/etc/security/cacerts does not reliably verify modern TLS
// chains with the bundled OpenSSL. Materialize the Mozilla CA bundle that ships
// with the app into internal storage and point libcurl at it. Falls back to the
// OS trust store when no bundled bundle is present (e.g. desktop builds).
const std::string& caBundlePath() {
    std::call_once(gCaBundleOnce, []() {
        char* pref = SDL_GetPrefPath("TypingMaestro", "Auth");
        if (!pref) return;
        std::string dest = std::string(pref) + "cacert.pem";
        SDL_free(pref);

        if (FILE* f = std::fopen(dest.c_str(), "rb")) {
            std::fseek(f, 0, SEEK_END);
            long sz = std::ftell(f);
            std::fclose(f);
            if (sz > 1024) {
                gCaBundlePath = dest;
                return;
            }
        }

        const char* candidates[] = {"cacert.pem", "assets/cacert.pem"};
        for (const char* src : candidates) {
            SDL_IOStream* io = SDL_IOFromFile(src, "rb");
            if (!io) continue;
            std::string data;
            char buf[8192];
            bool ok = true;
            for (;;) {
                size_t got = SDL_ReadIO(io, buf, sizeof(buf));
                if (got == 0) {
                    if (SDL_GetIOStatus(io) == SDL_IO_STATUS_ERROR) ok = false;
                    break;
                }
                if (data.size() + got > 4u * 1024u * 1024u) {
                    ok = false;
                    break;
                }
                data.append(buf, got);
            }
            SDL_CloseIO(io);
            if (!ok || data.size() <= 1024) continue;

            std::string tmp = dest + ".tmp";
            {
                std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
                if (!f.is_open()) continue;
                f.write(data.data(), static_cast<std::streamsize>(data.size()));
                f.flush();
                if (!f.good()) {
                    f.close();
                    std::remove(tmp.c_str());
                    continue;
                }
            }
            if (std::rename(tmp.c_str(), dest.c_str()) != 0) {
                std::remove(tmp.c_str());
                continue;
            }
            gCaBundlePath = dest;
            return;
        }
    });
    return gCaBundlePath;
}

void enqueueMain(std::function<void()> fn) {
    if (!fn || gShuttingDown.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(gDoneMtx);
    gVoidDone.push_back(PendingVoidCb{std::move(fn)});
}

int progressAbortCb(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return gShuttingDown.load(std::memory_order_relaxed) ? 1 : 0;
}

size_t writeBodyCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    if (nmemb != 0 && size > std::numeric_limits<size_t>::max() / nmemb) return 0;
    const size_t total = size * nmemb;
    auto* out = static_cast<std::string*>(userdata);
    if (out->size() >= kMaxHttpBodyBytes || total > kMaxHttpBodyBytes - out->size()) {
        return 0;  // Exceeded response size cap; libcurl aborts with CURLE_WRITE_ERROR
    }
    out->append(ptr, total);
    return total;
}

size_t headerLineCb(char* buffer, size_t size, size_t nitems, void* userdata) {
    if (nitems != 0 && size > std::numeric_limits<size_t>::max() / nitems) return 0;
    const size_t total = size * nitems;
    if (total > 5 &&
        std::tolower(static_cast<unsigned char>(buffer[0])) == 'e' &&
        std::tolower(static_cast<unsigned char>(buffer[1])) == 't' &&
        std::tolower(static_cast<unsigned char>(buffer[2])) == 'a' &&
        std::tolower(static_cast<unsigned char>(buffer[3])) == 'g' &&
        buffer[4] == ':') {
        size_t a = 5;
        while (a < total && (buffer[a] == ' ' || buffer[a] == '\t')) ++a;
        size_t b = total;
        while (b > a && (buffer[b - 1] == '\r' || buffer[b - 1] == '\n' ||
                         buffer[b - 1] == ' ' || buffer[b - 1] == '\t')) {
            --b;
        }
        auto* etagOut = static_cast<std::string*>(userdata);
        if (b - a <= kMaxHeaderEtagBytes) {
            etagOut->assign(buffer + a, b - a);
        }
    }
    return total;
}

std::string randomHex(size_t n) {
    thread_local std::mt19937_64 rng(
        (uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count() ^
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

void writeAuthCacheAtomic(const std::string& path,
                          const std::string& fallbackUid,
                          const std::string& uid,
                          const std::string& refreshToken,
                          const std::string& projectId) {
    if (path.empty()) return;
    std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f.is_open()) return;
        f << fallbackUid << "\n" << uid << "\n" << refreshToken << "\n" << projectId << "\n";
        f.flush();
        if (!f.good()) {
            f.close();
            std::remove(tmp.c_str());
            return;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
    }
}

void refreshEffectiveUidLocked() {
    gEffectiveUid = !gUid.empty() ? gUid : gFallbackUid;
    gAuthReadyAtomic.store(!gEffectiveUid.empty(), std::memory_order_release);
    uint64_t prev = gUidVersion.load(std::memory_order_relaxed);
    gUidVersion.store(prev + 1ULL, std::memory_order_release);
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
        writeAuthCacheAtomic(p, gFallbackUid, gUid, gRefreshToken, projectId);
    }
    refreshEffectiveUidLocked();
}

void saveCachedAuthLocked(const std::string& projectId) {
    std::string p = authCachePath();
    if (!p.empty()) {
        writeAuthCacheAtomic(p, gFallbackUid, gUid, gRefreshToken, projectId);
    }
    refreshEffectiveUidLocked();
}

bool parseHex4(const std::string& s, size_t i, unsigned& out) {
    if (i + 4 > s.size()) return false;
    unsigned v = 0;
    for (size_t k = 0; k < 4; ++k) {
        unsigned char c = static_cast<unsigned char>(s[i + k]);
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (c - '0');
        else if (c >= 'a' && c <= 'f') v |= (10u + (c - 'a'));
        else if (c >= 'A' && c <= 'F') v |= (10u + (c - 'A'));
        else return false;
    }
    out = v;
    return true;
}

void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.append("\xEF\xBF\xBD", 3);
    }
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
                case 'u': {
                    unsigned cp = 0;
                    if (!parseHex4(s, i, cp)) {
                        out.append("\xEF\xBF\xBD", 3);
                        break;
                    }
                    i += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        unsigned lo = 0;
                        if (i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u' &&
                            parseHex4(s, i + 2, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            i += 6;
                            unsigned combined = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                            appendUtf8(out, combined);
                        } else {
                            // Lone high surrogate -> replacement character U+FFFD
                            out.append("\xEF\xBF\xBD", 3);
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        // Lone low surrogate -> replacement character U+FFFD
                        out.append("\xEF\xBF\xBD", 3);
                    } else {
                        appendUtf8(out, cp);
                    }
                    break;
                }
                default: out.push_back(e); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

bool skipJsonStringInPlace(const std::string& s, size_t& i) {
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    while (i < s.size()) {
        char c = s[i++];
        if (c == '"') return true;
        if (c == '\\' && i < s.size()) ++i;
    }
    return false;
}

size_t skipJsonValue(const std::string& s, size_t i) {
    i = skipWs(s, i);
    if (i >= s.size()) return i;
    if (s[i] == '"') {
        skipJsonStringInPlace(s, i);
        return i;
    }
    if (s[i] == '{' || s[i] == '[') {
        char openCh = s[i], closeCh = (openCh == '{') ? '}' : ']';
        int depth = 1;
        ++i;
        while (i < s.size() && depth > 0) {
            if (s[i] == '"') {
                skipJsonStringInPlace(s, i);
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

bool parseLocaleSafeDouble(const char* p, size_t len, double& out) {
    if (len == 0) return false;
    size_t i = 0;
    bool neg = false;
    if (p[i] == '-') { neg = true; ++i; }
    else if (p[i] == '+') { ++i; }
    if (i >= len || !std::isdigit(static_cast<unsigned char>(p[i]))) return false;

    double val = 0.0;
    while (i < len && std::isdigit(static_cast<unsigned char>(p[i]))) {
        val = val * 10.0 + static_cast<double>(p[i] - '0');
        ++i;
    }
    if (i < len && p[i] == '.') {
        ++i;
        double frac = 0.0, scale = 0.1;
        size_t fdigits = 0;
        while (i < len && std::isdigit(static_cast<unsigned char>(p[i]))) {
            frac += static_cast<double>(p[i] - '0') * scale;
            scale *= 0.1;
            ++i;
            ++fdigits;
        }
        if (fdigits == 0) return false;
        val += frac;
    }
    int exp = 0;
    if (i < len && (p[i] == 'e' || p[i] == 'E')) {
        ++i;
        bool eneg = false;
        if (i < len && p[i] == '-') { eneg = true; ++i; }
        else if (i < len && p[i] == '+') { ++i; }
        if (i >= len || !std::isdigit(static_cast<unsigned char>(p[i]))) return false;
        while (i < len && std::isdigit(static_cast<unsigned char>(p[i]))) {
            if (exp < 10000) exp = exp * 10 + (p[i] - '0');
            ++i;
        }
        if (eneg) exp = -exp;
    }
    if (exp != 0) val *= std::pow(10.0, static_cast<double>(exp));
    if (!std::isfinite(val)) return false;
    out = neg ? -val : val;
    return true;
}

bool parseLocaleSafeInt(const std::string& raw, long long& out) {
    if (raw.empty()) return false;
    char* endp = nullptr;
    errno = 0;
    long long v = std::strtoll(raw.c_str(), &endp, 10);
    if (errno != 0 || endp == raw.c_str()) return false;
    out = v;
    return true;
}

// Single-pass object lookup returning raw value span without allocating a vector of all entries.
template <typename Fn>
bool scanJsonObject(const std::string& jsonObj, const std::string& key, Fn&& fn) {
    size_t i = skipWs(jsonObj, 0);
    if (i >= jsonObj.size() || jsonObj[i] != '{') return false;
    ++i;
    std::string k;
    while (i < jsonObj.size()) {
        i = skipWs(jsonObj, i);
        if (i >= jsonObj.size() || jsonObj[i] == '}') break;
        if (!readJsonString(jsonObj, i, k)) break;
        i = skipWs(jsonObj, i);
        if (i >= jsonObj.size() || jsonObj[i] != ':') break;
        ++i;
        size_t valStart = skipWs(jsonObj, i);
        size_t valEnd = skipJsonValue(jsonObj, valStart);
        if (k == key && fn(valStart, valEnd)) return true;
        i = skipWs(jsonObj, valEnd);
        if (i < jsonObj.size() && jsonObj[i] == ',') ++i;
    }
    return false;
}

const std::string* findEntryRaw(const std::vector<JsonEntry>& entries, const std::string& key) {
    for (const auto& e : entries) {
        if (e.key == key) return &e.rawJson;
    }
    return nullptr;
}

std::string entryAsString(const std::vector<JsonEntry>& entries, const std::string& key) {
    for (const auto& e : entries) {
        if (e.key != key) continue;
        size_t i = 0;
        std::string val;
        if (readJsonString(e.rawJson, i, val)) return val;
    }
    return {};
}

long long entryAsInt(const std::vector<JsonEntry>& entries, const std::string& key, long long def) {
    for (const auto& e : entries) {
        if (e.key != key || e.rawJson.empty()) continue;
        if (e.rawJson[0] == '-' || std::isdigit(static_cast<unsigned char>(e.rawJson[0]))) {
            long long v = 0;
            if (parseLocaleSafeInt(e.rawJson, v)) return v;
        }
    }
    return def;
}

std::string urlEncodeParam(const std::string& v) {
    static const char* hx = "0123456789ABCDEF";
    std::string out;
    out.reserve(v.size());
    for (unsigned char c : v) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hx[(c >> 4) & 0xF]);
            out.push_back(hx[c & 0xF]);
        }
    }
    return out;
}

Response performRawHttp(CURL* reusedCurl, const char* method, const std::string& url, const std::string& payload,
                        const std::string& reqEtag, bool wantsEtag, bool formUrlEncoded = false) {
    ensureCurlGlobals();
    Response r;
    if (gShuttingDown.load(std::memory_order_acquire)) {
        r.error = "HTTP client shutting down";
        return r;
    }

    const bool ownsCurl = (reusedCurl == nullptr);
    CURL* curl = ownsCurl ? curl_easy_init() : reusedCurl;
    if (!curl) {
        r.error = "Failed to initialize HTTP client";
        return r;
    }
    if (!ownsCurl) curl_easy_reset(curl);

    CURLSH* share = nullptr;
    {
        std::lock_guard<std::mutex> slk(gShareMtx);
        share = gCurlShare;
    }
    if (share) curl_easy_setopt(curl, CURLOPT_SHARE, share);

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
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progressAbortCb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, nullptr);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    const std::string& caPath = caBundlePath();
    if (!caPath.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, caPath.c_str());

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
        r.error = (rc == CURLE_WRITE_ERROR && r.body.size() >= kMaxHttpBodyBytes)
                      ? "HTTP response exceeded size limit"
                      : curl_easy_strerror(rc);
    } else if (r.httpCode == 304) {
        r.ok = true;
        r.notModified = true;
    } else if (r.httpCode >= 200 && r.httpCode < 300) {
        r.ok = true;
    } else {
        r.ok = false;
        std::string apiErr;
        if (!r.body.empty()) {
            auto entries = parseJsonObjectEntries(r.body);
            apiErr = entryAsString(entries, "error");
            if (apiErr.empty()) {
                if (const std::string* errObj = findEntryRaw(entries, "error")) {
                    if (!errObj->empty() && (*errObj)[0] == '{') {
                        apiErr = jsonGetString(*errObj, "message");
                    }
                }
            }
        }
        if (!apiErr.empty()) r.error = "HTTP " + std::to_string(r.httpCode) + ": " + apiErr;
        else r.error = "HTTP " + std::to_string(r.httpCode);
    }

    curl_slist_free_all(headers);
    if (ownsCurl) curl_easy_cleanup(curl);
    return r;
}

bool refreshOrSignUpSync(CURL* reusedCurl) {
    if (gShuttingDown.load(std::memory_order_acquire)) return false;
    Config cfg;
    std::string baseOverride;
    {
        std::lock_guard<std::mutex> lk(gCfgMtx);
        cfg = gConfig;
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
        Response rr = performRawHttp(reusedCurl, "POST", refreshUrl, body, "", false, true);
        if (rr.ok) {
            auto entries = parseJsonObjectEntries(rr.body);
            std::string tok = entryAsString(entries, "id_token");
            if (tok.empty()) tok = entryAsString(entries, "idToken");
            std::string ref = entryAsString(entries, "refresh_token");
            if (ref.empty()) ref = entryAsString(entries, "refreshToken");
            std::string uid = entryAsString(entries, "user_id");
            if (uid.empty()) uid = entryAsString(entries, "localId");
            int64_t expiresIn = std::max(300LL, entryAsInt(entries, "expires_in", 3600));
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

    if (gShuttingDown.load(std::memory_order_acquire)) return false;

    // Fresh Anonymous Sign-Up via Firebase Identity Toolkit REST API
    std::string signUpUrl = baseOverride.empty()
        ? ("https://identitytoolkit.googleapis.com/v1/accounts:signUp?key=" + cfg.apiKey)
        : (baseOverride + "/v1/accounts:signUp?key=" + cfg.apiKey);
    Response rs = performRawHttp(reusedCurl, "POST", signUpUrl, "{\"returnSecureToken\":true}", "", false, false);
    if (rs.ok) {
        auto entries = parseJsonObjectEntries(rs.body);
        std::string tok = entryAsString(entries, "idToken");
        std::string ref = entryAsString(entries, "refreshToken");
        std::string uid = entryAsString(entries, "localId");
        int64_t expiresIn = std::max(300LL, entryAsInt(entries, "expiresIn", 3600));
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

    // Strip optional trailing .json before segment encoding, then re-append.
    if (p.size() >= 5 && p.compare(p.size() - 5, 5, ".json") == 0) {
        p.erase(p.size() - 5);
    }

    std::string encodedPath;
    encodedPath.reserve(p.size() + 8);
    size_t pos = 0;
    while (pos < p.size()) {
        size_t slash = p.find('/', pos);
        size_t end = (slash == std::string::npos) ? p.size() : slash;
        if (end > pos) {
            if (!encodedPath.empty()) encodedPath.push_back('/');
            encodedPath += urlEncodeParam(p.substr(pos, end - pos));
        }
        if (slash == std::string::npos) break;
        pos = slash + 1;
    }

    std::string full = base + "/" + encodedPath + ".json";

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

Response performHttp(CURL* reusedCurl, const char* method, const std::string& path, const std::string& payload,
                     const std::string& reqEtag = "", bool wantsEtag = false) {
    if (gShuttingDown.load(std::memory_order_acquire)) {
        Response r;
        r.error = "HTTP client shutting down";
        return r;
    }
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
        if (needRefresh) refreshOrSignUpSync(reusedCurl);
    }
    Response r = performRawHttp(reusedCurl, method, buildRtdbUrl(path), payload, reqEtag, wantsEtag, false);
    if (!r.ok && r.httpCode == 401 && !gShuttingDown.load(std::memory_order_acquire)) {
        if (refreshOrSignUpSync(reusedCurl)) {
            r = performRawHttp(reusedCurl, method, buildRtdbUrl(path), payload, reqEtag, wantsEtag, false);
        }
    }
    return r;
}

void workerLoop() {
    ensureCurlGlobals();
    CURL* curl = curl_easy_init();
    for (;;) {
        std::function<void(CURL*)> job;
        {
            std::unique_lock<std::mutex> lk(gPoolMtx);
            gPoolCv.wait(lk, [] { return gShuttingDown.load(std::memory_order_acquire) || !gJobs.empty(); });
            if (gShuttingDown.load(std::memory_order_acquire) && gJobs.empty()) break;
            if (gJobs.empty()) continue;
            job = std::move(gJobs.front());
            gJobs.pop_front();
        }
        if (job && !gShuttingDown.load(std::memory_order_acquire)) {
            job(curl);
        }
    }
    if (curl) curl_easy_cleanup(curl);
}

void ensureWorkersLocked() {
    if (gPoolStarted) return;
    gPoolStarted = true;
    gWorkers.reserve(kWorkerCount);
    for (size_t i = 0; i < kWorkerCount; ++i) {
        gWorkers.emplace_back(workerLoop);
    }
}

bool enqueueJob(std::function<void(CURL*)> job) {
    if (!job || gShuttingDown.load(std::memory_order_acquire)) return false;
    {
        std::lock_guard<std::mutex> lk(gPoolMtx);
        if (gShuttingDown.load(std::memory_order_acquire)) return false;
        ensureWorkersLocked();
        gJobs.push_back(std::move(job));
    }
    gPoolCv.notify_one();
    return true;
}

void finishAuthWaiters(bool ok, const std::string& uid, const std::string& err) {
    std::vector<AuthCb> waiters;
    {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        gAuthInFlight = false;
        waiters.swap(gAuthWaiters);
    }
    if (waiters.empty() || gShuttingDown.load(std::memory_order_acquire)) return;
    enqueueMain([waiters = std::move(waiters), ok, uid, err]() {
        for (const auto& w : waiters) {
            if (w) w(ok, uid, err);
        }
    });
}

void spawnAsync(const char* method, const std::string& path, const std::string& payload,
                const std::string& reqEtag, bool wantsEtag, Callback cb) {
    if (gShuttingDown.load(std::memory_order_acquire)) return;
    std::string m = method;
    enqueueJob([m = std::move(m), path, payload, reqEtag, wantsEtag, cb = std::move(cb)](CURL* curl) mutable {
        Response resp = performHttp(curl, m.c_str(), path, payload, reqEtag, wantsEtag);
        if (!gShuttingDown.load(std::memory_order_acquire) && cb) {
            std::lock_guard<std::mutex> lk(gDoneMtx);
            gDone.push_back(PendingResult{std::move(cb), std::move(resp)});
        }
    });
}

}  // namespace

void initialize() {
    ensureCurlGlobals();
    const std::string proj = config().projectId;
    {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        loadCachedAuthLocked(proj);
    }
    std::lock_guard<std::mutex> plk(gPoolMtx);
    if (!gPoolStarted) {
        gShuttingDown.store(false, std::memory_order_release);
        ensureWorkersLocked();
    }
}

void shutdown() {
    gShuttingDown.store(true, std::memory_order_release);
    std::vector<std::thread> toJoin;
    {
        std::lock_guard<std::mutex> plk(gPoolMtx);
        gJobs.clear();
        toJoin.swap(gWorkers);
        gPoolStarted = false;
    }
    gPoolCv.notify_all();
    for (auto& t : toJoin) {
        if (t.joinable()) t.join();
    }
    {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        gAuthInFlight = false;
        gAuthWaiters.clear();
    }
    {
        std::lock_guard<std::mutex> lk(gDoneMtx);
        gDone.clear();
        gVoidDone.clear();
    }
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

bool serverOffsetSynced() { return gServerOffsetSynced.load(std::memory_order_acquire); }
int64_t serverOffsetMs() { return gServerOffsetMs.load(std::memory_order_relaxed); }
int64_t serverNowMs() { return localEpochMs() + gServerOffsetMs.load(std::memory_order_relaxed); }

bool authReady() {
    if (gAuthReadyAtomic.load(std::memory_order_acquire)) return true;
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
    thread_local uint64_t tCachedVer = 0;
    thread_local std::string tCachedUid;
    uint64_t v = gUidVersion.load(std::memory_order_acquire);
    if (v != 0 && tCachedVer == v) return tCachedUid;

    const std::string proj = config().projectId;
    std::lock_guard<std::mutex> lk(gAuthMtx);
    loadCachedAuthLocked(proj);
    v = gUidVersion.load(std::memory_order_acquire);
    tCachedUid = gEffectiveUid;
    tCachedVer = v;
    return tCachedUid;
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
    ensureCurlGlobals();
    if (gShuttingDown.load(std::memory_order_acquire)) return false;
    return refreshOrSignUpSync(nullptr);
}

void ensureAnonymousAuthAsync(AuthCb cb) {
    initialize();
    if (gShuttingDown.load(std::memory_order_acquire)) return;

    const std::string proj = config().projectId;
    bool tokenFresh = false;
    std::string cachedUid;
    {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        loadCachedAuthLocked(proj);
        int64_t nowSec = localEpochMs() / 1000;
        if (!gIdToken.empty() && !gUid.empty() && gTokenExpiryEpochSec > nowSec + 120) {
            tokenFresh = true;
            cachedUid = gUid;
        } else {
            if (cb) gAuthWaiters.push_back(std::move(cb));
            if (gAuthInFlight) return;
            gAuthInFlight = true;
        }
    }
    if (tokenFresh) {
        if (cb) enqueueMain([cb = std::move(cb), cachedUid = std::move(cachedUid)]() { cb(true, cachedUid, ""); });
        return;
    }

    bool queued = enqueueJob([](CURL* curl) {
        struct AuthGuard {
            bool done = false;
            ~AuthGuard() {
                if (!done) finishAuthWaiters(false, authUid(), "Anonymous auth aborted");
            }
        } guard;
        bool ok = refreshOrSignUpSync(curl);
        std::string uid = authUid();
        std::string err = authError();
        guard.done = true;
        finishAuthWaiters(ok, uid, err);
    });
    if (!queued) {
        std::lock_guard<std::mutex> lk(gAuthMtx);
        gAuthInFlight = false;
        gAuthWaiters.clear();
    }
}

void syncServerTimeOffsetAsync(std::function<void(bool ok, int64_t offsetMs)> cb) {
    initialize();
    if (gShuttingDown.load(std::memory_order_acquire)) return;
    enqueueJob([cb = std::move(cb)](CURL* curl) mutable {
        std::string uid = authUid();
        int64_t t0 = localEpochMs();
        Response r = performHttp(curl, "PUT", "clockPing/" + uid, "{\"ts\":{\".sv\":\"timestamp\"}}");
        int64_t t1 = localEpochMs();
        bool ok = false;
        int64_t off = gServerOffsetMs.load(std::memory_order_relaxed);
        if (r.ok) {
            int64_t srv = static_cast<int64_t>(jsonGetInt(r.body, "ts", 0));
            if (srv > 1000000000000LL) {
                int64_t mid = t0 + (t1 - t0) / 2;
                off = srv - mid;
                gServerOffsetMs.store(off, std::memory_order_relaxed);
                gServerOffsetSynced.store(true, std::memory_order_release);
                ok = true;
            }
        }
        if (cb) enqueueMain([cb = std::move(cb), ok, off]() { cb(ok, off); });
    });
}

Response rtdbGet(const std::string& path) { return performHttp(nullptr, "GET", path, ""); }
Response rtdbGetWithEtag(const std::string& path, const std::string& etag) { return performHttp(nullptr, "GET", path, "", etag, true); }
Response rtdbPush(const std::string& path, const std::string& jsonPayload) { return performHttp(nullptr, "POST", path, jsonPayload); }
Response rtdbPut(const std::string& path, const std::string& jsonPayload) { return performHttp(nullptr, "PUT", path, jsonPayload); }
Response rtdbPatch(const std::string& path, const std::string& jsonPayload) { return performHttp(nullptr, "PATCH", path, jsonPayload); }
Response rtdbDelete(const std::string& path) { return performHttp(nullptr, "DELETE", path, ""); }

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
    std::string out;
    scanJsonObject(jsonObj, key, [&](size_t s, size_t e) {
        out.assign(jsonObj, s, e - s);
        return true;
    });
    return out;
}

std::string jsonGetString(const std::string& jsonObj, const std::string& key, const std::string& def) {
    std::string out = def;
    scanJsonObject(jsonObj, key, [&](size_t s, size_t e) {
        if (s < e && jsonObj[s] == '"') {
            size_t idx = s;
            std::string val;
            if (readJsonString(jsonObj, idx, val)) {
                out = std::move(val);
                return true;
            }
        }
        return false;
    });
    return out;
}

bool jsonGetBool(const std::string& jsonObj, const std::string& key, bool def) {
    bool out = def;
    scanJsonObject(jsonObj, key, [&](size_t s, size_t e) {
        const size_t len = e - s;
        if (len == 4 && jsonObj.compare(s, 4, "true") == 0) { out = true; return true; }
        if (len == 5 && jsonObj.compare(s, 5, "false") == 0) { out = false; return true; }
        return false;
    });
    return out;
}

long long jsonGetInt(const std::string& jsonObj, const std::string& key, long long def) {
    long long out = def;
    scanJsonObject(jsonObj, key, [&](size_t s, size_t e) {
        if (s < e && (jsonObj[s] == '-' || std::isdigit(static_cast<unsigned char>(jsonObj[s])))) {
            long long v = 0;
            if (parseLocaleSafeInt(jsonObj.substr(s, e - s), v)) {
                out = v;
                return true;
            }
        }
        return false;
    });
    return out;
}

double jsonGetDouble(const std::string& jsonObj, const std::string& key, double def) {
    double out = def;
    scanJsonObject(jsonObj, key, [&](size_t s, size_t e) {
        if (s < e && (jsonObj[s] == '-' || std::isdigit(static_cast<unsigned char>(jsonObj[s])))) {
            double v = 0.0;
            if (parseLocaleSafeDouble(jsonObj.data() + s, e - s, v)) {
                out = v;
                return true;
            }
        }
        return false;
    });
    return out;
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
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

}  // namespace FirebaseClient
