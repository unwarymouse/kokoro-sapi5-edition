#include "text_split.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>

namespace kokoro_sapi {

bool is_text_space(wchar_t c) {
    if (c < 0x80) return c == L' ' || (c >= L'\t' && c <= L'\r');   // std::iswspace's ASCII ones, without the call
    return std::iswspace(c) || c == 0x00A0 || c == 0x3000 || (c >= 0x2000 && c <= 0x200A);
}

bool is_combining_mark(wchar_t c) {
    if (c < 0x0300) return false;   // the first marks are those of Combining Diacritical Marks, U+0300 to U+036F
    WORD type1 = 0, type3 = 0;
    return GetStringTypeW(CT_CTYPE1, &c, 1, &type1) && (type1 & (C1_ALPHA | C1_DIGIT | C1_SPACE)) == 0 &&
           GetStringTypeW(CT_CTYPE3, &c, 1, &type3) && (type3 & (C3_NONSPACING | C3_VOWELMARK)) != 0;
}

namespace {

// Unicode's mandatory line breaks: LF VT FF CR, U+0085 (next line), U+2028 (line separator),
// U+2029 (paragraph separator). All of them are whitespace too.
bool is_line_break(wchar_t c) { return (c >= L'\n' && c <= L'\r') || c == 0x0085 || c == 0x2028 || c == 0x2029; }

bool is_cjk_terminator(wchar_t c) { return c == 0x3002 || c == 0xFF01 || c == 0xFF1F; }
// U+0964 U+0965: the Devanagari danda and double danda, Hindi's full stop (a space follows it, as after '.').
bool is_terminator(wchar_t c) {
    return c == L'.' || c == L'!' || c == L'?' || c == 0x2026 || c == 0x0964 || c == 0x0965 || is_cjk_terminator(c);
}
// Closing quotes and brackets: the European closing quotes U+201C U+2018 (German) and U+00AB U+00BB (guillemets, which
// close either way round) and the CJK U+300D U+300F U+3011 U+3009 U+300B U+FF09 U+FF63 included.
bool is_closer(wchar_t c) {
    return c == L'"' || c == L'\'' || c == L')' || c == L']' || c == 0x201D || c == 0x2019 || c == 0x201C || c == 0x2018 ||
           c == 0x00AB || c == 0x00BB || c == 0x300D || c == 0x300F || c == 0x3011 || c == 0x3009 || c == 0x300B ||
           c == 0xFF09 || c == 0xFF63;
}

size_t skip_spaces(std::wstring_view text, size_t i) {
    while (i < text.size() && is_text_space(text[i])) ++i;
    return i;
}

// An uppercase letter, or an opening quote or bracket: what starts a sentence after an abbreviation's full stop.
bool is_capital(wchar_t c) {
    WORD type = 0;
    return GetStringTypeW(CT_CTYPE1, &c, 1, &type) && (type & C1_UPPER) != 0;
}
bool is_opener(wchar_t c) {
    return c == L'"' || c == L'\'' || c == L'(' || c == L'[' || c == L'{' || c == 0x201C || c == 0x2018 || c == 0x201E ||
           c == 0x201A || c == 0x00AB || c == 0x00BB;
}

// true when the '.' at index dot directly follows a letter and the word it ends, which runs back to the
// previous whitespace or to from (the piece's first character), is an abbreviation that ends no sentence
// there: it holds no digit ("1990s", "1st") and either
//   - its letters (lower-cased) are a title that stands before a name or a number ("Dr.", "Sgt.", "Fig."):
//     never a sentence end;
//   - or they are an abbreviation that stands after a word (a company, a street, a month, "etc.", the dotted
//     "a.m." and "p.m.", checked before the single-letter rule): a sentence end when the text goes on at
//     `next` (the first character after the dot's terminators, closers and whitespace) with a capital
//     letter, or with an opening quote or bracket and a capital ("Acme Corp. Then", "Corp. is big");
//   - or its last letter-run is a single letter ("A", "U.S", "e.g"): never a sentence end.
// Only letters count and only a '.' ends a letter-run: apostrophes, quotes, brackets and hyphens are
// skipped, so "didn't" and "John's" are one run each.
// `title_sr`: the voice speaks Spanish or Portuguese, where "Sr." (señor, senhor) and its plurals "Sres." and "Srs."
// are titles before a name ("Sr. Ruiz"); in every other language "Sr." is the English suffix after one.
bool abbreviation_before(std::wstring_view text, size_t from, size_t dot, size_t next, bool title_sr) {
    static constexpr std::wstring_view kBeforeName[] = {
        L"mr", L"mrs", L"ms", L"dr", L"prof", L"st", L"no", L"vs",
        // From the normalization bias research (1.3): ranks, offices, and the shorthand of documents and addresses.
        L"sgt", L"lt", L"col", L"capt", L"cpt", L"maj", L"gen", L"cpl", L"pvt", L"pfc", L"cmdr", L"cdr", L"adm", L"lcdr",
        L"gov", L"rep", L"sen", L"hon", L"rev", L"fr", L"pres", L"fig", L"figs", L"vol", L"mt", L"dept", L"tel", L"ext",
        L"attn", L"appt", L"mfg", L"mgmt", L"mgr", L"pkg", L"govt", L"intl", L"assn", L"est", L"misc", L"univ", L"bldg",
        L"hwy", L"pkwy", L"apt",
        // The titles of the other languages the voices speak (Spanish, Portuguese, Italian, French): "Sra. Ruiz",
        // "Dott. Bianchi". "Sr." is a title for a Spanish or Portuguese voice only (title_sr); for the others it is an
        // English suffix below ("John Smith Sr. Then").
        L"sra", L"srta", L"dra", L"ud", L"uds", L"sig", L"sigg", L"dott", L"avv", L"mme", L"mlle"};
    static constexpr std::wstring_view kAfterWord[] = {
        L"corp", L"bros", L"co", L"inc", L"ltd", L"rd", L"ave", L"blvd", L"esq", L"jr", L"sr", L"etc", L"approx",
        L"jan", L"feb", L"mar", L"apr", L"jun", L"jul", L"aug", L"sep", L"sept", L"oct", L"nov", L"dec"};
    if (dot == from || !std::iswalpha(text[dot - 1])) return false;     // after a bracket or quote: "B)."
    // The word before the dot, read back at most kScan characters: a stretch without whitespace ("a." and U+3002 again and again) would
    // otherwise be read again from its start at every dot. A word cut short there is no listed abbreviation.
    constexpr size_t kScan = 64;
    const size_t floor = dot - from > kScan ? dot - kScan : from;
    size_t start = dot;
    while (start > floor && !is_text_space(text[start - 1])) --start;
    const bool whole_word = start == from || is_text_space(text[start - 1]);
    std::wstring letters;
    size_t last_run = 0;
    for (size_t i = start; i < dot; ++i) {
        const wchar_t c = text[i];
        if (c == L'.') {
            last_run = 0;
        } else if (std::iswdigit(c)) {
            return false;
        } else if (std::iswalpha(c)) {
            letters += c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
            ++last_run;
        }
    }
    const bool sentence_next = next < text.size() &&
                               (is_capital(text[next]) || (is_opener(text[next]) && next + 1 < text.size() && is_capital(text[next + 1])));
    if (last_run == 1 && (letters == L"am" || letters == L"pm")) return !sentence_next;   // "a.m.", "p.m."
    if (last_run == 1) return true;
    if (!whole_word) return false;
    if (title_sr && (letters == L"sr" || letters == L"sres" || letters == L"srs")) return true;
    for (std::wstring_view abbreviation : kAfterWord)
        if (letters == abbreviation) return !sentence_next;
    for (std::wstring_view title : kBeforeName)
        if (letters == title) return true;
    return false;
}

// The code point at t[i]: a surrogate pair is one.
char32_t code_point_at(std::wstring_view t, size_t i) {
    if (is_high_surrogate(t[i]) && i + 1 < t.size() && is_low_surrogate(t[i + 1]))
        return 0x10000 + ((static_cast<char32_t>(t[i]) - 0xD800) << 10) + (static_cast<char32_t>(t[i + 1]) - 0xDC00);
    return t[i];
}

bool is_regional_indicator(char32_t cp) { return cp >= 0x1F1E6 && cp <= 0x1F1FF; }

// A code point that belongs to the character before it, as the text rules count characters (text_rules.cpp,
// extends_character): a combining mark, ZWNJ, ZWJ, an emoji skin tone, a tag or VS17-VS256.
bool extends_character(char32_t cp) {
    if (cp > 0xFFFF)
        return (cp >= 0x1F3FB && cp <= 0x1F3FF) || (cp >= 0xE0020 && cp <= 0xE007F) || (cp >= 0xE0100 && cp <= 0xE01EF);
    return cp == 0x200C || cp == 0x200D || is_combining_mark(static_cast<wchar_t>(cp));
}

// Whether a hard cut may fall right before text[k] (from < k): not inside a surrogate pair, before a code point that
// extends the character before it, right after a ZWJ (an emoji ZWJ sequence goes on with what follows it), or between
// the two regional indicators of a flag (an odd number of them stands right before k, from `from` on).
bool cut_allowed(std::wstring_view text, size_t from, size_t k) {
    if (is_low_surrogate(text[k]) && is_high_surrogate(text[k - 1])) return false;
    const char32_t cp = code_point_at(text, k);
    if (extends_character(cp) || text[k - 1] == 0x200D) return false;
    if (!is_regional_indicator(cp)) return true;
    size_t before = 0;
    for (size_t j = k; j >= from + 2 && is_regional_indicator(code_point_at(text, j - 2)); j -= 2) ++before;
    return before % 2 == 0;
}

// Where the part of the piece text[from, to) that starts at from (a non-space) ends: to when the rest
// weighs at most max_weight; else right after the last clause mark within budget that is not text[from]
// (a leading "- " is no cut) and that whitespace follows; else at the space the budget ran out on, or
// the last space within it; else where the budget runs out, taking at least one character, moved back to the start
// of the character it would cut (cut_allowed) unless that character starts the part. A low surrogate weighs 0, so
// the budget never runs out between it and its high surrogate.
size_t part_end(std::wstring_view text, size_t from, size_t to, size_t max_weight) {
    size_t weight = 0;
    size_t clause = from, space = from;    // the cut candidates found so far; from means none
    for (size_t i = from; i < to; ++i) {
        const wchar_t c = text[i];
        // Without its high surrogate, which carries a pair's weight, a low one is a symbol of its own: at 0, a run of
        // them would never use up the budget, and the voice would get all of it as one piece.
        const bool lone_low = is_low_surrogate(c) && (i == from || !is_high_surrogate(text[i - 1]));
        const size_t w = lone_low ? 8 : static_cast<size_t>(char_weight(c, i + 1 < to ? text[i + 1] : 0));
        if (weight + w > max_weight) {
            if (clause > from) return clause;
            if (is_text_space(c)) return i;
            if (space > from) return space;
            if (i > from) {   // a hard cut: back to where the character the budget ran out in starts
                size_t cut = i;
                while (cut > from && !cut_allowed(text, from, cut))
                    cut -= cut >= from + 2 && is_low_surrogate(text[cut - 1]) && is_high_surrogate(text[cut - 2]) ? 2 : 1;
                return cut > from ? cut : i;   // one character heavier than the budget: cut where the budget ran out
            }
            return i + 1 < to && is_high_surrogate(c) && is_low_surrogate(text[i + 1]) ? i + 2 : i + 1;
        }
        weight += w;
        if (is_text_space(c)) space = i;
        else if (i > from && is_clause_mark(c) && i + 1 < to && is_text_space(text[i + 1])) clause = i + 1;
    }
    return to;
}

// Adds the piece text[from, to) (from at a non-space) without its trailing whitespace, cut into parts
// of at most max_weight (0: uncut); each part starts at its first non-space character. Only the last part
// ends the piece's sentence. A cut that is not after a clause mark is a join (TextSpan::join).
void add_piece(std::wstring_view text, size_t from, size_t to, size_t max_weight, std::vector<TextSpan>& pieces) {
    while (to > from && is_text_space(text[to - 1])) --to;
    uint8_t join_prev = 0;
    while (from < to) {
        const size_t end = max_weight > 0 ? part_end(text, from, to, max_weight) : to;
        size_t last = end;
        while (is_text_space(text[last - 1])) --last;    // the spaces before a cut at a space
        const bool joins = end < to && !is_clause_mark(text[last - 1]) && text[last - 1] != 0x060C;
        pieces.push_back({from, last - from, end == to, static_cast<uint8_t>(join_prev | (joins ? 1 : 0))});
        join_prev = joins ? 2 : 0;
        from = skip_spaces(text, end);
    }
}

} // namespace

// The classes are GetStringTypeW's. CT_CTYPE1 gives combining marks no class, so CT_CTYPE3's nonspacing
// and vowel-mark flags find them; a few spacing marks carry neither flag and cost 8 (the Devanagari
// visarga U+0903, the Telugu and Malayalam anusvara U+0C02 and U+0D02). CT_CTYPE1 also calls the Latin-1
// symbols (copyright U+00A9, plus-minus U+00B1, degree U+00B0, times U+00D7) punctuation, so they cost 1.
int char_weight(wchar_t c, wchar_t /*next: unused, kept for callers walking text*/) {
    if (c < 0x80) {   // what the classes below give ASCII, without the call: digits 6, letters, controls and the space 1
        if (c >= L'0' && c <= L'9') return 6;
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c <= L' ' || c == 0x7F) return 1;
        return std::wcschr(L".,;:'\"-()?!", c) ? 1 : 4;
    }
    if (is_low_surrogate(c)) return 0;                           // its high surrogate carried the weight
    if (is_high_surrogate(c)) return 8;                          // supplementary plane: emoji and symbols
    WORD type = 0;
    GetStringTypeW(CT_CTYPE1, &c, 1, &type);
    if (type & C1_DIGIT) return 6;
    if (type & (C1_ALPHA | C1_SPACE | C1_CNTRL | C1_BLANK)) return 1;
    if (c < 0x80) return std::wcschr(L".,;:'\"-()?!", c) ? 1 : 4;  // ASCII punctuation and symbols
    if (type & C1_PUNCT) return 1;                               // curly quotes, dashes, ellipsis: prose punctuation
    if (is_combining_mark(c)) return 1;                          // part of its letter
    return 8;                                                    // other symbols
}

