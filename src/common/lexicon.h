#pragma once
#include <string>
#include "text_rules.h"

// The speech text rules in a per-user JSON file (spec 3.4a), written by the settings window and read by the engine:
//   { "version": 1, "replacements": [ { "from": "NVDA", "to": "N V D A", "whole_word": true } ],
//     "censor": { "enabled": true, "replacement": "bleep", "words": [ ... ] }, "links": "site", "numbers": true,
//     "foreign_scripts": true, "roman_numerals": true, "symbol_repeats": true, "symbols": true, "repeated_letters": true, "long_words": true,
//     "long_word_limit": 20, "bias": "common" }
// Reading is lenient: a missing key, or one of the wrong type, keeps its default (so a 1.0 file, without "symbols",
// reads it as true, a 1.0 or 1.1 file, without the 1.2 keys, reads them as true, true and 20, a file from before
// 1.3, without "bias", reads it as "common", and one from before 1.6, without "roman_numerals" and "symbol_repeats",
// reads both as true, and one from before 1.7, without "foreign_scripts", reads it as true; the settings window has no
// control for "roman_numerals" and "foreign_scripts" and writes back what it found, and
// shows "symbol_repeats" as its "Say a repeated symbol once" box); "long_word_limit" is an
// integer, clamped to kMinLongWordLimit..kMaxLongWordLimit (10..100); a replacement without a non-empty "from" and
// empty or non-string censor words are skipped; "links" is "site", "link", "skip" or "full" (anything else: "site"); "bias" is one of
// bias_names() in any case, stored in lower case (anything else: "common"); comments and a UTF-8 BOM are allowed. Only
// a file that cannot be read, or is not a JSON object, is malformed.
namespace kokoro_sapi {
std::wstring lexicon_path();                                                        // %LOCALAPPDATA%\Kokoro TTS\lexicon.json
// Missing file -> defaults and true; malformed -> defaults, false and an error line; unknown keys ignored.
// A censor list that holds exactly the default words (in any order) loads as an empty censor_words, so a later
// update of the default list reaches users who never edited theirs.
bool load_lexicon(const std::wstring& path, TextRules& out, std::string& error);
// Writes the default censor list out when censor_words is empty, so the user sees and can edit it; UTF-8, indented.
bool save_lexicon(const std::wstring& path, const TextRules& rules, std::string& error);   // creates folders; writes .tmp then MoveFileEx-replaces; an unreadable old file is kept as .bak, and when that fails nothing is replaced
// Re-reads the file when its last-write time changes (one GetFileAttributesEx per call); one per engine instance.
// A file that appears or disappears counts as a change (no file: the defaults). A malformed file keeps the rules in
// use and sets `problem` once, at the call that finds it, for the caller to log; one that another program holds open is
// said once too, and tried again at each call. Not thread-safe: Speak alone uses it.
class LexiconCache {
public:
    explicit LexiconCache(std::wstring path = lexicon_path());
    const TextRules& current(std::string& problem);
private:
    std::wstring path_; TextRules rules_; unsigned long long last_write_ = 0; bool loaded_ = false;
};
}
