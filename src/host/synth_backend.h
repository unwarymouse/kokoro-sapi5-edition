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
    // or kDoneError with `error` set. Empty text is kDoneOk with no audio.
    virtual uint32_t synthesize(const std::string& voice_id, const std::string& text, float speed,
                                const std::function<bool()>& stop,
                                const std::function<void(std::vector<int16_t>&& pcm)>& on_audio,
                                std::string& error) = 0;
};

// Phase 1's backend: silence, 50 ms per code point of text (none for text of whitespace only) at 24 kHz divided by
// the speed, in chunks of 200 ms (4800 samples), each after simulated work of 1/20 of its duration that a cancel cuts
// short. It accepts the ids of <model_dir>\voices.json (load fails without a valid catalogue) and needs no model and
// no espeak-ng data.
std::unique_ptr<ISynthBackend> make_stub_backend();

} // namespace kokoro_sapi::host
