#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace FirebaseClient {

struct Config {
    std::string apiKey;
    std::string authDomain;
    std::string databaseURL;
    std::string projectId;
    std::string storageBucket;
    std::string messagingSenderId;
    std::string appId;
    std::string measurementId;
};

struct Response {
    bool ok = false;
    long httpCode = 0;
    std::string body;
    std::string error;
    std::string etag;
    bool notModified = false;
    bool isNetworkError = false;
};

using Callback = std::function<void(const Response&)>;

void initialize();
void shutdown();
Config config();
void setDatabaseUrl(const std::string& url);
void setAuthEndpointBase(const std::string& url); // e.g. for local/mock testing

// Firebase Anonymous Authentication & Server Clock Offset
void ensureAnonymousAuthAsync(std::function<void(bool ok, const std::string& uid, const std::string& err)> cb = {});
bool ensureAnonymousAuthSync();
bool authReady();
bool usingRealFirebaseAuth();
bool authIsNetworkError();
bool clockSyncNetworkError();
std::string authUid();
std::string authToken();
std::string authError();

void syncServerTimeOffsetAsync(std::function<void(bool ok, int64_t offsetMs)> cb = {});
bool serverOffsetSynced();
int64_t serverOffsetMs();
int64_t serverNowMs();
int64_t localEpochMs();

// Synchronous Realtime Database REST helpers (run off the render thread).
Response rtdbGet(const std::string& path);
Response rtdbGetWithEtag(const std::string& path, const std::string& etag);
Response rtdbPush(const std::string& path, const std::string& jsonPayload);
Response rtdbPut(const std::string& path, const std::string& jsonPayload);
Response rtdbPatch(const std::string& path, const std::string& jsonPayload);
Response rtdbDelete(const std::string& path);

// Non-blocking async RTDB helpers; callbacks execute on the caller thread inside pollCallbacks().
void rtdbGetAsync(const std::string& path, Callback cb);
void rtdbGetWithEtagAsync(const std::string& path, const std::string& etag, Callback cb);
void rtdbPushAsync(const std::string& path, const std::string& jsonPayload, Callback cb);
void rtdbPutAsync(const std::string& path, const std::string& jsonPayload, Callback cb);
void rtdbPatchAsync(const std::string& path, const std::string& jsonPayload, Callback cb);
void rtdbDeleteAsync(const std::string& path, Callback cb);
void pollCallbacks();

// JSON inspection & encoding utilities for RTDB REST payloads.
struct JsonEntry {
    std::string key;
    std::string rawJson;
};
std::vector<JsonEntry> parseJsonObjectEntries(const std::string& jsonObj);
std::vector<std::string> parseJsonArrayItems(const std::string& jsonArr);
std::string jsonGetRaw(const std::string& jsonObj, const std::string& key);
std::string jsonGetString(const std::string& jsonObj, const std::string& key, const std::string& def = "");
bool jsonGetBool(const std::string& jsonObj, const std::string& key, bool def = false);
long long jsonGetInt(const std::string& jsonObj, const std::string& key, long long def = 0);
double jsonGetDouble(const std::string& jsonObj, const std::string& key, double def = 0.0);
std::string jsonEscape(const std::string& s);

}  // namespace FirebaseClient
