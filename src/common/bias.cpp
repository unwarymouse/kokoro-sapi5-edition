// Spec 3.4a normalization bias: the dictionaries (data/bias/README.md) and what they hold, terms, units and patterns;
// bias.h describes each. As in text_rules.cpp, every pass is a single left-to-right scan that copies the text it does
// not rewrite.
#include "bias.h"
#include <windows.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iterator>
#include <memory>
#include <utility>
#include <json.hpp>
#include "paths.h"
#include "text_rules.h"
#include "text_split.h"
#include "utf.h"

namespace kokoro_sapi {

namespace {
using json = nlohmann::json;

constexpr LONGLONG kMaxBiasBytes = 1024 * 1024;   // the shipped files are some 20 KB: a bigger one is no dictionary
constexpr size_t kMaxFromCharacters = 40;          // data/bias/README.md
constexpr size_t kQuotedCharacters = 40;           // the most of a text an error message quotes

constexpr const wchar_t* kNames[] = {L"none", L"common", L"computers", L"medical", L"engineering", L"financial", L"military"};
constexpr const wchar_t* kTitles[] = {L"None", L"Common", L"Computers", L"Medical", L"Engineering", L"Financial", L"Military"};

struct PatternName { BiasPattern pattern; const char* name; };
constexpr PatternName kPatternNames[] = {{BiasPattern::MilitaryTime, "military_time"}, {BiasPattern::MoneyMagnitudes, "money_magnitudes"}};

constexpr wchar_t kPound = 0x00A3, kYen = 0x00A5, kEuro = 0x20AC;

bool is_digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool is_ascii_letter(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }
bool is_letter(wchar_t c) { return is_letter_or_digit(c) && !is_digit(c); }
unsigned digit_value(wchar_t c) { return static_cast<unsigned>(c - L'0'); }
bool is_one_of(wchar_t c, std::wstring_view set) { return set.find(c) != std::wstring_view::npos; }
wchar_t ascii_upper(wchar_t c) { return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c; }
wchar_t ascii_lower(wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c; }
bool is_apostrophe(wchar_t c) { return c == L'\'' || c == 0x2019; }
// A closing quote or bracket, as the splitter takes them after a sentence's terminator.
bool is_closer(wchar_t c) {
    return c == L'"' || c == L'\'' || c == L')' || c == L']' || c == L'}' || c == 0x201D || c == 0x2019 || c == 0x201C || c == 0x2018 ||
           c == 0x00AB || c == 0x00BB;
}
// What no dictionary text may hold: a C0 or C1 control character (NUL included) or DEL.
bool is_control(wchar_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

// `word` is `lower` (ASCII letters in lower case) in any case.
bool same_word(std::wstring_view word, std::wstring_view lower) {
    if (word.size() != lower.size()) return false;
    for (size_t k = 0; k < word.size(); ++k)
        if (ascii_lower(word[k]) != lower[k]) return false;
    return true;
}

size_t digits_end(std::wstring_view t, size_t i) {
    while (i < t.size() && is_digit(t[i])) ++i;
    return i;
}

std::wstring upper(std::wstring_view s) {
    std::wstring u(s);
    if (!u.empty()) CharUpperBuffW(u.data(), static_cast<DWORD>(u.size()));
    return u;
}

// What may stand between a number and its unit or time suffix: one space, also the no-break, thin and narrow
// no-break spaces of typesetting ("5 mg" with U+00A0, U+2009 or U+202F).
bool is_unit_space(wchar_t c) { return c == L' ' || c == 0x00A0 || c == 0x2009 || c == 0x202F; }

// ---- the file ----

// The whole file. Shared for writing and deleting too, so an upgrade can replace it while the engine reads it. `opened`:
// false when it could not be read (another program holds it), which may pass without the file changing.
bool read_all(const std::wstring& path, std::string& bytes, std::string& error, bool& opened) {
    opened = false;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        error = "cannot open " + to_utf8(path) + " (error " + std::to_string(code) + ")";
        return false;
    }
    const std::unique_ptr<void, decltype(&CloseHandle)> closer(file, &CloseHandle);
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart > kMaxBiasBytes) {
        error = to_utf8(path) + " is unreadable or larger than 1 MB";
        opened = true;
        return false;
    }
    bytes.assign(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (!bytes.empty() && !ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr)) {
        error = "cannot read " + to_utf8(path);
        return false;
    }
    bytes.resize(got);
    opened = true;
    return true;
}

// The text of a JSON string; false for anything else.
bool text_of(const json& value, std::wstring& out) {
    if (!value.is_string()) return false;
    out = to_utf16(value.get_ref<const std::string&>());
    return true;
}

const json* member(const json& object, const char* key) {
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &*it;
}

// A text for an error message: in quotes, at most its first kQuotedCharacters characters ("..." after a longer one),
// control characters as '?'. An error message never holds a value whole: a file may make one megabytes long or
// nested 100,000 deep, and json.hpp's dump() recurses into it (review I1).
std::string quoted(const std::string& utf8) {
    std::string out = "\"";
    size_t characters = 0, i = 0;
    for (; i < utf8.size(); ++i) {
        const auto byte = static_cast<unsigned char>(utf8[i]);
        if ((byte & 0xC0) != 0x80 && characters++ == kQuotedCharacters) break;   // the next character would be one too many
        out += byte < 0x20 || byte == 0x7F ? '?' : utf8[i];
    }
    if (i < utf8.size()) out += "...";
    return out + "\"";
}

// A JSON value for an error message: a text quoted, anything else by its type ("(an array)").
std::string described(const json& value) {
    if (value.is_string()) return quoted(value.get_ref<const std::string&>());
    const std::string type = value.type_name();
    if (type == "null") return "(null)";
    return std::string(type == "array" || type == "object" ? "(an " : "(a ") + type + ")";
}

// What is wrong with a term's `from` (nullptr when nothing), as tools/check_bias.py sees it: a control character, more
// than 40 characters, no letter or digit, whitespace at an end.
const char* from_problem(const std::wstring& from) {
    if (std::any_of(from.begin(), from.end(), is_control)) return "has a control character";
    const auto characters = std::count_if(from.begin(), from.end(), [](wchar_t c) { return !is_low_surrogate(c); });
    if (static_cast<size_t>(characters) > kMaxFromCharacters) return "has more than 40 characters";
    if (std::none_of(from.begin(), from.end(), is_letter_or_digit)) return "has no letter or digit";
    if (is_text_space(from.front()) || is_text_space(from.back())) return "has whitespace at an end";
    return nullptr;
}

bool has_control(const std::wstring& text) { return std::any_of(text.begin(), text.end(), is_control); }

// What is said, with each capital "A" that stands alone (between spaces or at an end) as "eh": espeak-ng reads a lone
// "A" as the article, "eh" as the letter's name ("A P R" -> "eh P R"; "a share" stays).
std::wstring letter_a_said(std::wstring said) {
    for (size_t i = 0; i < said.size(); ++i) {
        if (said[i] != L'A' || (i > 0 && said[i - 1] != L' ') || (i + 1 < said.size() && said[i + 1] != L' ')) continue;
        said.replace(i, 1, L"eh");
        ++i;
    }
    return said;
}

// The order terms are tried in at a position: longest `from` first; at one length an exact_case term before one that
// matches any casing ("PT", physical therapy, before "pt", patient), then `from` in ordinal order. Of two equal `from`s
// the first stays where it was (stable), which keeps the file's first.
void sort_terms(std::vector<BiasTerm>& terms) {
    std::stable_sort(terms.begin(), terms.end(), [](const BiasTerm& a, const BiasTerm& b) {
        if (a.from.size() != b.from.size()) return a.from.size() > b.from.size();
        if (a.exact_case != b.exact_case) return a.exact_case;
        return a.from < b.from;
    });
}

bool read_terms(const json& list, BiasDictionary& out, std::string& error) {
    for (size_t i = 0; i < list.size(); ++i) {
        const json& item = list[i];
        const std::string where = "terms[" + std::to_string(i) + "]";
        BiasTerm term;
        const json* from = item.is_object() ? member(item, "from") : nullptr;
        if (!from || !text_of(*from, term.from) || term.from.empty()) {
            error = where + ": no \"from\" text";
            return false;
        }
        if (const char* wrong = from_problem(term.from)) {
            error = where + ": \"from\" " + wrong;
            return false;
        }
        const json* to = member(item, "to");
        const std::string named = where + " " + quoted(from->get_ref<const std::string&>());
        if (!to || !text_of(*to, term.to) || term.to.empty()) {
            error = named + ": no \"to\" text";
            return false;
        }
        if (has_control(term.to)) {
            error = named + ": \"to\" has a control character";
            return false;
        }
        term.to = letter_a_said(std::move(term.to));
        term.exact_case = std::any_of(term.from.begin(), term.from.end(), [](wchar_t c) { return IsCharUpperW(c) != FALSE; });
        term.key = term.exact_case ? term.from : upper(term.from);
        out.terms.push_back(std::move(term));
    }
    sort_terms(out.terms);   // equal `from`s end up side by side, the file's first one first
    out.terms.erase(std::unique(out.terms.begin(), out.terms.end(), [](const BiasTerm& a, const BiasTerm& b) { return a.from == b.from; }),
                    out.terms.end());
    index_bias_terms(out);
    return true;
}

bool read_units(const json& object, BiasDictionary& out, std::string& error) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        const json& words = it.value();
        const std::string where = "units[" + quoted(it.key()) + "]";
        const std::wstring key = to_utf16(it.key());
        BiasUnit unit;
        if (key.empty() || has_control(key)) {
            error = where + ": an empty key, or one with a control character";
            return false;
        }
        if (!words.is_array() || words.size() != 2 || !text_of(words[0], unit.singular) || !text_of(words[1], unit.plural) ||
            unit.singular.empty() || unit.plural.empty()) {
            error = where + ": not [singular, plural] (two non-empty texts)";
            return false;
        }
        if (has_control(unit.singular) || has_control(unit.plural)) {
            error = where + ": a control character in its words";
            return false;
        }
        unit.singular = letter_a_said(std::move(unit.singular));
        unit.plural = letter_a_said(std::move(unit.plural));
        out.units.emplace(key, std::move(unit));
    }
    return true;
}

