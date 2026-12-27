#include "keymap_heatmap.hpp"
#include "hindi_keymap.hpp"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <unordered_map>

namespace KeymapHeatmap {
namespace {

struct RawDef {
    const char* label;
    const char* baseAscii;
    int  wide;
    bool special;
    bool shift;
    bool homing;
    bool leftHand;
};

static RawDef K(const char* lbl, const char* base, bool left) {
    return {lbl, base, 0, false, false, false, left};
}
static RawDef KH(const char* lbl, const char* base, bool left) {
    return {lbl, base, 0, false, false, true, left};
}
static RawDef KS(const char* lbl, const char* base, int wide, bool left) {
    return {lbl, base, wide, true, false, false, left};
}
static RawDef KSH(bool left) {
    return {"Shift", "shift", 3, false, true, false, left};
}

struct LayoutStore {
    std::vector<KeySpec> grid[2][2][NUM_ROWS];
    bool built = false;
};

LayoutStore& store() {
    static LayoutStore ls;
    if (!ls.built) {
        ls.built = true;

        const std::vector<RawDef> enNorm[NUM_ROWS] = {
            // Row 0: number row (cols 0..5 left, 6..12 right)
            {K("`","`",true), K("1","1",true), K("2","2",true), K("3","3",true), K("4","4",true), K("5","5",true),
             K("6","6",false), K("7","7",false), K("8","8",false), K("9","9",false), K("0","0",false), K("-","-",false), K("=","=",false)},
            // Row 1: top row (Tab + Q..T left, Y..backslash right)
            {KS("Tab","tab",1,true), K("Q","q",true), K("W","w",true), K("E","e",true), K("R","r",true), K("T","t",true),
             K("Y","y",false), K("U","u",false), K("I","i",false), K("O","o",false), K("P","p",false), K("[","[",false), K("]","]",false), KS("\\","\\",1,false)},
            // Row 2: home row (Caps + A..G left, H..Enter right)
            {KS("Caps","capslock",2,true), K("A","a",true), K("S","s",true), K("D","d",true), KH("F","f",true), K("G","g",true),
             K("H","h",false), KH("J","j",false), K("K","k",false), K("L","l",false), K(";",";",false), K("'","'",false), KS("Enter","enter",2,false)},
            // Row 3: bottom row (LShift + Z..B left, N..RShift right)
            {KSH(true), K("Z","z",true), K("X","x",true), K("C","c",true), K("V","v",true), K("B","b",true),
             K("N","n",false), K("M","m",false), K(",",",",false), K(".",".",false), K("/","/",false), KSH(false)}
        };

        const std::vector<RawDef> enShift[NUM_ROWS] = {
            {K("~","`",true), K("!","1",true), K("@","2",true), K("#","3",true), K("$","4",true), K("%","5",true),
             K("^","6",false), K("&","7",false), K("*","8",false), K("(","9",false), K(")","0",false), K("_","-",false), K("+","=",false)},
            {KS("Tab","tab",1,true), K("Q","q",true), K("W","w",true), K("E","e",true), K("R","r",true), K("T","t",true),
             K("Y","y",false), K("U","u",false), K("I","i",false), K("O","o",false), K("P","p",false), K("{","[",false), K("}","]",false), KS("|","\\",1,false)},
            {KS("Caps","capslock",2,true), K("A","a",true), K("S","s",true), K("D","d",true), KH("F","f",true), K("G","g",true),
             K("H","h",false), KH("J","j",false), K("K","k",false), K("L","l",false), K(":",";",false), K("\"","'",false), KS("Enter","enter",2,false)},
            {KSH(true), K("Z","z",true), K("X","x",true), K("C","c",true), K("V","v",true), K("B","b",true),
             K("N","n",false), K("M","m",false), K("<",",",false), K(">",".",false), K("?","/",false), KSH(false)}
        };

        for (int r = 0; r < NUM_ROWS; ++r) {
            for (const RawDef& d : enNorm[r]) {
                ls.grid[0][0][r].push_back({d.label, d.baseAscii, d.wide, d.special, d.shift, d.homing, d.leftHand});
            }
            for (const RawDef& d : enShift[r]) {
                ls.grid[0][1][r].push_back({d.label, d.baseAscii, d.wide, d.special, d.shift, d.homing, d.leftHand});
            }
        }

        // Hindi (InScript) inherits physical positions from EN matching HUD lines 1099-1116.
        for (int sh = 0; sh < 2; ++sh) {
            for (int r = 0; r < NUM_ROWS; ++r) {
                for (size_t c = 0; c < ls.grid[0][0][r].size(); ++c) {
                    const KeySpec& srcN = ls.grid[0][0][r][c];
                    const KeySpec& src  = ls.grid[0][sh][r][c];
                    if (src.shift || (src.special && (src.baseAscii == "tab" || src.baseAscii == "capslock" || src.baseAscii == "enter"))) {
                        ls.grid[1][sh][r].push_back(src);
                        continue;
                    }
                    // Keycaps show the bare matra/letter like a real InScript keyboard; a
                    // dotted circle (U+25CC) hides the matra when the label is rendered
                    // through the Latin UI font's Devanagari fallback.
                    std::string lbl = HindiKeymap::deckLabel(srcN.label.c_str(), sh != 0);
                    KeySpec hk = src;
                    hk.label   = lbl;
                    hk.special = false;
                    ls.grid[1][sh][r].push_back(std::move(hk));
                }
            }
        }
    }
    return ls;
}

KeyGrid g_persistent[2][2];
bool g_persLoaded = false;

const std::string& persistPath() {
    static const std::string p = []() -> std::string {
        char* pref = SDL_GetPrefPath("TypingMaestro", "Telemetry");
        if (!pref) return {};
        std::string res = std::string(pref) + "keymap_stats.dat";
        SDL_free(pref);
        return res;
    }();
    return p;
}

std::string lowerStr(std::string s) {
    for (char& ch : s) ch = (char)std::tolower((unsigned char)ch);
    return s;
}

}  // namespace

int KeyStats::acc() const {
    if (hits == 0) return 0;
    double ok = (hits > errors) ? (double)(hits - errors) : 0.0;
    return std::clamp((int)std::lround(ok * 100.0 / (double)hits), 0, 100);
}

int KeyStats::errPct() const {
    if (hits == 0) return 0;
    return std::clamp((int)std::lround((double)errors * 100.0 / (double)hits), 0, 100);
}

int KeyStats::wpm() const {
    if (hits == 0 || !std::isfinite(timeSec) || timeSec <= 0.05) return 0;
    double ok = (hits > errors) ? (double)(hits - errors) : 0.0;
    double val = (ok / 5.0) / (timeSec / 60.0);
    if (!std::isfinite(val)) return 0;
    return std::clamp((int)std::lround(std::clamp(val, 0.0, 260.0)), 0, 260);
}

void KeyGrid::initForLayout(int lang, int shift) {
    lang = (lang == 1) ? 1 : 0;
    shift = (shift == 1) ? 1 : 0;
    for (int r = 0; r < NUM_ROWS; ++r) {
        size_t n = rowLayout(lang, shift, r).size();
        rows[r].assign(n, KeyStats{});
    }
}

void KeyGrid::clearCounts() {
    for (int r = 0; r < NUM_ROWS; ++r) {
        for (KeyStats& ks : rows[r]) ks = KeyStats{};
    }
}

void KeyGrid::addHit(int r, int c, bool ok, double dtSec) {
    if (r < 0 || r >= NUM_ROWS) return;
    if (c < 0 || c >= (int)rows[r].size()) return;
    KeyStats& ks = rows[r][(size_t)c];
    ks.hits += 1;
    if (!ok) ks.errors += 1;
    if (dtSec > 0.0 && dtSec < 6.0) ks.timeSec += dtSec;
    else ks.timeSec += 0.35; // reasonable fallback interval for first/outlier char
}

const KeyStats& KeyGrid::at(int r, int c) const {
    static const KeyStats empty{};
    if (r < 0 || r >= NUM_ROWS) return empty;
    if (c < 0 || c >= (int)rows[r].size()) return empty;
    return rows[r][(size_t)c];
}

const std::vector<KeySpec>& rowLayout(int lang, int shift, int row) {
    int l = (lang == 1) ? 1 : 0;
    int s = (shift != 0) ? 1 : 0;
    int r = std::clamp(row, 0, NUM_ROWS - 1);
    return store().grid[l][s][r];
}

const char* deckTitle(int lang, int shift) {
    if (lang == 1) return shift ? "Keymap Deck - Hindi (Shift)" : "Keymap Deck - Hindi (InScript)";
    return shift ? "Keymap Deck - English (Shift)" : "Keymap Deck - English";
}

HeatPalette heatColors(bool special, bool hasData, int acc) {
    HeatPalette p;
    if (special) {
        p.fill = 0x1D263B;
        p.border = 0x475A7E;
        p.text = 0xE2E8F0;
        p.dot = 0x64748B;
        p.tierName = "Special";
        return p;
    }
    if (!hasData) {
        p.fill = 0x161F33;
        p.border = 0x3E5278;
        p.text = 0xCBD5E1;
        p.dot = 0x64748B;
        p.tierName = "Untyped";
        return p;
    }
    if (acc >= 96) {
        p.fill = 0x0F5D46; p.border = 0x34D399; p.text = 0xECFDF5; p.dot = 0x10B981; p.tierName = "Mastered";
    } else if (acc >= 92) {
        p.fill = 0x154A73; p.border = 0x38BDF8; p.text = 0xE0F2FE; p.dot = 0x38BDF8; p.tierName = "Good";
    } else if (acc >= 88) {
        p.fill = 0x432372; p.border = 0xA78BFA; p.text = 0xF3E8FF; p.dot = 0xA78BFA; p.tierName = "Average";
    } else if (acc >= 85) {
        p.fill = 0x703B12; p.border = 0xF59E0B; p.text = 0xFEF3C7; p.dot = 0xF59E0B; p.tierName = "Weak";
    } else {
        p.fill = 0x731C32; p.border = 0xFB7185; p.text = 0xFFE4E6; p.dot = 0xF43F5E; p.tierName = "Needs work";
    }
    return p;
}

const std::vector<LegendItem>& legendItems() {
    static const std::vector<LegendItem> items = {
        {"Mastered",   0x10B981},
        {"Good",       0x38BDF8},
        {"Average",    0xA78BFA},
        {"Weak",       0xF59E0B},
        {"Needs work", 0xF43F5E},
    };
    return items;
}

bool locateBaseAscii(const std::string& baseAscii, bool shiftNeeded, int& outRow, int& outCol) {
    (void)shiftNeeded;
    if (baseAscii.empty()) return false;
    static const std::unordered_map<std::string, std::pair<int, int>> tbl = []() {
        std::unordered_map<std::string, std::pair<int, int>> m;
        m.reserve(64);
        for (int r = 0; r < NUM_ROWS; ++r) {
            const auto& row = rowLayout(0, 0, r);
            for (size_t c = 0; c < row.size(); ++c) {
                m.emplace(lowerStr(row[c].baseAscii), std::make_pair(r, (int)c));
            }
        }
        return m;
    }();
    auto lookup = [&](const std::string& key) -> bool {
        auto it = tbl.find(key);
        if (it == tbl.end()) return false;
        outRow = it->second.first;
        outCol = it->second.second;
        return true;
    };
    bool hasUpper = false;
    for (unsigned char ch : baseAscii) {
        if (ch >= 'A' && ch <= 'Z') { hasUpper = true; break; }
    }
    if (!hasUpper) return lookup(baseAscii);
    return lookup(lowerStr(baseAscii));
}

bool locateToken(const std::string& utf8Tok, bool hindi, int& outRow, int& outCol, bool& outShift) {
    if (utf8Tok.empty() || utf8Tok == " ") return false;
    HindiKeymap::KeyInfo ki = HindiKeymap::getKeyInfo(utf8Tok, hindi);
    outShift = ki.shiftNeeded;
    return locateBaseAscii(ki.baseKey, ki.shiftNeeded, outRow, outCol);
}

bool isLeftHandKey(int row, int col) {
    if (row < 0 || row >= NUM_ROWS) return true;
    const auto& rl = rowLayout(0, 0, row);
    if (col < 0 || col >= (int)rl.size()) return true;
    return rl[(size_t)col].leftHand;
}

void recordKeystroke(KeyGrid grids[2], const std::string& targetTok, bool hindi, bool ok, double dtSec) {
    int r = -1, c = -1;
    bool sh = false;
    if (!locateToken(targetTok, hindi, r, c, sh)) return;
    int sIdx = sh ? 1 : 0;
    if (grids[sIdx].rows[0].empty()) grids[sIdx].initForLayout(hindi ? 1 : 0, sIdx);
    grids[sIdx].addHit(r, c, ok, dtSec);
    if (sh) {
        // Also track Shift key usage opposite the pressed hand
        int shiftCol = isLeftHandKey(r, c) ? ((int)rowLayout(0, 1, 3).size() - 1) : 0;
        if (grids[1].rows[3].size() > (size_t)shiftCol) {
            grids[1].addHit(3, shiftCol, ok, dtSec * 0.25);
        }
    }
}

static void ensurePersistentInit() {
    if (g_persLoaded) return;
    loadPersistent();
}

void loadPersistent() {
    for (int l = 0; l < 2; ++l) {
        for (int s = 0; s < 2; ++s) {
            g_persistent[l][s].initForLayout(l, s);
        }
    }
    g_persLoaded = true;
    const std::string& p = persistPath();
    if (p.empty()) return;
    size_t sz = 0;
    void* raw = SDL_LoadFile(p.c_str(), &sz);
    if (!raw) return;
    std::string text(static_cast<const char*>(raw), sz);
    SDL_free(raw);

    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.empty() || line[0] == '#') continue;
        int l = 0, s = 0, r = 0, c = 0;
        unsigned long long hits = 0, errs = 0;
        double ts = 0.0;
        if (std::sscanf(line.c_str(), "%d %d %d %d %llu %llu %lf", &l, &s, &r, &c, &hits, &errs, &ts) == 7) {
            if (l >= 0 && l < 2 && s >= 0 && s < 2 && r >= 0 && r < NUM_ROWS &&
                c >= 0 && c < (int)g_persistent[l][s].rows[r].size()) {
                if (!std::isfinite(ts) || ts < 0.0 || ts >= 1e9) ts = 0.0;
                errs = std::min(errs, hits);
                g_persistent[l][s].rows[r][(size_t)c] = KeyStats{(uint64_t)hits, (uint64_t)errs, ts};
            }
        }
    }
}

