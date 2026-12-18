// The speech text rule for Roman numerals (spec 3.4c, layer 2); see roman_numerals.h. One left-to-right scan that
// copies the text it does not rewrite; every context is read from the piece as it came in.
#include "roman_numerals.h"
#include <windows.h>
#include <algorithm>
#include <cwchar>
#include <iterator>
#include "text_rules.h"
#include "text_split.h"

namespace kokoro_sapi {

namespace {

// A title or a regnal name, and whether a single V, a single X and "VI" after it count (titles; regnal_single_letter,
// which never lists VI).
struct RomanListed { std::wstring_view name; bool v; bool x; bool vi; };

#include "roman_lists.inc"

// No listed word is longer than this; a longer word ends the look back (or forward), so a numeral after a huge token
// costs no more than one after a short one.
constexpr size_t kMaxWordLength = 32;
// The most words a numeral looks back at: a royal title, a name of two words and "the" ("Pope John Paul the I").
constexpr size_t kMaxWordsBefore = 4;
static_assert(kTitlesMaxWords <= kMaxWordsBefore && kHeadingWordsMaxWords <= kMaxWordsBefore &&
              kRegnalNamesMaxWords + 2 <= kMaxWordsBefore && kRegnalSingleLetterMaxWords <= kRegnalNamesMaxWords);

constexpr const wchar_t* kOrdinalUnits[] = {L"", L"first", L"second", L"third", L"fourth", L"fifth", L"sixth",
                                            L"seventh", L"eighth", L"ninth", L"tenth", L"eleventh", L"twelfth",
                                            L"thirteenth", L"fourteenth", L"fifteenth", L"sixteenth", L"seventeenth",
                                            L"eighteenth", L"nineteenth"};
constexpr const wchar_t* kOrdinalTens[] = {L"", L"", L"twentieth", L"thirtieth", L"fortieth", L"fiftieth", L"sixtieth",
                                           L"seventieth", L"eightieth", L"ninetieth"};

constexpr wchar_t kRightQuote = 0x2019;   // ’ : an apostrophe, a closing quote

bool is_roman_letter(wchar_t c) { return c != 0 && std::wcschr(L"IVXLCDM", c) != nullptr; }
bool is_apostrophe(wchar_t c) { return c == L'\'' || c == kRightQuote; }
// What separates the words a phrase is made of: a space or a no-break space, nothing else.
bool is_word_gap(wchar_t c) { return c == L' ' || c == 0x00A0; }
bool is_word_char(wchar_t c) { return is_letter_or_digit(c) || is_apostrophe(c); }
// Markdown's emphasis marks ("**World War I**", "_Henry VIII_", "~~gone~~", "`code`"): looked through around a word
// or a numeral, and a boundary on either side of a numeral outside an identifier (marks_end_word, marks_start_word).
bool is_emphasis_mark(wchar_t c) { return c == L'*' || c == L'_' || c == L'~' || c == L'`'; }
// Past the emphasis marks that start at t[i].
size_t after_marks(std::wstring_view t, size_t i) {
    while (i < t.size() && is_emphasis_mark(t[i])) ++i;
    return i;
}
// Before the emphasis marks that end just before t[i].
size_t before_marks(std::wstring_view t, size_t i) {
    while (i > 0 && is_emphasis_mark(t[i - 1])) --i;
    return i;
}
// A mark run is a boundary of a numeral only outside an identifier: no letter or digit right after the marks that start
// at t[i] (the end: "an IV_drip line", "Final Fantasy X_Y" stay) or right before those that end before t[i] (the
// start: "a*IV drip" stays). "_Henry VIII_ ruled" and "an *IV* drip" have whitespace there.
bool marks_end_word(std::wstring_view t, size_t i) {
    const size_t past = after_marks(t, i);
    return past == t.size() || !is_letter_or_digit(t[past]);
}
bool marks_start_word(std::wstring_view t, size_t i) {
    const size_t first = before_marks(t, i);
    return first == 0 || !is_letter_or_digit(t[first - 1]);
}

// What may stand right before a numeral: whitespace, an opening bracket or quote, an emphasis mark. closes_numeral
// takes the closing form of each ("{Chapter IV}", "<Chapter IV>") and the marks.
bool opens_numeral(wchar_t c) {
    return is_text_space(c) || (c != 0 && std::wcschr(L"([{<\"'", c) != nullptr) || c == 0x201C || c == 0x2018 ||
           c == 0x00AB || is_emphasis_mark(c);
}

// The value of a numeral in strict modern form, M{0,3}(CM|CD|D?C{0,3})(XC|XL|L?X{0,3})(IX|IV|V?I{0,3}); 0 for anything
// else. Reads no more than 15 letters of `s`, however long it is.
int roman_value(std::wstring_view s) {
    size_t i = 0;
    int value = 0;
    const auto take = [&](wchar_t c) {
        if (i < s.size() && s[i] == c) {
            ++i;
            return true;
        }
        return false;
    };
    for (int k = 0; k < 3 && take(L'M'); ++k) value += 1000;
    const auto digit = [&](wchar_t one, wchar_t five, wchar_t ten, int unit) {
        if (i + 1 < s.size() && s[i] == one && s[i + 1] == ten) {
            i += 2;
            value += 9 * unit;
        } else if (i + 1 < s.size() && s[i] == one && s[i + 1] == five) {
            i += 2;
            value += 4 * unit;
        } else {
            if (take(five)) value += 5 * unit;
            for (int k = 0; k < 3 && take(one); ++k) value += unit;
        }
    };
    digit(L'C', L'D', L'M', 100);
    digit(L'X', L'L', L'C', 10);
    digit(L'I', L'V', L'X', 1);
    return i == s.size() ? value : 0;
}

// A token that stands as a whole word: text[begin, end), then maybe a possessive up to `after`.
struct Token {
    size_t begin = 0, end = 0, after = 0;
    bool possessive = false;
};

// Whether what follows text[end] lets the token end there (roman_numerals.h); sets the token's `after` and
// `possessive`.
bool closes_numeral(std::wstring_view t, Token& tok) {
    const size_t end = tok.end;
    tok.after = end;
    if (end == t.size()) return true;
    const wchar_t c = t[end];
    if (is_emphasis_mark(c)) {   // "**World War I**": the word after, if any, comes after the marks
        tok.after = after_marks(t, end);
        return marks_end_word(t, end);
    }
    if (is_text_space(c) || (c != 0 && std::wcschr(L".,;:!?)]}>\"", c) != nullptr) || c == 0x201D || c == 0x00BB)
        return true;
    if (!is_apostrophe(c)) return false;
    if (end + 1 < t.size() && t[end + 1] == L's' && (end + 2 == t.size() || !is_letter_or_digit(t[end + 2]))) {
        tok.after = after_marks(t, end + 2);   // "**Louis XIV's** court"
        tok.possessive = true;
        return true;
    }
    return end + 1 == t.size() || !is_letter_or_digit(t[end + 1]);   // a closing quote
}

// A word next to the token: its text lower case (ASCII; U+2019 as '), its first character as written. `readable` is
// false for a word longer than any listed one, which matches nothing. A word before the token that a hyphen joins to
// the word before it ("Hans-Adam") is its last part in `lower` and `first`, as every list but the regnal names reads
// it; `compound` is then the whole of it, lower case, and `compound_first` its first character (empty and 0 otherwise).
struct Word {
    std::wstring lower;
    wchar_t first = 0;
    bool readable = true;
    std::wstring compound;
    wchar_t compound_first = 0;
};

bool is_capital(wchar_t c) { return c >= L'A' && c <= L'Z'; }

// One capital letter standing as a word: a letter a rule or the user spelled ("Category I D").
bool is_spelled_letter(const Word& w) { return w.readable && w.lower.size() == 1 && is_capital(w.first); }

std::wstring lower_word(std::wstring_view w) {
    std::wstring l(w);
    for (wchar_t& c : l) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        else if (c == kRightQuote) c = L'\'';
    }
    return l;
}

// The words before text[at], nearest first, as many as `words` holds: each separated from the next by exactly one
// space or no-break space. Two of them, or anything else, end the look: NVDA joins separate screen elements with two
// spaces ("Title  I Am Legend", where "Title" is a column header), and a tab or a line break parts things as well. The
// look also ends after a word too long to be listed. Emphasis marks right before the numeral, or right before or after
// a word, are looked through: no part of the word or of the gap.
size_t words_before(std::wstring_view t, size_t at, Word (&words)[kMaxWordsBefore]) {
    size_t count = 0;
    size_t pos = before_marks(t, at);   // "an *IV* drip": the marks before the numeral are no part of the gap
    while (count < kMaxWordsBefore) {
        if (pos < 2 || !is_word_gap(t[pos - 1]) || is_word_gap(t[pos - 2])) break;   // exactly one gap, then more
        const size_t end = before_marks(t, pos - 1);   // "*Chapter* IV": the marks after a word are no part of it
        size_t stop = end;
        if (stop > 0 && t[stop - 1] == L'.') --stop;   // one full stop may end a word
        size_t begin = stop;
        while (begin > 0 && is_word_char(t[begin - 1]) && stop - begin <= kMaxWordLength) --begin;
        if (stop - begin > kMaxWordLength) {         // too long to be listed: a word, but one that matches nothing
            words[count++] = Word{{}, 0, false};
            break;
        }
        while (begin < stop && is_apostrophe(t[begin])) ++begin;   // an opening quote is no part of the word
        if (begin == stop) break;                     // no word
        Word w{lower_word(t.substr(begin, end - begin)), t[begin], true};
        // Parts that hyphens join to it, each a run of word characters: the whole is the compound. One too long to be
        // listed ends the look after this word, as a hyphen did before compounds were read.
        size_t whole = begin;
        while (whole >= 2 && t[whole - 1] == L'-' && is_word_char(t[whole - 2])) {
            size_t part = whole - 1;
            while (part > 0 && is_word_char(t[part - 1]) && end - part <= kMaxWordLength) --part;
            if (end - part > kMaxWordLength) {
                whole = begin;
                break;
            }
            while (part < whole - 1 && is_apostrophe(t[part])) ++part;
            if (part == whole - 1) break;             // only apostrophes before the hyphen
            whole = part;
        }
        if (whole < begin) {
            w.compound = lower_word(t.substr(whole, end - whole));
            w.compound_first = t[whole];
        }
        words[count++] = std::move(w);
        // The next word must be joined to this one by one gap alone (a hyphen left there ends the look); marks before
        // this word ("World **War** I") are no part of the gap.
        pos = before_marks(t, whole);
    }
    return count;
}

// The word after text[from]: exactly one space or no-break space, then a run of letters, digits and apostrophes.
// `first` is 0 when there is none (no gap, two gaps or more, or no word after the gap); a word too long to be listed
// keeps its first character but matches nothing. Punctuation after it does not matter, nor do emphasis marks before it.
Word word_after(std::wstring_view t, size_t from) {
    if (from >= t.size() || !is_word_gap(t[from])) return {};
    if (from + 1 < t.size() && is_word_gap(t[from + 1])) return {};
    const size_t begin = after_marks(t, from + 1);   // "Diablo IV *drip*": the marks before a word are no part of it
    size_t end = begin;
    while (end < t.size() && is_word_char(t[end]) && end - begin <= kMaxWordLength) ++end;
    if (end == begin) return {};
    if (end - begin > kMaxWordLength) return Word{{}, t[begin], false};
    return Word{lower_word(t.substr(begin, end - begin)), t[begin], true};
}

template <size_t N> bool listed(const std::wstring_view (&list)[N], std::wstring_view w) {
    return std::binary_search(std::begin(list), std::end(list), w);
}

// The phrase of `count` words starting `from` words back (words[from] is its last word), lower case, single spaces;
// empty when a word of it is too long or missing, or when a word after its first is a compound: only the first word's
// last part may begin a phrase ("pre-Chapter IV"), as before compounds were read.
std::wstring phrase(const Word* words, size_t n, size_t from, size_t count) {
    if (from + count > n) return {};
    std::wstring p;
    for (size_t k = from + count; k-- > from;) {
        if (!words[k].readable || (k + 1 < from + count && !words[k].compound.empty())) return {};
        if (!p.empty()) p += L' ';
        p += words[k].lower;
    }
    return p;
}

// The most words of a listed phrase that the words before end in, from `from` back: 0 when none.
template <size_t N>
size_t longest_match(const std::wstring_view (&list)[N], size_t max_words, const Word* words, size_t n, size_t from) {
    for (size_t k = std::min(max_words, n > from ? n - from : 0); k > 0; --k) {
        const std::wstring p = phrase(words, n, from, k);
        if (!p.empty() && listed(list, p)) return k;
    }
    return 0;
}

template <size_t N> const RomanListed* listed_entry(const RomanListed (&list)[N], std::wstring_view w) {
    const auto it = std::lower_bound(std::begin(list), std::end(list), w,
                                     [](const RomanListed& e, std::wstring_view v) { return e.name < v; });
    return it != std::end(list) && it->name == w ? &*it : nullptr;
}

// Whether a title or ruler entry lists the numeral `s` (a single V, a single X, or VI).
bool lists_numeral(const RomanListed* e, std::wstring_view s) {
    return e && ((s == L"V" && e->v) || (s == L"X" && e->x) || (s == L"VI" && e->vi));
}

const RomanListed* title_match(const Word* words, size_t n) {
    for (size_t k = std::min(kTitlesMaxWords, n); k > 0; --k) {
        const std::wstring p = phrase(words, n, 0, k);
        if (p.empty()) continue;
        if (const RomanListed* title = listed_entry(kTitles, p)) return title;
    }
    return nullptr;
}

// A single V or X followed by a full stop, whitespace and a capital letter: an initial ("James V. Forrestal").
bool initial_follows(std::wstring_view t, size_t end) {
    if (end + 1 >= t.size() || t[end] != L'.' || !is_text_space(t[end + 1])) return false;
    size_t next = end + 1;
    while (next < t.size() && is_text_space(t[next])) ++next;
    return next < t.size() && IsCharUpperW(t[next]);
}

// Whether text[0, at) holds nothing but whitespace and opening brackets or quotes: the token is the first word of
// the text. A comma, a colon or a dash before it is not "no word before" ("Diablo III, IV use the same engine").
// The look stops at the first other character, which for a later token is at the latest the end of an earlier one,
// so the scan stays linear.
bool first_word_of_text(std::wstring_view t, size_t at) {
    while (at > 0 && opens_numeral(t[at - 1])) --at;
    return at == 0;
}

bool intravenous(std::wstring_view t, const Token& tok, const Word* words, size_t n) {
    const std::wstring before = n > 0 && words[0].readable ? words[0].lower : std::wstring();
    // A word before that makes IV a number ("Class IV medications", "type IV therapy"): nothing below applies.
    if (n > 0 && listed(kIvNotBefore, before)) return false;
    const Word after = word_after(t, tok.after);
    // (a) "the IV", unless the word after means the number: a listed one, or one with a capital ("the IV Corps",
    // "the IV Olympiad").
    if (n > 0 && listed(kIvBefore, before) && !listed(kIvNotAfter, after.lower) &&
        !(after.first != 0 && IsCharUpperW(after.first)))
        return true;
    // (b) a clearly medical noun after it, whatever stands before.
    if (listed(kIvAfterClear, after.lower)) return true;
    // (c) a generic noun after it, after a preposition or a clinical verb, or at the start of the text.
    return listed(kIvAfterGeneric, after.lower) &&
           ((n > 0 && listed(kIvBeforeWeak, before)) || first_word_of_text(t, tok.begin));
}

// What the token text[tok.begin, tok.end) becomes; empty: it stays.
std::wstring rewrite_token(std::wstring_view t, const Token& tok) {
    const std::wstring_view s = t.substr(tok.begin, tok.end - tok.begin);
    Word words[kMaxWordsBefore];
    const size_t n = words_before(t, tok.begin, words);
    if (s == L"iv") return intravenous(t, tok, words, n) ? L"I V" : L"";
    if (s.size() == 1 && s[0] != L'I' && s[0] != L'V' && s[0] != L'X') return {};   // a single C, D, L or M: never
    const int value = roman_value(s);
    if (value == 0) return {};
    const bool single = s.size() == 1;   // I, V or X
    // The pronoun: a single I followed by a word that usually follows "I" ("The Best Book I Read This Year"). Only
    // after a heading phrase of one word (part 1): a phrase of two or more ("World War I took") or a ruler with a
    // royal title or a possessive ("Queen Elizabeth I never married") makes the numeral near certain, and the list
    // holds words that follow a numeral as often as the pronoun.
    bool pronoun = false;
    if (single) {
        // A spelled word, not a numeral: a single capital letter before it, or one after it other than A and I
        // (a user's replacement may have spelled "ID" as "I D"; "Part I A New Hope" goes on to the parts below).
        // The half for the letter before only guards future list entries: no listed heading, title or regnal phrase
        // ends in a one-letter word today, so no row can fail without it.
        const Word after = word_after(t, tok.after);
        if (n > 0 && is_spelled_letter(words[0])) return {};
        if (is_spelled_letter(after) && after.first != L'A' && after.first != L'I') return {};
        pronoun = s == L"I" && !tok.possessive && listed(kAfterPronounI, after.lower);
    }

    // 1. heading words: values up to 89 (no C, D or M: "Psalm CXIX", "Book CD" stay), a single letter only after a
    // phrase whose first letter in the text is a capital ("Volume V"; "volume V and temperature T" stays), and no
    // pronoun after a phrase of one word.
    if (const size_t k = longest_match(kHeadingWords, kHeadingWordsMaxWords, words, n, 0); k > 0) {
        if (value <= 89 && (!single || is_capital(words[k - 1].first)) && !(pronoun && k == 1))
            return std::to_wstring(value);
    }
    // 2. rulers: the name may be one word written with a hyphen ("Hans-Adam"), the compound of the nearest word.
    const size_t the = n > 0 && words[0].readable && words[0].compound.empty() && words[0].lower == L"the" ? 1 : 0;
    size_t k = 0;
    wchar_t first = 0;
    std::wstring name;
    bool whole_name = true;   // the name is the whole of its first word: a royal title before it counts
    if (the < n && words[the].readable && !words[the].compound.empty() && listed(kRegnalNames, words[the].compound)) {
        k = 1;
        first = words[the].compound_first;
        name = words[the].compound;
    } else if ((k = longest_match(kRegnalNames, kRegnalNamesMaxWords, words, n, the)) > 0) {
        first = words[the + k - 1].first;
        name = phrase(words, n, the, k);
        whole_name = words[the + k - 1].compound.empty();   // "Jean-Paul II" is read at "Paul", as before
    }
    // The name's first word begins with a capital letter: "innocent IV" and "urban II" are no popes.
    if (k > 0 && is_capital(first)) {
        const std::wstring_view ordinal_prefix = the ? L"" : L"the ";
        const bool royal = whole_name && the + k < n && words[the + k].readable &&
                           listed(kRoyalTitles, words[the + k].lower);
        if (s == L"V" || s == L"X") {
            // A single V or X: the rulers listed with that letter ("Henry V"; "Michael X" is a letter), or a royal
            // title before the name or a possessive after the numeral; never an initial ("James V. Forrestal").
            if ((lists_numeral(listed_entry(kRegnalSingleLetter, name), s) || royal || tok.possessive) &&
                !initial_follows(t, tok.end))
                return std::wstring(ordinal_prefix) + ordinal_words(value);
        } else if (value == 1) {
            if (royal || tok.possessive) return std::wstring(ordinal_prefix) + ordinal_words(value);
        } else if (value <= 99) {
            return std::wstring(ordinal_prefix) + ordinal_words(value);
        }
    }
    // 3. intravenous
    if (s == L"IV" && intravenous(t, tok, words, n)) return L"I V";
    // 4. titles: a single V, a single X or VI, where the title lists it ("Civilization VI"; "Diablo VI" stays, and
    // eSpeak NG spells it).
    if (s == L"V" || s == L"X" || s == L"VI") {
        if (lists_numeral(title_match(words, n), s)) return std::to_wstring(value);
    }
    return {};
}

} // namespace