size_t text_weight(std::wstring_view text) {
    size_t total = 0;
    for (size_t i = 0; i < text.size(); ++i)
        total += static_cast<size_t>(char_weight(text[i], i + 1 < text.size() ? text[i + 1] : 0));
    return total;
}

std::vector<TextSpan> split_sentences(std::wstring_view text, size_t max_weight, std::string_view language) {
    const std::string_view primary = language.substr(0, language.find_first_of("-_"));
    const bool title_sr = primary.size() == 2 && (_strnicmp(primary.data(), "es", 2) == 0 || _strnicmp(primary.data(), "pt", 2) == 0);
    std::vector<TextSpan> pieces;
    const size_t n = text.size();
    size_t start = skip_spaces(text, 0);    // the current piece's first character
    size_t j = start;
    while (j < n) {
        if (is_line_break(text[j])) {
            add_piece(text, start, j, max_weight, pieces);
            start = j = skip_spaces(text, j + 1);
        } else if (is_terminator(text[j])) {
            size_t k = j + 1;                   // past the terminators and closers that follow
            bool cjk = is_cjk_terminator(text[j]);
            for (; k < n && (is_terminator(text[k]) || is_closer(text[k])); ++k) cjk = cjk || is_cjk_terminator(text[k]);
            if ((cjk || k == n || is_text_space(text[k])) && !(text[j] == L'.' && abbreviation_before(text, start, j, skip_spaces(text, k), title_sr))) {
                add_piece(text, start, k, max_weight, pieces);
                start = k = skip_spaces(text, k);
            }
            j = k;
        } else {
            ++j;
        }
    }
    add_piece(text, start, n, max_weight, pieces);
    return pieces;
}

