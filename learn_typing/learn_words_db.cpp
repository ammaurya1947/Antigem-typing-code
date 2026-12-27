#if !defined(_WIN32)
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#include <sys/types.h>
#endif
#include "learn_words_db.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <string_view>
#include <unordered_map>

namespace LearnWordsDB {

struct EntryLoc {
    uint64_t offset = 0;
    uint32_t length = 0;
};

struct DbIndex {
    bool built = false;
    std::string path;
    std::unordered_map<std::string, EntryLoc> entries[2];  // 0 = english, 1 = hindi
};

static DbIndex& dbIndex() {
    static DbIndex idx;
    return idx;
}

static std::string findDbPath() {
    std::vector<std::string> candidates;
    if (const char* bp = SDL_GetBasePath()) {
        candidates.push_back(std::string(bp) + "learn_typing/learn_typing_words.json");
        candidates.push_back(std::string(bp) + "learn_typing_words.json");
    }
    candidates.push_back("learn_typing/learn_typing_words.json");
    candidates.push_back("learn_typing_words.json");
    candidates.push_back("./learn_typing_words.json");
    candidates.push_back("/data/user/0/ai.antigem/files/home/projects/learn_typing/learn_typing_words.json");
    candidates.push_back("/data/user/0/ai.antigem/files/home/projects/learn_typing_words.json");
    for (const auto& p : candidates) {
        std::ifstream f(p, std::ios::binary);
        if (f.good()) return p;
    }
    return {};
}

static void skipWs(const char*& p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
}

static bool parseJsonString(const char*& p, const char* end, std::string& out) {
    skipWs(p, end);
    if (p >= end || *p != '"') return false;
    p++;
    out.clear();
    while (p < end) {
        char c = *p++;
        if (c == '"') return true;
        if (c == '\\' && p < end) {
            char esc = *p++;
            switch (esc) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                default: out += esc; break;
            }
        } else {
            out += c;
        }
    }
    return false;
}

static inline bool startsWith(std::string_view sv, std::string_view pfx) {
    return sv.size() >= pfx.size() && sv.compare(0, pfx.size(), pfx) == 0;
}

static size_t findJsonKeyValue(std::string_view line, std::string_view key) {
    size_t pos = 0;
    while (pos < line.size()) {
        size_t q = line.find('"', pos);
        if (q == std::string_view::npos) return std::string_view::npos;
        size_t start = q + 1;
        if (start + key.size() < line.size() &&
            line.compare(start, key.size(), key) == 0 &&
            line[start + key.size()] == '"') {
            size_t after = start + key.size() + 1;
            while (after < line.size() && (line[after] == ' ' || line[after] == '\t')) after++;
            if (after < line.size() && line[after] == ':') return after + 1;
        }
        pos = start;
    }
    return std::string_view::npos;
}

static void parseStringArray(std::string_view line, std::string_view key, std::vector<std::string>& out) {
    size_t valPos = findJsonKeyValue(line, key);
    if (valPos == std::string_view::npos) return;
    const char* p = line.data() + valPos;
    const char* end = line.data() + line.size();
    skipWs(p, end);
    if (p >= end || *p != '[') return;
    p++;
    std::string item;
    while (p < end) {
        skipWs(p, end);
        if (p >= end || *p == ']') break;
        if (*p == ',') { p++; continue; }
        if (*p == '"') {
            if (!parseJsonString(p, end, item)) break;
            if (!item.empty()) out.push_back(std::move(item));
        } else {
            p++;
        }
    }
}

static std::string parseFieldString(std::string_view line, std::string_view key) {
    size_t valPos = findJsonKeyValue(line, key);
    if (valPos == std::string_view::npos) return {};
    const char* p = line.data() + valPos;
    const char* end = line.data() + line.size();
    std::string out;
    parseJsonString(p, end, out);
    return out;
}

static int parseFieldInt(std::string_view line, std::string_view key) {
    size_t valPos = findJsonKeyValue(line, key);
    if (valPos == std::string_view::npos) return 0;
    const char* p = line.data() + valPos;
    const char* end = line.data() + line.size();
    skipWs(p, end);
    int v = 0;
    constexpr int kMax = std::numeric_limits<int>::max();
    while (p < end && *p >= '0' && *p <= '9') {
        int d = *p - '0';
        if (v > (kMax - d) / 10) return kMax;
        v = v * 10 + d;
        p++;
    }
    return v;
}

