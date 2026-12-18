#pragma once
// Rule-based emulation of the spaCy 3.8 English tokenizer (en_core_web_sm 3.8.0: prefix/suffix/infix rules,
// tokenizer exceptions, URL match, whitespace handling) plus a small deterministic part-of-speech guesser that stands
// in for spaCy's statistical tagger where misaki looks at the tag.
#include <string>
#include <string_view>
#include <vector>

namespace kokoro_sapi::g2p_en {

struct SpacyToken {
  std::u32string text;
  std::string tag;             // PTB fine-grained tag (spaCy tag_), "_SP" for whitespace tokens
  std::u32string whitespace;   // "" or " "
};

std::vector<SpacyToken> spacy_tokenize(std::u32string_view text);   // tags left empty

// misaki's subtokenize regex (splits a spaCy token into words, numbers, apostrophes, hyphen runs, camelCase parts)
std::vector<std::u32string> subtokenize(std::u32string_view word);

// Fills SpacyToken::tag. Deterministic, table-driven; see en_tagger.cpp for what it does and does not attempt.
struct TaggerOptions {
  bool heuristics = true;   // false: only the context-free tags (punctuation, CD, symbols, closed-class words)
};
class Lexicon;
// `lex` (may be null) answers "is this word in the gold lexicon" for the ALL-CAPS rules.
void guess_tags(std::vector<SpacyToken>& tokens, const TaggerOptions& options = {}, const Lexicon* lex = nullptr);

}  // namespace kokoro_sapi::g2p_en