bool read_patterns(const json& list, BiasDictionary& out, std::string& error) {
    for (const json& name : list) {
        const auto known = std::find_if(std::begin(kPatternNames), std::end(kPatternNames), [&name](const PatternName& p) {
            return name.is_string() && name.get_ref<const std::string&>() == p.name;
        });
        if (known == std::end(kPatternNames)) {
            error = "patterns: unknown pattern " + described(name);
            return false;
        }
        if (std::find(out.patterns.begin(), out.patterns.end(), known->pattern) == out.patterns.end()) out.patterns.push_back(known->pattern);
    }
    return true;
}

bool read_dictionary(const json& j, BiasDictionary& out, std::string& error) {
    if (!j.is_object()) {
        error = "not a JSON object";
        return false;
    }
    const json* name = member(j, "name");
    const json* title = member(j, "title");
    const json* version = member(j, "version");
    const json* terms = member(j, "terms");
    const json* units = member(j, "units");
    const json* patterns = member(j, "patterns");
    if (!name || !text_of(*name, out.name)) error = "\"name\" is missing or not text";
    else if (!title || !text_of(*title, out.title)) error = "\"title\" is missing or not text";
    else if (!version || !version->is_number_integer() || version->get<std::int64_t>() != 1) error = "\"version\" is not 1";
    else if (!terms || !terms->is_array()) error = "\"terms\" is missing or not a list";
    else if (!units || !units->is_object()) error = "\"units\" is missing or not an object";
    else if (!patterns || !patterns->is_array()) error = "\"patterns\" is missing or not a list";
    else return read_terms(*terms, out, error) && read_units(*units, out, error) && read_patterns(*patterns, out, error);
    return false;
}

