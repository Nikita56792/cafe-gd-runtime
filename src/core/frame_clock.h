#pragma once

#include <algorithm>
#include <cmath>

// The actual process delta shared by translated methods, including methods
// called indirectly by animations/timers rather than _process(float delta).
namespace frame_clock {
inline float process_delta = 1.0f / 60.0f;
inline float real_delta = 1.0f / 60.0f;

inline void begin(float real_seconds, float time_scale = 1.0f, bool paused = false) {
    real_delta = std::isfinite(real_seconds) ? std::max(0.0f, real_seconds) : 0.0f;
    const float scale = std::isfinite(time_scale) ? std::max(0.0f, time_scale) : 1.0f;
    process_delta = paused ? 0.0f : real_delta * scale;
}
}
