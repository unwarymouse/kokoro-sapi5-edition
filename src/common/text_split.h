#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace kokoro_sapi {

// UTF-16 code units, relative to the string passed in. sentence_end (split_sentences): false for each part cut
// from a longer piece but its last, true for a span that ends at a terminator, a line break or the end of the text.
// join (a cut away from a clause mark, split_sentences' or QuickStart's, speak_plan.h): 1 the next span goes on mid-clause
// from this one, 2 this one goes on from the span before it, 3 both; the host keeps less silence at such a join
// (protocol.h kSynthJoinNext, kSynthJoinPrev).
struct TextSpan { size_t offset; size_t length; bool sentence_end = true; uint8_t join = 0; };

// Per-character cost in "letters", from the Godot Piper project's measurements: a letter, mark, space,
// control or prose punctuation . , ; : ' " - ( ) ? ! costs 1; any other ASCII symbol 4; a digit 6
// (read as number words); anything else that is not a letter (symbols, emoji) 8. A low surrogate costs 0
// (its high surrogate carried the weight). The classes come from GetStringTypeW; text_split.cpp lists
// the few characters whose weight strays from this rule.
int char_weight(wchar_t c, wchar_t next = 0);
size_t text_weight(std::wstring_view text);

// A clause mark: , ; : - U+2013 U+2014 (where split_sentences, early_cut and quick_cut prefer to cut).
bool is_clause_mark(wchar_t c);

// Whitespace, here and in split_words: iswspace, U+00A0, U+3000 and U+2000-U+200A.
bool is_text_space(wchar_t c);

// UTF-16 surrogates: a high one and the low one after it are one code point beyond U+FFFF.
inline bool is_high_surrogate(wchar_t c) { return c >= 0xD800 && c <= 0xDBFF; }
inline bool is_low_surrogate(wchar_t c) { return c >= 0xDC00 && c <= 0xDFFF; }

// A combining mark as GetStringTypeW classes it: no letter, digit or space class (CT_CTYPE1, which gives the marks
// none), nonspacing or a vowel mark (CT_CTYPE3): diacritics, vowel signs, VS1-VS16, the keycap U+20E3. It belongs to
// the character before it (char_weight: it costs 1; text_rules: it extends a character).
bool is_combining_mark(wchar_t c);

// Sentence pieces. A sentence ends at . ! ? U+2026 U+0964 U+0965 (the Devanagari danda) U+3002 U+FF01 U+FF1F (plus any directly following
// terminators and closing quotes or brackets: " ' ) ] U+2019 U+201D and the CJK U+300D U+300F U+3011
// U+3009 U+300B U+FF09 U+FF63) when followed by whitespace or the end (a run holding one of the CJK
// U+3002 U+FF01 U+FF1F ends it whatever follows: CJK text puts no space after them), or at a line break
// (LF, VT, FF, CR, U+0085, U+2028, U+2029). A '.' right after a letter does not end a sentence when its
// word (back to whitespace or the piece's start) holds no digit and either its last run of letters is a
// single letter ("A." "U.S." "e.g." "i.e.") or its letters are Mr Mrs Ms Dr St vs etc No Prof Sr Jr Inc
// Ltd (case-insensitive). `language` is the voice's BCP-47 tag: for Spanish and Portuguese ("es", "pt") "Sr.", "Sres."
// and "Srs." are titles before a name ("Sr. Ruiz"), never a sentence end; for any other (or none) "Sr." is the English
// suffix ("John Smith Sr. Then" ends a sentence). Only a '.' ends a run of letters; apostrophes, quotes and other marks in the
// word are skipped, so "didn't." and "John's." end a sentence, as does "1990s." (a digit). Pieces are
// trimmed of whitespace at both ends and keep trailing punctuation; whitespace-only stretches produce no
// piece. A piece heavier than max_weight is cut after the last , ; : or dash (- U+2013 U+2014) within
// budget that is followed by whitespace and is not the first character of the text left to cut (keeping
// the punctuation with the left part; "1,000" and "10:30" stay whole, a leading "- " is no cut), else at
// the last space, else hard (taking at least one character, never half a surrogate pair, and moved back to
// the start of a character when that leaves the part one: not before a combining mark, ZWNJ, ZWJ, variation
// selector, skin tone or tag, not right after a ZWJ, not between the two regional indicators of a flag);
// max_weight 0 means no cutting. Every part of a cut piece but the last has sentence_end false. A cut at a space or a
// hard one, not after a clause mark, sets join 1 on the part before it and 2 on the part after it.
std::vector<TextSpan> split_sentences(std::wstring_view text, size_t max_weight = 200, std::string_view language = {});

