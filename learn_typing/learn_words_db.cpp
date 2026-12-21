#include "learn_words_db.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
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

static void parseStringArray(const std::string& line, const char* key, std::vector<std::string>& out) {
    std::string pat = std::string("\"") + key + "\":[";
    size_t pos = line.find(pat);
    if (pos == std::string::npos) {
        pat = std::string("\"") + key + "\": [";
        pos = line.find(pat);
        if (pos == std::string::npos) return;
    }
    const char* p = line.data() + pos + pat.size();
    const char* end = line.data() + line.size();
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

static std::string parseFieldString(const std::string& line, const char* key) {
    std::string pat = std::string("\"") + key + "\":";
    size_t pos = line.find(pat);
    if (pos == std::string::npos) return {};
    const char* p = line.data() + pos + pat.size();
    const char* end = line.data() + line.size();
    std::string out;
    parseJsonString(p, end, out);
    return out;
}

static int parseFieldInt(const std::string& line, const char* key) {
    std::string pat = std::string("\"") + key + "\":";
    size_t pos = line.find(pat);
    if (pos == std::string::npos) return 0;
    const char* p = line.data() + pos + pat.size();
    const char* end = line.data() + line.size();
    skipWs(p, end);
    int v = 0;
    while (p < end && *p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; }
    return v;
}

static void ensureIndex() {
    DbIndex& idx = dbIndex();
    if (idx.built) return;
    idx.built = true;
    idx.path = findDbPath();
    if (idx.path.empty()) return;

    FILE* fp = std::fopen(idx.path.c_str(), "rb");
    if (!fp) return;

    int curLang = -1;  // 1 = hindi, 0 = english
    bool inCombos = false;
    std::string buf;
    char chunk[8192];

    auto processLine = [&](uint64_t lineStart, const std::string& line) {
        size_t first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return;
        const std::string trimmed = line.substr(first);
        if (trimmed.rfind("\"hindi\"", 0) == 0) { curLang = 1; inCombos = false; return; }
        if (trimmed.rfind("\"english\"", 0) == 0) { curLang = 0; inCombos = false; return; }
        if (curLang >= 0 && trimmed.rfind("\"combinations\"", 0) == 0) { inCombos = true; return; }
        if (inCombos && curLang >= 0) {
            if (trimmed[0] == ']') { inCombos = false; return; }
            if (trimmed.rfind("{\"id\":\"", 0) == 0) {
                size_t q = trimmed.find('"', 7);
                if (q != std::string::npos) {
                    std::string id = trimmed.substr(7, q - 7);
                    idx.entries[curLang][id] = {lineStart, (uint32_t)line.size()};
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
                buf.append(chunk + seg, i - seg);
                processLine(lineStart, buf);
                buf.clear();
                lineStart = pos + i + 1;
                seg = i + 1;
            }
        }
        if (seg < n) buf.append(chunk + seg, n - seg);
        pos += n;
    }
    if (!buf.empty()) processLine(lineStart, buf);
    std::fclose(fp);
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
    _fseeki64(fp, (long long)it->second.offset, SEEK_SET);
#else
    std::fseek(fp, (long)it->second.offset, SEEK_SET);
#endif
    std::string line(it->second.length, '\0');
    size_t got = std::fread(&line[0], 1, line.size(), fp);
    std::fclose(fp);
    if (got == 0) return false;
    line.resize(got);

    out.type = parseFieldString(line, "type");
    out.realWordCount = parseFieldInt(line, "realWordCount");

    std::vector<std::string> words, nums;
    if (out.type != "number_practice") parseStringArray(line, "words", words);
    if (out.type == "number_practice" || out.type == "mixed_practice") parseStringArray(line, "numberSequences", nums);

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