// ---- terms ----

// Whether term `t` matches text[i, ...) as a whole word (`up`: the text's CharUpperBuffW copy).
bool term_matches(const BiasTerm& t, std::wstring_view text, std::wstring_view up, size_t i) {
    const size_t n = text.size(), len = t.key.size();
    const std::wstring_view source = t.exact_case ? text : up;
    if (len == 0 || len > n - i || source[i] != t.key[0] || source.compare(i, len, t.key) != 0) return false;
    return !(i + len < n && (is_letter_or_digit(text[i + len]) || is_combining_mark(text[i + len])));   // "cafe" and U+0301, decomposed
}

using IndexEntry = BiasTermIndex::Entry;

bool is_amount_sign(wchar_t c) { return c == L'$' || c == L'#' || c == kPound || c == kEuro || c == kYen; }

// The terms of `groups` whose key starts with `c` (`ascii`: the groups of the ASCII units); none when there are none.
std::pair<const IndexEntry*, const IndexEntry*> group_of(const BiasTermIndex& index, const std::vector<std::pair<wchar_t, BiasTermIndex::Group>>& groups,
                                                         const std::array<uint16_t, 128>& ascii, wchar_t c) {
    const BiasTermIndex::Group* g = nullptr;
    if (c < 0x80) {
        if (ascii[c]) g = &groups[ascii[c] - 1u].second;
    } else {
        const auto it = std::lower_bound(groups.begin(), groups.end(), c, [](const auto& e, wchar_t v) { return e.first < v; });
        if (it != groups.end() && it->first == c) g = &it->second;
    }
    if (!g) return {nullptr, nullptr};
    return {index.entries.data() + g->begin, index.entries.data() + g->end};
}

