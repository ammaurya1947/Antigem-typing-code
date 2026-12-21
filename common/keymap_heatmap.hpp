#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace KeymapHeatmap {

inline constexpr float WIDE_FLEX[4] = {1.0f, 1.35f, 1.65f, 1.95f};
inline constexpr int NUM_ROWS = 4;

struct KeySpec {
    std::string label;
    std::string baseAscii;  // lowercase/unshifted physical QWERTY identifier (e.g. "f", ";", "tab", "shift")
    int  wide    = 0;       // index into WIDE_FLEX (0..3)
    bool special = false;   // Tab, Caps, Enter, Shift (plus '\' / '|' in EN matching HUD)
    bool shift   = false;
    bool homing  = false;   // F and J
    bool leftHand = true;   // physical touch-typing hand split
};

struct KeyStats {
    uint64_t hits    = 0;
    uint64_t errors  = 0;
    double   timeSec = 0.0;

    bool hasData() const { return hits > 0; }
    int acc() const;
    int errPct() const;
    int wpm() const;
};

struct KeyGrid {
    std::vector<KeyStats> rows[NUM_ROWS];

    void initForLayout(int lang, int shift);
    void clearCounts();
    void addHit(int r, int c, bool ok, double dtSec);
    const KeyStats& at(int r, int c) const;
};

struct HeatPalette {
    uint32_t    fill     = 0x1B2336;
    uint32_t    border   = 0x334155;
    uint32_t    text     = 0x94A3B8;
    uint32_t    dot      = 0x64748B;
    const char* tierName = "Untyped";
};

struct LegendItem {
    const char* label;
    uint32_t    dotRgb;
};

// Shared 4-row HUD Keymap layout (lang: 0=EN, 1=HI Mangal Inscript; shift: 0=Normal, 1=Shift).
const std::vector<KeySpec>& rowLayout(int lang, int shift, int row);
const char* deckTitle(int lang, int shift);

// Exact HUD 5-tier heatmap color logic + Special & Untyped states.
HeatPalette heatColors(bool special, bool hasData, int acc);
const std::vector<LegendItem>& legendItems();

// Reverse lookup from a typed/target UTF-8 character or Hindi ligature token -> physical (row, col, shiftNeeded).
bool locateToken(const std::string& utf8Tok, bool hindi, int& outRow, int& outCol, bool& outShift);
bool locateBaseAscii(const std::string& baseAscii, bool shiftNeeded, int& outRow, int& outCol);
bool isLeftHandKey(int row, int col);

// Record a keystroke into a 2-layer [normal/shift] session KeyGrid.
void recordKeystroke(KeyGrid grids[2], const std::string& targetTok, bool hindi, bool ok, double dtSec);

// Persistent cross-session per-key telemetry store (starts completely empty at 0; saved to SDL pref path).
void loadPersistent();
void savePersistent();
void resetPersistent();
const KeyStats& persistentStat(int lang, int shift, int row, int col);
void recordSessionGrids(int lang, const KeyGrid grids[2]);
void recordLearnKeyStats(bool hindi,
                         const std::unordered_map<std::string, int>& keyUse,
                         const std::unordered_map<std::string, int>& keyErr,
                         double elapsedSec);

}  // namespace KeymapHeatmap
