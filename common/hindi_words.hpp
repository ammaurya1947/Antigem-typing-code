#pragma once
#include <cstddef>
#include <string>

// TYPING MAESTRO - Hindi 10,000-word bank
namespace HindiWords {

extern const char* const kHindi[];
extern const size_t kHindiCount;

// Returns all words joined as one space-separated std::string (cached on first call).
const std::string& hindiWordsString();

}  // namespace HindiWords