// The first term, in the terms' order, that matches at text[i]. With the index, only the exact_case terms whose key starts
// with text[i] and the others whose key starts with up[i] can: the two groups are walked together in the terms' order,
// and a term whose key is too long for the rest of the text, or whose second unit differs, is passed over unread.
const BiasTerm* term_at(std::wstring_view text, std::wstring_view up, size_t i, const BiasDictionary& d) {
    if (i > 0 && is_letter_or_digit(text[i - 1])) return nullptr;   // a whole word starts after no letter or digit
    // A term that starts with a point (the calibre ".50") after an amount sign is the amount's decimal point: "$.50".
    if (i > 0 && text[i] == L'.' && is_amount_sign(text[i - 1])) return nullptr;
    const BiasTermIndex& index = d.term_index;
    if (index.count != d.terms.size()) {   // no index for these terms: each in turn
        for (const BiasTerm& t : d.terms)
            if (term_matches(t, text, up, i)) return inside_word(text, i) ? nullptr : &t;   // nor after the marks of a letter
        return nullptr;
    }
    auto [a, a_end] = group_of(index, index.exact, index.ascii_exact, text[i]);
    auto [b, b_end] = group_of(index, index.folded, index.ascii_folded, up[i]);
    const size_t rest = text.size() - i;
    while (a != a_end || b != b_end) {
        const bool exact = b == b_end || (a != a_end && a->position < b->position);
        const IndexEntry& e = exact ? *a++ : *b++;
        if (e.length > rest || (e.length >= 2 && (exact ? text : up)[i + 1] != e.second)) continue;
        if (term_matches(d.terms[e.position], text, up, i)) return inside_word(text, i) ? nullptr : &d.terms[e.position];
    }
    return nullptr;
}

// ---- military time ----

// The digits text[begin, end) as a military time: exactly four, hh 00-23 and mm 00-59.
bool military_time_at(std::wstring_view t, size_t begin, size_t end, unsigned& hh, unsigned& mm) {
    if (end - begin != 4) return false;
    hh = digit_value(t[begin]) * 10 + digit_value(t[begin + 1]);
    mm = digit_value(t[begin + 2]) * 10 + digit_value(t[begin + 3]);
    return hh <= 23 && mm <= 59;
}

// One half of a military time: 00 -> "zero zero", 01..09 -> "zero one".."zero nine", else the number in words.
std::wstring time_half(unsigned v) {
    if (v == 0) return L"zero zero";
    if (v < 10) return L"zero " + number_to_words(static_cast<int>(v));
    return number_to_words(static_cast<int>(v));
}

std::wstring military_words(unsigned hh, unsigned mm) { return time_half(hh) + L" " + (mm == 0 ? std::wstring(L"hundred") : time_half(mm)); }

// The suffix after a time that ends at t[i] (glued, or after one space): Z, hrs, hours or h in any case, followed by
// neither a letter nor a digit, nor by a full stop and a letter (an abbreviation: "0600 H.Q.", review m4). What it
// says, with `end` after it; nullptr when there is none.
const wchar_t* time_suffix_at(std::wstring_view t, size_t i, size_t& end) {
    struct Suffix { std::wstring_view text; const wchar_t* words; };
    static constexpr Suffix kSuffixes[] = {{L"HOURS", L" hours"}, {L"HRS", L" hours"}, {L"H", L" hours"}, {L"Z", L" zulu"}};
    const size_t at = i < t.size() && is_unit_space(t[i]) ? i + 1 : i;
    for (const Suffix& s : kSuffixes) {
        const size_t stop = at + s.text.size();
        if (stop > t.size()) continue;
        bool same = true;
        for (size_t k = 0; k < s.text.size() && same; ++k) same = ascii_upper(t[at + k]) == s.text[k];
        if (!same || (stop < t.size() && is_letter_or_digit(t[stop]))) continue;
        if (stop + 1 < t.size() && t[stop] == L'.' && is_letter(t[stop + 1])) continue;
        end = stop;
        return s.words;
    }
    return nullptr;
}

// The word that ends right before t[end] (ASCII letters, not the end of a longer word); empty when there is none.
std::wstring_view word_before(std::wstring_view t, size_t end) {
    size_t begin = end;
    while (begin > 0 && is_ascii_letter(t[begin - 1])) --begin;
    if (begin > 0 && is_letter_or_digit(t[begin - 1])) return {};
    return t.substr(begin, end - begin);
}

// A cue one space before the run at t[i] that makes 1000-2359 a time (the controller's rule after the review): at, by,
// until, till, from, to, before, after, between, around, approx (also "approx.") and approximately in any case, NLT and
// NET in capitals, "later than" and "earlier than" (what Military's NLT term says), or "@", also glued ("@1400").
bool time_cue_before(std::wstring_view t, size_t i) {
    static constexpr std::wstring_view kCues[] = {L"at", L"by", L"until", L"till", L"from", L"to", L"before", L"after",
                                                  L"between", L"around", L"approx", L"approximately"};
    if (i == 0) return false;
    if (t[i - 1] == L'@') return true;
    if (i < 2 || !is_unit_space(t[i - 1])) return false;
    if (t[i - 2] == L'@') return true;
    const size_t end = t[i - 2] == L'.' ? i - 2 : i - 1;   // "approx. 1400"
    const std::wstring_view word = word_before(t, end);
    if (word.empty()) return false;
    if (word == L"NLT" || word == L"NET") return true;
    if (std::any_of(std::begin(kCues), std::end(kCues), [word](std::wstring_view cue) { return same_word(word, cue); })) return true;
    if (!same_word(word, L"than") || end - word.size() < 2 || !is_unit_space(t[end - word.size() - 1])) return false;
    const std::wstring_view before = word_before(t, end - word.size() - 1);
    return same_word(before, L"later") || same_word(before, L"earlier");
}

