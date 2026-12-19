// Speech text rules (spec 3.4a): links, symbol repeats (3.4d), symbol runs, repeated letters, replacements, the swear
// filter, long words and numbers, with Roman numerals (roman_numerals.cpp) and then the normalization bias (bias.cpp)
// between the replacements and the swear filter. Each rule is described in text_rules.h; everything here is a single
// left-to-right scan that copies the text it does not rewrite.
#include "text_rules.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cwchar>
#include <iterator>
#include <memory>
#include <span>
#include <utility>
#include "bias.h"
#include "foreign_scripts.h"
#include "roman_numerals.h"
#include "text_split.h"

namespace kokoro_sapi {

// The default swear filter list: common English swear words with their usual forms, and slurs. Lower case; the
// settings window shows it and lets the user edit it. Words that are just as often ordinary ("a pin prick", "a chink
// in the armour", "spic and span", "the pussy cat") are left for the user to add.
static const wchar_t* const kDefaultCensorWords[] = {
    L"fuck", L"fucks", L"fucking", L"fuckin", L"fucked", L"fucker", L"fuckers",
    L"motherfucker", L"motherfuckers", L"motherfucking",
    L"shit", L"shits", L"shitty", L"bullshit", L"bitch", L"bitches", L"asshole", L"assholes", L"cunt", L"cunts",
    L"cocksucker", L"cocksuckers", L"dickhead", L"dickheads", L"bastard", L"bastards", L"whore", L"whores",
    L"slut", L"sluts", L"twat", L"twats", L"wanker", L"wankers",
    L"nigger", L"niggers", L"nigga", L"faggot", L"faggots", L"fag", L"retard", L"retards", L"retarded",
    L"kike", L"tranny",
};

namespace {

constexpr const wchar_t* kOnes[] = {L"zero", L"one", L"two", L"three", L"four", L"five", L"six", L"seven", L"eight",
                                    L"nine", L"ten", L"eleven", L"twelve", L"thirteen", L"fourteen", L"fifteen",
                                    L"sixteen", L"seventeen", L"eighteen", L"nineteen"};
constexpr const wchar_t* kTens[] = {L"", L"", L"twenty", L"thirty", L"forty", L"fifty", L"sixty", L"seventy", L"eighty", L"ninety"};

bool is_ascii_digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool is_ascii_letter(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }
unsigned digit_value(wchar_t c) { return static_cast<unsigned>(c - L'0'); }

// A letter or a digit as GetStringTypeW classes them (ASCII without the call).
bool is_alnum(wchar_t c) {
    if (c < 0x80) return is_ascii_digit(c) || is_ascii_letter(c);
    WORD type = 0;
    return GetStringTypeW(CT_CTYPE1, &c, 1, &type) && (type & (C1_ALPHA | C1_DIGIT)) != 0;
}

bool is_one_of(wchar_t c, const wchar_t* set) { return c != 0 && std::wcschr(set, c) != nullptr; }

std::wstring upper(std::wstring_view s) {
    std::wstring u(s);
    if (!u.empty()) CharUpperBuffW(u.data(), static_cast<DWORD>(u.size()));
    return u;
}

std::wstring lower(std::wstring_view s) {
    std::wstring l(s);
    if (!l.empty()) CharLowerBuffW(l.data(), static_cast<DWORD>(l.size()));
    return l;
}

// ---- numbers ----

std::wstring small_number_words(unsigned v) {   // 0..99
    if (v < 20) return kOnes[v];
    std::wstring w = kTens[v / 10];
    if (v % 10 != 0) {
        w += L' ';
        w += kOnes[v % 10];
    }
    return w;
}

size_t digits_end(std::wstring_view t, size_t i) {
    while (i < t.size() && is_ascii_digit(t[i])) ++i;
    return i;
}

// A digit run and the runs glued to it by '.' or ',' (each followed by a digit).
struct NumberGroup {
    size_t end = 0;            // one past its last digit
    std::wstring integer;      // the integer part, thousands separators removed
    std::wstring fraction;     // the decimal part; empty: none
    bool readable = false;     // a whole number, a decimal or a thousands form; anything else is left alone
};

NumberGroup read_group(std::wstring_view t, size_t begin) {
    std::vector<std::wstring_view> runs;
    std::wstring separators;
    size_t i = digits_end(t, begin);
    runs.push_back(t.substr(begin, i - begin));
    while (i + 1 < t.size() && (t[i] == L'.' || t[i] == L',') && is_ascii_digit(t[i + 1])) {
        separators += t[i];
        const size_t start = i + 1;
        i = digits_end(t, start);
        runs.push_back(t.substr(start, i - start));
    }
    NumberGroup g;
    g.end = i;
    const size_t commas = std::min(separators.find_first_not_of(L','), separators.size());
    const std::wstring_view rest = std::wstring_view(separators).substr(commas);
    if (!rest.empty() && rest != L".") return g;   // "1.2.3", "1.5,3"
    if (commas > 0) {                               // thousands: 1-3 digits, then groups of exactly three
        if (runs[0].size() > 3) return g;
        for (size_t k = 1; k <= commas; ++k)
            if (runs[k].size() != 3) return g;     // "3,14", "1,2345"
    }
    for (size_t k = 0; k <= commas; ++k) g.integer += runs[k];
    if (!rest.empty()) g.fraction = runs.back();
    g.readable = true;
    return g;
}

std::wstring group_words(const NumberGroup& g, bool digit_by_digit) {
    const std::wstring& d = g.integer;
    std::wstring w;
    if (digit_by_digit || d.size() >= 4) w = speak_digits(d);
    else if (d.size() == 3) w = three_digit_words(d);
    else w = small_number_words(d.size() == 1 ? digit_value(d[0]) : digit_value(d[0]) * 10 + digit_value(d[1]));
    if (!g.fraction.empty()) w += L" point " + speak_digits(g.fraction);
    return w;
}

bool is_plain_year(const NumberGroup& g) {
    return g.integer.size() == 4 && g.fraction.empty() && g.integer >= L"1000" && g.integer <= L"2099";
}

// Two years joined by a '-', the second one later or the same, maybe its last two digits alone: "1914-1918", "1914-18".
// Not "2003-04", which may be a month.
bool is_year_range(const std::vector<NumberGroup>& chain) {
    if (chain.size() != 2 || !is_plain_year(chain[0]) || !chain[1].fraction.empty()) return false;
    const std::wstring& from = chain[0].integer;
    const std::wstring& to = chain[1].integer;
    return (is_plain_year(chain[1]) && to >= from) || (to.size() == 2 && to[0] != L'0' && to > from.substr(2));
}

// What may not touch a number: a letter, a digit, ':' or '/' (x86, MP3, 1st, 10:30, 1/2).
bool blocks_number(wchar_t c) { return is_alnum(c) || c == L':' || c == L'/'; }
// '#' and the currency signs dollar, pound (U+00A3), euro (U+20AC) and yen (U+00A5): "$5" and "#1" are an amount and a
// number sign the voice reads itself.
constexpr wchar_t kAmountSigns[] = L"$#\u00A3\u20AC\u00A5";
constexpr wchar_t kCentCurrencies[] = L"$\u00A3\u20AC";   // the currencies whose decimals the English G2P reads as cents or pence
// What may not stand right before a number either: one of those.
bool blocks_number_after(wchar_t c) { return blocks_number(c) || is_one_of(c, kAmountSigns); }

// ---- links ----

bool is_label_char(wchar_t c) { return is_ascii_letter(c) || is_ascii_digit(c) || c == L'-'; }     // bare domains
bool is_host_char(wchar_t c) { return is_alnum(c) || c == L'-' || c == L'.'; }                    // after :// or www.
bool is_local_char(wchar_t c) { return is_label_char(c) || is_one_of(c, L"._%+"); }               // e-mail local part
bool is_trailing_punct(wchar_t c) { return is_one_of(c, L".,;:!?)"); }
// What may follow a bare domain without a path: punctuation, a closing bracket or quote.
bool ends_domain(wchar_t c) { return is_one_of(c, L".,;:!?)]}>\"'") || c == 0x2019 || c == 0x201D || c == 0x00BB; }

// "http://", "https://" and "www." may start where the text before is not part of a word, a host or a path. A '.'
// right before a scheme is a missing space ("here.https://x.y"): no host or path ends just before "://".
bool free_start(std::wstring_view t, size_t i, bool scheme) {
    return i == 0 || !(is_alnum(t[i - 1]) || is_one_of(t[i - 1], scheme ? L"-_@/\\" : L".-_@/\\"));
}

// The top-level domains a name without "http(s)://" or "www." must end in to be a link: common generic and country
// ones. Anything else after the last dot ("readme.txt", "setup.exe", "Node.js", "home.then") is a file name or two
// words without a space.
constexpr std::wstring_view kKnownTopLevelDomains[] = {
    L"com", L"org", L"net", L"edu", L"gov", L"mil", L"int", L"info", L"biz", L"io", L"co", L"uk", L"de", L"fr", L"ca",
    L"au", L"us", L"eu", L"nl", L"ru", L"jp", L"cn", L"in", L"br", L"es", L"it", L"se", L"no", L"ch", L"at", L"be",
    L"dk", L"fi", L"pl", L"cz", L"ie", L"nz", L"za", L"mx", L"ar", L"kr", L"tv", L"me", L"app", L"dev", L"ai", L"xyz",
    L"site", L"online", L"tech", L"store", L"blog", L"news", L"cloud", L"gg", L"fm", L"ly", L"to", L"cc", L"ws", L"pro",
    L"name", L"mobi", L"asia", L"tel", L"travel", L"museum", L"aero", L"coop", L"jobs",
};

bool known_top_level_domain(std::wstring_view label) {
    const std::wstring l = lower(label);
    return std::find(std::begin(kKnownTopLevelDomains), std::end(kKnownTopLevelDomains), l) != std::end(kKnownTopLevelDomains);
}

// The start of a word: start of text, whitespace, or an opening bracket or quote.
bool word_start(std::wstring_view t, size_t i) {
    if (i == 0) return true;
    const wchar_t c = t[i - 1];
    return is_text_space(c) || is_one_of(c, L"([{<\"'") || c == 0x201C || c == 0x2018 || c == 0x00AB;
}

bool starts_with_nocase(std::wstring_view t, size_t i, std::wstring_view lower_prefix) {
    if (t.size() - i < lower_prefix.size()) return false;
    for (size_t k = 0; k < lower_prefix.size(); ++k) {
        wchar_t c = t[i + k];
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        if (c != lower_prefix[k]) return false;
    }
    return true;
}

// What ends a link that runs on: whitespace, or a character beyond ASCII that is no letter, digit or combining mark,
// which no address holds unescaped: a dash (U+2014), an ellipsis, a curly quote, the punctuation of Chinese and
// Japanese text (U+3002, U+FF0C), an emoji (a surrogate). Letters beyond ASCII, in an international host or a path,
// are part of it.
bool ends_link(wchar_t c) {
    return is_text_space(c) || (c >= 0x80 && !is_alnum(c) && !is_combining_mark(c));
}

// The end of a link that runs on (ends_link), the punctuation that closes the sentence around it left out.
size_t token_end(std::wstring_view t, size_t i) {
    size_t end = i;
    while (end < t.size() && !ends_link(t[end])) ++end;
    while (end > i && is_trailing_punct(t[end - 1])) --end;
    return end;
}

// The host of an address that starts at t[from] (after "://", or at "www."): up to the first '/', '?' or '#', after
// a user ("user@"), and only its letters, digits, '-' and '.' (no port).
std::wstring_view host_at(std::wstring_view t, size_t from, size_t end) {
    std::wstring_view s = t.substr(from, end > from ? end - from : 0);
    s = s.substr(0, std::min(s.find_first_of(L"/?#"), s.size()));
    if (const size_t at = s.rfind(L'@'); at != std::wstring_view::npos) s.remove_prefix(at + 1);
    size_t n = 0;
    while (n < s.size() && is_host_char(s[n])) ++n;
    s = s.substr(0, n);
    while (!s.empty() && s.back() == L'.') s.remove_suffix(1);
    return s;
}

// The host's last two labels, or three for example.co.uk, lower case and joined by `dot` (" dot ").
std::wstring site_name(std::wstring_view host, std::wstring_view dot_word) {
    std::vector<std::wstring_view> labels;
    for (size_t i = 0; i <= host.size();) {
        const size_t dot = std::min(host.find(L'.', i), host.size());
        if (dot > i) labels.push_back(host.substr(i, dot - i));
        i = dot + 1;
    }
    // A leading "www" names no part of the site: www.gov.uk is gov.uk, not "www dot gov dot uk".
    if (labels.size() >= 3 && lower(labels.front()) == L"www") labels.erase(labels.begin());
    if (labels.empty()) return {};
    // An IP address: its last two numbers ("link to 1 dot 1" for 192.168.1.1) name nothing.
    if (std::all_of(labels.begin(), labels.end(), [](std::wstring_view label) { return std::all_of(label.begin(), label.end(), is_ascii_digit); }))
        return {};
    size_t take = std::min<size_t>(2, labels.size());
    if (labels.size() >= 3) {
        static constexpr std::wstring_view kSecondLevel[] = {L"co", L"com", L"org", L"net", L"ac", L"gov", L"edu"};
        const std::wstring second = lower(labels[labels.size() - 2]);
        if (std::find(std::begin(kSecondLevel), std::end(kSecondLevel), second) != std::end(kSecondLevel)) take = 3;
    }
    std::wstring site;
    for (size_t k = labels.size() - take; k < labels.size(); ++k) {
        if (!site.empty()) site += dot_word;
        site += labels[k];
    }
    return lower(site);
}

struct Link { size_t end = 0; std::wstring_view host; };

// [A-Za-z0-9._%+-]+ @ a domain whose last label is 2 or more letters; the local part starts at t[i].
bool email_at(std::wstring_view t, size_t i, Link& link) {
    if (!is_local_char(t[i]) || (i > 0 && is_local_char(t[i - 1]))) return false;
    size_t at = i;
    while (at < t.size() && is_local_char(t[at])) ++at;
    if (at >= t.size() || t[at] != L'@') return false;
    size_t end = at + 1;
    while (end < t.size() && (is_label_char(t[end]) || t[end] == L'.')) ++end;
    while (end > at + 1 && (t[end - 1] == L'.' || t[end - 1] == L'-')) --end;   // a full stop after the address
    const std::wstring_view domain = t.substr(at + 1, end - at - 1);
    const size_t dot = domain.rfind(L'.');
    if (dot == std::wstring_view::npos || dot == 0) return false;
    const std::wstring_view tld = domain.substr(dot + 1);
    if (tld.size() < 2 || !std::all_of(tld.begin(), tld.end(), is_ascii_letter)) return false;
    link.end = end;
    link.host = domain;
    return true;
}

// label(.label)+ at the start of a word, the last label a known top-level domain in one case and not glued to "://",
// then a path, the end, whitespace or punctuation.
bool bare_domain_at(std::wstring_view t, size_t i, Link& link) {
    if (!is_label_char(t[i]) || !word_start(t, i)) return false;
    size_t end = i, last = i, labels = 0;
    for (;;) {
        last = end;
        while (end < t.size() && is_label_char(t[end])) ++end;
        ++labels;
        if (end + 1 < t.size() && t[end] == L'.' && is_label_char(t[end + 1])) {
            ++end;
            continue;
        }
        break;
    }
    const std::wstring_view tld = t.substr(last, end - last);   // letters only once it is a known one
    if (labels < 2 || !known_top_level_domain(tld)) return false;
    if (t.substr(end).starts_with(L"://")) return false;         // "here.https://x.y": the address starts after the dot
    const bool lower_case = std::all_of(tld.begin(), tld.end(), [](wchar_t c) { return c >= L'a'; });
    const bool upper_case = std::all_of(tld.begin(), tld.end(), [](wchar_t c) { return c <= L'Z'; });
    if (!lower_case && !upper_case) return false;   // "It ends.In time", "Go.To": a missing space, not a site
    link.host = t.substr(i, end - i);
    if (end < t.size() && t[end] == L'/') end = token_end(t, i);
    else if (end < t.size() && !is_text_space(t[end]) && !ends_domain(t[end])) return false;
    link.end = end;
    return true;
}

bool link_at(std::wstring_view t, size_t i, Link& link) {
    if (free_start(t, i, true)) {
        for (const std::wstring_view scheme : {std::wstring_view(L"https://"), std::wstring_view(L"http://")}) {
            if (!starts_with_nocase(t, i, scheme)) continue;
            link.end = token_end(t, i);
            link.host = host_at(t, i + scheme.size(), link.end);
            return true;
        }
    }
    if (free_start(t, i, false) && starts_with_nocase(t, i, L"www.") && i + 4 < t.size() && is_alnum(t[i + 4])) {
        link.end = token_end(t, i);
        link.host = host_at(t, i, link.end);
        return true;
    }
    return email_at(t, i, link) || bare_domain_at(t, i, link);
}

// ---- replacements and the swear filter ----

// The patterns of a list (the user's replacements, or the swear words) made ready for replace_patterns: each non-empty
// `from` as its CharUpperBuffW copy, in the order they are tried, longest first (stable: of two as long, the list's
// first), and grouped by their first unit, so that a position is tried against only the patterns that can match there.
struct PatternSet {
    struct Entry { std::wstring upper; uint32_t source; bool whole_word; };   // source: its position in the list
    struct Group { uint32_t begin, end; };                                     // positions[begin, end)
    std::vector<Entry> entries;                    // in the order they are tried
    std::vector<uint32_t> positions;               // indices into entries, grouped by first unit, ascending in a group
    std::vector<std::pair<wchar_t, Group>> groups; // by first unit, sorted
    std::array<uint16_t, 128> ascii{};             // an ASCII first unit's group, plus one (0: none)

