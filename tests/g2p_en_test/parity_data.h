#pragma once
// Reference data for g2p_en_test: the shared, loaded EnglishG2P, the recorded-espeak fake fallback, and the
// sentence sets (fixtures + held-out corpus) with the reference's own spaCy tokens.
#include <atomic>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "g2p_en.h"

namespace g2ptest {

using kokoro_sapi::g2p_en::EnglishG2P;

struct RefToken {   // final misaki token from en-us.json / en-gb.json (fixtures only)
  std::string text, phonemes, tag, source;
};

struct Sentence {
  std::string id, text;
  bool digits = false;
  std::vector<EnglishG2P::Token> spacy;   // the reference's spaCy tokens (text, tag, whitespace)
  std::string expected[2];                // [0] en-us, [1] en-gb
  std::vector<RefToken> ref_tokens[2];    // fixtures only
};

struct DataSet {
  std::string name;
  std::vector<Sentence> sentences;
};

const EnglishG2P& g2p();                    // both dialects loaded (aborts the test run if the lexicons are missing)
std::wstring misaki_dir();
std::wstring fixture_dir();
const DataSet& fixtures();                  // en-us.json/en-gb.json + en-oracle-fixtures.json
const DataSet& corpus();                    // en-oracle-corpus.json (the tag rules were tuned on this and fixtures)
const DataSet& heldout();                   // en-oracle-heldout.json (never looked at while tuning)

// Fallback answering from recorded EspeakFallback results (fixtures' fallback_calls, en-oov-words.json, the oracle
// files' fallback maps). Unknown words return "" and are counted.
const kokoro_sapi::g2p_en::WordFallback& fake_fallback();
std::size_t fallback_misses();
std::vector<std::string> fallback_missed_words();

}  // namespace g2ptest