// What may not stand right before a military time at t[i]: a letter, a digit, '.', ':', ',', '/', an amount sign, or a
// '-' or '+' after a letter (a UTC offset: "UTC-0600", "GMT+0530", review m5).
bool blocks_time_before(std::wstring_view t, size_t i) {
    if (i == 0) return false;
    const wchar_t c = t[i - 1];
    if (is_letter_or_digit(c) || is_one_of(c, L".:,/") || is_amount_sign(c)) return true;
    return (c == L'-' || c == L'+') && i >= 2 && is_letter(t[i - 2]);
}

// What may not follow one (without a suffix): a letter, a digit, '%', or '.', ':', ',' or '/' with a letter or digit
// after it (a decimal, a time, a date). A full stop or comma that ends a sentence or clause may.
bool blocks_time_after(std::wstring_view t, size_t j) {
    const wchar_t c = t[j];
    return is_letter_or_digit(c) || c == L'%' || (is_one_of(c, L".:,/") && j + 1 < t.size() && is_letter_or_digit(t[j + 1]));
}

// ---- money magnitudes ----

struct Magnitude { std::wstring_view text; const wchar_t* words; };
constexpr Magnitude kMagnitudes[] = {   // the longer ones first
    {L"bln", L"billion"}, {L"MM", L"million"}, {L"mm", L"million"}, {L"mn", L"million"}, {L"bn", L"billion"},
    {L"tn", L"trillion"}, {L"K", L"thousand"}, {L"k", L"thousand"}, {L"M", L"million"}, {L"m", L"million"},
    {L"B", L"billion"}, {L"b", L"billion"}, {L"T", L"trillion"},
};

const wchar_t* currency_words(wchar_t sign) {
    switch (sign) {
        case L'$': return L"dollars";
        case kEuro: return L"euros";
        case kPound: return L"pounds";
        case kYen: return L"yen";
        default: return nullptr;
    }
}

// 0..999 in full, as an amount is said: "two hundred fifty", "one hundred five", "nine hundred", "forty two".
std::wstring amount_words(unsigned v) {
    if (v < 100) return number_to_words(static_cast<int>(v));
    std::wstring w = number_to_words(static_cast<int>(v / 100)) + L" hundred";
    if (v % 100 != 0) w += L" " + number_to_words(static_cast<int>(v % 100));
    return w;
}

// ---- the engine's cache ----

// A file's last-write time; 0 when there is no such file.
unsigned long long last_write_time(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return (static_cast<unsigned long long>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
}
} // namespace

const std::vector<std::wstring>& bias_names() {
    static const std::vector<std::wstring> names(std::begin(kNames), std::end(kNames));
    return names;
}

const std::vector<std::wstring>& bias_titles() {
    static const std::vector<std::wstring> titles(std::begin(kTitles), std::end(kTitles));
    return titles;
}

void index_bias_terms(BiasDictionary& d) {
    BiasTermIndex index;
    std::vector<std::pair<wchar_t, BiasTermIndex::Entry>> exact, folded;   // first unit, entry; in the terms' order
    for (size_t k = 0; k < d.terms.size(); ++k) {
        const std::wstring& key = d.terms[k].key;
        if (key.empty()) continue;   // matches nowhere
        const BiasTermIndex::Entry e{static_cast<uint32_t>(k), static_cast<uint32_t>(key.size()), key.size() >= 2 ? key[1] : L'\0'};
        (d.terms[k].exact_case ? exact : folded).push_back({key[0], e});
    }
    const auto make_groups = [&index](std::vector<std::pair<wchar_t, BiasTermIndex::Entry>>& entries,
                                      std::vector<std::pair<wchar_t, BiasTermIndex::Group>>& groups, std::array<uint16_t, 128>& ascii) {
        // Stable: within a group the positions stay ascending, the order term_at must try them in.
        std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (size_t k = 0; k < entries.size();) {
            const wchar_t first = entries[k].first;
            BiasTermIndex::Group g{static_cast<uint32_t>(index.entries.size()), 0};
            for (; k < entries.size() && entries[k].first == first; ++k) index.entries.push_back(entries[k].second);
            g.end = static_cast<uint32_t>(index.entries.size());
            groups.push_back({first, g});
            if (first < 0x80) ascii[first] = static_cast<uint16_t>(groups.size());
        }
    };
    make_groups(exact, index.exact, index.ascii_exact);
    make_groups(folded, index.folded, index.ascii_folded);
    index.count = d.terms.size();
    d.term_index = std::move(index);
}

