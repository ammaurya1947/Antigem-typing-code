#include "hindi_keymap.hpp"
#include <algorithm>

namespace HindiKeymap {

static std::string toLowerAscii(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    return s;
}

const std::unordered_map<std::string, std::string>& hindiMap() {
    // Hindi INSCRIPT map for Typing Maestro (final, confirmed with Sangam)
    // A-D, H: from the original hindiMap() code. E, F: Smart Typing Tutor INSCRIPT layout.
    // '~' -> ऒ. z and Z are intentionally NOT mapped (they produce no Hindi character).
    static const std::unordered_map<std::string, std::string> m = {
        // unshifted
        {"a", "ो"}, {"s", "े"}, {"d", "्"}, {"f", "ि"}, {"g", "ु"},
        {"h", "प"}, {"j", "र"}, {"k", "क"}, {"l", "त"}, {";", "च"}, {"'", "ट"},
        {"q", "ौ"}, {"w", "ै"}, {"e", "ा"}, {"r", "ी"}, {"t", "ू"},
        {"y", "ब"}, {"u", "ह"}, {"i", "ग"}, {"o", "द"}, {"p", "ज"}, {"[", "ड"}, {"]", "़"},
        {"x", "ं"}, {"c", "म"}, {"v", "न"}, {"b", "व"}, {"n", "ल"}, {"m", "स"},
        {",", ","}, {".", "."}, {"/", "य"}, {"=", "ृ"},
        // shifted
        {"A", "ओ"}, {"S", "ए"}, {"D", "अ"}, {"F", "इ"}, {"G", "उ"},
        {"H", "फ"}, {"J", "ऱ"}, {"K", "ख"}, {"L", "थ"}, {":", "छ"}, {"\"", "ठ"},
        {"Q", "औ"}, {"W", "ऐ"}, {"E", "आ"}, {"R", "ई"}, {"T", "ऊ"},
        {"Y", "भ"}, {"U", "ङ"}, {"I", "घ"}, {"O", "ध"}, {"P", "झ"}, {"{", "ढ"}, {"}", "ञ"},
        {"X", "ँ"}, {"C", "ण"}, {"V", "ऩ"}, {"B", "ऴ"}, {"N", "ळ"}, {"M", "श"},
        {"<", "ष"}, {">", "।"}, {"?", "?"},
        {"~", "ऒ"}, {"!", "ऍ"}, {"@", "ॅ"}, {"#", "्र"}, {"$", "र्"},
        {"%", "ज्ञ"}, {"^", "त्र"}, {"&", "क्ष"}, {"*", "श्र"}, {"_", "ः"}, {"+", "ऋ"},
    };
    return m;
}

const std::unordered_map<std::string, std::string>& shiftLabels() {
    static const std::unordered_map<std::string, std::string> m = {
        {"`", "~"}, {"1", "!"}, {"2", "@"}, {"3", "#"}, {"4", "$"}, {"5", "%"},
        {"6", "^"}, {"7", "&"}, {"8", "*"}, {"9", "("}, {"0", ")"}, {"-", "_"},
        {"=", "+"}, {"[", "{"}, {"]", "}"}, {"\\", "|"}, {";", ":"}, {"'", "\""},
        {",", "<"}, {".", ">"}, {"/", "?"},
    };
    return m;
}

const std::unordered_map<std::string, std::string>& shiftReverse() {
    static const std::unordered_map<std::string, std::string> m = {
        {"!", "1"}, {"@", "2"}, {"#", "3"}, {"$", "4"}, {"%", "5"}, {"^", "6"},
        {"&", "7"}, {"*", "8"}, {"(", "9"}, {")", "0"}, {"_", "-"}, {"+", "="},
        {"{", "["}, {"}", "]"}, {"|", "\\"}, {":", ";"}, {"\"", "'"}, {"<", ","},
        {">", "."}, {"?", "/"}, {"~", "`"},
    };
    return m;
}

std::string mapChar(const std::string& raw, bool hindi) {
    if (!hindi) return raw;
    const auto& hm = hindiMap();
    auto it = hm.find(raw);
    return it != hm.end() ? it->second : raw;
}

KeyInfo englishKeyInfo(const std::string& ch) {
    bool hasUpper = false;
    for (char c : ch) if (c >= 'A' && c <= 'Z') hasUpper = true;
    if (hasUpper) return {toLowerAscii(ch), true};
    const auto& sr = shiftReverse();
    auto it = sr.find(ch);
    if (it != sr.end()) return {it->second, true};
    return {toLowerAscii(ch), false};
}

KeyInfo getKeyInfo(const std::string& ch, bool hindi) {
    if (hindi) {
        static std::unordered_map<std::string, std::string> rev;
        if (rev.empty()) {
            for (const auto& kv : hindiMap()) rev[kv.second] = kv.first;
        }
        auto it = rev.find(ch);
        if (it != rev.end()) return englishKeyInfo(it->second);
    }
    return englishKeyInfo(ch);
}

std::string deckLabel(const char* qwertyKey, bool shifted) {
    if (!qwertyKey) return "";
    std::string k = toLowerAscii(qwertyKey);
    std::string phys = k;
    if (shifted) {
        if (k.size() == 1 && k[0] >= 'a' && k[0] <= 'z') {
            phys = std::string(1, (char)(k[0] - 32));
        } else {
            auto it = shiftLabels().find(k);
            if (it != shiftLabels().end()) phys = it->second;
        }
    }
    const auto& hm = hindiMap();
    auto it = hm.find(phys);
    if (it != hm.end()) return it->second;
    // Unmapped keys: z, Z, \, | stay blank; digits, -, (, ) fall back cleanly
    if (phys == "z" || phys == "Z" || phys == "\\" || phys == "|") return "";
    return phys;
}

std::vector<uint32_t> utf8Decode(const std::string& s) {
    std::vector<uint32_t> o;
    const unsigned char* p = (const unsigned char*)s.data();
    size_t n = s.size(), i = 0;
    while (i < n) {
        unsigned char c = p[i];
        uint32_t cp = 0xFFFDu;
        size_t adv = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < n && (p[i + 1] & 0xC0) == 0x80) {
            uint32_t cand = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(p[i + 1] & 0x3F);
            if (cand >= 0x80) { cp = cand; adv = 2; }
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n && (p[i + 1] & 0xC0) == 0x80 && (p[i + 2] & 0xC0) == 0x80) {
            uint32_t cand = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(p[i + 1] & 0x3F) << 6) | (uint32_t)(p[i + 2] & 0x3F);
            if (cand >= 0x800 && !(cand >= 0xD800 && cand <= 0xDFFF)) { cp = cand; adv = 3; }
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n && (p[i + 1] & 0xC0) == 0x80 &&
                   (p[i + 2] & 0xC0) == 0x80 && (p[i + 3] & 0xC0) == 0x80) {
            uint32_t cand = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(p[i + 1] & 0x3F) << 12) |
                            ((uint32_t)(p[i + 2] & 0x3F) << 6) | (uint32_t)(p[i + 3] & 0x3F);
            if (cand >= 0x10000 && cand <= 0x10FFFF) { cp = cand; adv = 4; }
        }
        i += adv;
        o.push_back(cp);
    }
    return o;
}

