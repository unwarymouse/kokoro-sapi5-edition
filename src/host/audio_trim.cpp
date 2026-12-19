#include "audio_trim.h"
#include <algorithm>
#include <cmath>

namespace kokoro_sapi::host {

namespace {
bool loud(const float* samples, size_t from, size_t to) {
    for (size_t i = from; i < to; ++i) {
        if (std::fabs(samples[i]) >= kTrimPeak) return true;   // NaN is not loud
    }
    return false;
}
} // namespace

std::pair<size_t, size_t> trim_silence(const float* samples, size_t count, size_t lead_keep, size_t tail_keep) {
    if (!samples || count == 0) return {0, 0};
    const size_t frames = (count + kTrimFrame - 1) / kTrimFrame;
    size_t first = frames, last = 0;
    for (size_t f = 0; f < frames; ++f) {
        if (loud(samples, f * kTrimFrame, std::min(count, (f + 1) * kTrimFrame))) { first = f; break; }
    }
    if (first == frames) return {0, 0};
    for (size_t f = frames; f-- > first;) {
        if (loud(samples, f * kTrimFrame, std::min(count, (f + 1) * kTrimFrame))) { last = f; break; }
    }
    const size_t begin = first * kTrimFrame > lead_keep ? first * kTrimFrame - lead_keep : 0;
    const size_t end = std::min(count, (last + 1) * kTrimFrame + tail_keep);
    return {begin, end};
}

} // namespace kokoro_sapi::host