std::wstring normalize_bias_name(std::wstring_view name) {
    std::wstring lowered(name);
    for (wchar_t& c : lowered)
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    for (const wchar_t* known : kNames)
        if (lowered == known) return lowered;
    return L"common";
}

bool parse_bias(std::string_view json_utf8, BiasDictionary& out, std::string* error) {
    out = BiasDictionary{};
    std::string problem;
    try {
        const json j = json::parse(json_utf8.begin(), json_utf8.end(), nullptr, false);   // no exceptions
        if (j.is_discarded()) problem = "not valid JSON";
        else if (read_dictionary(j, out, problem)) return true;
    } catch (const std::exception& e) {
        problem = std::string("cannot read the dictionary: ") + e.what();
    }
    out = BiasDictionary{};
    if (error) *error = problem;
    return false;
}

namespace {
// load_bias_file; `opened` is read_all's.
bool load_file(const std::wstring& path, BiasDictionary& out, std::string* error, bool& opened) {
    out = BiasDictionary{};
    opened = true;
    std::string bytes, problem;
    try {
        if (!read_all(path, bytes, problem, opened)) {
            if (error) *error = problem;
            return false;
        }
    } catch (const std::exception& e) {
        if (error) *error = "cannot read " + to_utf8(path) + ": " + e.what();
        return false;
    }
    if (parse_bias(bytes, out, &problem)) return true;
    if (error) *error = to_utf8(path) + ": " + problem;
    return false;
}
} // namespace

bool load_bias_file(const std::wstring& path, BiasDictionary& out, std::string* error) {
    bool opened = false;
    return load_file(path, out, error, opened);
}

std::wstring apply_bias_terms(std::wstring_view text, const BiasDictionary& d) {
    if (d.terms.empty() || text.empty()) return std::wstring(text);
    const std::wstring up = upper(text);
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        if (const BiasTerm* hit = term_at(text, up, i, d)) {
            out += hit->to;
            i += hit->key.size();
            // An abbreviation's full stop that ends the text, closing quotes and brackets aside, is the sentence's too
            // ("pears, etc.", "Acme Corp.)"): it stays. The splitter ends a piece there before a capital letter.
            const auto rest = text.substr(i);
            if (hit->from.back() == L'.' && hit->to.back() != L'.' && std::all_of(rest.begin(), rest.end(), [](wchar_t c) { return is_text_space(c) || is_closer(c); }))
                out += L'.';
        } else {
            out += text[i++];
        }
    }
    return out;
}

std::wstring apply_bias_units(std::wstring_view text, const BiasDictionary& d) {
    if (d.units.empty()) return std::wstring(text);
    std::wstring out;
    size_t copied = 0;   // text[copied, ...) is not in out yet
    const size_t n = text.size();
    for (size_t i = 0; i < n;) {
        // A number glued to a word is none ("x5mg"); one glued to a currency sign is an amount, not a measurement ("$5mm").
        if (!is_digit(text[i]) || (i > 0 && (is_letter_or_digit(text[i - 1]) || currency_words(text[i - 1]) != nullptr))) {
            ++i;
            continue;
        }
        size_t end = digits_end(text, i);
        if (end + 1 < n && text[end] == L'.' && is_digit(text[end + 1])) end = digits_end(text, end + 1);
        const size_t at = end < n && is_unit_space(text[end]) ? end + 1 : end;
        const std::pair<const std::wstring, BiasUnit>* unit = nullptr;   // the longest key that fits there
        bool apostrophe = false;                                           // a key there has an apostrophe after it
        // Only a key that starts with text[at] can fit: in the map's ordinal order those are together, from the first key
        // not less than that one character.
        const auto first = at < n ? d.units.lower_bound(std::wstring(1, text[at])) : d.units.end();
        for (auto it = first; it != d.units.end() && !it->first.empty() && it->first[0] == text[at]; ++it) {
            const auto& entry = *it;
            const std::wstring& key = entry.first;
            if (key.empty() || key.size() > n - at || text.compare(at, key.size(), key) != 0) continue;
            const size_t after = at + key.size();
            apostrophe = apostrophe || (after < n && is_apostrophe(text[after]));
            if (key.size() == 1 && is_ascii_letter(key[0]) && at != end) continue;   // one letter: only glued (review I3)
            if (after < n && is_letter_or_digit(text[after])) continue;
            if (!unit || key.size() > unit->first.size()) unit = &entry;
        }
        if (!unit || apostrophe) {   // "5 mg's", "the 5 W's": the token stays as it is (review m8)
            i = end;
            continue;
        }
        // Exactly "1", and not the end of a larger number ("2,1", "3.1" read as a whole elsewhere) nor a fraction after a
        // point with no letter or digit before it (".1 mg": point one, less than one).
        const bool larger = i >= 2 && (text[i - 1] == L',' || text[i - 1] == L'.') && is_digit(text[i - 2]);
        const bool fraction = i >= 1 && text[i - 1] == L'.' && (i == 1 || !is_letter_or_digit(text[i - 2]));
        const bool one = text.substr(i, end - i) == L"1" && !larger && !fraction;
        out.append(text.substr(copied, end - copied));
        out += L' ';
        out += one ? unit->second.singular : unit->second.plural;
        size_t resume = at + unit->first.size();
        // A full stop after the key that a space and a word in lower case follow is the abbreviation's, no sentence end:
        // it goes ("5 min. later", review m8).
        if (resume < n && text[resume] == L'.') {
            size_t next = resume + 1;
            while (next < n && is_text_space(text[next])) ++next;
            if (next > resume + 1 && next < n && IsCharLowerW(text[next])) ++resume;
        }
        copied = i = resume;
    }
    out.append(text.substr(copied));
    return out;
}