void savePersistent() {
    ensurePersistentInit();
    const std::string& p = persistPath();
    if (p.empty()) return;
    std::ostringstream oss;
    oss << "# TM Keymap Telemetry v1\n";
    for (int l = 0; l < 2; ++l) {
        for (int s = 0; s < 2; ++s) {
            for (int r = 0; r < NUM_ROWS; ++r) {
                for (size_t c = 0; c < g_persistent[l][s].rows[r].size(); ++c) {
                    const KeyStats& ks = g_persistent[l][s].rows[r][c];
                    if (ks.hits > 0 || ks.errors > 0 || ks.timeSec > 0.0) {
                        oss << l << ' ' << s << ' ' << r << ' ' << c << ' '
                            << (unsigned long long)ks.hits << ' '
                            << (unsigned long long)ks.errors << ' '
                            << ks.timeSec << '\n';
                    }
                }
            }
        }
    }
    std::string out = oss.str();
    std::string tmp = p + ".tmp";
    if (SDL_SaveFile(tmp.c_str(), out.data(), out.size())) {
        if (std::rename(tmp.c_str(), p.c_str()) != 0) std::remove(tmp.c_str());
    }
}

void resetPersistent() {
    for (int l = 0; l < 2; ++l) {
        for (int s = 0; s < 2; ++s) {
            g_persistent[l][s].initForLayout(l, s);
        }
    }
    g_persLoaded = true;
    savePersistent();
}

