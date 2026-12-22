#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace HindiKeymap {

struct KeyInfo {
    std::string baseKey;
    bool shiftNeeded = false;
};

// Universal Hindi INSCRIPT mapping (~ -> ऒ; z and Z are intentionally unmapped).
const std::unordered_map<std::string, std::string>& hindiMap();
const std::unordered_map<std::string, std::string>& shiftLabels();
const std::unordered_map<std::string, std::string>& shiftReverse();

// Maps a typed key string to Hindi when active (falls back to input if unmapped).
std::string mapChar(const std::string& raw, bool hindi);

// Reverse lookup from character (English or Hindi) to physical key + Shift flag.
KeyInfo englishKeyInfo(const std::string& ch);
KeyInfo getKeyInfo(const std::string& ch, bool hindi);

// HUD keycap label for a QWERTY base key in Hindi mode (empty when unmapped, e.g. z/Z).
std::string deckLabel(const char* qwertyKey, bool shifted);

// UTF-8 & Devanagari token helpers shared across Learn Typing & future modules.
std::vector<uint32_t> utf8Decode(const std::string& s);
std::string utf8Encode(uint32_t cp);
bool isCombiningDeva(uint32_t cp);
std::string displayToken(const std::string& tok);

// True when tok has no visible base glyph before its Devanagari mark(s) — e.g. a
// bare keycap matra (ा, ि, ो, ्, ं ...) or the रकार keycap "्र". Such tokens must be
// shaped without HarfBuzz's automatic dotted circle (U+25CC).
bool isStandaloneDevaMark(const std::string& tok);

// Multi-codepoint Hindi Shift+Number tokens (क्ष, त्र, ज्ञ, श्र, ्र, र्), longest first.
const std::vector<std::vector<uint32_t>>& multiKeyTokens();
int tokenLenAt(const std::vector<uint32_t>& cps, int pos, bool tokMode);

}  // namespace HindiKeymap
