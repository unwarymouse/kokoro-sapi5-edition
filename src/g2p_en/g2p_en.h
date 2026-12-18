#pragma once
// Native English grapheme-to-phoneme for Kokoro-82M: a port of misaki 0.9.4 `en.G2P(trf=False, british=B,
// fallback=EspeakFallback(british=B), unk='')` followed by kokoro 0.9.4 `KPipeline.en_tokenize`, with spaCy's
// tokenizer emulated by rules and its statistical tagger replaced by a small deterministic tag guesser.
//
// Thread safety: after load(), phonemize() may be called concurrently from any number of threads. The lazily loaded
// second dialect is loaded once under std::call_once. No exception escapes the public functions.
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace kokoro_sapi::g2p_en {

// espeak-ng for ONE word the lexicon does not know, already mapped to Kokoro's symbols exactly like misaki's
// EspeakFallback.__call__ (E2M table, ɚ -> əɹ, dialect replacements, ɾ -> T, ʔ -> t, ties removed). Receives the
// word as it appears in the text (possibly a merged token such as "blockchain-based" or "St."). Return "" when espeak
// produced nothing. Must be safe to call from the threads that call phonemize().
using WordFallback = std::function<std::string(std::string_view word_utf8, bool british)>;

class EnglishG2P {
 public:
  EnglishG2P();
  ~EnglishG2P();
  EnglishG2P(const EnglishG2P&) = delete;
  EnglishG2P& operator=(const EnglishG2P&) = delete;

  // `lexicon_dir` holds us_gold.json, us_silver.json, gb_gold.json, gb_silver.json (misaki's files, unmodified).
  // Loads the dialect(s) named by `preload` now (default: US) and the other one on first use. Returns false and an
  // error message if a preloaded dialect fails to load.
  enum class Preload { us, gb, both, none };
  bool load(const std::wstring& lexicon_dir, std::string& error, Preload preload = Preload::us);

  // Loads (if needed) and reports whether the dialect is usable.
  bool ensure_loaded(bool british, std::string& error) const;

  // UTF-8 text (one sentence or a longer piece) -> Kokoro phoneme string (UTF-8): the reference pipeline's chunks
  // joined by one space (for text up to 510 phonemes that is exactly KPipeline's single chunk). Empty on failure.
  std::string phonemize(std::string_view text_utf8, bool british, const WordFallback& fallback) const;

  // KPipeline.en_tokenize chunking: phoneme strings of at most ~510 symbols each, split at sentence/clause
  // punctuation like the reference. Empty chunks are dropped.
  std::vector<std::string> phonemize_chunks(std::string_view text_utf8, bool british,
                                            const WordFallback& fallback) const;

  // Test hooks: run the pipeline from given spaCy-level tokens (text, tag, whitespace — e.g. the reference's own
  // tokens) instead of this library's tokenizer/tagger, and expose the tokenizer+tagger result.
  struct Token {
    std::string text, tag, whitespace;
  };
  std::vector<std::string> phonemize_tokens(const std::vector<Token>& tokens, bool british,
                                            const WordFallback& fallback) const;
  std::vector<Token> tokenize(std::string_view text_utf8, bool british, bool tag_heuristics = true) const;

  // Memory held by the loaded lexicons (approximate bytes) and entry counts, for diagnostics.
  std::size_t memory_bytes() const;

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

}  // namespace kokoro_sapi::g2p_en
