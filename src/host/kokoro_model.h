#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "synth_tuning.h"

namespace kokoro_sapi::host {

// The Kokoro ONNX model on ONNX Runtime's C++ API (CPU). Inputs: the token ids with their pads (int64 [1, n]), one
// style vector (float32 [1, 256]) and the speed (float32 [1]); output 0 is the waveform at 24 kHz (float32, any
// shape: flattened). The input names are looked up when the model loads ("input_ids" or "tokens", "style" or "ref_s",
// "speed"), so another export of the same model works too.
//
// onnxruntime.dll is loaded by its full path from `runtime_dir` (the host exe's folder), never by name: Windows ships
// an older onnxruntime.dll in System32 that a search by name may find first. The ORT C++ API is initialized from that
// module (ORT_API_MANUAL_INIT), so nothing links against onnxruntime.lib and nothing calls into ONNX Runtime before
// load(): a missing or unusable DLL is a load error the client hears about.
//
// Threads: load() and run() on one thread at a time; cancel() and reset_cancel() from any thread at any time.
class KokoroModel {
public:
    KokoroModel();
    ~KokoroModel();
    KokoroModel(const KokoroModel&) = delete;
    KokoroModel& operator=(const KokoroModel&) = delete;

    bool load(const std::wstring& model_path, const std::wstring& runtime_dir, const SynthTuning& tuning, std::string& error);
    bool loaded() const;
    // "ONNX Runtime 1.32.0, 4 threads", for the log and HELLO_OK.
    std::string describe() const;

    enum class Result { ok, cancelled, error };
    // One inference: `ids` with their pads (tokenizer.h with_pads), `style` kStyleDim floats, `speed` as is (the
    // caller clamps it). `audio` receives the waveform. A run that cancel() ended returns cancelled, never error.
    Result run(const std::vector<int64_t>& ids, const float* style, float speed, std::vector<float>& audio, std::string& error);
    // Ends a run in progress (RunOptions::SetTerminate) and makes every later run return cancelled until reset_cancel().
    void cancel();
    void reset_cancel();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace kokoro_sapi::host
