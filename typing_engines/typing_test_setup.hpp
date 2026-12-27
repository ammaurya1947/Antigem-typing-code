#pragma once

#include <SDL3/SDL.h>
#include <functional>
#include <string>

namespace TypingTestSetup {

struct ConfigState {
    std::string source = "typing-test";
    std::string language = "en";         // "en" | "hi"
    std::string difficulty = "standard"; // "standard" | "advanced"
    int duration = 2;                    // 2, 5, 10, 15, 20, 25, 30, 60 minutes
    bool useBackspace = true;
    bool highlightRunning = true;
    bool highlightWrong = true;
    bool colorCorrect = true;
    bool colorWrong = true;
    std::string selectedParagraphId;
    std::string selectedParagraphTopic;
    std::string playerName = "Maestro";
    std::string testMode = "custom";     // "custom" | "raw"
    std::string examName;
    std::string subExamName;
    int keystrokeTarget = 0;
    std::string speedNote;
    std::string backspaceNote;
};

void open(SDL_Window* win, SDL_Renderer* ren, int midW, int midH, int rightW, int rightH,
          const std::string& playerName = "", const std::string& source = "typing-test");
void openParagraphForExam(const std::string& playerName, const std::string& lang, const std::string& diff);
void setExamSync(const std::string& examName, const std::string& subExamName,
                 const std::string& lang, const std::string& diff,
                 int durationMin, bool useBackspace, bool hlRunning,
                 bool hlWrong, bool clCorrect, bool clWrong,
                 int keystrokeTarget, const std::string& speedNote, const std::string& backspaceNote);
void close();
void setUserName(const std::string& name);

// HUD registers a callback that launches the selected test mode with the chosen paragraph.
using StartHandler = std::function<void(const std::string& paragraphText)>;
void setStartHandler(StartHandler h);
void requestStart(const std::string& paragraphText);

bool isOpen();
bool isConfigOpen();
bool isParagraphOpen();
void openParagraphPanel();
void closeParagraphPanel();
void setSingleColumnMode(bool enabled);
bool isSingleColumnMode();

bool consumeNotification(std::string& outToast);

void onEventConfig(const SDL_Event& e, float lx, float ly, bool inside, int mw, int mh);
void onEventParagraph(const SDL_Event& e, float lx, float ly, bool inside, int rw, int rh);

bool stepAndDrawConfig(SDL_Renderer* ren, float dt, int mw, int mh);
bool stepAndDrawParagraph(SDL_Renderer* ren, float dt, int rw, int rh);

void resetAssets();

void setSelection(const std::string& lang, const std::string& diff);
void setTestMode(const std::string& mode);
const ConfigState& state();

}  // namespace TypingTestSetup
