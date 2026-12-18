#pragma once
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace kokoro_sapi {

// SAPI rates run -10..10; the de-facto convention (RHVoice, Outloud, NaturalVoiceSAPIAdapter) is that
// +10 speaks about three times as fast and -10 a third as fast: factor = 3^(rate/10).
inline int clamp_rate(int rate) { return std::clamp(rate, -10, 10); }
inline float rate_factor(int rate) { return std::pow(3.0f, static_cast<float>(rate) / 10.0f); }

// The user's Speed setting runs -20..20 in even steps of 0.1x: +n speaks (1 + n/10) times as fast and -n
// (1 + n/10) times as slow, so +-20 is three times faster or slower, the same ends as SAPI's +-10.
constexpr int kSpeedMax = 20;
inline int clamp_speed(int speed) { return std::clamp(speed, -kSpeedMax, kSpeedMax); }
inline float speed_factor(int speed) {
    const int s = clamp_speed(speed);
    const float f = 1.0f + static_cast<float>(std::abs(s)) / 10.0f;
    return s >= 0 ? f : 1.0f / f;
}

// Kokoro's speed input (2.0 = twice as fast) is a plain factor on the pace. The user's Speed setting and the program's
// own SAPI rate multiply, each clamped first: speed = speed_factor(setting) * 3^(rate/10). The result stays inside
// what the model renders well, kMinKokoroSpeed..kMaxKokoroSpeed; the host clamps what it receives to the same range.
constexpr float kMinKokoroSpeed = 0.5f;
constexpr float kMaxKokoroSpeed = 2.0f;
inline float clamp_kokoro_speed(float speed) {
    if (std::isnan(speed)) return 1.0f;
    return std::clamp(speed, kMinKokoroSpeed, kMaxKokoroSpeed);
}
inline float kokoro_speed(int speed_setting, int sapi_rate) {
    return clamp_kokoro_speed(speed_factor(speed_setting) * rate_factor(clamp_rate(sapi_rate)));
}

} // namespace kokoro_sapi
