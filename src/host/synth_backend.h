#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "synth_tuning.h"

namespace kokoro_sapi::host {

// Where a backend finds its files.
struct BackendPaths {
    std::wstring model_dir;     // <install>\model: kokoro model, voices\<id>.bin, voices.json (voice_catalogue.h)
    std::wstring espeak_data;   // espeak-ng-data
    std::wstring first_voice;   // the voice likely to speak first (the user's): when it is an added one, its own model is
                                // loaded instead of Kokoro's, which then loads when a voice needs it
};

// What turns one piece of text into 24 kHz 16-bit mono audio for the host's single synthesis thread (server.h). One
// instance serves every voice of the catalogue.
//
// Threads: load() runs once, on the host's loader thread, before set_ready; synthesize() only on the synthesis thread,
// never at the same time as load(). cancel() may come from any thread at any time, while synthesize() runs or not; it
// makes the running synthesize() (or the next one, until reset_cancel()) return kDoneCancelled soon, without more
// audio. The server calls reset_cancel() under its queue lock as it takes the next job and cancel() under the same
// lock, so a cancel meets the job it was meant for and never the next one (spec 3.4b B).
class ISynthBackend {
public:
    virtual ~ISynthBackend() = default;
    virtual const char* name() const = 0;   // for HELLO_OK and the log: "stub", later the model and runtime
    // Loads the model and the voice catalogue. False: a one-line `error` for the log and every client's HELLO.
    virtual bool load(const BackendPaths& paths, const SynthTuning& tuning, std::string& error) = 0;
    virtual bool has_voice(const std::string& voice_id) const = 0;   // a catalogue id, compared without ASCII case
    virtual void cancel() = 0;
    virtual void reset_cancel() = 0;
    // Synthesizes `text` (UTF-8, one piece) in `voice_id` at `speed` (clamped to rate_map.h's 0.5..2.0). on_audio
    // receives the audio in order, in chunks of any size >= 1 sample, on this thread; `stop` is polled between chunks
    // (true: the client cancelled or left). Returns a proto::DoneStatus: kDoneOk, kDoneCancelled (cancel() or `stop`),
    // or kDoneError with `error` set. Empty text is kDoneOk with no audio. `flags`: the request's (protocol.h
    // kSynthJoinNext, kSynthJoinPrev: less silence kept at that end of the audio).
    virtual uint32_t synthesize(const std::string& voice_id, const std::string& text, float speed,
                                const std::function<bool()>& stop,
                                const std::function<void(std::vector<int16_t>&& pcm)>& on_audio,
                                std::string& error, uint32_t flags = 0) = 0;
};

// Phase 1's backend: silence, 50 ms per code point of text (none for text of whitespace only) at 24 kHz divided by
// the speed, in chunks of 200 ms (4800 samples), each after simulated work of 1/20 of its duration that a cancel cuts
// short. It accepts the ids of <model_dir>\voices.json (load fails without a valid catalogue) and needs no model and
// no espeak-ng data.
std::unique_ptr<ISynthBackend> make_stub_backend();

// The real backend (kokoro_backend.cpp): text -> phonemes (g2p.h: English through misaki's lexicons with eSpeak NG for
// unknown words, the other languages through eSpeak NG and misaki's mapping) -> tokens -> the Kokoro model on ONNX
// Runtime (kokoro_model.h) -> 24 kHz audio, its leading and trailing near-silence trimmed (audio_trim.h). Needs
// <model_dir>\kokoro-v1.0.onnx, <model_dir>\voices\<id>.bin, voices.json, the espeak-ng data and onnxruntime.dll
// beside the exe; <model_dir>\lexicon\*.json for English (without them English falls back to eSpeak NG alone, which
// the name says). English runs the model once per chunk of the G2P (at most 510 phonemes, cut at punctuation as the
// reference does); any text still longer than 510 tokens runs as several inferences, cut at punctuation or a space.
// A voice the user added (voice_catalogue.h) speaks with its own model, loaded when it is first asked for, and with eSpeak
// NG's phonemes alone, which it was trained on. At most one such model is kept, beside Kokoro's own; of the two, one that
// has not spoken for a minute is freed at the next request. An added voice that cannot be used (its files do not load, its
// model does not run), or that was removed after a request named it, is spoken by the catalogue's default voice (logged):
// a screen reader must not fall silent over it. One that failed is tried again when its files change, and after some
// seconds, later minutes. One of the catalogue's own whose style file cannot be read is spoken by the default voice too,
// and looked at again at each request. Voices added or removed while the host runs are seen at the next request.
// Each request is logged on one line (see tools/analyze_host_log.py):
//   "synth <voice>: <n> chars, <n> tokens, <n> runs, audio <ms> ms, synth <ms> ms, g2p <ms> ms, first audio <ms> ms, rtf <x>"
std::unique_ptr<ISynthBackend> make_kokoro_backend();

// Whether the added voice in `folder` (<id>.onnx and <id>.bin, the folder named by the id) can speak: its files load and
// the model gives sound for a short word. False: a one-line `error`.
bool check_added_voice(const std::wstring& folder, const SynthTuning& tuning, std::string& error);

} // namespace kokoro_sapi::host
