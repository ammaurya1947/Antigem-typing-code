#pragma once

#include <SDL3/SDL.h>
#include <string>
#include <utility>
#include <vector>

namespace ExamConfig {

struct State {
    int examIdx = 0;
    int subIdx = 0;
    std::string examName = "AIIMS";
    std::string subExamName = "CRE";
    std::string language = "en";         // "en" | "hi"
    std::string difficulty = "standard"; // "standard" | "advanced"
    int durationMin = 15;
    bool useBackspace = true;
    bool backspaceWordLock = false;
    bool highlightRunning = false;
    bool highlightWrong = true;
    bool colorCorrect = true;
    bool colorWrong = true;
    int keystrokeTarget = 0;
    std::string speedNote;
    std::string backspaceNote;

    // --- added: scoring / category context (existing fields above are unchanged) ---
    int category = 0;                 // selected category tier (0 = first tier, e.g. UR / General)
    std::string categoryLabel;        // "" when the exam has no category-wise limits
    int officialDurationMin = 0;      // duration written in the official rule (may differ from durationMin)
    bool officialBackspace = true;    // backspace as per the official rule
    std::string penaltySummary;       // one-line penalty rule for result / header display
};

// -----------------------------------------------------------------------------
// Scoring API
// Feed the numbers of a finished test into evaluate() and it applies the penalty /
// marks / qualification rule of the exam + sub-exam + language + category that is
// currently selected in this screen.
// -----------------------------------------------------------------------------
struct Attempt {
    int         category = -1;      // -1 = use the category selected on the exam screen
    std::string language;           // "" = use the selected language ("en" | "hi")
    double      minutes = 0;        // 0 = use the selected test duration

    double grossKeystrokes = 0;     // every key depression counted for the test
    double typedWords = 0;          // 0 => grossKeystrokes / 5
    double wrongWords = 0;          // number of wrong words (when not split into full / half)
    double correctWords = -1;       // -1 => typedWords - wrong words
    double fullMistakes = 0;        // full mistakes (omission, substitution, addition ...)
    double halfMistakes = 0;        // half mistakes (spacing, punctuation, transposition ...)
    double wrongKeystrokes = 0;     // wrong key presses (keystroke / KDPH based exams)
    double passageWords = 0;        // total words in the passage (only some exams use it)
};

struct ResultRow   { std::string label, value; };
struct ResultCheck { std::string text; bool ok = true; };

struct Result {
    bool   ok = false;
    double grossWpm = 0, netWpm = 0, netKdph = 0, accuracy = 0, errorPct = 0;
    double marks = 0, maxMarks = 0;
    bool   hasMarks = false;
    bool   qualifyKnown = true;      // false => the exam gives no published pass rule
    bool   qualified = false;
    std::string verdict;             // "QUALIFIED" | "NOT QUALIFIED" | "SCORE ONLY"
    std::string primaryLabel, primary;  // headline number, e.g. "Net speed" / "33.0 WPM"
    std::string breakdown;           // the formula with the actual numbers filled in
    std::string note;                // assumptions / what the official notice does not publish
    std::vector<ResultRow>   rows;
    std::vector<ResultCheck> checks;
};

Result evaluate(const Attempt& attempt);

namespace Embed {

void open(SDL_Window* win, SDL_Renderer* ren, int pw, int ph, const std::string& playerName = "");
void close();
bool isOpen();

void onEvent(const SDL_Event& e, float lx, float ly, bool inside, int pw, int ph);
bool stepAndDraw(SDL_Renderer* ren, float dt, int pw, int ph);
void resetAssets();

const State& state();
void setUserName(const std::string& name);
void setArModeForTest(bool expandSettings, const std::string& lang = "");

}  // namespace Embed

}  // namespace ExamConfig
