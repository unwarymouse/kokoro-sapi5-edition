#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

// Kokoro's phoneme tokenizer: one token per code point of the phoneme string, by the vocabulary of the model's
// config.json (generated into vocab.inc at build time by tools/gen_kokoro_vocab.py). KModel.forward drops the code
// points it has no id for; so does this.
namespace kokoro_sapi::host {

constexpr size_t kMaxPhonemeTokens = 510;   // the model's context of 512, less the pad at each end
constexpr int64_t kPadToken = 0;
constexpr int64_t kSpaceToken = 16;

// The token id of a code point; 0 when the vocabulary has none.
int64_t token_id(char32_t cp);
// The number of symbols in the vocabulary (114 for Kokoro v1.0).
size_t vocabulary_size();

// The ids of `phonemes` (UTF-8): unknown code points dropped, every run of whitespace one space, none at either end.
// No pads.
std::vector<int64_t> tokenize(std::string_view phonemes);

// [0, ids..., 0]: what the model's input_ids take.
std::vector<int64_t> with_pads(const std::vector<int64_t>& ids);

// True for the tokens that carry no sound of their own: punctuation, quotes, brackets and the space.
bool is_pause_token(int64_t id);

// `ids` cut into pieces of at most `max_tokens` (>= 1) each, for one model run per piece. A cut falls after the last
// sentence or clause punctuation (. ! ? ; : , — …) that leaves a piece of at least half the maximum, else after the
// last space in that span, else at the maximum itself; the spaces at a cut are dropped. A text that fits is one piece.
std::vector<std::vector<int64_t>> split_tokens(const std::vector<int64_t>& ids, size_t max_tokens = kMaxPhonemeTokens);

// The row of a voice's style table (510 rows) for a run of `tokens` tokens without pads: clamp(tokens - 1, 0, 509).
size_t style_row(size_t tokens);

} // namespace kokoro_sapi::host
