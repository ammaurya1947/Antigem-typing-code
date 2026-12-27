#include "paragraph_bank.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <unordered_map>

namespace ParagraphBank {
namespace {

std::unordered_map<std::string, int> gAttempts;
bool gAttemptsLoaded = false;

std::string attemptsFilePath() {
    static std::string dir;
    if (dir.empty()) {
        if (char* p = SDL_GetPrefPath("TypingMaestro", "TypingTest")) {
            dir = p;
            SDL_free(p);
        } else {
            const char* h = std::getenv("HOME");
            dir = h ? (std::string(h) + "/") : "./";
        }
    }
    return dir + "paragraph_attempts.cfg";
}

void ensureAttemptsLoaded() {
    if (gAttemptsLoaded) return;
    gAttemptsLoaded = true;
    std::ifstream in(attemptsFilePath());
    std::string line;
    while (std::getline(in, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string id = line.substr(0, eq);
        int cnt = std::atoi(line.substr(eq + 1).c_str());
        if (cnt > 0) gAttempts[id] = cnt;
    }
}

void saveAttempts() {
    std::string path = attemptsFilePath();
    std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc | std::ios::binary);
        if (!out.good()) return;
        for (const auto& kv : gAttempts) {
            out << kv.first << '=' << kv.second << '\n';
        }
        out.flush();
        if (!out.good()) {
            out.close();
            std::remove(tmp.c_str());
            return;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
    }
}

std::string findJsonPath(const char* filename) {
    std::vector<std::string> candidates;
    if (const char* bp = SDL_GetBasePath()) {
        candidates.push_back(std::string(bp) + "typing_engines/paragraphs/" + filename);
        candidates.push_back(std::string(bp) + "paragraphs/" + filename);
        candidates.push_back(std::string(bp) + filename);
    }
    candidates.push_back(std::string("typing_engines/paragraphs/") + filename);
    candidates.push_back(std::string("paragraphs/") + filename);
    candidates.push_back(std::string("./paragraphs/") + filename);
    candidates.push_back(std::string("/data/user/0/ai.antigem/files/home/projects/typing_engines/paragraphs/") + filename);
    candidates.push_back(std::string("/data/user/0/ai.antigem/files/home/projects/paragraphs/") + filename);
    for (const auto& p : candidates) {
        std::ifstream f(p, std::ios::binary);
        if (f.good()) return p;
    }
    return {};
}

void skipWs(const char*& p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7F) {
        out.push_back((char)cp);
    } else if (cp <= 0x7FF) {
        out.push_back((char)(0xC0 | ((cp >> 6) & 0x1F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back((char)(0xE0 | ((cp >> 12) & 0x0F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | ((cp >> 18) & 0x07)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parseHex4(const char*& p, const char* end, uint32_t& out) {
    if (p + 4 > end) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        int hv = hexVal(p[i]);
        if (hv < 0) return false;
        v = (v << 4) | (uint32_t)hv;
    }
    p += 4;
    out = v;
    return true;
}

bool parseJsonString(const char*& p, const char* end, std::string& out) {
    skipWs(p, end);
    if (p >= end || *p != '"') return false;
    ++p;
    out.clear();
    while (p < end) {
        char c = *p++;
        if (c == '"') return true;
        if (c == '\\' && p < end) {
            char esc = *p++;
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    uint32_t cp = 0;
                    if (parseHex4(p, end, cp)) {
                        if (cp >= 0xD800 && cp <= 0xDBFF && p + 2 <= end && p[0] == '\\' && p[1] == 'u') {
                            const char* q = p + 2;
                            uint32_t lo = 0;
                            if (parseHex4(q, end, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                                p = q;
                            }
                        }
                        appendUtf8(out, cp);
                    }
                    break;
                }
                default: out.push_back(esc); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

bool skipJsonValue(const char*& p, const char* end) {
    skipWs(p, end);
    if (p >= end) return false;
    char c = *p;
    if (c == '"') {
        std::string tmp;
        return parseJsonString(p, end, tmp);
    }
    if (c == '{' || c == '[') {
        char closeC = (c == '{') ? '}' : ']';
        int depth = 1;
        ++p;
        while (p < end && depth > 0) {
            char cur = *p++;
            if (cur == '"') {
                --p;
                std::string tmp;
                if (!parseJsonString(p, end, tmp)) return false;
            } else if (cur == c) {
                ++depth;
            } else if (cur == closeC) {
                --depth;
            }
        }
        return depth == 0;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r' && *p != '\t') {
        ++p;
    }
    return true;
}

std::string sanitizeAttemptId(const std::string& id) {
    std::string out = id;
    for (char& ch : out) {
        if (ch == '=' || ch == '\n' || ch == '\r' || ch == '\t') ch = '_';
    }
    return out;
}

bool parseJsonInt(const char*& p, const char* end, int& out) {
    skipWs(p, end);
    if (p >= end) return false;
    errno = 0;
    char* next = nullptr;
    long v = std::strtol(p, &next, 10);
    if (next == p) return false;
    if (next > end) return false;
    p = next;
    if (errno == ERANGE) {
        out = (v == LONG_MIN) ? INT_MIN : INT_MAX;
    } else if (v < INT_MIN) {
        out = INT_MIN;
    } else if (v > INT_MAX) {
        out = INT_MAX;
    } else {
        out = (int)v;
    }
    return true;
}

std::string sanitizeInlinePreview(const std::string& src) {
    std::string out;
    out.reserve(std::min<size_t>(src.size(), 260));
    bool prevSpace = true;
    for (size_t i = 0; i < src.size();) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
            if (!prevSpace) {
                if (out.size() + 1 > 260) break;
                out.push_back(' ');
                prevSpace = true;
            }
            ++i;
            continue;
        }
        size_t n = 1;
        if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        if (i + n > src.size()) break;
        if (out.size() + n > 260) break;
        out.append(src, i, n);
        prevSpace = false;
        i += n;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::vector<ParagraphItem> loadFromFile(const char* filename) {
    ensureAttemptsLoaded();
    std::vector<ParagraphItem> items;
    std::string path = findJsonPath(filename);
    if (path.empty()) return items;

    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.good()) return items;
    std::streamsize sz = f.tellg();
    std::string raw;
    if (sz > 0) {
        raw.resize((size_t)sz);
        f.seekg(0, std::ios::beg);
        if (!f.read(&raw[0], sz)) {
            std::streamsize got = f.gcount();
            if (got <= 0) return items;
            raw.resize((size_t)got);
        }
    } else {
        f.seekg(0, std::ios::beg);
        raw.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    }
    if (raw.empty()) return items;

    const char* p = raw.data();
    const char* end = p + raw.size();
    skipWs(p, end);
    if (p >= end || *p != '[') return items;
    ++p;

    while (p < end) {
        skipWs(p, end);
        if (p >= end || *p == ']') break;
        if (*p == ',') { ++p; continue; }
        if (*p != '{') { skipJsonValue(p, end); continue; }
        ++p;

        ParagraphItem item;
        bool hasOrder = false;
        while (p < end) {
            skipWs(p, end);
            if (p >= end || *p == '}') { if (p < end) ++p; break; }
            if (*p == ',') { ++p; continue; }

            std::string key;
            if (!parseJsonString(p, end, key)) break;
            skipWs(p, end);
            if (p >= end || *p != ':') break;
            ++p;
            skipWs(p, end);

            if (key == "id") {
                if (!parseJsonString(p, end, item.id)) skipJsonValue(p, end);
            } else if (key == "category") {
                if (!parseJsonString(p, end, item.category)) skipJsonValue(p, end);
            } else if (key == "topic") {
                if (!parseJsonString(p, end, item.topic)) skipJsonValue(p, end);
            } else if (key == "preview") {
                if (!parseJsonString(p, end, item.preview)) skipJsonValue(p, end);
            } else if (key == "text") {
                if (!parseJsonString(p, end, item.text)) skipJsonValue(p, end);
            } else if (key == "keystrokes") {
                if (!parseJsonInt(p, end, item.keystrokes)) skipJsonValue(p, end);
            } else if (key == "words") {
                if (!parseJsonInt(p, end, item.words)) skipJsonValue(p, end);
            } else if (key == "order") {
                if (parseJsonInt(p, end, item.order)) hasOrder = true;
                else skipJsonValue(p, end);
            } else {
                skipJsonValue(p, end);
            }
        }

        if (!item.id.empty() && !item.text.empty()) {
            if (item.preview.empty()) item.preview = sanitizeInlinePreview(item.text);
            if (!hasOrder) item.order = (int)items.size() + 1;
            auto it = gAttempts.find(sanitizeAttemptId(item.id));
            item.attempts = (it != gAttempts.end()) ? it->second : 0;
            items.push_back(std::move(item));
        }
    }

    std::stable_sort(items.begin(), items.end(), [](const ParagraphItem& a, const ParagraphItem& b) {
        return a.order < b.order;
    });
    return items;
}

int bucketIndex(const std::string& language, const std::string& difficulty) {
    bool hi = (language == "hi");
    bool adv = (difficulty == "advanced");
    return (hi ? 1 : 0) + (adv ? 2 : 0);
}

struct BankCache {
    bool loaded[4] = {};
    std::vector<ParagraphItem> list[4];
};

BankCache& bankCache() {
    static BankCache c;
    return c;
}

const char* fileForBucket(int idx) {
    switch (idx) {
        case 0: return "english_std.json";
        case 1: return "hindi_std.json";
        case 2: return "english_adv.json";
        default: return "hindi_adv.json";
    }
}

}  // namespace

const std::vector<ParagraphItem>& listFor(const std::string& language, const std::string& difficulty) {
    int idx = bucketIndex(language, difficulty);
    BankCache& c = bankCache();
    if (!c.loaded[idx]) {
        c.loaded[idx] = true;
        c.list[idx] = loadFromFile(fileForBucket(idx));
    }
    return c.list[idx];
}

const ParagraphItem* findById(const std::string& language, const std::string& difficulty, const std::string& id) {
    const auto& items = listFor(language, difficulty);
    for (const auto& it : items) {
        if (it.id == id) return &it;
    }
    return nullptr;
}

int attemptsFor(const std::string& id) {
    ensureAttemptsLoaded();
    auto it = gAttempts.find(sanitizeAttemptId(id));
    return (it != gAttempts.end()) ? it->second : 0;
}

void recordAttempt(const std::string& id) {
    if (id.empty()) return;
    std::string key = sanitizeAttemptId(id);
    if (key.empty()) return;
    ensureAttemptsLoaded();
    int v = ++gAttempts[key];
    saveAttempts();
    BankCache& c = bankCache();
    for (int i = 0; i < 4; ++i) {
        if (!c.loaded[i]) continue;
        for (auto& it : c.list[i]) {
            if (it.id == id || sanitizeAttemptId(it.id) == key) { it.attempts = v; break; }
        }
    }
}

}  // namespace ParagraphBank
