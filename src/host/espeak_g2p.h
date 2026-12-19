#pragma once
#include <string>
#include <string_view>

// eSpeak NG (linked statically, third_party/espeak-ng) driven the way Kokoro's Python reference drives it: phonemizer's
// EspeakBackend around espeak_TextToPhonemes, then misaki's mapping to Kokoro's phoneme symbols (phonemizer.h).
//
// eSpeak NG keeps its state in globals (the data path, the voice, the translator): every call below takes one
// process-wide mutex, and switches the voice when the language differs from the last call's.
namespace kokoro_sapi::host {

// The files eSpeak NG's LoadPhData needs: with one missing, espeak_Initialize prints an error and would call exit(1)
// without espeakINITIALIZE_DONT_EXIT, and with a damaged one it can crash, so they are checked first (espeak_files.h).
bool espeak_data_problem(const std::wstring& data_dir, std::string& error);

// espeak_Initialize(AUDIO_OUTPUT_SYNCHRONOUS, 0, <data_dir>, espeakINITIALIZE_DONT_EXIT), once per process. A path
// with characters outside the ANSI code page goes as its 8.3 form (paths.h path_for_ansi_api). Later calls return the
// first call's result (eSpeak NG cannot be pointed at other data once it has loaded some).
bool espeak_initialize(const std::wstring& data_dir, std::string& error);

// phonemizer.backend.EspeakBackend(language, preserve_punctuation=True, with_stress=True, tie='^',
// language_switch=remove_flags ? 'remove-flags' : 'keep-flags').phonemize([text])[0].strip(): eSpeak NG's IPA with
// '^' ties and the punctuation of `text` kept. `language` is an eSpeak language code ("es", "fr-fr", "en-us"), found
// the way phonemizer finds it: the first voice whose first language it is. False, with `error`, when eSpeak NG is not
// initialized or has no such voice; an empty `out` for text that has nothing to say.
bool espeak_phonemize(std::string_view text_utf8, const std::string& language, bool remove_flags, std::string& out,
                      std::string& error);

// misaki EspeakG2P(language)(text)[0]: the Kokoro phonemes of `text` in a language other than English (es, fr-fr,
// it, pt-br, hi). False only as espeak_phonemize fails.
bool espeak_g2p(std::string_view text_utf8, const std::string& language, std::string& phonemes, std::string& error);

// misaki EspeakFallback(british)(MToken(word))[0]: the Kokoro phonemes of one English word that misaki's lexicons do
// not have. Empty when eSpeak NG gives nothing (or is not initialized). This is the function g2p.cpp hands to the
// English G2P (g2p_en.h WordFallback).
std::string espeak_word_fallback(std::string_view word_utf8, bool british);

// English without its lexicons (g2p.h: a dialect whose lexicon files are missing or broken): a whole English text
// through eSpeak NG (en-us, or en-gb when british) and EspeakFallback's mapping, as if the text were one unknown word.
// `remove_flags`: eSpeak's "(fr)" language switch flags are cut out, as Kokoro Voice Trainer makes the phonemes that an
// added voice (voice_catalogue.h) is trained on; misaki's own EspeakFallback keeps them.
bool espeak_english_g2p(std::string_view text_utf8, bool british, std::string& phonemes, std::string& error,
                        bool remove_flags = false);

} // namespace kokoro_sapi::host
