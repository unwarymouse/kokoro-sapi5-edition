#pragma once
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The text processing that Kokoro's Python reference wraps around eSpeak NG, ported exactly so that the phonemes the
// host gives the model are the ones the model was trained on: phonemizer-fork 3.3.2's EspeakBackend (punctuation
// kept out of eSpeak and put back afterwards, its line post-processing, the tie character) and misaki 0.9.4's
// espeak.py (EspeakG2P for the languages other than English, EspeakFallback for English words its lexicons lack).
// Nothing here calls eSpeak: the one call phonemizer makes per chunk of text comes in as a function, so all of it is
// testable against the reference fixtures (tests/fixtures/g2p) without eSpeak NG. espeak_g2p.h puts the two together.
namespace kokoro_sapi::host::phonemizer {

std::u32string to_u32(std::string_view utf8);   // invalid UTF-8 becomes U+FFFD
std::string to_utf8(std::u32string_view text);

// Python's str.isspace() (and so re's \s and str.strip() for str): the code points Unicode calls whitespace, plus
// U+001C..U+001F.
bool is_py_space(char32_t c);

// phonemizer's default punctuation marks (punctuation.py _DEFAULT_MARKS): ;:,.!?¡¿—…"«»“”(){}[]
bool is_mark(char32_t c);

// One run of punctuation (with the whitespace around it) that Punctuation.preserve took out of the text.
struct Mark {
    std::u32string text;
    char position = 'I';   // 'B' begins the text, 'E' ends it, 'I' inside, 'A' the text is nothing else
};
struct Preserved {
    std::vector<std::u32string> chunks;   // what eSpeak phonemizes, one call each; empty chunks are dropped
    std::vector<Mark> marks;
};
// Punctuation.preserve([text]) for one text (misaki passes one string, so the text is one "line" even with line breaks
// in it).
Preserved preserve(const std::u32string& text);
// Punctuation.restore(phonemized, marks, Separator(word=' '), strip=False): the phonemized chunks (as postprocess_line
// left them) with the marks put back. phonemizer returns a list; for one line it has one element, or none when there
// was neither text nor a mark.
std::vector<std::u32string> restore(std::vector<std::u32string> phonemized, std::vector<Mark> marks);

enum class LanguageSwitch { keep_flags, remove_flags };
// EspeakBackend._postprocess_line(line, ..., Separator(phone='', word=' '), strip=False) with with_stress=True and
// tie='^': what eSpeak returned for one chunk (its clauses joined by one space) becomes words each followed by one
// space, U+0361 ties become '^', and with remove_flags the "(en)"-style language switch flags are cut out.
std::u32string postprocess_line(std::u32string line, LanguageSwitch mode);

// The whole of EspeakBackend(language, preserve_punctuation=True, with_stress=True, tie='^', language_switch=mode)
// .phonemize([text]), each chunk given to `espeak` (UTF-8 in, eSpeak's clauses joined by one space out, as
// EspeakWrapper.text_to_phonemes returns them). nullopt where phonemizer returns an empty list; else its first
// element, not yet stripped.
std::optional<std::u32string> phonemize(const std::u32string& text, LanguageSwitch mode,
                                        const std::function<std::string(const std::string& chunk_utf8)>& espeak);

// str.strip() with Python's whitespace.
std::u32string py_strip(std::u32string_view s);
// str.replace(old, new): every non-overlapping occurrence, left to right.
void replace_all(std::u32string& s, std::u32string_view from, std::u32string_view to);

// misaki EspeakG2P.__call__ (version None), split around the eSpeak call: misaki_g2p_input is the text handed to
// phonemizer (« » to “ ”, then ( ) to « »), misaki_g2p_output what it makes of phonemizer's ps[0].strip() (the tie
// pairs to Kokoro's single symbols, '^' and '-' removed, « » back to ( )).
std::u32string misaki_g2p_input(std::u32string text);
std::u32string misaki_g2p_output(std::u32string raw);

// misaki EspeakFallback.__call__ (version None) after the eSpeak call: `raw` is phonemizer's ps[0].strip() for one
// English word (en-us, or en-gb when british).
std::u32string misaki_fallback_output(std::u32string raw, bool british);

} // namespace kokoro_sapi::host::phonemizer