std::wstring rewrite_military_time(std::wstring_view t) {
    std::wstring out;
    size_t copied = 0;   // t[copied, ...) is not in out yet
    for (size_t i = 0; i < t.size();) {
        if (!is_digit(t[i])) {
            ++i;
            continue;
        }
        std::vector<std::pair<size_t, size_t>> runs{{i, digits_end(t, i)}};   // a chain: runs joined by '-' with a digit on each side
        while (runs.back().second + 1 < t.size() && t[runs.back().second] == L'-' && is_digit(t[runs.back().second + 1])) {
            const size_t next = runs.back().second + 1;
            runs.push_back({next, digits_end(t, next)});
        }
        const size_t end = runs.back().second;
        std::vector<std::pair<unsigned, unsigned>> times;
        for (const auto& [begin, stop] : runs) {
            unsigned hh = 0, mm = 0;
            if (!military_time_at(t, begin, stop, hh, mm)) break;
            times.push_back({hh, mm});
        }
        size_t resume = end;
        const wchar_t* suffix = times.size() == runs.size() ? time_suffix_at(t, end, resume) : nullptr;
        const bool alone = !blocks_time_before(t, i) && (suffix || end == t.size() || !blocks_time_after(t, end));
        // A time: its (first) number 0000-0959, or a suffix after it, or a cue before it; "2000 troops" is no time.
        const bool cued = t[i] == L'0' || suffix || time_cue_before(t, i);
        if (times.size() == runs.size() && alone && cued) {
            out.append(t.substr(copied, i - copied));
            for (size_t k = 0; k < times.size(); ++k) {
                if (k > 0) out += L'-';
                out += military_words(times[k].first, times[k].second);
            }
            if (suffix) out += suffix;
            copied = resume;
        }
        i = std::max(end, copied);
    }
    out.append(t.substr(copied));
    return out;
}

std::wstring rewrite_money_magnitudes(std::wstring_view t) {
    std::wstring out;
    size_t copied = 0;   // t[copied, ...) is not in out yet
    for (size_t i = 0; i < t.size();) {
        if (!is_digit(t[i])) {
            ++i;
            continue;
        }
        const size_t integer_end = digits_end(t, i);
        size_t end = integer_end;
        // A decimal point with no letter or digit before it (".5M", "$.5M"): the digits are the fraction, "point five".
        const bool leading_point = i > 0 && t[i - 1] == L'.' && (i == 1 || !is_letter_or_digit(t[i - 2]));
        if (!leading_point && end + 1 < t.size() && t[end] == L'.' && is_digit(t[end + 1])) end = digits_end(t, end + 1);
        const size_t number = leading_point ? i - 1 : i;   // the number: its point, or its first digit
        const wchar_t* currency = number > 0 ? currency_words(t[number - 1]) : nullptr;
        const size_t begin = currency ? number - 1 : number;   // the token: its sign, or the number
        const Magnitude* magnitude = nullptr;
        for (const Magnitude& m : kMagnitudes) {
            const size_t stop = end + m.text.size();
            if (t.substr(end).starts_with(m.text) && (stop == t.size() || !is_letter_or_digit(t[stop]))) {
                magnitude = &m;
                break;
            }
        }
        const bool part_of_more = begin >= 2 && (t[begin - 1] == L'.' || t[begin - 1] == L',') && is_digit(t[begin - 2]);   // "1,250K"
        const bool alone = (begin == 0 || !is_letter_or_digit(t[begin - 1])) && !part_of_more;
        if (magnitude && (leading_point || integer_end - i <= 3) && alone) {
            unsigned integer = 0;
            for (size_t k = i; k < integer_end; ++k) integer = integer * 10 + digit_value(t[k]);
            out.append(t.substr(copied, begin - copied));
            if (leading_point) out += L"point " + speak_digits(t.substr(i, integer_end - i));
            else out += amount_words(integer);
            if (end > integer_end) out += L" point " + speak_digits(t.substr(integer_end + 1, end - integer_end - 1));
            out += L" ";
            out += magnitude->words;
            if (currency) {
                out += L" ";
                out += currency;
            }
            copied = end + magnitude->text.size();
        }
        i = std::max(end, copied);
    }
    out.append(t.substr(copied));
    return out;
}