static void ensureIndex() {
    DbIndex& idx = dbIndex();
    if (idx.built) return;
    idx.path = findDbPath();
    if (idx.path.empty()) return;

    FILE* fp = std::fopen(idx.path.c_str(), "rb");
    if (!fp) return;
    idx.entries[0].clear();
    idx.entries[1].clear();

    int curLang = -1;  // 1 = hindi, 0 = english
    bool inCombos = false;
    std::string buf;
    char chunk[8192];

    auto processLine = [&](uint64_t lineStart, std::string_view line) {
        size_t first = line.find_first_not_of(" \t\r\n");
        if (first == std::string_view::npos) return;
        std::string_view trimmed = line.substr(first);
        if (startsWith(trimmed, "\"hindi\"")) { curLang = 1; inCombos = false; return; }
        if (startsWith(trimmed, "\"english\"")) { curLang = 0; inCombos = false; return; }
        if (curLang >= 0 && startsWith(trimmed, "\"combinations\"")) { inCombos = true; return; }
        if (inCombos && curLang >= 0) {
            if (trimmed[0] == ']') { inCombos = false; return; }
            if (startsWith(trimmed, "{\"id\":\"")) {
                size_t q = trimmed.find('"', 7);
                if (q != std::string_view::npos) {
                    std::string_view id = trimmed.substr(7, q - 7);
                    idx.entries[curLang].emplace(std::string(id), EntryLoc{lineStart, static_cast<uint32_t>(line.size())});
                }
            }
        }
    };

    uint64_t lineStart = 0;
    uint64_t pos = 0;
    while (true) {
        size_t n = std::fread(chunk, 1, sizeof(chunk), fp);
        if (n == 0) break;
        size_t seg = 0;
        for (size_t i = 0; i < n; i++) {
            if (chunk[i] == '\n') {
                if (buf.empty()) {
                    processLine(lineStart, std::string_view(chunk + seg, i - seg));
                } else {
                    buf.append(chunk + seg, i - seg);
                    processLine(lineStart, std::string_view(buf.data(), buf.size()));
                    buf.clear();
                }
                lineStart = pos + i + 1;
                seg = i + 1;
            }
        }
        if (seg < n) buf.append(chunk + seg, n - seg);
        pos += n;
    }
    if (!buf.empty()) processLine(lineStart, std::string_view(buf.data(), buf.size()));
    bool readErr = (std::ferror(fp) != 0);
    std::fclose(fp);
    if (!readErr) {
        idx.built = true;
    } else {
        idx.entries[0].clear();
        idx.entries[1].clear();
    }
}

std::string comboIdFromSets(bool hindi, const std::vector<std::string>& setIds) {
    static const std::unordered_map<std::string, char> hiMap = {
        {"hi-home", 'A'}, {"hi-shift-home", 'B'}, {"hi-upper", 'C'}, {"hi-shift-upper", 'D'},
        {"hi-bottom", 'E'}, {"hi-shift-bottom", 'F'}, {"hi-number", 'G'}, {"hi-shift-number", 'H'},
    };
    static const std::unordered_map<std::string, char> enMap = {
        {"en-home", 'A'}, {"en-upper", 'B'}, {"en-bottom", 'C'}, {"en-number", 'D'},
    };
    const auto& mp = hindi ? hiMap : enMap;
    std::string id;
    for (const auto& s : setIds) {
        auto it = mp.find(s);
        if (it != mp.end() && id.find(it->second) == std::string::npos) id += it->second;
    }
    std::sort(id.begin(), id.end());
    return id;
}

bool loadPracticePool(bool hindi, const std::vector<std::string>& setIds, PracticePool& out, std::mt19937& rng) {
    out = PracticePool();
    ensureIndex();
    DbIndex& idx = dbIndex();
    const int langIdx = hindi ? 1 : 0;
    out.comboId = comboIdFromSets(hindi, setIds);
    out.hasH = hindi && out.comboId.find('H') != std::string::npos;
    if (out.comboId.empty() || idx.path.empty()) return false;

    auto it = idx.entries[langIdx].find(out.comboId);
    if (it == idx.entries[langIdx].end()) return false;

    FILE* fp = std::fopen(idx.path.c_str(), "rb");
    if (!fp) return false;
#if defined(_WIN32)
    if (it->second.offset > static_cast<uint64_t>(std::numeric_limits<long long>::max()) ||
        _fseeki64(fp, static_cast<long long>(it->second.offset), SEEK_SET) != 0) {
        std::fclose(fp);
        return false;
    }
#else
    if (it->second.offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
        fseeko(fp, static_cast<off_t>(it->second.offset), SEEK_SET) != 0) {
        std::fclose(fp);
        return false;
    }
#endif
    if (it->second.length == 0) {
        std::fclose(fp);
        return false;
    }
    std::string line(it->second.length, '\0');
    size_t got = std::fread(&line[0], 1, line.size(), fp);
    std::fclose(fp);
    if (got != line.size()) return false;

    std::string_view lineView(line.data(), line.size());
    out.type = parseFieldString(lineView, "type");
    out.realWordCount = parseFieldInt(lineView, "realWordCount");

    std::vector<std::string> words, nums;
    if (out.type != "number_practice") parseStringArray(lineView, "words", words);
    if (out.type == "number_practice" || out.type == "mixed_practice") parseStringArray(lineView, "numberSequences", nums);

    out.items.reserve(words.size() + nums.size());
    out.items.insert(out.items.end(), std::make_move_iterator(words.begin()), std::make_move_iterator(words.end()));
    out.items.insert(out.items.end(), std::make_move_iterator(nums.begin()), std::make_move_iterator(nums.end()));
    std::shuffle(out.items.begin(), out.items.end(), rng);
    return !out.items.empty();
}

size_t indexedCount(bool hindi) {
    ensureIndex();
    return dbIndex().entries[hindi ? 1 : 0].size();
}

}  // namespace LearnWordsDB
