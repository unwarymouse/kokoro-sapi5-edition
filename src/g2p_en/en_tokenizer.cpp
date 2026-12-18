// spaCy 3.8 English tokenizer emulation. The algorithm follows spacy/tokenizer.pyx (_tokenize_affixes,
// _split_affixes, _attach_tokens); the affix rules are hand translations of en_core_web_sm 3.8.0's
// prefix_search / suffix_search / infix_finditer / url_match regexes (see tools/gen_g2p_en_tables.py for where the
// exception table comes from). Character classes use Unicode categories in place of spaCy's explicit ranges.
#include "en_tokenizer.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <unordered_map>

#include "en_unicode.h"
#include "en_util.h"

namespace kokoro_sapi::g2p_en {
namespace {

struct SpecialCase {
  const char* key;
  const char* tokens;   // joined by \x1F
};
#include "spacy_exceptions.inc"

struct U32Hash {
  std::size_t operator()(const std::u32string& s) const noexcept {
    std::size_t h = 1469598103934665603ull;
    for (char32_t c : s) h = (h ^ c) * 1099511628211ull;
    return h;
  }
};
using SpecialMap = std::unordered_map<std::u32string, std::vector<std::u32string>, U32Hash>;

const SpecialMap& specials() {
  static const SpecialMap map = [] {
    SpecialMap m;
    m.reserve(std::size(kSpecialCases) * 2);
    for (const auto& sc : kSpecialCases) {
      std::vector<std::u32string> toks;
      std::string_view all(sc.tokens);
      std::size_t start = 0;
      for (;;) {
        const std::size_t sep = all.find('\x1F', start);
        toks.push_back(uni::from_utf8(all.substr(start, sep == std::string_view::npos ? sep : sep - start)));
        if (sep == std::string_view::npos) break;
        start = sep + 1;
      }
      m.emplace(uni::from_utf8(sc.key), std::move(toks));
    }
    return m;
  }();
  return map;
}
const std::vector<std::u32string>* special(std::u32string_view s) {
  const auto& m = specials();
  auto it = m.find(std::u32string(s));
  return it == m.end() ? nullptr : &it->second;
}

// ---- character classes
constexpr std::u32string_view kPunctSingles =   // shared single-char prefix/suffix punctuation
    U"…,:;!?¿؟¡()[]{}<>_#*&。？！，、；：～·।،۔؛٪'\"”“`‘´’‚„»«「」『』（）〔〕【】《》〈〉⟦⟧";
constexpr std::u32string_view kQuoteish = U"'\"”“`‘´’‚,„»«「」『』（）〔〕【】《》〈〉⟦⟧";
constexpr std::u32string_view kPeriodAfter =   // the punctuation part of the lookbehind before a final '.'
    U"%²-+…|,:;!?¿؟¡()[]{}<>_#*&。？！，、；：～·।،۔؛٪'\"”“`‘´’‚„»«「」『』（）〔〕【】《》〈〉⟦⟧";
constexpr std::u32string_view kCurrencySingles = U"$£€¥฿₽﷼₴";

bool is_currency_char(char32_t c) { return contains(kCurrencySingles, c) || (c >= 0x20A0 && c <= 0x20BF); }
bool sym(char32_t c) { return uni::is_symbol(c); }
bool alpha(char32_t c) { return uni::is_alpha(c); }
bool lower_cls(char32_t c) { return uni::is_lower(c) || (c >= 0x80 && uni::category(c) == uni::kLo); }
bool upper_cls(char32_t c) { return uni::is_upper(c) || (c >= 0x80 && uni::category(c) == uni::kLo); }
bool digit09(char32_t c) { return c >= U'0' && c <= U'9'; }

std::size_t find_prefix(std::u32string_view s) {
  if (s.empty()) return 0;
  const char32_t c = s[0];
  if (contains(U"§%=—–", c)) return 1;
  if (c == U'+') return (s.size() > 1 && digit09(s[1])) ? 0 : 1;
  if (contains(kPunctSingles, c)) return 1;
  if (c == U'.' && s.size() > 1 && s[1] == U'.') {
    std::size_t n = 0;
    while (n < s.size() && s[n] == U'.') ++n;
    return n;
  }
  if (is_currency_char(c)) return 1;
  if (starts_with(s, U"US$")) return 3;
  if (starts_with(s, U"C$") || starts_with(s, U"A$")) return 2;
  if (sym(c)) return 1;
  return 0;
}

const std::u32string_view kUnits[] = {
    U"km", U"km²", U"km³", U"m", U"m²", U"m³", U"dm", U"dm²", U"dm³", U"cm", U"cm²", U"cm³", U"mm", U"mm²",
    U"mm³", U"ha", U"µm", U"nm", U"yd", U"in", U"ft", U"kg", U"g", U"mg", U"µg", U"t", U"lb", U"oz", U"m/s",
    U"km/h", U"kmh", U"mph", U"hPa", U"Pa", U"mbar", U"mb", U"MB", U"kb", U"KB", U"gb", U"GB", U"tb", U"TB",
    U"T", U"G", U"M", U"K", U"%", U"км", U"км²", U"км³", U"м", U"м²", U"м³", U"дм", U"дм²", U"дм³", U"см",
    U"см²", U"см³", U"мм", U"мм²", U"мм³", U"нм", U"кг", U"г", U"мг", U"м/с", U"км/ч", U"кПа", U"Па",
    U"мбар", U"Кб", U"КБ", U"кб", U"Мб", U"МБ", U"мб", U"Гб", U"ГБ", U"гб", U"Тб", U"ТБ"};

bool currency_word(std::u32string_view t) {
  if (t.size() == 1) return is_currency_char(t[0]);
  return t == U"US$" || t == U"C$" || t == U"A$";
}

std::size_t find_suffix(std::u32string_view s) {
  const std::size_t n = s.size();
  for (std::size_t i = 0; i < n; ++i) {
    const std::u32string_view tail = s.substr(i);
    const char32_t prev = i > 0 ? s[i - 1] : 0;
    bool ok = false;
    if (tail.size() == 1 && (contains(kPunctSingles, tail[0]) || sym(tail[0]) || tail[0] == U'—' || tail[0] == U'–'))
      ok = true;
    else if (tail == U"……")
      ok = true;
    else if (tail.size() >= 2 && std::all_of(tail.begin(), tail.end(), [](char32_t c) { return c == U'.'; }))
      ok = true;
    else if (tail == U"'s" || tail == U"'S" || tail == U"’s" || tail == U"’S")
      ok = true;
    else if (tail == U"+" && i > 0 && digit09(prev))
      ok = true;
    else if (tail == U"." && i >= 2 && s[i - 2] == U'°' && contains(U"FfCcKk", prev))
      ok = true;
    else if (i > 0 && digit09(prev) && currency_word(tail))
      ok = true;
    else if (i > 0 && digit09(prev) && std::find(std::begin(kUnits), std::end(kUnits), tail) != std::end(kUnits))
      ok = true;
    else if (tail == U"." && i > 0 && (digit09(prev) || lower_cls(prev) || contains(kPeriodAfter, prev)))
      ok = true;
    else if (tail == U"." && i >= 2 && upper_cls(prev) && upper_cls(s[i - 2]))
      ok = true;
    if (ok) return n - i;
  }
  return 0;
}

struct Span {
  std::size_t start, end;
};

std::vector<Span> find_infixes(std::u32string_view s) {
  std::vector<Span> out;
  const std::size_t n = s.size();
  std::size_t i = 0;
  while (i < n) {
    const char32_t c = s[i];
    const char32_t prev = i > 0 ? s[i - 1] : 0;
    const char32_t next = i + 1 < n ? s[i + 1] : 0;
    std::size_t len = 0;
    if (c == U'.' && next == U'.') {
      len = 1;
      while (i + len < n && s[i + len] == U'.') ++len;
    } else if (c == U'…' || sym(c)) {
      len = 1;
    } else if (i > 0 && digit09(prev) && contains(U"+-*^", c) && (digit09(next) || next == U'-')) {
      len = 1;
    } else if (c == U'.' && i > 0 && i + 1 < n && (lower_cls(prev) || contains(kQuoteish, prev)) &&
               (upper_cls(next) || contains(kQuoteish, next))) {
      len = 1;
    } else if (c == U',' && i > 0 && i + 1 < n && alpha(prev) && alpha(next)) {
      len = 1;
    } else if (i > 0 && (alpha(prev) || digit09(prev))) {
      // (?:-|–|—|--|---|——|~)(?=[alpha])
      static const std::u32string_view kDashes[] = {U"-", U"–", U"—", U"--", U"---", U"——", U"~"};
      for (auto d : kDashes) {
        if (s.substr(i, d.size()) == d && i + d.size() < n && alpha(s[i + d.size()])) {
          len = d.size();
          break;
        }
      }
      if (!len && contains(U":<>=/", c) && i + 1 < n && alpha(next)) len = 1;
    }
    if (len) {
      out.push_back({i, i + len});
      i += len;
    } else {
      ++i;
    }
  }
  return out;
}

bool label_char(char32_t c) { return (c < 0x80 && (std::isalnum(static_cast<int>(c)) != 0)) || (c >= 0xA1 && c <= 0xFFFF); }

// url_match (spaCy's URL_MATCH): optional scheme, optional user@, domain labels + lowercase TLD, optional port/path.
bool url_match(std::u32string_view s) {
  auto host_rest = [](std::u32string_view h) {
    std::size_t k = 0;
    while (k < h.size() && (label_char(h[k]) || h[k] == U'_' || h[k] == U'-' || h[k] == U'.')) ++k;
    std::u32string_view host = h.substr(0, k), rest = h.substr(k);
    const std::size_t last_dot = host.rfind(U'.');
    if (last_dot == std::u32string_view::npos || last_dot == 0) return false;
    const std::u32string_view tld = host.substr(last_dot + 1);
    if (tld.size() < 2 || tld.size() > 63) return false;
    for (char32_t c : tld)
      if (!lower_cls(c)) return false;
    std::size_t start = 0;
    const std::u32string_view labels = host.substr(0, last_dot);
    for (;;) {
      const std::size_t dot = labels.find(U'.', start);
      const std::u32string_view lab = labels.substr(start, dot == std::u32string_view::npos ? dot : dot - start);
      if (lab.empty() || lab.size() > 64 || !label_char(lab.front()) || !label_char(lab.back())) return false;
      if (dot == std::u32string_view::npos) break;
      start = dot + 1;
    }
    if (!rest.empty() && rest[0] == U':') {
      std::size_t d = 1;
      while (d < rest.size() && digit09(rest[d])) ++d;
      if (d - 1 < 2 || d - 1 > 5) return false;
      rest = rest.substr(d);
    }
    if (rest.empty()) return true;
    if (!contains(U"/?#", rest[0])) return false;
    for (char32_t c : rest)
      if (uni::is_space(c)) return false;
    return true;
  };
  std::u32string_view t = s;
  const std::size_t scheme = t.find(U"://");
  if (scheme != std::u32string_view::npos && scheme >= 2) {
    bool ok = true;
    for (std::size_t k = 0; k < scheme; ++k)
      if (!(label_char(t[k]) || t[k] == U'_' || t[k] == U'+' || t[k] == U'-' || t[k] == U'.')) ok = false;
    if (ok) t = t.substr(scheme + 3);
  }
  for (std::size_t at = t.size(); at-- > 0;) {
    if (t[at] == U'@' && at > 0 && host_rest(t.substr(at + 1))) return true;
  }
  return host_rest(t);
}

void push(std::vector<SpacyToken>& out, std::u32string_view text) { out.push_back({std::u32string(text), {}, {}}); }

void attach_core(std::vector<SpacyToken>& out, std::u32string_view s, bool specials_on) {
  if (s.empty()) return;
  if (const auto* sp = specials_on ? special(s) : nullptr) {
    for (const auto& t : *sp) push(out, t);
    return;
  }
  if (url_match(s)) {
    push(out, s);
    return;
  }
  const auto infixes = find_infixes(s);
  if (infixes.empty()) {
    push(out, s);
    return;
  }
  std::size_t start = 0;
  for (const auto& m : infixes) {
    if (m.start == 0) continue;   // `infix_start == start_before_infixes`
    if (m.start != start) push(out, s.substr(start, m.start - start));
    if (m.start != m.end) push(out, s.substr(m.start, m.end - m.start));
    start = m.end;
  }
  if (start < s.size()) push(out, s.substr(start));
}

// Tokenizer._tokenize for one whitespace-free span (or a whitespace span).
void tokenize_span(std::vector<SpacyToken>& out, std::u32string_view span, bool specials_on) {
  auto special = [&](std::u32string_view x) { return specials_on ? g2p_en::special(x) : nullptr; };
  if (const auto* sp = special(span)) {
    for (const auto& t : *sp) push(out, t);
    return;
  }
  std::vector<std::u32string_view> prefixes, suffixes;
  std::u32string_view s = span;
  std::size_t last_size = 0;
  while (!s.empty() && s.size() != last_size) {
    if (special(s)) break;
    last_size = s.size();
    const std::size_t pre_len = find_prefix(s);
    std::u32string_view prefix, minus_pre;
    if (pre_len) {
      prefix = s.substr(0, pre_len);
      minus_pre = s.substr(pre_len);
      if (!minus_pre.empty() && special(minus_pre)) {
        s = minus_pre;
        prefixes.push_back(prefix);
        break;
      }
    }
    const std::size_t suf_len = find_suffix(s.substr(pre_len));
    std::u32string_view suffix, minus_suf;
    if (suf_len) {
      suffix = s.substr(s.size() - suf_len);
      minus_suf = s.substr(0, s.size() - suf_len);
      if (!minus_suf.empty() && special(minus_suf)) {
        s = minus_suf;
        suffixes.push_back(suffix);
        break;
      }
    }
    if (pre_len && suf_len && pre_len + suf_len <= s.size()) {
      s = s.substr(pre_len, s.size() - pre_len - suf_len);
      prefixes.push_back(prefix);
      suffixes.push_back(suffix);
    } else if (pre_len) {
      s = minus_pre;
      prefixes.push_back(prefix);
    } else if (suf_len) {
      s = minus_suf;
      suffixes.push_back(suffix);
    }
    if (special(s)) break;
  }
  for (auto p : prefixes) push(out, p);
  attach_core(out, s, specials_on);
  for (auto it = suffixes.rbegin(); it != suffixes.rend(); ++it) push(out, *it);
}

std::vector<SpacyToken> tokenize_affixes(std::u32string_view text, bool specials_on) {
  std::vector<SpacyToken> out;
  if (text.empty()) return out;
  bool in_ws = uni::is_space(text[0]);
  std::size_t start = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char32_t uc = text[i];
    if (uni::is_space(uc) != in_ws) {
      if (start < i) tokenize_span(out, text.substr(start, i - start), specials_on);
      if (uc == U' ') {
        if (!out.empty()) out.back().whitespace = U" ";
        start = i + 1;
      } else {
        start = i;
      }
      in_ws = !in_ws;
    }
  }
  if (start < text.size()) {
    tokenize_span(out, text.substr(start), specials_on);
    if (!out.empty()) out.back().whitespace = (text.back() == U' ' && !in_ws) ? U" " : U"";
  }
  return out;
}

// Tokenizer._special_matcher / _apply_special_cases: special cases that the affix rules would split (e.g. "m." in
// "0.8m.", where the suffix rules split off "." and then "m") are matched again over the token sequence and merged.
struct SpecialPattern {
  std::vector<std::u32string> orths;
  const std::vector<std::u32string>* replacement;
};
const std::unordered_map<std::u32string, std::vector<SpecialPattern>, U32Hash>& special_patterns() {
  static const auto table = [] {
    std::unordered_map<std::u32string, std::vector<SpecialPattern>, U32Hash> t;
    for (const auto& [key, toks] : specials()) {
      if (!(find_prefix(key) || find_suffix(key) || !find_infixes(key).empty() || contains(key, U' '))) continue;
      SpecialPattern p;
      for (auto& tk : tokenize_affixes(key, false)) p.orths.push_back(tk.text);
      p.replacement = &toks;
      if (p.orths.empty()) continue;
      t[p.orths[0]].push_back(std::move(p));
    }
    return t;
  }();
  return table;
}

void apply_special_cases(std::vector<SpacyToken>& doc) {
  const auto& table = special_patterns();
  std::vector<SpacyToken> out;
  out.reserve(doc.size());
  std::size_t i = 0;
  while (i < doc.size()) {
    const SpecialPattern* best = nullptr;
    auto it = table.find(doc[i].text);
    if (it != table.end()) {
      for (const auto& p : it->second) {
        if (i + p.orths.size() > doc.size() || (best && p.orths.size() <= best->orths.size())) continue;
        bool ok = true;
        for (std::size_t k = 0; k < p.orths.size() && ok; ++k) {
          if (doc[i + k].text != p.orths[k]) ok = false;
          if (k + 1 < p.orths.size() && !doc[i + k].whitespace.empty()) ok = false;
        }
        if (ok) best = &p;
      }
    }
    if (!best || best->orths.size() < 2) {
      out.push_back(std::move(doc[i]));
      ++i;
      continue;
    }
    const std::u32string ws = doc[i + best->orths.size() - 1].whitespace;
    for (const auto& t : *best->replacement) out.push_back({t, {}, {}});
    out.back().whitespace = ws;
    i += best->orths.size();
  }
  doc = std::move(out);
}

}  // namespace

std::vector<SpacyToken> spacy_tokenize(std::u32string_view text) {
  std::vector<SpacyToken> out = tokenize_affixes(text, true);
  apply_special_cases(out);
  for (auto& t : out)
    if (!t.text.empty() && std::all_of(t.text.begin(), t.text.end(), uni::is_space)) t.tag = "_SP";
  return out;
}

}  // namespace kokoro_sapi::g2p_en