std::wstring apply_bias(std::wstring_view text, const BiasDictionary& d) {
    std::wstring said = apply_bias_terms(apply_bias_units(text, d), d);
    for (const BiasPattern pattern : d.patterns)
        said = pattern == BiasPattern::MilitaryTime ? rewrite_military_time(said) : rewrite_money_magnitudes(said);
    return said;
}

BiasDictionary merge_bias(const BiasDictionary& base, const BiasDictionary& field) {
    BiasDictionary merged;
    merged.name = field.name;
    merged.title = field.title;
    merged.terms = field.terms;
    std::vector<std::wstring> taken;   // the field's `from`s, sorted for the look-up
    for (const BiasTerm& t : field.terms) taken.push_back(t.from);
    std::sort(taken.begin(), taken.end());
    for (const BiasTerm& t : base.terms)
        if (!std::binary_search(taken.begin(), taken.end(), t.from)) merged.terms.push_back(t);
    sort_terms(merged.terms);
    index_bias_terms(merged);
    merged.units = field.units;
    merged.units.insert(base.units.begin(), base.units.end());   // a key the field has keeps the field's words
    merged.patterns = field.patterns;
    return merged;
}

const BiasDictionary* BiasCache::current(const std::wstring& install_dir, std::wstring_view name, std::string& problem) {
    problem.clear();
    const std::wstring wanted = normalize_bias_name(name);
    if (wanted == L"none") return nullptr;
    if (install_dir != install_dir_) {   // another install folder (another token): nothing kept is about it
        install_dir_ = install_dir;
        made_.clear();
        good_.clear();
        reported_.clear();
    }
    const std::wstring common_path = bias_file(install_dir, L"common");
    const std::wstring field_path = wanted == L"common" ? std::wstring() : bias_file(install_dir, wanted);
    const unsigned long long common_time = last_write_time(common_path);
    const unsigned long long field_time = field_path.empty() ? 0 : last_write_time(field_path);
    const auto kept = made_.find(wanted);
    if (kept != made_.end() && kept->second.common == common_time && kept->second.field == field_time && !kept->second.unopened)
        return kept->second.usable ? &kept->second.dictionary : nullptr;
    BiasDictionary common, field;
    bool unopened = false;
    const bool common_ok = read(common_path, common_time, common, problem, unopened);
    const bool field_ok = !field_path.empty() && read(field_path, field_time, field, problem, unopened);
    Made& made = made_[wanted];
    made.common = common_time;
    made.field = field_time;
    made.unopened = unopened;
    made.usable = common_ok || field_ok;
    made.dictionary = common_ok && field_ok ? merge_bias(common, field) : field_ok ? std::move(field) : std::move(common);
    return made.usable ? &made.dictionary : nullptr;
}

// One file of a bias: true with `out` when it loads, or when it is there but fails and gave a dictionary before (that
// one); a missing file forgets what it gave. A failure is a line for `problem`, unless this state of the file (its
// last-write time; 0: missing) was said before. `unopened` becomes true for one that is there but could not be read.
bool BiasCache::read(const std::wstring& path, unsigned long long last_write, BiasDictionary& out, std::string& problem, bool& unopened) {
    std::string error;
    bool opened = true;
    if (last_write != 0 && load_file(path, out, &error, opened)) {
        reported_.erase(path);
        good_[path] = out;
        return true;
    }
    if (last_write == 0) {
        error = to_utf8(path) + " is missing";
        good_.erase(path);
    }
    if (!opened) unopened = true;
    const auto kept = good_.find(path);
    const auto said = reported_.find(path);
    if (said == reported_.end() || said->second != last_write) {
        reported_[path] = last_write;
        problem += (problem.empty() ? "" : "; ") + error + (kept != good_.end() ? " (its last good reading stays)" : " (it adds nothing)");
    }
    if (kept == good_.end()) return false;
    out = kept->second;
    return true;
}

} // namespace kokoro_sapi
