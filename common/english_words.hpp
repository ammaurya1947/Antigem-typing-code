#pragma once
#include <cstddef>
#include <string>

// TYPING MAESTRO - English 10,000-word bank
namespace EnglishWords {

extern const char* const kEnglish[];
extern const size_t kEnglishCount;

// Returns all words joined as one space-separated std::string (cached on first call).
const std::string& englishWordsString();

}  // namespace EnglishWords
