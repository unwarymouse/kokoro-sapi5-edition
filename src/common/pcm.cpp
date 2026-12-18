#include "pcm.h"
#include <cmath>

namespace kokoro_sapi {

namespace {
// Rounds to the nearest sample value and clips to the int16 range (so -2.0 reaches -32768); NaN is silence.
int16_t clip16(float v) {
    if (v >= 32767.0f) return 32767;
    if (v <= -32768.0f) return -32768;
    if (std::isnan(v)) return 0;
    return static_cast<int16_t>(std::lrintf(v));
}
} // namespace

std::vector<int16_t> to_pcm16(const float* samples, size_t count) {
    std::vector<int16_t> out;
    if (!samples || count == 0) return out;
    out.resize(count);
    for (size_t i = 0; i < count; ++i) out[i] = clip16(samples[i] * 32767.0f);
    return out;
}

void apply_gain(std::vector<int16_t>& pcm, float gain) {
    for (int16_t& s : pcm) s = clip16(static_cast<float>(s) * gain);
}

void apply_gain_limited(std::vector<int16_t>& pcm, float gain) {
    constexpr float kKnee = 0.8f, kRoom = 1.0f - kKnee;
    for (int16_t& s : pcm) {
        float y = static_cast<float>(s) / 32768.0f * gain;
        const float a = std::fabs(y);
        if (a > kKnee) y = std::copysign(kKnee + kRoom * std::tanh((a - kKnee) / kRoom), y);
        s = clip16(y * 32768.0f);   // 1.0 lands on 32767; NaN is silence
    }
}

} // namespace kokoro_sapi