std::string utf8Encode(uint32_t cp) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFDu;
    std::string s;
    if (cp < 0x80) s += (char)cp;
    else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
    else { s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
    return s;
}

bool isCombiningDeva(uint32_t cp) {
    return (cp >= 0x0900 && cp <= 0x0903) || (cp >= 0x093A && cp <= 0x094F) ||
           (cp >= 0x0951 && cp <= 0x0957) || cp == 0x0962 || cp == 0x0963 ||
           cp == 0x200C || cp == 0x200D;
}

std::string displayToken(const std::string& tok) {
    auto c = utf8Decode(tok);
    if (!c.empty() && isCombiningDeva(c[0])) return utf8Encode(0x25CC) + tok;
    return tok;
}

bool isStandaloneDevaMark(const std::string& tok) {
    for (uint32_t cp : utf8Decode(tok)) {
        if (cp == 0x200C || cp == 0x200D || cp == 0xFEFF) continue; // joiners/BOM are invisible
        return isCombiningDeva(cp);
    }
    return false;
}

const std::vector<std::vector<uint32_t>>& multiKeyTokens() {
    static std::vector<std::vector<uint32_t>> v;
    if (v.empty()) {
        for (const auto& kv : hindiMap()) {
            auto c = utf8Decode(kv.second);
            if (c.size() > 1) v.push_back(std::move(c));
        }
        std::sort(v.begin(), v.end(), [](const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
            return a.size() > b.size();
        });
    }
    return v;
}

int tokenLenAt(const std::vector<uint32_t>& cps, int pos, bool tokMode) {
    if (!tokMode || pos < 0 || pos >= (int)cps.size()) return 1;
    for (const auto& t : multiKeyTokens()) {
        int n = (int)t.size();
        if (n <= (int)cps.size() - pos && std::equal(t.begin(), t.end(), cps.begin() + pos)) return n;
    }
    return 1;
}

}  // namespace HindiKeymap
