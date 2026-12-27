#pragma once

#include <functional>
#include <string>
#include <vector>

namespace AppPrefs {

struct OnlineHostPrefs {
    bool saved = false;
    std::string language = "en";
    int durationMin = 2;
    bool useBackspace = true;
    bool highlightRunning = true;
    bool highlightWrong = true;
    bool colorCorrect = true;
    bool qualifyEnabled = false;
    int targetWpm = 30;

    bool secondSessionEnabled = false;
    int breakSec = 30;
    std::string language2 = "en";
    int durationMin2 = 2;
    bool useBackspace2 = true;
    bool highlightRunning2 = true;
    bool highlightWrong2 = true;
    bool colorCorrect2 = true;
};

struct State {
    // Home HUD
    int homeLang = 0;          // 0 = EN, 1 = HI
    int homeRange = 0;         // 0 = 7D, 1 = 30D, 2 = ALL

    // Instant Sprint
    int sprintLang = 0;        // 0 = EN, 1 = HI
    int sprintMinutes = 1;     // 1..15

    // Typing Test Config (and Raw vs Custom active mode)
    std::string ttLanguage = "en";
    std::string ttDifficulty = "standard";
    int ttDuration = 2;
    bool ttUseBackspace = true;
    bool ttHighlightRunning = true;
    bool ttHighlightWrong = true;
    bool ttColorWords = true;
    std::string ttTestMode = "custom";  // "custom" | "raw"

    // Exam Config
    bool examSaved = false;
    std::string examName;
    std::string subExamName;
    int examIdx = 0;
    int subIdx = 0;
    std::string examLanguage = "en";
    std::string examDifficulty = "advanced"; // "standard" | "advanced" | "ar"
    int examDuration = 15;
    bool examUseBackspace = true;
    bool examHighlightRunning = false;
    bool examHighlightWrong = true;
    bool examColorHighlight = true;
    int examCategory = 0;
    bool examSettingsExpanded = false;

    // Custom Typing Test & Notebook Config
    bool ccNotebookTab = false;
    std::string ccLanguage = "en";
    int ccDuration = 2;
    bool ccUseBackspace = true;
    bool ccHighlightRunning = true;
    bool ccHighlightWrong = true;
    bool ccColorHighlight = true;
    std::string ccNbLanguage = "en";
    int ccNbDuration = 15;
    bool ccNbTargetOn = false;
    bool ccNbTargetWords = true;
    std::string ccNbTargetStr = "250";
    bool ccNbBackspace = true;
    bool ccNbHighlight = true;

    // Typing Engines (font sizes + exam sound/scroll/focus)
    int ttsRawFontSize = 26;
    int ttsCustomFontSize = 28;
    float examFontDp = 29.0f;
    bool examSoundOn = true;
    bool examAutoScroll = true;
    bool examFocus = false;
    int notebookFontSize = 28;

    // Learn Typing
    bool learnWordMode = false;
    bool learnHindi = false;
    int learnChapter = 0;
    bool learnFingerGuide = true;
    bool learnWordSetsSaved = false;
    std::vector<std::string> learnCheckedSets;

    // Online Test Host Config ("room" and "live")
    OnlineHostPrefs onlineRoom;
    OnlineHostPrefs onlineLive;
};

const State& get();
void load();
void save();
void update(const std::function<void(State&)>& fn);

}  // namespace AppPrefs
