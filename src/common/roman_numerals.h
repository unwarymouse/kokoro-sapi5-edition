#pragma once
#include <string>
#include <string_view>

namespace kokoro_sapi {

// The speech text rule for Roman numerals (spec 3.4c, layer 2). eSpeak NG reads a numeral of two or more letters and
// value 2 to 49 as its bare number (layer 1, the patched English dictionary), except a lone "VI", which it spells as
// the abbreviation; this rule rewrites what it cannot know. It runs right after the user's replacements and before
// the normalization bias (apply_text_rules), which spells acronyms as single capital letters ("ID" -> "I D").
//
// It sees one piece of what is said at a time (the splitter's pieces, the early cut's), called "the text" here.
// A numeral is a maximal run of the capital ASCII letters I V X L C D M in strict modern form (value 1 to 3999;
// "IIII", "VX" and "IC" are none), a single C, D, L or M never. Before it: the start of the text, whitespace, or an opening
// bracket or quote. After it: the end, whitespace, one of . , ; : ! ? ) ] } > " or a closing quote, or a possessive
// ('s or U+2019 s, followed by no letter or digit), which stays. Anything else on either side (a hyphen, a letter, a
// digit): no numeral. Markdown's emphasis marks, one or more of * _ ~ and the backtick, are looked through: right before
// a word, or right after a word or a numeral, they are no part of it when its words are compared with the lists, and
// they count as a boundary before and after a numeral ("**World War I**", "an *IV* drip"), but only when no letter or
// digit stands right before the marks before it, or right after the marks after it: inside an identifier they are none
// ("an IV_drip line", "Final Fantasy X_Y", "a*IV drip" stay); they stay in the text.
// "The words before" are the words separated from the numeral and from each other by exactly one
// space (U+0020 or U+00A0); "the word after" is separated from the numeral (or its possessive) the same way. Two
// spaces, a tab or a line break end the context: NVDA joins separate screen elements with two spaces. A word is a run
// of letters, digits and apostrophes (not leading ones) and may end in one full stop; a word before that hyphens join
// to the words before it is read by its last part, except as a regnal name ("Hans-Adam"). A listed phrase matches
// when the last words, lower case, are it; U+2019 counts as an apostrophe. Every context is read from the text as it
// came in. A single I, V or X stays when the word before it is a single capital letter, or the word after it is one
// other than A and I ("Category I D", "Scene X Y": spelled words). Then the first part that applies wins:
//  1. heading: the words before end in a heading word or phrase, and the value is at most 89 (no C, D or M: "Psalm
//     CXIX" stays): the number in digits ("Super Bowl LVIII" -> "Super Bowl 58"); a single I, V or X only when the
//     phrase starts with a capital letter in the text ("Part I", "Volume V"; not "in part I agree", "volume V"); a
//     single I not after a phrase of one word when the word after it is in after_pronoun_i, the pronoun ("The Best
//     Book I Read This Year"; but "World War I took", after two words, is the numeral).
//  2. ruler: the words before end in a regnal name (one or two words, the longest) whose first letter in the text is
//     a capital ("innocent IV" stays), maybe followed by "the": "the " (unless "the" is there) and the ordinal in
//     words for 2 to 99 ("Henry VIII" -> "Henry the eighth"). A single V or X only when regnal_single_letter lists
//     that letter for the name ("Henry V"; "Michael X" stays), a royal title stands before the name ("Queen Mary V")
//     or a possessive follows ("Michael X's"); a single I only by the title or the possessive, whatever word
//     follows ("Queen Elizabeth I never married", "Charles I's"); a single V or X followed by a full stop,
//     whitespace and a capital letter is an initial and stays in every case ("James V. Forrestal").
//  3. intravenous: never when the word before is in iv_not_before ("Class IV medications"); otherwise the token "IV"
//     or "iv" becomes "I V" when (a) the word before is in iv_before and the word after,
//     if there is one, is not in iv_not_after and does not begin with a capital letter ("the IV Corps", "the IV
//     Olympiad" stay); or (b) the word after is in iv_after_clear; or (c) the word after is in iv_after_generic and
//     the word before is in iv_before_weak or the token is the first word of the text (nothing before it but
//     whitespace and opening brackets or quotes: "Diablo III, IV use" stays). Punctuation may follow the word after.
//  4. title: a single V, a single X or "VI" listed for the title the words before end in: "5", "10" or "6" ("Grand
//     Theft Auto V", "Civilization VI"; "Diablo VI" stays).
// Anything else stays as written. The lists come from data/roman/lists.json (roman_lists.inc, generated). One pass,
// linear in the length of the text: each numeral looks at no more than four words before it and one after, and a
// word longer than any listed one ends the look. No exceptions beyond std::bad_alloc.
std::wstring rewrite_roman_numerals(std::wstring_view text);

// 1..99 in words: "first", "twelfth", "twenty third", "ninety ninth"; anything else: empty.
std::wstring ordinal_words(int n);

} // namespace kokoro_sapi
