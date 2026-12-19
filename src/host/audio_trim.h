#pragma once
#include <cstddef>
#include <utility>

// Kokoro pads each run's audio with near-silence at both ends; between the runs of one text and between the pieces
// SAPI asks for it would add up to pauses the text does not have. trim_silence finds the part worth keeping,
// conservatively: a frame counts as sound when its peak passes kTrimPeak (about -46 dBFS, well under the quiet end of
// a soft consonant's noise in Kokoro's output), and kTrimLeadKeep before the first such frame and kTrimTailKeep after
// the last one are kept, so a fade-in, a breath or a released final consonant stays whole.
namespace kokoro_sapi::host {

constexpr size_t kTrimFrame = 240;        // 10 ms at 24 kHz
constexpr float kTrimPeak = 0.005f;        // in full-scale units (|sample| <= 1)
constexpr size_t kTrimLeadKeep = 1200;    // 50 ms before the first frame of sound
constexpr size_t kTrimTailKeep = 3600;    // 150 ms after the last one
// At a QuickStart join inside a phrase (protocol.h kSynthJoinNext, kSynthJoinPrev): together about the silence
// between two words of one phrase.
constexpr size_t kTrimJoinLeadKeep = 480;    // 20 ms
constexpr size_t kTrimJoinTailKeep = 1440;   // 60 ms

// [begin, end) of `samples` to keep; (0, 0) when no frame reaches kTrimPeak (nothing but near-silence).
std::pair<size_t, size_t> trim_silence(const float* samples, size_t count, size_t lead_keep = kTrimLeadKeep,
                                       size_t tail_keep = kTrimTailKeep);

} // namespace kokoro_sapi::host