// The early cut of a Speak's first piece (spec 3.4b C). For a piece that weighs more than `over`: the offset just
// after the first clause mark (, ; : - U+2013 U+2014) that is not the piece's first character, that whitespace
// follows, and that leaves at least `min_side` of weight before the cut (the mark included) and after it (from the
// next non-space on). 0 when the piece is not heavier than `over` or has no such mark.
size_t early_cut(std::wstring_view piece, size_t over, size_t min_side);

// QuickStart (spec 3.4b C, HKCU QuickStart 0 off, 1 balanced, 2 fastest): how a Speak's first sentences are cut so
// the first audio comes soon and every later piece is synthesized while the one before it plays. The first piece is
// cut to about first_target; each next part may weigh about `growth` times the one before (the host synthesizes
// about four times faster than it speaks, so that is hidden behind the playback), until parts are sentence-sized.
struct QuickStartCut {
    size_t first_over = 0;      // 0: no cut; a Speak's first piece heavier than this is cut
    size_t first_target = 0;    // the weight its first part aims at
    size_t min_words = 4;       // words on each side of a cut, at least
    double growth = 3.0;        // a later part aims at this many times the weight of the part before it
    std::string language;       // the voice's BCP-47 tag: whose function words guide the cut (and, in build_steps,
                                // whose titles split_sentences knows)
};
// The cut for QuickStart `level` (0, 1, 2; others count as 1) and a voice of `language`.
QuickStartCut quick_start_cut(int level, std::string_view language);

// Where to cut `piece` for a first part of about `target` weight, at whitespace: the offset where the first part ends
// (before the whitespace), 0 for no cut. In order of preference, within a window around the target: after a clause
// mark (, ; : dash), before a conjunction, preposition or relative word of the language's small table, then (only
// within a narrower window) at a plain word boundary; failing those, a clause mark or function word further away,
// then the plain word boundary nearest the target. Never inside brackets or quotes, between two digits ("1 000"),
// after a word that ends in '.' (an abbreviation), after a determiner, possessive or preposition, or before a Hindi
// postposition; at least `min_words` words on each side.
size_t quick_cut(std::wstring_view piece, size_t target, size_t min_words, std::string_view language);

// Whitespace-separated words of a piece (offsets relative to the piece).
std::vector<TextSpan> split_words(std::wstring_view piece);

// One byte offset per word, spread over [0, total_bytes) in proportion to the words' weights, rounded
// down to an even number (16-bit samples), non-decreasing, first = 0 (all 0 when the words weigh
// nothing). Empty words -> empty result.
std::vector<uint64_t> place_word_offsets(std::wstring_view piece, const std::vector<TextSpan>& words, uint64_t total_bytes);

// Where a bookmark at piece[char_offset] goes in the piece's audio, given the words and their place_word_offsets: at
// the offset of the first word that starts at or after char_offset (a tie, so a stable sort that has the bookmark
// first keeps it ahead of that word's event), or at the end of the audio (total_bytes rounded down to even) when no
// word follows. With no words at all: 0, or the end for a bookmark at the end of the text.
uint64_t place_bookmark_offset(std::wstring_view piece, const std::vector<TextSpan>& words,
                               const std::vector<uint64_t>& word_offsets, size_t char_offset, uint64_t total_bytes);

} // namespace kokoro_sapi