const KeyStats& persistentStat(int lang, int shift, int row, int col) {
    ensurePersistentInit();
    int l = (lang == 1) ? 1 : 0;
    int s = (shift != 0) ? 1 : 0;
    return g_persistent[l][s].at(row, col);
}

void recordSessionGrids(int lang, const KeyGrid grids[2]) {
    ensurePersistentInit();
    int l = (lang == 1) ? 1 : 0;
    for (int s = 0; s < 2; ++s) {
        for (int r = 0; r < NUM_ROWS; ++r) {
            size_t n = std::min(g_persistent[l][s].rows[r].size(), grids[s].rows[r].size());
            for (size_t c = 0; c < n; ++c) {
                const KeyStats& src = grids[s].rows[r][c];
                KeyStats& dst = g_persistent[l][s].rows[r][c];
                dst.hits    += src.hits;
                dst.errors  += src.errors;
                dst.timeSec += src.timeSec;
            }
        }
    }
    savePersistent();
}

void recordLearnKeyStats(bool hindi,
                         const std::unordered_map<std::string, int>& keyUse,
                         const std::unordered_map<std::string, int>& keyErr,
                         double elapsedSec) {
    ensurePersistentInit();
    int l = hindi ? 1 : 0;
    int totalHits = 0;
    for (const auto& kv : keyUse) totalHits += std::max(0, kv.second);
    double perHitTime = (totalHits > 0 && std::isfinite(elapsedSec) && elapsedSec > 0.1)
                            ? std::clamp(elapsedSec / totalHits, 0.08, 2.5)
                            : 0.35;

    for (const auto& kv : keyUse) {
        int u = kv.second;
        if (u <= 0) continue;
        auto ie = keyErr.find(kv.first);
        int e = (ie != keyErr.end()) ? std::clamp(ie->second, 0, u) : 0;
        int r = -1, c = -1;
        if (lowerStr(kv.first) == "shift") {
            if (!g_persistent[l][1].rows[3].empty()) {
                KeyStats& dst = g_persistent[l][1].rows[3][0];
                dst.hits += (uint64_t)u;
                dst.errors += (uint64_t)e;
                dst.timeSec += (double)u * perHitTime;
            }
            continue;
        }
        HindiKeymap::KeyInfo ki = HindiKeymap::englishKeyInfo(kv.first);
        int shIdx = ki.shiftNeeded ? 1 : 0;
        if (locateBaseAscii(ki.baseKey, ki.shiftNeeded, r, c)) {
            if (r >= 0 && r < NUM_ROWS && c >= 0 && c < (int)g_persistent[l][shIdx].rows[r].size()) {
                KeyStats& dst = g_persistent[l][shIdx].rows[r][(size_t)c];
                dst.hits    += (uint64_t)u;
                dst.errors  += (uint64_t)e;
                dst.timeSec += (double)u * perHitTime;
            }
        }
    }
    savePersistent();
}

}  // namespace KeymapHeatmap