    const Group* group(wchar_t c) const {
        if (c < 0x80) return ascii[c] ? &groups[ascii[c] - 1u].second : nullptr;
        const auto it = std::lower_bound(groups.begin(), groups.end(), c, [](const auto& g, wchar_t v) { return g.first < v; });
        return it != groups.end() && it->first == c ? &it->second : nullptr;
    }
};

// `items`: (from, whole_word) for each item of the list, in its order.
PatternSet make_pattern_set(const std::vector<std::pair<std::wstring_view, bool>>& items) {
    PatternSet set;
    for (size_t k = 0; k < items.size(); ++k)
        if (!items[k].first.empty()) set.entries.push_back({upper(items[k].first), static_cast<uint32_t>(k), items[k].second});
    std::stable_sort(set.entries.begin(), set.entries.end(),
                     [](const PatternSet::Entry& a, const PatternSet::Entry& b) { return a.upper.size() > b.upper.size(); });
    std::vector<std::pair<wchar_t, uint32_t>> firsts;   // first unit, entry; in the order of entries
    for (size_t k = 0; k < set.entries.size(); ++k) firsts.push_back({set.entries[k].upper[0], static_cast<uint32_t>(k)});
    std::stable_sort(firsts.begin(), firsts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (size_t k = 0; k < firsts.size();) {
        const wchar_t c = firsts[k].first;
        PatternSet::Group g{static_cast<uint32_t>(set.positions.size()), 0};
        for (; k < firsts.size() && firsts[k].first == c; ++k) set.positions.push_back(firsts[k].second);
        g.end = static_cast<uint32_t>(set.positions.size());
        set.groups.push_back({c, g});
        if (c < 0x80) set.ascii[c] = static_cast<uint16_t>(set.groups.size());
    }
    return set;
}

// The pattern set of the last list of one kind, kept for the next call with the same list: a Speak's pieces, and the
// Speaks after it, use the rules of one lexicon. Under a lock, as engines in one process may speak on several threads;
// the set is shared, so a set replaced meanwhile stays whole for a call still using it.
template <typename List>
struct KeptPatternSet {
    SRWLOCK lock = SRWLOCK_INIT;
    List list;
    std::shared_ptr<const PatternSet> set;
};

template <typename List, typename Items>
std::shared_ptr<const PatternSet> kept_pattern_set(KeptPatternSet<List>& kept, const List& list, Items items_of) {
    AcquireSRWLockShared(&kept.lock);
    std::shared_ptr<const PatternSet> set = kept.set && kept.list == list ? kept.set : nullptr;   // compares, never throws
    ReleaseSRWLockShared(&kept.lock);
    if (set) return set;
    set = std::make_shared<const PatternSet>(make_pattern_set(items_of(list)));
    List copy = list;   // copied outside the lock, which nothing that can throw may hold
    AcquireSRWLockExclusive(&kept.lock);
    kept.list.swap(copy);
    kept.set = set;
    ReleaseSRWLockExclusive(&kept.lock);
    return set;
}

KeptPatternSet<std::vector<Replacement>> g_kept_replacements;   // the user's replacements
KeptPatternSet<std::vector<std::wstring>> g_kept_censor_words;   // a swear word list of the user's own

std::vector<std::pair<std::wstring_view, bool>> replacement_items(const std::vector<Replacement>& rules) {
    std::vector<std::pair<std::wstring_view, bool>> items;
    items.reserve(rules.size());
    for (const Replacement& r : rules) items.push_back({r.from, r.whole_word});
    return items;
}

std::vector<std::pair<std::wstring_view, bool>> censor_items(const std::vector<std::wstring>& words) {
    std::vector<std::pair<std::wstring_view, bool>> items;
    items.reserve(words.size());
    for (const std::wstring& w : words) items.push_back({w, true});
    return items;
}

// The pass apply_replacements and apply_censor share: at each position the first pattern of `set` that matches there
// (whole_word: neither neighbour a letter or digit, nor a combining mark after it) is replaced by to_of(its entry), and
// the pass goes on after it; one left-to-right pass.
template <typename To>
std::wstring replace_patterns(std::wstring_view text, const PatternSet& set, To to_of) {
    if (set.entries.empty() || text.empty()) return std::wstring(text);
    const std::wstring up = upper(text);
    const size_t n = text.size();
    std::wstring out;
    out.reserve(n);
    size_t copied = 0;   // text[copied, ...) is not in out yet
    for (size_t i = 0; i < n;) {
        const PatternSet::Group* g = set.group(up[i]);
        const PatternSet::Entry* hit = nullptr;
        for (uint32_t k = g ? g->begin : 0; g && k < g->end; ++k) {
            const PatternSet::Entry& p = set.entries[set.positions[k]];
            const size_t len = p.upper.size();
            if (len > n - i || up.compare(i, len, p.upper) != 0) continue;
            // A combining mark after it belongs to its last letter ("cafe" and U+0301 are one word): no whole word ends there.
            // Nor does one start after the marks of a letter: "kar" in the Hindi "shikar" follows a vowel sign.
            if (p.whole_word && (inside_word(text, i) ||
                                 (i + len < n && (is_alnum(text[i + len]) || is_combining_mark(text[i + len]))))) continue;
            hit = &p;
            break;
        }
        if (hit) {
            out.append(text.substr(copied, i - copied));
            out += to_of(*hit);
            i += hit->upper.size();
            copied = i;
        } else {
            ++i;
        }
    }
    out.append(text.substr(copied));
    return out;
}

// ---- characters: what the symbol, letter and word rules walk ----

// The Unicode ranges the rules go by (text_rules.h, trim_symbol_runs and trim_letter_runs).
struct CodeRange {
    char32_t first, last;
    constexpr bool holds(char32_t cp) const { return cp >= first && cp <= last; }
};
// Beyond U+FFFF, where GetStringTypeW classes nothing, the emoji and pictograph blocks (Mahjong Tiles to Symbols and
// Pictographs Extended-A) are the symbols and the mathematical digits (bold, double-struck, sans-serif and monospace:
// the digits of "fancy text") the digits; every other code point there is taken for a letter.
constexpr CodeRange kEmojiBlocks{0x1F000, 0x1FAFF};
constexpr CodeRange kMathematicalDigits{0x1D7CE, 0x1D7FF};
constexpr CodeRange kRegionalIndicators{0x1F1E6, 0x1F1FF};   // two of them are one flag
constexpr CodeRange kSkinTones{0x1F3FB, 0x1F3FF};            // emoji modifiers: part of the emoji before them
constexpr CodeRange kTags{0xE0020, 0xE007F};                 // tag characters: subdivision flags such as Scotland's
constexpr CodeRange kVariationSelectors17To256{0xE0100, 0xE01EF};
// In the BMP, where Windows' character table (CT_CTYPE1) is older than Unicode and has no class at all for the code
// points added since, such a code point is a symbol only in the punctuation and symbol blocks (General Punctuation to
// Miscellaneous Symbols and Arrows, where the newer emoji such as U+2705 and U+274C live, and Supplemental
// Punctuation); anywhere else it is a letter of a script or an addition newer than the table.
constexpr CodeRange kSymbolBlocks[] = {{0x2000, 0x2BFF}, {0x2E00, 0x2E7F}};
// The scripts that write no spaces between words: a letter of theirs is a word of its own to the long-word rule, so a
// clause of Chinese, Japanese or Thai is never one long word. Hangul is not among them: Korean writes spaces.
constexpr CodeRange kUnspacedScripts[] = {
    {0x0E00, 0x0E7F},     // Thai
    {0x0E80, 0x0EFF},     // Lao
    {0x0F00, 0x0FFF},     // Tibetan
    {0x1000, 0x109F},     // Myanmar
    {0x1780, 0x17FF},     // Khmer
    {0x3040, 0x309F},     // Hiragana
    {0x30A0, 0x30FF},     // Katakana
    {0x3100, 0x312F},     // Bopomofo
    {0x31A0, 0x31BF},     // Bopomofo Extended
    {0x31F0, 0x31FF},     // Katakana Phonetic Extensions
    {0x3400, 0x4DBF},     // CJK Unified Ideographs Extension A
    {0x4E00, 0x9FFF},     // CJK Unified Ideographs
    {0xF900, 0xFAFF},     // CJK Compatibility Ideographs
    {0xFF65, 0xFF9F},     // halfwidth Katakana
    {0x1B000, 0x1B16F},   // the kana supplements: Kana Supplement, Kana Extended-A, Small Kana Extension
    {0x20000, 0x3FFFF},   // planes 2 and 3, all ideographs: CJK Extensions B to H and later, the compatibility supplement
};
constexpr char32_t kZeroWidthNonJoiner = 0x200C, kZeroWidthJoiner = 0x200D;
constexpr char32_t kFirstCombiningMark = 0x0300;   // Combining Diacritical Marks: no mark comes before them

// The code point at t[i] and its length in UTF-16 units: 2 for a surrogate pair, else 1 (a lone surrogate is one).
char32_t code_point_at(std::wstring_view t, size_t i, size_t& length) {
    if (is_high_surrogate(t[i]) && i + 1 < t.size() && is_low_surrogate(t[i + 1])) {
        length = 2;
        return 0x10000 + ((static_cast<char32_t>(t[i]) - 0xD800) << 10) + (static_cast<char32_t>(t[i + 1]) - 0xDC00);
    }
    length = 1;
    return t[i];
}

// What a character is, by its first code point (text_rules.h). Unspaced: a letter of a script that writes no spaces
// between words (kUnspacedScripts), a letter to the letter rule and a word of its own to the long-word rule. A sign glued
// to a number (sign_of_number) is none of the others: it ends a symbol run, a letter run and a word, and no rule drops
// it.
enum class CharClass { Space, Letter, Unspaced, Digit, Symbol, Sign };

bool in_ranges(char32_t cp, std::span<const CodeRange> ranges) {
    return std::any_of(ranges.begin(), ranges.end(), [cp](const CodeRange& r) { return r.holds(cp); });
}

// The class of a code point: whitespace (is_text_space), a digit (C1_DIGIT), a letter (C1_ALPHA), else a symbol; ASCII
// without the call. GetStringTypeW classes UTF-16 units, so beyond U+FFFF (every surrogate is just C1_DEFINED) only the
// emoji and pictograph blocks are symbols and the mathematical digits digits; the rest are letters. In the BMP, a code
// point newer than Windows' table (CT_CTYPE1 gives it no class at all) is a symbol only in the punctuation and symbol
// blocks, else a letter. A letter in kUnspacedScripts is Unspaced; the digits and punctuation of those scripts keep
// their classes.
CharClass class_of(char32_t cp) {
    const auto letter = [cp] { return in_ranges(cp, kUnspacedScripts) ? CharClass::Unspaced : CharClass::Letter; };
    if (cp > 0xFFFF) return kEmojiBlocks.holds(cp) ? CharClass::Symbol : kMathematicalDigits.holds(cp) ? CharClass::Digit : letter();
    const auto c = static_cast<wchar_t>(cp);
    if (is_text_space(c)) return CharClass::Space;
    if (c < 0x80) return is_ascii_digit(c) ? CharClass::Digit : is_ascii_letter(c) ? CharClass::Letter : CharClass::Symbol;
    WORD type = 0;
    if (!GetStringTypeW(CT_CTYPE1, &c, 1, &type)) return CharClass::Symbol;
    if (type & C1_DIGIT) return CharClass::Digit;
    if (type & C1_ALPHA) return letter();
    if (type != 0) return CharClass::Symbol;
    return in_ranges(cp, kSymbolBlocks) ? CharClass::Symbol : letter();
}

// What belongs to the character before it: a combining mark (is_combining_mark), ZWNJ, ZWJ, an emoji skin tone, a tag
// or VS17-VS256.
bool extends_character(char32_t cp) {
    if (cp > 0xFFFF) return kSkinTones.holds(cp) || kTags.holds(cp) || kVariationSelectors17To256.holds(cp);
    if (cp == kZeroWidthNonJoiner || cp == kZeroWidthJoiner) return true;
    return cp >= kFirstCombiningMark && is_combining_mark(static_cast<wchar_t>(cp));
}

// A sign glued to a number: minus, plus, '#' or a currency sign the number rule knows (kAmountSigns) right before an
// ASCII digit ("-5", "$2.50", "#1"). It ends a symbol run and is never counted or dropped: the number keeps its sign.
bool sign_of_number(std::wstring_view t, size_t i) {
    return i + 1 < t.size() && (t[i] == L'-' || t[i] == L'+' || is_one_of(t[i], kAmountSigns)) && is_ascii_digit(t[i + 1]);
}

// The character that starts at t[i] (text_rules.h, trim_symbol_runs): one past its end, its class and its first code
// point. The one walker of the three shortening rules.
struct Character { size_t end = 0; CharClass kind = CharClass::Symbol; char32_t first = 0; };

Character character_at(std::wstring_view t, size_t i) {
    size_t length = 0;
    const char32_t first = code_point_at(t, i, length);
    Character c{i + length, class_of(first), first};
    if (kRegionalIndicators.holds(first) && c.end < t.size()) {   // two regional indicators are one flag
        const char32_t second = code_point_at(t, c.end, length);
        if (kRegionalIndicators.holds(second)) c.end += length;
    }
    while (c.end < t.size()) {
        const char32_t next = code_point_at(t, c.end, length);
        if (!extends_character(next)) break;
        c.end += length;
        if (next == kZeroWidthJoiner && c.kind == CharClass::Symbol && c.end < t.size()) {   // an emoji ZWJ sequence goes on with the symbol after it
            const char32_t joined = code_point_at(t, c.end, length);
            if (class_of(joined) == CharClass::Symbol && !extends_character(joined)) c.end += length;
        }
    }
    if (c.kind == CharClass::Symbol && c.end == i + 1 && sign_of_number(t, i)) c.kind = CharClass::Sign;   // a bare sign, nothing joined to it
    return c;
}

// Where the run of plain ASCII characters that starts at t[i] ends: ASCII letters and digits, and U+0020 too when
// `spaces`, each followed by an ASCII unit or by the end, so that no mark, joiner or modifier can belong to it. For each of
// them character_at gives the character alone and its class (Letter, Digit or Space): the rules that walk characters take
// such a run in one step.
size_t plain_ascii_end(std::wstring_view t, size_t i, bool spaces) {
    const size_t n = t.size();
    for (; i < n; ++i) {
        const wchar_t c = t[i];
        if (!(is_ascii_letter(c) || is_ascii_digit(c) || (spaces && c == L' '))) break;
        if (i + 1 < n && t[i + 1] >= 0x80) break;   // what follows may belong to it: character_at decides
    }
    return i;
}

// A letter's first code point without its case: CharLowerW, Windows' one-to-one case pairs ("A" and "a" are one
// letter; the long s and the final sigma have no capital there and stay letters of their own). Beyond U+FFFF, where
// CharLowerW works on single UTF-16 units, the code point as it is.
char32_t fold_case(char32_t cp) {
    if (cp < 0x80) return cp >= U'A' && cp <= U'Z' ? cp - U'A' + U'a' : cp;   // CharLowerW's ASCII pairs, without the call
    if (cp > 0xFFFF) return cp;
    auto c = static_cast<wchar_t>(cp);
    CharLowerBuffW(&c, 1);
    return c;
}

// The marks that shape a sentence and that eSpeak NG does not name, with their typographic forms (spec 3.4d): pauses
// and tone ("Wait...", "well--maybe", "really??"), never said once however many there are. Then the fullwidth and
// ideographic marks of Chinese and Japanese text (U+FF01 U+FF1F U+3002 U+FF0C U+3001 U+FF1B U+FF1A) and the inverted
// Spanish ones (U+00A1 U+00BF): the rule runs for every voice.
constexpr std::wstring_view kSentenceMarks = L".,;:!?-'\"()[]{}\u2026\u2013\u2014\u2018\u2019\u201c\u201d\u00ab\u00bb"
                                             L"\uff01\uff1f\u3002\uff0c\u3001\uff1b\uff1a\u00a1\u00bf";

// The symbols whose count is the information, never said once (spec 3.4d): rating stars (four black stars and a white
// one are four of five) and currency signs ("$$$" is a price tier).
constexpr CodeRange kCountedSymbols[] = {
    {U'$', U'$'},          // dollar
    {0x00A2, 0x00A5},      // cent, pound, currency sign, yen
    {0x20A0, 0x20CF},      // the currency block (euro, rupee, ...)
    {0x2605, 0x2606},      // black and white star
    {0x2729, 0x2730},      // the dingbat stars
    {0x2B50, 0x2B50},      // white medium star (the emoji)
    {0x1F31F, 0x1F31F},    // glowing star
};

// A character that collapse_symbol_repeats says once when it repeats: a symbol that is no sentence mark and whose count
// says nothing (a sign glued to a number is no symbol).
bool says_once(const Character& c) {
    if (c.kind != CharClass::Symbol || in_ranges(c.first, kCountedSymbols)) return false;
    return c.first > 0xFFFF || kSentenceMarks.find(static_cast<wchar_t>(c.first)) == std::wstring_view::npos;
}

// Where the word (a run of letters and digits, as skip_long_words counts them) that starts at t[i] ends when it holds a
// digit; i when it holds none. The letter rule leaves such a word whole.
size_t end_of_word_with_digit(std::wstring_view t, size_t i) {
    bool digit = false;
    size_t end = plain_ascii_end(t, i, false);   // plain ASCII letters and digits first, a unit at a time
    for (size_t k = i; k < end && !digit; ++k) digit = is_ascii_digit(t[k]);
    while (end < t.size()) {
        const Character c = character_at(t, end);
        if (c.kind != CharClass::Letter && c.kind != CharClass::Digit) break;
        digit = digit || c.kind == CharClass::Digit;
        end = c.end;
    }
    return digit ? end : i;
}

} // namespace

bool is_letter_or_digit(wchar_t c) { return is_alnum(c); }

bool inside_word(std::wstring_view text, size_t i) {
    while (i > 0 && is_combining_mark(text[i - 1])) --i;
    return i > 0 && is_alnum(text[i - 1]);
}

const std::vector<std::wstring>& default_censor_words() {
    static const std::vector<std::wstring> words(std::begin(kDefaultCensorWords), std::end(kDefaultCensorWords));
    return words;
}

std::wstring number_to_words(int value) {
    const bool negative = value < 0;
    const unsigned magnitude = negative ? 0u - static_cast<unsigned>(value) : static_cast<unsigned>(value);
    std::wstring w = magnitude < 100 ? small_number_words(magnitude) : speak_digits(std::to_wstring(magnitude));
    return negative ? L"minus " + w : w;
}

std::wstring speak_digits(std::wstring_view digits) {
    std::wstring w;
    for (const wchar_t c : digits) {
        if (!is_ascii_digit(c)) continue;
        if (!w.empty()) w += L' ';
        w += kOnes[digit_value(c)];
    }
    return w;
}

std::wstring three_digit_words(std::wstring_view d3) {
    if (d3.size() != 3 || !std::all_of(d3.begin(), d3.end(), is_ascii_digit) || d3[0] == L'0') return speak_digits(d3);
    std::wstring w = kOnes[digit_value(d3[0])];
    const unsigned tens = digit_value(d3[1]), units = digit_value(d3[2]);
    if (tens == 0 && units == 0) return w + L" hundred";
    if (tens == 0) return w + L" oh " + kOnes[units];
    return w + L' ' + small_number_words(tens * 10 + units);
}

std::wstring rewrite_numbers(std::wstring_view text, NumberStyle style) {
    std::wstring out;
    size_t copied = 0;   // text[copied, ...) is not in out yet
    for (size_t i = 0; i < text.size();) {
        if (!is_ascii_digit(text[i])) {
            ++i;
            continue;
        }
        std::vector<NumberGroup> chain{read_group(text, i)};   // groups joined by a '-' with a digit on each side
        while (chain.back().end + 1 < text.size() && text[chain.back().end] == L'-' && is_ascii_digit(text[chain.back().end + 1]))
            chain.push_back(read_group(text, chain.back().end + 1));
        const size_t end = chain.back().end;
        const bool minus = i > 0 && text[i - 1] == L'-' && (i == 1 || is_text_space(text[i - 2]) || text[i - 2] == L'(');
        const size_t begin = minus ? i - 1 : i;
        const bool readable = std::all_of(chain.begin(), chain.end(), [](const NumberGroup& g) { return g.readable; });
        // A decimal point with no digit before it (".5 mm", "-.5", "$.99") is the number's own: read as a whole number,
        // "five" would lose it; left as written, the voice reads "point five". A '.' after a letter or a digit is not.
        const bool leading_point = begin > 0 && text[begin - 1] == L'.' && (begin == 1 || !is_alnum(text[begin - 2]));
        const bool alone = (begin == 0 || !blocks_number_after(text[begin - 1])) && !leading_point &&
                           (end == text.size() || !blocks_number(text[end]));
        if (readable && alone) {
            const bool by_digit = std::any_of(chain.begin(), chain.end(), [](const NumberGroup& g) { return g.integer.size() >= 4; });
            if (style == NumberStyle::words) {
                out.append(text.substr(copied, begin - copied));
                if (minus) out += L"minus ";
                for (size_t k = 0; k < chain.size(); ++k) {
                    if (k > 0) out += L'-';
                    out += group_words(chain[k], by_digit);
                }
                copied = end;
            } else {
                // The English G2P reads amounts, years, thousands and decimals itself: only what it gets wrong is
                // written out. A chain with a group of 4 or more digits (a phone number) digit by digit, but not an ISO
                // date (dddd-dd-dd), which it reads as a year and numbers; a number with a leading zero ("007") digit by
                // digit; a minus sign (it drops "-5" after a word) as "minus", the number after it left as written.
                const bool iso_date = chain.size() == 3 && chain[0].integer.size() == 4 && chain[1].integer.size() == 2 &&
                                      chain[2].integer.size() == 2 &&
                                      std::all_of(chain.begin(), chain.end(), [](const NumberGroup& g) { return g.fraction.empty(); });
                const bool zero_led = chain.size() == 1 && chain[0].integer.size() >= 2 && chain[0].integer[0] == L'0' &&
                                      chain[0].fraction.empty() && text.substr(i, end - i).find(L',') == std::wstring_view::npos;
                // Years and amounts with a thousands comma are no phone number: the G2P reads them, once the hyphen stands
                // apart (it runs the two numbers together otherwise).
                const bool range = chain.size() > 1 && by_digit && !iso_date &&
                                   (is_year_range(chain) || text.substr(i, end - i).find(L',') != std::wstring_view::npos);
                if (range) {
                    out.append(text.substr(copied, begin - copied));
                    if (minus) out += L"minus ";
                    for (const wchar_t c : text.substr(i, end - i)) {
                        if (c == L'-') out += L" - ";
                        else out += c;
                    }
                    copied = end;
                } else if ((chain.size() > 1 && by_digit && !iso_date) || zero_led) {
                    out.append(text.substr(copied, begin - copied));
                    if (minus) out += L"minus ";
                    for (size_t k = 0; k < chain.size(); ++k) {
                        if (k > 0) out += L'-';
                        out += zero_led ? speak_digits(chain[k].integer) : group_words(chain[k], true);
                    }
                    copied = end;
                } else if (minus) {
                    out.append(text.substr(copied, begin - copied));
                    out += L"minus ";
                    copied = i;   // the digits as written
                }
            }
        }
        i = end;
        if (style != NumberStyle::g2p || chain.size() != 1 || !readable) continue;
        const bool ends = end == text.size() || !is_alnum(text[end]);
        // One decimal of an amount is tens of cents, which the G2P reads as cents: "$1.5", "$.5".
        const size_t amount = leading_point ? begin - 1 : begin;
        const std::wstring& decimals = leading_point ? chain[0].integer : chain[0].fraction;
        if (ends && decimals.size() == 1 && (!leading_point || chain[0].fraction.empty()) && amount > 0 &&
            is_one_of(text[amount - 1], kCentCurrencies)) {
            out.append(text.substr(copied, end - copied));
            out += L'0';
            copied = end;
        }
        // Feet and inches: the G2P drops an apostrophe between two digits ("5'10" is 510 to it).
        if (chain[0].integer.size() <= 2 && chain[0].fraction.empty() && end + 1 < text.size() &&
            (text[end] == L'\'' || text[end] == 0x2019) && is_ascii_digit(text[end + 1])) {
            const NumberGroup inches = read_group(text, end + 1);
            if (inches.integer.size() <= 2 && inches.readable && (inches.end == text.size() || !blocks_number(text[inches.end]))) {
                out.append(text.substr(copied, end - copied));
                out += L' ';
                copied = i = end + 1;
            }
        }
    }
    out.append(text.substr(copied));
    return out;
}

const LinkWords& link_words(std::string_view language) {
    static const LinkWords kEnglish{L"link", L"link to ", L" dot "};
    // What a voice of each catalogue language says for a link, in its language (the site's labels stay as written).
    static const std::pair<std::string_view, LinkWords> kOthers[] = {
        {"es", {L"enlace", L"enlace a ", L" punto "}},
        {"fr", {L"lien", L"lien vers ", L" point "}},
        {"it", {L"link", L"link a ", L" punto "}},
        {"pt", {L"link", L"link para ", L" ponto "}},
        {"hi", {L"\u0932\u093F\u0902\u0915", L"\u0932\u093F\u0902\u0915 ", L" \u0921\u0949\u091F "}},   // लिंक, डॉट
    };
    const std::string_view primary = language.substr(0, language.find('-'));
    for (const auto& [code, words] : kOthers) {
        if (primary.size() == code.size() &&
            std::equal(primary.begin(), primary.end(), code.begin(), [](char a, char b) { return (a | 0x20) == b; }))
            return words;
    }
    return kEnglish;
}

std::wstring rewrite_links(std::wstring_view text, LinkMode mode, size_t max_site_label, RunState* run, const LinkWords& words) {
    const bool carried = run && run->link;
    if (run) run->link = false;
    if (mode == LinkMode::Full) return std::wstring(text);
    // What follows a link up to the end of the text is only the punctuation token_end leaves out: the link ends the text.
    const auto ends_text = [&](size_t end) { return std::all_of(text.begin() + static_cast<ptrdiff_t>(end), text.end(), is_trailing_punct); };
    size_t start = 0;
    if (carried) {   // the rest of the link the piece before was cut in: said with that piece, or skipped with it
        start = token_end(text, 0);
        if (ends_text(start)) run->link = true;   // nothing has ended it yet: the link goes on in the next piece too
    }
    // Every link holds a '.' or a ':' (a scheme's "://", "www.", a domain's dots, an address's domain): without either,
    // the text has none.
    if (text.find_first_of(L".:", start) == std::wstring_view::npos) return std::wstring(text.substr(start));
    std::wstring out;
    size_t copied = start;
    for (size_t i = start; i < text.size();) {
        Link link;
        // A link starts with a character of an address's local part (which the labels', "http" and "www" are), and never
        // right after an ASCII letter or digit (no scheme, "www.", address or domain may: free_start, email_at, word_start).
        const bool inside_word = i > 0 && (is_ascii_letter(text[i - 1]) || is_ascii_digit(text[i - 1]));
        if (inside_word || !is_local_char(text[i]) || !link_at(text, i, link)) {
            ++i;
            continue;
        }
        size_t keep = i;               // text[copied, keep) goes out before what the link becomes
        size_t resume = link.end;
        if (mode == LinkMode::Skip) {  // one adjacent space goes with it: the one before, else the one after
            if (i > copied && is_text_space(text[i - 1])) --keep;
            else if (link.end < text.size() && is_text_space(text[link.end])) ++resume;
        }
        out.append(text.substr(copied, keep - copied));
        if (mode == LinkMode::Site) {
            // A name the long-word rule would cut ("link to  dot com") is no name: "link", as when no host is found.
            const std::wstring site = site_name(link.host, words.dot);
            const bool whole = max_site_label == 0 || skip_long_words(site, max_site_label) == site;
            out += site.empty() || !whole ? std::wstring(words.link) : std::wstring(words.link_to) + site;
        } else if (mode == LinkMode::Link) {
            out += words.link;
        }
        if (run && ends_text(link.end)) run->link = true;
        copied = i = resume;
    }
    out.append(text.substr(copied));
    return out;
}

std::wstring trim_symbol_runs(std::wstring_view text, size_t keep, RunState* run) {
    std::wstring out;
    out.reserve(text.size());
    size_t symbols = run ? run->symbols : 0;   // the symbols of the run so far (one the text goes on with), this one included
    for (size_t i = 0; i < text.size();) {
        if (const size_t plain = plain_ascii_end(text, i, true); plain > i) {   // no symbols: each ends a run and stays
            out.append(text.substr(i, plain - i));
            symbols = 0;
            i = plain;
            continue;
        }
        const Character c = character_at(text, i);
        symbols = c.kind == CharClass::Symbol ? symbols + 1 : 0;
        if (symbols <= keep) out.append(text.substr(i, c.end - i));
        i = c.end;
    }
    if (run) run->symbols = symbols;
    return out;
}

std::wstring collapse_symbol_repeats(std::wstring_view text, RunState* run) {
    std::wstring out;
    out.reserve(text.size());
    // A copy, not a reference: `last` may still view it when run->symbol is refilled at the end.
    const std::array<wchar_t, 16> carried = run ? run->symbol : std::array<wchar_t, 16>{};
    // The symbol character of the run so far (one the text goes on with); empty: none.
    std::wstring_view last(carried.data(),
                           static_cast<size_t>(std::find(carried.begin(), carried.end(), L'\0') - carried.begin()));
    bool whole = false;        // the run so far is a '+' run right after an operand ("C++", "arr[i]++"): said whole
    // The character before is a letter or digit, or a ')' or ']' that closes an operand (one the text goes on after).
    bool after_word = run && run->operand;
    for (size_t i = 0; i < text.size();) {
        if (const size_t plain = plain_ascii_end(text, i, true); plain > i) {   // none is said once: each ends a repeat
            last = {};
            whole = false;
            out.append(text.substr(i, plain - i));
            after_word = text[plain - 1] != L' ';
            i = plain;
            continue;
        }
        const Character c = character_at(text, i);
        const std::wstring_view ch = text.substr(i, c.end - i);
        if (!says_once(c)) {
            last = {};
            whole = false;
            out.append(ch);
        } else if (ch == last) {   // compares no more units than the character has: the pass stays linear
            if (whole) out.append(ch);
        } else {
            last = ch;
            whole = c.first == U'+' && after_word;
            out.append(ch);
        }
        after_word = c.kind == CharClass::Letter || c.kind == CharClass::Unspaced || c.kind == CharClass::Digit ||
                     c.first == U')' || c.first == U']';
        i = c.end;
    }
    if (run) {
        run->symbol.fill(L'\0');
        if (!whole && last.size() <= run->symbol.size()) std::copy(last.begin(), last.end(), run->symbol.begin());
        run->operand = after_word;
    }
    return out;
}

std::wstring trim_letter_runs(std::wstring_view text, size_t keep, RunState* run) {
    std::wstring out;
    out.reserve(text.size());
    char32_t letter = run ? run->letter : 0;   // the run so far (one the text goes on with): its letter, case-folded,
    size_t letters = run ? run->letters : 0;   // and its length, this one included
    bool in_word = false;                      // the character before is a letter or digit of a word
    size_t whole_until = 0;                    // text[..., whole_until) is a word that holds a digit: left whole
    for (size_t i = 0; i < text.size();) {
        const Character c = character_at(text, i);
        const bool word = c.kind == CharClass::Letter || c.kind == CharClass::Digit;
        if (word && !in_word) whole_until = end_of_word_with_digit(text, i);   // each word is looked through once more
        in_word = word;
        if (i >= whole_until && (c.kind == CharClass::Letter || c.kind == CharClass::Unspaced)) {
            const char32_t folded = fold_case(c.first);
            letters = folded == letter ? letters + 1 : 1;
            letter = folded;
        } else {   // no letter, or one of a word with a digit: no run
            letter = 0;
            letters = 0;
        }
        if (letters <= keep) out.append(text.substr(i, c.end - i));
        i = c.end;
    }
    if (run) {
        run->letter = letter;
        run->letters = letters;
    }
    return out;
}

std::wstring skip_long_words(std::wstring_view text, size_t limit, RunState* run) {
    std::wstring out;
    out.reserve(text.size());
    size_t copied = 0;                   // text[copied, ...) is not in out yet
    size_t word = run ? run->word : 0;   // the word's characters so far (one the text goes on with), this one included
    size_t start = 0;                    // where the word's characters in this text begin
    const auto skip = [&](size_t end) {  // the word text[start, end) goes; the whitespace around it stays
        out.append(text.substr(copied, start - copied));
        copied = end;
    };
    for (size_t i = 0; i < text.size();) {
        if (const size_t plain = plain_ascii_end(text, i, false); plain > i) {   // letters and digits of a word
            if (word == 0) start = i;
            word += plain - i;
            i = plain;
            continue;
        }
        const Character c = character_at(text, i);
        if (c.kind == CharClass::Letter || c.kind == CharClass::Digit) {   // an Unspaced letter is a word of its own: it ends one
            if (word++ == 0) start = i;
        } else {
            if (word > limit && i > start) skip(i);   // i == start: the word ended where the text starts
            word = 0;
        }
        i = c.end;
    }
    if (word > limit && text.size() > start) skip(text.size());
    out.append(text.substr(copied));
    if (run) run->word = word;
    return out;
}

std::wstring apply_replacements(std::wstring_view text, const std::vector<Replacement>& rules) {
    if (rules.empty() || text.empty()) return std::wstring(text);
    const std::shared_ptr<const PatternSet> set = kept_pattern_set(g_kept_replacements, rules, replacement_items);
    return replace_patterns(text, *set, [&rules](const PatternSet::Entry& e) { return std::wstring_view(rules[e.source].to); });
}

std::wstring apply_censor(std::wstring_view text, const std::vector<std::wstring>& words, std::wstring_view replacement) {
    if (words.empty() || text.empty()) return std::wstring(text);
    const auto to = [replacement](const PatternSet::Entry&) { return replacement; };
    if (&words == &default_censor_words()) {   // the list most users have: made once
        static const PatternSet kDefault = make_pattern_set(censor_items(default_censor_words()));
        return replace_patterns(text, kDefault, to);
    }
    const std::shared_ptr<const PatternSet> set = kept_pattern_set(g_kept_censor_words, words, censor_items);
    return replace_patterns(text, *set, to);
}

std::wstring apply_text_rules(std::wstring_view text, const TextRules& rules, bool english_voice, RunState* run,
                              const BiasDictionary* bias, std::string_view language) {
    std::wstring said = rewrite_links(text, rules.links, rules.long_words ? rules.long_word_limit : 0, run,
                                      link_words(english_voice ? std::string_view() : language));
    // Before the symbol runs, so "******" is one asterisk, not three; after the links, whose "//" are gone by then.
    if (rules.symbol_repeats) {
        said = collapse_symbol_repeats(said, run);
    } else if (run) {
        run->symbol.fill(L'\0');
        run->operand = false;
    }
    if (rules.symbols) said = trim_symbol_runs(said, 3, run);
    else if (run) run->symbols = 0;
    if (rules.repeated_letters) {
        said = trim_letter_runs(said, 3, run);
    } else if (run) {
        run->letter = 0;
        run->letters = 0;
    }
    said = apply_replacements(said, rules.replacements);
    // After the replacements, which may give a foreign word a reading of the user's own; its digits go on to the number rule.
    if (english_voice && rules.foreign_scripts) said = name_foreign_scripts(said);
    // Before the bias, which spells acronyms as single capital letters ("ID" -> "I D") that the rule must never read as
    // numerals; its digits go on to the number rule.
    if (english_voice && rules.roman_numerals) said = rewrite_roman_numerals(said);
    if (bias && english_voice && !bias->empty()) said = apply_bias(said, *bias);   // English words, as the number rule
    // The default list is English swear words: a voice of another language only filters a list of the user's own.
    if (rules.censor_enabled && (english_voice || !rules.censor_words.empty())) {
        const std::vector<std::wstring>& words = rules.censor_words.empty() ? default_censor_words() : rules.censor_words;
        said = apply_censor(said, words, rules.censor_replacement.empty() ? std::wstring_view(L"bleep") : std::wstring_view(rules.censor_replacement));
    }
    if (rules.long_words) {
        // The word carried over a hard cut is the source's: when the source neither goes on with a word at its start nor
        // ends in one, what the rules above wrote there ("Japanese letters" for a run of kana) is no part of a word cut
        // in two, and its count must not be added to the next piece's first word.
        // Looked at only when there is a word to carry (an empty text goes on with the word).
        const auto is_word = [](CharClass k) { return k == CharClass::Letter || k == CharClass::Digit; };
        if (run && run->word > 0 && !text.empty() && !is_word(character_at(text, 0).kind)) run->word = 0;
        said = skip_long_words(said, rules.long_word_limit, run);
        if (run && run->word > 0 && !text.empty()) {
            CharClass last = CharClass::Letter;   // the class of the source's last character
            for (size_t i = 0; i < text.size();) {
                if (const size_t plain = plain_ascii_end(text, i, true); plain > i) {
                    last = text[plain - 1] == L' ' ? CharClass::Space : CharClass::Letter;   // a digit is as good: a word
                    i = plain;
                    continue;
                }
                const Character c = character_at(text, i);
                last = c.kind;
                i = c.end;
            }
            if (!is_word(last)) run->word = 0;
        }
    } else if (run) {
        run->word = 0;
    }
    if (english_voice && rules.numbers) said = rewrite_numbers(said, NumberStyle::g2p);
    return said;
}

} // namespace kokoro_sapi
