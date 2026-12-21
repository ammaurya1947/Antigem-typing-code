#pragma once
#include <random>
#include <string>
#include <vector>

namespace LearnWordsDB {

struct PracticePool {
    std::string comboId;
    std::string type;  // "words" | "mixed_practice" | "number_practice"
    int realWordCount = 0;
    bool hasH = false;
    std::vector<std::string> items;
};

// Maps checked UI row IDs (e.g. {"hi-upper", "hi-home"}) -> sorted group combo ID (e.g. "AC").
std::string comboIdFromSets(bool hindi, const std::vector<std::string>& setIds);

// Loads words/numberSequences ONLY for the requested combination ID from learn_typing_words.json.
bool loadPracticePool(bool hindi, const std::vector<std::string>& setIds, PracticePool& out, std::mt19937& rng);

// Diagnostic helpers (also used for verification tests).
size_t indexedCount(bool hindi);

}  // namespace LearnWordsDB