std::wstring ordinal_words(int n) {
    if (n < 1 || n > 99) return {};
    if (n < 20) return kOrdinalUnits[n];
    if (n % 10 == 0) return kOrdinalTens[n / 10];
    return number_to_words(n - n % 10) + L' ' + kOrdinalUnits[n % 10];
}

std::wstring rewrite_roman_numerals(std::wstring_view text) {
    std::wstring out;
    size_t copied = 0;   // text[copied, ...) is not in out yet
    for (size_t i = 0; i < text.size();) {
        Token tok;
        tok.begin = i;
        if (is_roman_letter(text[i])) {   // a maximal run: the scan never stops inside one
            tok.end = i;
            while (tok.end < text.size() && is_roman_letter(text[tok.end])) ++tok.end;
        } else if (text[i] == L'i' && i + 1 < text.size() && text[i + 1] == L'v') {
            tok.end = i + 2;
        } else {
            ++i;
            continue;
        }
        const bool opens =
            i == 0 || (opens_numeral(text[i - 1]) && (!is_emphasis_mark(text[i - 1]) || marks_start_word(text, i)));
        if (opens && closes_numeral(text, tok)) {
            const std::wstring said = rewrite_token(text, tok);
            if (!said.empty()) {
                out.append(text.substr(copied, i - copied));
                out += said;
                copied = tok.end;
            }
        }
        i = tok.end;
    }
    if (copied == 0) return std::wstring(text);
    out.append(text.substr(copied));
    return out;
}

} // namespace kokoro_sapi
