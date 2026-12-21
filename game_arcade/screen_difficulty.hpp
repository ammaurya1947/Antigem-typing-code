#pragma once
#include <algorithm>
#include <cmath>

// ============================================================================
//  Screen-size-independent difficulty & playfield normalization
//  Keeps vertical fall/rise time, word pill legibility, and horizontal spawn
//  density consistent across small phones, tablets, and ultra-wide monitors.
// ============================================================================
namespace ScreenNorm {

static constexpr float kWorldH      = 720.0f;
static constexpr float kMinWorldW   = 900.0f;   // guarantees word pills & menus never clip on narrow/portrait screens
static constexpr float kMaxLaneW    = 1280.0f;  // caps spawn spread on ultra-wide monitors so angles/density match 16:9

struct Metrics {
    float scale   = 1.0f;   // uniform world -> pixel scale
    float worldW  = 1280.0f;
    float yOffset = 0.0f;   // pixel Y offset when H/scale > kWorldH (tall/portrait displays)
};

inline Metrics compute(int pixelW, int pixelH) {
    Metrics m;
    float w = static_cast<float>(std::max(1, pixelW));
    float h = static_cast<float>(std::max(1, pixelH));
    m.scale   = std::min(h / kWorldH, w / kMinWorldW);
    m.worldW  = w / m.scale;
    m.yOffset = std::max(0.0f, (h - kWorldH * m.scale) * 0.5f);
    return m;
}

// Returns clamped [x0, x1] horizontal spawn bounds centered inside worldW.
inline void laneBounds(float worldW, float margin, float& outX0, float& outX1) {
    float laneW = std::min(worldW, kMaxLaneW);
    float left  = (worldW - laneW) * 0.5f;
    float right = left + laneW;
    float safeM = std::min(margin, laneW * 0.42f);
    outX0 = left + safeM;
    outX1 = std::max(outX0 + 1.0f, right - safeM);
}

}  // namespace ScreenNorm
