#pragma once

// ============================================================================
//  Unified Word Database (shared by Typing Space & Type or Die)
//  Merged, deduplicated, and organized by difficulty tier / level.
// ============================================================================
namespace WordDB {

enum Tier {
    TIER_STARTER = 0,   // Level 1-2:  3-4 letter short words
    TIER_EASY    = 1,   // Level 3-4:  5 letter rhythm words
    TIER_MEDIUM  = 2,   // Level 5-7:  6 letter intermediate words
    TIER_HARD    = 3,   // Level 8-9:  7-8 letter challenging words
    TIER_EXPERT  = 4,   // Level 10+:  9-12 letter boss / tank words
    TIER_COUNT   = 5
};

// Pick a word for a given 3-tier game difficulty (0=easy, 1=medium, 2=hard)
// filtered to [minLen, maxLen]. Falls back gracefully if range is tight.
const char* pickWord(int tier, int minLen, int maxLen);

// Pick a word matched to survival/arcade level (1..10+).
const char* pickWordForLevel(int level);

// Total unique words across all tiers.
int totalCount();

}  // namespace WordDB
