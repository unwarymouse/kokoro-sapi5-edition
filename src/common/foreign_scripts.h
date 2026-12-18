#pragma once
#include <string>
#include <string_view>

namespace kokoro_sapi {

// The speech text rule for letters of a script an English voice cannot read (spec 3.4e, 1.7). eSpeak NG says something
// for every such character ("Japanese letter" for each kana, "Thai letter E zero four four", "letter two one six two",
// "Hebrew shin", or a Cyrillic or Greek word spelled by its letters' names); this rule names the script once. It runs
// right after the user's replacements and before the Roman numerals (apply_text_rules), for English voices only: the
// words it writes are English.
//
// A run starts and ends with a letter of one listed script and holds, between its letters, nothing but letters of that
// script, whitespace, symbols, punctuation, digits and combining marks; a letter of any other script (Latin, Hangul,
// another listed script) or a Roman numeral character ends it. The digits, punctuation and symbols in a script's block
// (the baht sign, the Greek question mark, the Arabic question mark) are not its letters: a run never starts or ends
// with one. Combining marks, joiners and variation selectors (VS1 to VS256) right after the last letter belong to the
// run. The run becomes the script's name and "letters" ("Japanese letters"); what stands before
// and after it stays ("(Japanese letters)"). Kana and Han (with bopomofo) are one script: "Japanese" when the run holds
// a kana, "Chinese" when it does not. A run of one letter (marks are not counted) becomes "<name> letter" for the
// scripts whose characters eSpeak NG cannot name; for those whose letters it names (Greek, Cyrillic, Hebrew, Arabic) it
// stays as written, as does a run of theirs in which no two letters stand next to each other (alpha + beta = gamma).
// The scripts: Japanese, Chinese, Thai, Lao, Tibetan, Burmese, Khmer, Ethiopic, Syriac, Thaana, Odia, Telugu,
// Mongolian, Hebrew, Arabic, Cyrillic, Greek (docs/research/scripts/2026-11-15-foreign-scripts.md); the scripts eSpeak
// NG reads as words (Hangul, Devanagari, Bengali, Tamil, Georgian, Armenian and others) are left alone.
// A Roman numeral character, U+2160 to U+217F, becomes its value in digits (U+2162 -> "3", U+216B -> "12").
// The words and the digits are set off by one space from a letter or digit that touches them on either side
// (kana between "Valis" and "2" -> "Valis Japanese letters 2", kana and U+2162 -> "Japanese letters 3"). One pass, linear in the length of
// the text. No exceptions beyond std::bad_alloc.
std::wstring name_foreign_scripts(std::wstring_view text);

} // namespace kokoro_sapi
