#pragma once
#include <functional>
#include <string>
#include <string_view>

// The seam between the host and the English G2P (misaki's lexicon G2P ported to C++: src/g2p_en, the static library
// kokoro_g2p_en). The host owns this header and eSpeak NG; the English G2P owns its lexicons and rules and never calls
// eSpeak NG itself: for a word its lexicons cannot place it calls the fallback it is given.
//
// When src/g2p_en/CMakeLists.txt exists and defines the target kokoro_g2p_en, src/host links it and defines
// KOKORO_HAVE_G2P_EN, and English voices go through english_phonemes(); until then they use espeak_g2p.h's
// espeak_english_g2p (eSpeak NG alone).
namespace kokoro_sapi::g2p {

// misaki EspeakFallback.__call__ for ONE word (misaki passes MToken(text=word, tag='NN'); the tag is not used):
// `word_utf8` is the token's text as misaki has it (it may carry an apostrophe, a hyphen or a trailing full stop:
// "O'Reilly", "mmm-hmm", "St."), `british` selects en-gb over en-us. Returns the Kokoro-vocabulary phonemes, rating 2
// in misaki's terms, or "" when eSpeak NG gives nothing (misaki's (None, None)). Thread-safe (it takes eSpeak NG's
// lock); never throws. The host's implementation is host::espeak_word_fallback (espeak_g2p.h).
using EspeakWordFallback = std::function<std::string(std::string_view word_utf8, bool british)>;

// Implemented by kokoro_g2p_en: misaki en.G2P(trf=False, british=british, fallback=EspeakFallback(british), unk='')
// followed by KPipeline's tokens_to_ps, chunks joined by one space and stripped: exactly the "phonemes" field of
// tests/fixtures/g2p/en-us.json and en-gb.json for their "text". `text_utf8` is one piece of the engine's text (after
// its text rules: numbers, symbols and abbreviations already spelled out), normally one sentence, at most a few hundred
// characters; it may be empty or punctuation only. The result may be longer than the model's 510 tokens; the host
// splits it. Called on the host's synthesis thread only, never concurrently; it may call `fallback` any number of
// times. Must not throw (std::bad_alloc aside, which the host catches).
std::string english_phonemes(std::string_view text_utf8, bool british, const EspeakWordFallback& fallback);

} // namespace kokoro_sapi::g2p