size_t early_cut(std::wstring_view piece, size_t over, size_t min_side) {
    if (text_weight(piece) <= over) return 0;
    size_t left = 0;
    for (size_t i = 0; i < piece.size(); ++i) {
        left += static_cast<size_t>(char_weight(piece[i], i + 1 < piece.size() ? piece[i + 1] : 0));
        if (i == 0 || !is_clause_mark(piece[i]) || i + 1 >= piece.size() || !is_text_space(piece[i + 1])) continue;
        if (left < min_side) continue;                                   // too little to start with: the next mark
        if (text_weight(piece.substr(skip_spaces(piece, i + 1))) < min_side) return 0;   // later marks leave less still
        return i + 1;
    }
    return 0;
}

bool is_clause_mark(wchar_t c) { return c == L',' || c == L';' || c == L':' || c == L'-' || c == 0x2013 || c == 0x2014; }

namespace {
// The function words QuickStart cuts by (quick_cut), lower case: the words a cut may come before (conjunctions,
// prepositions, relative words), the words no cut comes after (those, and determiners and possessives, which belong
// with the noun after them, and auxiliaries, which belong with the verb after them), and for Hindi the postpositions and auxiliaries no cut comes before (they belong with the
// word before them).
struct FunctionWords {
    std::vector<std::wstring_view> before, not_after, not_before;
};

const FunctionWords& function_words(std::string_view language) {
    static const FunctionWords en{
        // not "that": a part that starts with a relative "that" is read as the demonstrative, stressed (misaki's tagger)
        {L"and", L"but", L"or", L"so", L"because", L"which", L"who", L"whom", L"whose", L"when", L"where", L"while",
         L"if", L"although", L"though", L"unless", L"until", L"since", L"with", L"without", L"for", L"from", L"to", L"of",
         L"in", L"on", L"at", L"by", L"about", L"after", L"before", L"into", L"through", L"during", L"as", L"than"},
        {L"the", L"a", L"an", L"my", L"your", L"his", L"her", L"its", L"our", L"their", L"this", L"these", L"those",
         L"some", L"any", L"no", L"every", L"each", L"very", L"not", L"to", L"of", L"in", L"on", L"at", L"by", L"for",
         L"with", L"from", L"and", L"or", L"but", L"that", L"is", L"are", L"was", L"were", L"be", L"been", L"has",
         L"have", L"had", L"will", L"would", L"can", L"could", L"should", L"must", L"i", L"you", L"he", L"she",
         L"we", L"they", L"it"},
        {L"that"}};
    static const FunctionWords es{
        {L"y", L"o", L"pero", L"porque", L"que", L"cuando", L"donde", L"mientras", L"si", L"aunque", L"con", L"sin",
         L"para", L"por", L"de", L"en", L"desde", L"hasta", L"sobre", L"entre", L"como"},
        {L"el", L"la", L"los", L"las", L"un", L"una", L"unos", L"unas", L"mi", L"mis", L"tu", L"tus", L"su", L"sus",
         L"nuestro", L"nuestra", L"este", L"esta", L"ese", L"esa", L"del", L"al", L"lo", L"de", L"en", L"con", L"por",
         L"para", L"y", L"o", L"que", L"muy", L"no", L"se", L"me", L"te", L"le", L"les", L"es", L"son", L"era", L"fue", L"ha", L"han",
         L"he", L"hemos", L"hab\u00eda", L"sido", L"est\u00e1", L"est\u00e1n", L"estaba"},
        {}};
    static const FunctionWords fr{
        {L"et", L"ou", L"mais", L"car", L"parce", L"que", L"qui", L"quand", L"o\u00f9", L"si", L"avec", L"sans", L"pour",
         L"par", L"de", L"dans", L"sur", L"depuis", L"pendant", L"comme", L"entre"},
        {L"le", L"la", L"les", L"un", L"une", L"des", L"du", L"au", L"aux", L"mon", L"ma", L"mes", L"ton", L"ta", L"tes",
         L"son", L"sa", L"ses", L"notre", L"votre", L"leur", L"leurs", L"ce", L"cet", L"cette", L"ces", L"de", L"\u00e0",
         L"en", L"et", L"ou", L"que", L"qui", L"tr\u00e8s", L"ne", L"je", L"tu", L"il", L"elle", L"nous", L"vous",
         L"ils", L"elles", L"on", L"est", L"sont", L"a", L"ont", L"se", L"me", L"te", L"\u00e9t\u00e9", L"ai", L"avons",
         L"avait", L"\u00e9tait", L"pas"},
        {}};
    static const FunctionWords it{
        {L"e", L"o", L"ma", L"perch\u00e9", L"che", L"quando", L"dove", L"mentre", L"se", L"con", L"senza", L"per",
         L"di", L"in", L"su", L"da", L"tra", L"fra", L"come"},
        {L"il", L"lo", L"la", L"i", L"gli", L"le", L"un", L"uno", L"una", L"mio", L"mia", L"suo", L"sua", L"del",
         L"della", L"dei", L"al", L"alla", L"nel", L"nella", L"questo", L"questa", L"di", L"a", L"in", L"con", L"per",
         L"e", L"o", L"che", L"molto", L"non", L"si", L"mi", L"ti", L"ci", L"\u00e8", L"sono", L"ha", L"hanno", L"ho",
         L"abbiamo", L"aveva", L"stato", L"stata", L"era"},
        {}};
    static const FunctionWords pt{
        {L"e", L"ou", L"mas", L"porque", L"que", L"quando", L"onde", L"enquanto", L"se", L"com", L"sem", L"para",
         L"por", L"de", L"em", L"desde", L"at\u00e9", L"sobre", L"entre", L"como"},
        {L"o", L"a", L"os", L"as", L"um", L"uma", L"uns", L"umas", L"meu", L"minha", L"seu", L"sua", L"do", L"da",
         L"dos", L"das", L"no", L"na", L"nos", L"nas", L"ao", L"este", L"esta", L"esse", L"essa", L"de", L"em", L"com",
         L"por", L"para", L"e", L"ou", L"que", L"muito", L"n\u00e3o", L"se", L"me", L"te", L"\u00e9", L"s\u00e3o", L"foi",
         L"tem", L"t\u00eam", L"tinha", L"sido", L"est\u00e1", L"est\u00e3o", L"estava"},
        {}};
    static const FunctionWords hi{
        // aur, ya, lekin, ki, kyonki, jab, jo, agar, jabki
        {L"\u0914\u0930", L"\u092f\u093e", L"\u0932\u0947\u0915\u093f\u0928", L"\u0915\u093f",
         L"\u0915\u094d\u092f\u094b\u0902\u0915\u093f", L"\u091c\u092c", L"\u091c\u094b", L"\u0905\u0917\u0930",
         L"\u091c\u092c\u0915\u093f"},
        // the same: a conjunction belongs with what follows it
        {L"\u0914\u0930", L"\u092f\u093e", L"\u0932\u0947\u0915\u093f\u0928", L"\u0915\u093f",
         L"\u0915\u094d\u092f\u094b\u0902\u0915\u093f", L"\u091c\u092c", L"\u091c\u094b", L"\u0905\u0917\u0930",
         L"\u091c\u092c\u0915\u093f"},
        // ka, ki, ke, mein, par, se, ko, ne, tak, hai, hain, tha, thi, the, raha, rahi, rahe
        {L"\u0915\u093e", L"\u0915\u0940", L"\u0915\u0947", L"\u092e\u0947\u0902", L"\u092a\u0930", L"\u0938\u0947",
         L"\u0915\u094b", L"\u0928\u0947", L"\u0924\u0915", L"\u0939\u0948", L"\u0939\u0948\u0902", L"\u0925\u093e",
         L"\u0925\u0940", L"\u0925\u0947", L"\u0930\u0939\u093e", L"\u0930\u0939\u0940", L"\u0930\u0939\u0947"}};
    const std::string_view primary = language.substr(0, language.find_first_of("-_"));
    if (primary == "es") return es;
    if (primary == "fr") return fr;
    if (primary == "it") return it;
    if (primary == "pt") return pt;
    if (primary == "hi") return hi;
    return en;
}

// A word as the tables hold it: lower case (ASCII and Latin-1 letters), its punctuation at either end dropped
// (an elision such as "l'" or "d'" is a word of its own here).
std::wstring table_form(std::wstring_view word) {
    size_t a = 0, b = word.size();
    const auto punct = [](wchar_t c) { return std::iswpunct(c) || c == 0x201C || c == 0x201D || c == 0x2018 || c == 0x2019 || c == 0x00AB || c == 0x00BB || c == 0x00BF || c == 0x00A1; };
    while (a < b && punct(word[a])) ++a;
    while (b > a && punct(word[b - 1])) --b;
    std::wstring out(word.substr(a, b - a));
    for (wchar_t& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

bool listed(const std::vector<std::wstring_view>& words, const std::wstring& word) {
    return std::find(words.begin(), words.end(), word) != words.end();
}

bool is_open_quote_or_bracket(wchar_t c) { return c == L'(' || c == L'[' || c == L'{' || c == 0x201C || c == 0x00AB || c == 0x2018; }
bool is_close_quote_or_bracket(wchar_t c) { return c == L')' || c == L']' || c == L'}' || c == 0x201D || c == 0x00BB || c == 0x2019; }
} // namespace

QuickStartCut quick_start_cut(int level, std::string_view language) {
    QuickStartCut q;
    q.language = std::string(language);
    if (level == 0) return q;
    if (level == 2) {   // fastest: about a second of speech first
        q.first_over = 30;
        q.first_target = 16;
        q.min_words = 4;
    } else {            // balanced: about a second and a half
        q.first_over = 45;
        q.first_target = 26;
        q.min_words = 4;
    }
    q.growth = 3.0;
    return q;
}

size_t quick_cut(std::wstring_view piece, size_t target, size_t min_words, std::string_view language) {
    if (target == 0) return 0;
    const FunctionWords& table = function_words(language);
    const std::vector<TextSpan> words = split_words(piece);
    if (words.size() < 2 * min_words) return 0;
    // Brackets and quotes: the words inside one (a straight double quote toggles).
    std::vector<int> depth(words.size(), 0);
    int open = 0, single = 0;   // single: the U+2018 not closed yet
    bool straight = false;
    size_t w = 0;
    for (size_t i = 0; i < piece.size(); ++i) {
        while (w < words.size() && words[w].offset + words[w].length <= i) ++w;
        const wchar_t c = piece[i];
        // U+2019 is the apostrophe too: before a letter ("don't"), or with no U+2018 to close ("the dogs' food"), it closes nothing.
        const bool apostrophe = c == 0x2019 && (single == 0 || (i + 1 < piece.size() && std::iswalpha(piece[i + 1])));
        if (c == 0x2018) ++single;
        else if (c == 0x2019 && !apostrophe) --single;
        if (is_open_quote_or_bracket(c)) ++open;
        else if (is_close_quote_or_bracket(c) && open > 0 && !apostrophe) --open;
        else if (c == L'"') straight = !straight;
        if (w < words.size() && i >= words[w].offset) depth[w] = std::max(depth[w], open + (straight ? 1 : 0));
    }
    struct Candidate { size_t end; size_t weight; int kind; };   // kind 0 clause mark, 1 function word, 2 plain
    std::vector<Candidate> found;
    for (size_t k = min_words; k + min_words <= words.size(); ++k) {   // a cut between word k-1 and word k
        const TextSpan& left = words[k - 1];
        const TextSpan& right = words[k];
        const std::wstring_view lw = piece.substr(left.offset, left.length), rw = piece.substr(right.offset, right.length);
        // Inside brackets or quotes: the cut would fall between the two words of one span (a closing mark on the
        // left word ends it; an opening mark on the right word starts one).
        const bool closes = is_close_quote_or_bracket(lw.back()) || (lw.back() == L'"' && lw.size() > 1);
        const bool opens = is_open_quote_or_bracket(rw.front()) || rw.front() == L'"';
        if (depth[k - 1] > 0 && depth[k] > 0 && !closes && !opens) continue;
        if (std::iswdigit(lw.back()) && std::iswdigit(rw.front())) continue;   // "1 000"
        const wchar_t last = lw.back();
        if (last == L'.') continue;                                            // "Dr. | Smith", "etc. |"
        const std::wstring lform = table_form(lw), rform = table_form(rw);
        if (listed(table.not_after, lform) && !is_clause_mark(last)) continue;
        if (listed(table.not_before, rform)) continue;
        const size_t end = left.offset + left.length;
        int kind = 2;
        if (is_clause_mark(last) || last == L'\u060C') kind = 0;
        else if (listed(table.before, rform)) kind = 1;
        found.push_back({end, text_weight(piece.substr(0, end)), kind});
    }
    const auto distance = [target](size_t weight) { return weight > target ? weight - target : target - weight; };
    // The best of one kind within [low, high] percent of the target: the closest to it.
    const auto best = [&](int kind, size_t low, size_t high) -> size_t {
        size_t pick = 0, gap = SIZE_MAX;
        for (const Candidate& c : found)
            if (c.kind == kind && c.weight * 100 >= target * low && c.weight * 100 <= target * high && distance(c.weight) < gap) {
                pick = c.end;
                gap = distance(c.weight);
            }
        return pick;
    };
    if (const size_t at = best(0, 60, 180)) return at;
    if (const size_t at = best(1, 60, 180)) return at;
    if (const size_t at = best(2, 80, 150)) return at;
    if (const size_t at = best(0, 0, 300)) return at;   // a clause mark further on beats no cut
    if (const size_t at = best(1, 0, 250)) return at;
    return best(2, 0, 400);                             // a long run with neither: the word boundary nearest the target
}

std::vector<TextSpan> split_words(std::wstring_view piece) {
    std::vector<TextSpan> words;
    for (size_t i = skip_spaces(piece, 0); i < piece.size(); i = skip_spaces(piece, i)) {
        const size_t start = i;
        while (i < piece.size() && !is_text_space(piece[i])) ++i;
        words.push_back({start, i - start});
    }
    return words;
}

std::vector<uint64_t> place_word_offsets(std::wstring_view piece, const std::vector<TextSpan>& words, uint64_t total_bytes) {
    std::vector<uint64_t> weights;
    weights.reserve(words.size());
    uint64_t total = 0;
    for (const TextSpan& w : words) {
        weights.push_back(text_weight(piece.substr(w.offset, w.length)));
        total += weights.back();
    }
    std::vector<uint64_t> offsets;
    offsets.reserve(words.size());
    uint64_t running = 0;
    for (const uint64_t w : weights) {
        offsets.push_back(total > 0 ? (total_bytes * running / total) & ~uint64_t{1} : 0);
        running += w;
    }
    return offsets;
}

uint64_t place_bookmark_offset(std::wstring_view piece, const std::vector<TextSpan>& words,
                               const std::vector<uint64_t>& word_offsets, size_t char_offset, uint64_t total_bytes) {
    const uint64_t end = total_bytes & ~uint64_t{1};
    if (char_offset >= piece.size()) return end;
    for (size_t i = 0; i < words.size() && i < word_offsets.size(); ++i)
        if (words[i].offset >= char_offset) return word_offsets[i];
    return words.empty() ? 0 : end;   // inside the last word or after it: the end
}

} // namespace kokoro_sapi
