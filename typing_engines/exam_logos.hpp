#pragma once
#include <SDL3/SDL.h>

namespace ExamLogos {

constexpr int LOGO_COUNT = 18;
constexpr int LOGO_SIZE  = 64;

// Renders the normalized 64x64 official website emblem centered at (cx, cy) inside radius r.
// Returns true if the bundled logo texture was drawn, false to fall back to letter badge.
bool draw(SDL_Renderer* ren, int idx, float cx, float cy, float radius, float alpha = 1.f);

// Releases cached GPU textures (call on renderer reset / asset cleanup).
void clearCache();

}  // namespace ExamLogos
