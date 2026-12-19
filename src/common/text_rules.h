#pragma once
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace kokoro_sapi {

struct BiasDictionary;   // bias.h

// Speech text rules (spec 3.4a): what a sentence piece says, rewritten just before it goes to the voice; the events
// keep the original text. Pure functions on UTF-16 text. "Letter" and "digit" for word boundaries and neighbours are
// GetStringTypeW's C1_ALPHA and C1_DIGIT; the digits of a number are ASCII 0-9.

enum class LinkMode { Site, Link, Skip, Full };
struct Replacement { std::wstring from; std::wstring to; bool whole_word = true; bool operator==(const Replacement&) const = default; };
// What TextRules::long_word_limit may be: lexicon.cpp clamps what it reads to it, and the settings window what it writes.
constexpr unsigned kMinLongWordLimit = 10, kMaxLongWordLimit = 100;

struct TextRules {
    std::vector<Replacement> replacements;
    bool censor_enabled = true;
    std::wstring censor_replacement = L"bleep";
    std::vector<std::wstring> censor_words;     // empty = use default_censor_words()
    LinkMode links = LinkMode::Site;
    bool numbers = true;
    bool foreign_scripts = true;                // name_foreign_scripts (1.7); no control in the settings window
    bool roman_numerals = true;                 // rewrite_roman_numerals (1.6); no control in the settings window
    bool symbol_repeats = true;                 // collapse_symbol_repeats (1.6)
    bool symbols = true;                        // trim_symbol_runs (1.1)
    bool repeated_letters = true;               // trim_letter_runs (1.2)
    bool long_words = true;                     // skip_long_words (1.2)
    unsigned long_word_limit = 20;              // 10..100 (lexicon.cpp clamps on read; TextPage clamps on apply)
    std::wstring bias = L"common";              // one of bias_names() (bias.h, 1.3); the engine loads its dictionary
    bool operator==(const TextRules&) const = default;
};

// What a piece cut hard from the same text continues (spoken_texts passes it from piece to piece). Each shortening rule
// reads its own part when the text starts and leaves there what the text ends in; the other parts it leaves alone.
struct RunState {
    // The symbol character of the repeat the text goes on with / ends in (collapse_symbol_repeats): its UTF-16 units,
    // the rest zero; all zero = none. A fixed array, so the state stays a plain value that copies without allocating;
    // a character longer than this (a symbol with many marks: no emoji sequence in use comes near) is not carried.
    std::array<wchar_t, 16> symbol{};
    // The text goes on after / ends in a letter, a digit, ')' or ']' (collapse_symbol_repeats): a '+' run there is said
    // whole ("C++" cut after the "C").
    bool operand = false;
    size_t symbols = 0;     // length of the symbol run the text goes on with / ends in
    char32_t letter = 0;    // the letter (case-folded) of the letter run the text goes on with / ends in, 0 = none
    size_t letters = 0;     // its length
    size_t word = 0;        // characters of the word the text goes on with / ends in (0 = none)
    bool link = false;      // the text goes on with / ends in a link (rewrite_links): the rest of it is not read
};

// A letter or a digit: GetStringTypeW's C1_ALPHA or C1_DIGIT (ASCII without the call). What a whole word may not touch,
// here and in the normalization bias (bias.h).
bool is_letter_or_digit(wchar_t c);

// Whether text[i, ...) goes on with a word: a letter or a digit right before it, the combining marks on that letter looked
// through (the vowel signs of Hindi, decomposed accents). No whole word starts there.
bool inside_word(std::wstring_view text, size_t i);

// Common English swear words with their usual forms (plurals, -ing, -in) and slurs, lower case; words that are as often
// ordinary (prick, chink, spic, pussy) are not in it.
const std::vector<std::wstring>& default_censor_words();

// Outside -99..99 the digits one by one ("one zero zero", "minus one two zero"). Tens and units are joined by a space.
std::wstring number_to_words(int value);                 // -99..99: "zero", "seventeen", "ninety nine", "minus five"
// One word per ASCII digit, joined by spaces; any other character is skipped.
std::wstring speak_digits(std::wstring_view digits);     // "4435" -> "four four three five" ("0" -> "zero")
// A leading 0 reads digit by digit ("034" -> "zero three four", "007" -> "zero zero seven", "000" -> "zero zero
// zero"), as does anything that is not exactly three ASCII digits.
std::wstring three_digit_words(std::wstring_view d3);     // "934" -> "nine thirty four", "105" -> "one oh five", "900" -> "nine hundred", "110" -> "one ten"
// Spec §3.4a number rule on standalone digit runs (optional leading '-', thousands separators ',', decimal '.').
// A group is a digit run with the runs glued to it by '.' or ',' (each followed by a digit). It is rewritten when it
// is a whole number, a decimal (one '.') or a thousands form (1-3 digits, then ",ddd" groups, then maybe a decimal
// part); any other group ("1.2.3", "192.168.1.1", "3,14", "1,2345") is left to espeak-ng whole. The integer part
// (separators removed): 1-2 digits -> number_to_words, exactly 3 -> three_digit_words, 4 or more -> speak_digits; a
// decimal part -> " point " + speak_digits. Groups joined by a '-' that has a digit on each side form a chain
// ("555-1234", "10-20"): the hyphens stay, and every group of a chain in which one integer part has 4 or more digits
// reads digit by digit (phone numbers and ISO dates: "1-800-555-1234" -> "one-eight zero zero-five five five-one two
// three four"), while other chains go group by group ("10-20" -> "ten-twenty", "100-200" -> "one hundred-two
// hundred"). A '-' right before the first group is "minus " when start of text, whitespace or '(' precedes it. A
// chain is left alone, whole, when a letter, a digit, ':' or '/' touches it on either side (x86, MP3, 1st, 10:30,
// 1/2, dates with slashes).
// NumberStyle::g2p is the rule for Kokoro's English, whose G2P (misaki's) reads numbers itself, better than the words
// above for amounts, years, thousands, decimals, ordinals and units ("$5.20", "1999", "8,000,000", "128GB"): of the
// groups the rule would read, it writes out only a chain with a group of 4 or more digits other than an ISO date
// dddd-dd-dd or a range (phone numbers: "555-1234" -> "five five five-one two three four"; the G2P would read "five hundred fifty
// five-twelve thirty four"), a single group of two or more digits with a leading zero and no separator, digit by digit
// ("007" -> "zero zero seven"; the G2P says "seven"), and the minus sign the rule reads, as "minus " before the number
// as written ("It was -5 degrees" -> "It was minus 5 degrees": the G2P drops "-5" there). Two more it gets wrong: an amount
// in dollars, pounds or euros with one decimal gets its second ("$1.5" -> "$1.50"; the G2P says "one dollar and five
// cents"), and feet and inches, 1 or 2 digits on each side of an apostrophe, a space for it ("5'10" -> "5 10"; the G2P
// reads 510). A range of years 1000-2099 ("1914-1918", "1914-18") and a chain with a thousands comma ("1,000-2,000") get
// spaces around the hyphen ("1914 - 1918"), so that the G2P reads each number by itself. The rest stays as written.
enum class NumberStyle { words, g2p };
std::wstring rewrite_numbers(std::wstring_view text, NumberStyle style = NumberStyle::words);
// Links, left to right: "http://" or "https://" (any case) not glued to a letter, digit or one of - _ @ / \ (after a
// '.' one starts a new address: "here.https://x.y"), up to its end; "www." not glued to a letter, digit or one of
// . - _ @ / \, up to its end; an e-mail address ([A-Za-z0-9._%+-]+ "@" a domain ending in "." and 2 or more letters);
// and a bare domain: label(.label)+ of [A-Za-z0-9-] labels at the start of a word (start of text, whitespace or an
// opening bracket or quote before it) whose last label is a known top-level domain (a fixed list of common ones: com,
// org, net, io, co, uk, de, app, dev, ...) in all lower or all upper case, not followed by "://", then a '/' and a
// path up to its end, or the end, whitespace or punctuation. A link that runs on ends at the next whitespace or at the
// first character beyond ASCII that is no letter, digit or combining mark, which no address holds unescaped: a dash
// (U+2014 in "https://x.y" U+2014 "it's"), an ellipsis, a curly quote, the punctuation of Chinese and Japanese text
// (U+3002, U+FF0C), an emoji; what follows it is read. Letters beyond ASCII (an international host or path) are part
// of it. So file names and words joined by a dot stay text ("readme.txt", "setup.exe", "Node.js", "home.then",
// "Hello.world", "It ends.In time", "Mr.Smith", "C:\dir\file.txt"), while "example.com", "github.io" and "bbc.co.uk" are links, as are, with any ending,
// "https://example.zip/x" and "www.example.md". Trailing . , ; : ! ? ) stay outside a link. The site is the host's
// last two labels, or its last three when there are three or more and the second-last is co, com, org, net, ac, gov or
// edu ("example.co.uk"), lower case and joined by " dot " (a user, port, path or query is not part of the host); a
// leading "www" label is left out first, so "www.gov.uk" is "gov dot uk".
// Site -> "link to <site>" ("link" when no host is found, or when `max_site_label` is not 0 and the site holds a word
// longer than it, which skip_long_words would take out: apply_text_rules passes the long-word limit while that rule is
// on, so a site is never said as "link to  dot com"), Link -> "link", Skip -> removed with one adjacent whitespace
// character (the one before it, else the one after), Full -> the text unchanged. A host of numbers only (an IP
// address) has no name: "link". `run`, when given: its `link` says that the text goes on with a link the piece before
// was cut in (a link heavier than a piece has no space to cut at), whose rest, up to where a link ends, is left out
// like the link itself; it comes back true when the text ends in a link.
// `words` are what is said: "link", "link to " and " dot " in English (link_words), in the voice's language for the
// others.
struct LinkWords { std::wstring_view link, link_to, dot; };
// The words for a voice's language (BCP-47: "es-ES", "fr-FR", "it-IT", "pt-BR", "hi-IN"; by the primary subtag, without
// ASCII case): Spanish "enlace", "enlace a ", " punto "; French "lien", "lien vers ", " point "; Italian "link", "link
// a ", " punto "; Portuguese "link", "link para ", " ponto "; Hindi "लिंक", "लिंक ", " डॉट ". English for any other
// language and for an empty one.
const LinkWords& link_words(std::string_view language);
std::wstring rewrite_links(std::wstring_view text, LinkMode mode, size_t max_site_label = 0, RunState* run = nullptr,
                           const LinkWords& words = link_words({}));   // http(s)://, www., name.tld/path, e-mail
// Spec §3.4a symbol runs: a run of more than `keep` consecutive characters that are neither letters, digits nor
// whitespace keeps its first `keep` characters and loses the rest: "!@$@$!@!@%$" -> "!@$", "Wow!!!!!! Really???" ->
// "Wow!!! Really???". A character is a code point (a surrogate pair is one) with what extends it: combining marks (no
// C1_ALPHA, C1_DIGIT or C1_SPACE class, C3_NONSPACING or C3_VOWELMARK: diacritics, vowel signs, VS1-VS16, the keycap
// U+20E3), ZWNJ, ZWJ (after a symbol it also takes the symbol that follows: an emoji ZWJ sequence), emoji skin tones
// U+1F3FB-U+1F3FF, tags U+E0020-U+E007F and VS17-VS256 U+E0100-U+E01EF; a regional indicator and the one after it are
// one flag. So an emoji sequence counts once and stacked diacritics stay with their letter. Its first code point says
// what a character is: whitespace (is_text_space), a letter or digit (C1_ALPHA or C1_DIGIT; beyond U+FFFF, where
// GetStringTypeW classes nothing, every code point outside the emoji and pictograph blocks U+1F000-U+1FAFF: CJK
// extensions, mathematical letters and digits, other scripts) or a symbol (anything else). Windows' character table is
// older than Unicode: a BMP code point it gives no class at all is a symbol only in U+2000-U+2BFF and U+2E00-U+2E7F
// (punctuation, arrows, dingbats: the newer emoji such as U+2705), elsewhere a letter (Georgian capitals, Javanese,
// newer Han). A sign glued to a number, - + # $ U+00A3 U+20AC U+00A5 right before an ASCII digit, is no symbol: it ends
// a run and stays ("Coffee.........$2.50" -> "Coffee...$2.50"). `run`, when given: its `symbols` is the length of the
// run the text goes on with (0: none; a piece cut hard from the same run, spoken_texts) and comes back as the length of
// the run the text ends in (0 when it ends in a letter, digit, whitespace or such a sign).
std::wstring trim_symbol_runs(std::wstring_view text, size_t keep = 3, RunState* run = nullptr);
// Spec 3.4d symbol repeats (1.6): a run of two or more of the same symbol character becomes one, the first as written:
// "**bold**" -> "*bold*", "a == b" -> "a = b", "### Title" -> "# Title". Characters, symbols and a sign glued to a
// number (which is no symbol and ends a run: "##1" stays, "###1" -> "##1") are trim_symbol_runs'; two characters are
// the same when all their code units are, so an emoji sequence is compared whole. Never collapsed: the marks that
// shape a sentence, . , ; : ! ? - ' " ( ) [ ] { } and U+2026 U+2013 U+2014 U+2018 U+2019 U+201C U+201D U+00AB U+00BB,
// the fullwidth and ideographic U+FF01 U+FF1F U+3002 U+FF0C U+3001 U+FF1B U+FF1A and the inverted U+00A1 U+00BF (by a
// character's first code point); the symbols whose count is the information, the rating stars U+2605 U+2606 U+2729 to
// U+2730 U+2B50 U+1F31F and the currency signs $ U+00A2 to U+00A5 and U+20A0 to U+20CF ("$$$" stays); and a run of '+'
// whose first '+' directly follows a letter, a digit, ')' or ']' ("C++", "i++", "arr[i]++"; "++i" and "a ++ b"
// collapse). `run`, when given: its `symbol` is the character the text goes on with (all
// zero: none) and comes back as the one the text ends in (none when it ends in anything else, in a '+' run said whole,
// or in a character longer than the field); its `operand` says that the text goes on after a letter, a digit, ')' or
// ']' and comes back as whether it ends in one. One pass, linear in the length of the text.
std::wstring collapse_symbol_repeats(std::wstring_view text, RunState* run = nullptr);
// Spec 3.4a repeated letters: a run of more than `keep` of the same letter keeps its first `keep` characters as written
// and loses the rest: "wwww" -> "www", "soooooo" -> "sooo", "AAAAAaaaa" -> "AAA". Characters are those of
// trim_symbol_runs (a letter with its marks is one; each goes or stays whole), and a letter is what that rule calls a
// letter or digit, less the digits (C1_DIGIT; beyond U+FFFF the mathematical digits U+1D7CE-U+1D7FF). Two letters are
// the same when their first code points are, case-insensitively: CharLowerW of each, which `letter` holds (beyond U+FFFF
// the code point as it is). Digits (their place value), symbols (the other rule's), whitespace and a sign glued to a
// number end a run and are never cut here. A word that holds a digit (a maximal run of letters and digits, as
// skip_long_words counts words) is a number or a code and is left whole, its letters in no run: "0xFFFFFFFF",
// "FFFF0000" and "1AAAA" keep their value, while "XXXXL" and "AAAA" are cut. Each word is looked through once before it
// is walked (still linear), and only as far as this text shows it: the part of a word cut hard by the splitter that
// does not hold its digit is walked as letters. `run`, when given: its `letter` and `letters` are the run the text goes
// on with (0 and 0: none) and come back as the run the text ends in (0 and 0 when it ends in anything but a letter, or
// in a word with a digit).
std::wstring trim_letter_runs(std::wstring_view text, size_t keep = 3, RunState* run = nullptr);
// Spec 3.4a long words: a word, a maximal run of letters and digits (characters and classes as in trim_letter_runs: a
// letter with its marks counts once; whitespace, symbols, hyphens, apostrophes and underscores end it), of more than
// `limit` characters is removed, the word alone: the whitespace around it stays, so its neighbours never run together
// (two spaces are nothing to the voice): "my key is laksjdhasd090a980sadasda ok" -> "my key is  ok". A letter of a
// script that writes no spaces between words (CJK ideographs, kana, bopomofo, Thai, Lao, Khmer, Myanmar, Tibetan) is a
// word of its own and never skipped, so a Chinese clause stays whole while a long Latin token glued to it still goes;
// Hangul is a letter like any other (Korean writes spaces). `run`, when given: its `word` is the length of the word the
// text goes on with (0: none), whose characters here count on from it, and comes back as the length of the word the
// text ends in (0 when it ends in anything but a letter or digit). A word that goes on past the end of the text is
// judged on what it has so far: a later text that takes it past the limit loses the rest, while the part already given
// back stays.
std::wstring skip_long_words(std::wstring_view text, size_t limit, RunState* run = nullptr);
// One left-to-right pass over the text: at each position the first rule (longest `from` first, equal lengths in list
// order) whose `from` matches there, compared on CharUpperBuffW copies, is replaced by its `to` as written, and the
// pass goes on after the matched text (each source span once; the output is not searched again). A whole-word rule
// matches only where neither neighbour in the original text is a letter or digit, or a mark on one. Rules with an empty `from` are
// ignored.
std::wstring apply_replacements(std::wstring_view text, const std::vector<Replacement>& rules);  // longest `from` first, case-insensitive
// The same pass with every (non-empty) word as a whole-word rule whose replacement is `replacement`.
std::wstring apply_censor(std::wstring_view text, const std::vector<std::wstring>& words, std::wstring_view replacement);  // whole word, case-insensitive
// links -> symbol repeats -> symbols -> repeated letters -> replacements -> foreign scripts -> Roman numerals -> bias ->
// censor -> long words
// -> numbers (each shortening rule only when its flag is on: rules.symbol_repeats (every voice), rules.symbols,
// rules.repeated_letters, rules.long_words with
// rules.long_word_limit; foreign scripts, name_foreign_scripts (foreign_scripts.h, 1.7), only when english_voice &&
// rules.foreign_scripts, after the replacements, so that a replacement can give a foreign word a reading; Roman numerals, rewrite_roman_numerals (roman_numerals.h, 1.6), only when english_voice &&
// rules.roman_numerals, before the bias, which spells acronyms as single capital letters ("ID" -> "I D") that the
// rule must never read as numerals, and the number rule reads the digits it writes; the bias, apply_bias,
// only when english_voice and `bias` is given and not empty: the caller loads the dictionary that rules.bias names,
// whose words are English; censor only when rules.censor_enabled, with default_censor_words() (English) only for an
// english_voice: a list of the user's own applies to every voice; numbers only when english_voice && rules.numbers, in
// NumberStyle::g2p, as Kokoro's English G2P reads the rest).
// The symbol-run and letter rules keep 3.
// The censor uses default_censor_words() when rules.censor_words is empty, and "bleep" when rules.censor_replacement is.
// `run` goes to the four shortening rules, each of which reads and leaves its own part; a rule that is off leaves its
// part at 0 (none).
// `language` is the voice's (BCP-47, the catalogue's): a voice that is not English says links in it (link_words).
std::wstring apply_text_rules(std::wstring_view text, const TextRules& rules, bool english_voice, RunState* run = nullptr,
                              const BiasDictionary* bias = nullptr, std::string_view language = {});

} // namespace kokoro_sapi
