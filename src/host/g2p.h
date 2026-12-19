#pragma once
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include "g2p_en.h"
#include "voice_catalogue.h"

// Text -> Kokoro phonemes for every voice of the catalogue, as the reference pipeline (kokoro 0.9.4 KPipeline) makes
// them: English through misaki's lexicon G2P (src/g2p_en, kokoro_g2p_en) with eSpeak NG for the words its lexicons
// lack, the other languages through eSpeak NG and misaki's EspeakG2P mapping (espeak_g2p.h). eSpeak NG must be
// initialized (espeak_initialize) before the first phonemes().
//
// English lexicons are misaki's us_gold/us_silver/gb_gold/gb_silver.json in <model_dir>\lexicon. A dialect whose
// lexicons cannot be loaded does not stop the host: its voices fall back to eSpeak NG alone for the whole text
// (espeak_english_g2p), which is logged once and shown in describe().
namespace kokoro_sapi::host {

constexpr wchar_t kLexiconFolderName[] = L"lexicon";   // <model_dir>\lexicon\*.json

class G2P {
public:
    // Points the English G2P at `lexicon_dir` and loads the dialect of `preload_british` now (the catalogue default
    // voice's), the other one on its first use. Never fails: a dialect that fails is recorded (log and describe()).
    void load(const std::wstring& lexicon_dir, bool preload_british);

    // The phonemes of `text` (UTF-8, one piece of the engine's text) for `voice`, in the chunks the reference runs the
    // model on: for English KPipeline.en_tokenize's chunks of at most 510 phonemes, for the other languages (and English
    // without its lexicons) the whole text as one string (the host's split_tokens cuts it if it is too long). Chunks
    // with nothing in them are left out; text with nothing to say gives none. False only when eSpeak NG fails (no
    // voice for the language, not initialized), with `error`. Called on the synthesis thread (and by tests).
    bool phonemes(const VoiceInfo& voice, std::string_view text, std::vector<std::string>& chunks, std::string& error);

    // "English lexicon G2P (us loaded, gb on first use)", "English: eSpeak NG only (lexicon: <why>)" and so on, for
    // the backend's name (HELLO_OK) and the log. Fixed at load(): a dialect that fails later is only logged.
    const std::string& describe() const { return describe_; }
    // Whether English in that dialect goes through the lexicons: loading it now when it has not been tried yet.
    bool lexicon_ready(bool british);
    // Bytes held by the lexicons loaded so far.
    size_t lexicon_bytes() const { return english_.memory_bytes(); }

private:
    enum class State { untried, ready, failed };
    g2p_en::EnglishG2P english_;
    std::mutex mutex_;      // state_ (lexicon_ready may be asked from any thread)
    State state_[2] = {State::untried, State::untried};   // [british]
    std::string describe_ = "English: eSpeak NG only (no lexicon loaded)";
};

} // namespace kokoro_sapi::host
