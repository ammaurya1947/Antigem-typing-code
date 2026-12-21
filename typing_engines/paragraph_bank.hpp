#pragma once

#include <string>
#include <vector>

namespace ParagraphBank {

struct ParagraphItem {
    std::string id;
    std::string category;
    std::string topic;
    std::string preview;
    std::string text;
    int keystrokes = 0;
    int words = 0;
    int order = 0;
    int attempts = 0;
};

const std::vector<ParagraphItem>& listFor(const std::string& language, const std::string& difficulty);
const ParagraphItem* findById(const std::string& language, const std::string& difficulty, const std::string& id);
int attemptsFor(const std::string& id);
void recordAttempt(const std::string& id);

}  // namespace ParagraphBank
