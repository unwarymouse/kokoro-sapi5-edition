#pragma once
#include <array>
#include <map>
#include <string>
#include <vector>

namespace kokoro_sapi::host {

constexpr size_t kStyleDim = 256;          // one style vector: the model's `style` input [1, 256]
constexpr size_t kStyleTableRows = 510;    // one row per phoneme count 1..510 (tokenizer.h style_row)
constexpr size_t kVoiceFileBytes = kStyleTableRows * kStyleDim * sizeof(float);   // 522,240: float32 [510, 1, 256]

// The voices' style tables, <model_dir>\voices\<id>.bin, each read the first time it is asked for and kept. Not
// thread-safe: the host's synthesis thread alone uses it.
class VoiceStore {
public:
    explicit VoiceStore(std::wstring voices_dir = {}) : dir_(std::move(voices_dir)) {}
    void set_directory(std::wstring voices_dir) { dir_ = std::move(voices_dir); table_.clear(); }
    // The style vector of voice `id` for a run of `tokens` tokens (tokenizer.h style_row picks the row); nullptr with a
    // one-line `error` when the file is missing, cannot be read or is not exactly kVoiceFileBytes long.
    const float* style(const std::wstring& id, size_t tokens, std::string& error);
    size_t loaded() const { return table_.size(); }
    // Parses a voice file's bytes into a table; false unless it is kVoiceFileBytes long.
    static bool parse(const std::vector<char>& bytes, std::vector<float>& table);
    // An added voice's <id>.bin: the same table, as it is or as the NumPy file (an uncompressed .npz or .npy) that Kokoro
    // Voice Trainer writes. False, with a one-line `error`, for anything else or a value that is no finite number.
    static bool read_added(const std::wstring& path, std::vector<float>& table, std::string& error);
private:
    std::wstring dir_;
    std::map<std::wstring, std::vector<float>> table_;   // id (lower case) -> kStyleTableRows * kStyleDim floats
};

} // namespace kokoro_sapi::host
