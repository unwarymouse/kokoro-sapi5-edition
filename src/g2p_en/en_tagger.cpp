// Deterministic stand-in for spaCy's statistical tagger (en_core_web_sm), for the places misaki looks at a tag:
//   - punctuation tags (which decide the punctuation phonemes: quotes “ ”, brackets, dashes),
//   - DT/PRP/TO/IN/RB/NN on the special-cased words (a, I, to, in, by, am, that, used, the, vs),
//   - NNP on capitalised words (spelling of ALL-CAPS words, lowercase retry of Titlecase words),
//   - the coarse class (VERB / NOUN / ADJ / ADV, VBD/VBN/VBP for read/wound/reread) of the ~790 lexicon entries
//     whose pronunciation depends on part of speech (record, live, use, close, ...).
// Every other word gets "XX", which misaki treats like "no information" (the lexicon's DEFAULT entry).
// Each rule below was kept only if it improved parity on the reference fixtures/corpus (see tests/g2p_en_test).
#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "en_lexicon.h"
#include "en_tokenizer.h"
#include "en_unicode.h"
#include "en_util.h"

namespace kokoro_sapi::g2p_en {
namespace {

using sv = std::u32string_view;

template <std::size_t N>
bool in(const std::array<sv, N>& set, sv w) {
  for (sv s : set)
    if (s == w) return true;
  return false;
}

// closed-class words (lowercase) -> PTB tag
struct Closed {
  sv word;
  const char* tag;
};
constexpr Closed kClosed[] = {
    {U"the", "DT"},    {U"a", "DT"},       {U"an", "DT"},      {U"this", "DT"},     {U"these", "DT"},
    {U"those", "DT"},  {U"every", "DT"},   {U"each", "DT"},    {U"some", "DT"},     {U"any", "DT"},
    {U"no", "DT"},     {U"another", "DT"}, {U"all", "DT"},     {U"both", "DT"},     {U"either", "DT"},
    {U"neither", "DT"}, {U"my", "PRP$"},   {U"your", "PRP$"},  {U"his", "PRP$"},    {U"her", "PRP$"},
    {U"its", "PRP$"},  {U"our", "PRP$"},   {U"their", "PRP$"}, {U"i", "PRP"},       {U"you", "PRP"},
    {U"he", "PRP"},    {U"she", "PRP"},    {U"it", "PRP"},     {U"we", "PRP"},      {U"they", "PRP"},
    {U"me", "PRP"},    {U"him", "PRP"},    {U"us", "PRP"},     {U"them", "PRP"},    {U"will", "MD"},
    {U"would", "MD"},  {U"can", "MD"},     {U"could", "MD"},   {U"shall", "MD"},    {U"should", "MD"},
    {U"may", "MD"},    {U"might", "MD"},   {U"must", "MD"},    {U"'ll", "MD"},      {U"’ll", "MD"},
    {U"'d", "MD"},     {U"’d", "MD"},      {U"ca", "MD"},      {U"wo", "MD"},       {U"to", "TO"},
    {U"of", "IN"},     {U"in", "IN"},      {U"on", "IN"},      {U"at", "IN"},       {U"by", "IN"},
    {U"for", "IN"},    {U"with", "IN"},    {U"from", "IN"},    {U"into", "IN"},     {U"onto", "IN"},
    {U"about", "IN"},  {U"over", "IN"},    {U"under", "IN"},   {U"after", "IN"},    {U"before", "IN"},
    {U"between", "IN"}, {U"through", "IN"}, {U"during", "IN"}, {U"without", "IN"},  {U"within", "IN"},
    {U"against", "IN"}, {U"among", "IN"},  {U"across", "IN"},  {U"behind", "IN"},   {U"beyond", "IN"},
    {U"near", "IN"},   {U"toward", "IN"},  {U"towards", "IN"}, {U"upon", "IN"},     {U"around", "IN"},
    {U"like", "IN"},   {U"than", "IN"},    {U"since", "IN"},   {U"until", "IN"},    {U"despite", "IN"},
    {U"per", "IN"},    {U"via", "IN"},     {U"vs", "IN"},      {U"vs.", "IN"},      {U"if", "IN"},
    {U"because", "IN"}, {U"although", "IN"}, {U"while", "IN"}, {U"whether", "IN"},  {U"and", "CC"},
    {U"or", "CC"},     {U"but", "CC"},     {U"nor", "CC"},     {U"is", "VBZ"},      {U"are", "VBP"},
    {U"was", "VBD"},   {U"were", "VBD"},   {U"be", "VB"},      {U"been", "VBN"},    {U"being", "VBG"},
    {U"am", "VBP"},    {U"'m", "VBP"},     {U"’m", "VBP"},     {U"'re", "VBP"},     {U"’re", "VBP"},
    {U"have", "VBP"},  {U"has", "VBZ"},    {U"had", "VBD"},    {U"'ve", "VBP"},     {U"’ve", "VBP"},
    {U"do", "VBP"},    {U"does", "VBZ"},   {U"did", "VBD"},    {U"n't", "RB"},      {U"n’t", "RB"},
    {U"not", "RB"},    {U"never", "RB"},   {U"who", "WP"},     {U"what", "WP"},     {U"which", "WDT"},
    {U"where", "WRB"}, {U"when", "WRB"},   {U"why", "WRB"},    {U"how", "WRB"},     {U"there", "EX"},
    {U"please", "UH"}, {U"let", "VB"},     {U"zero", "CD"},    {U"one", "CD"},      {U"two", "CD"},
    {U"three", "CD"},  {U"four", "CD"},    {U"five", "CD"},    {U"six", "CD"},      {U"seven", "CD"},
    {U"eight", "CD"},  {U"nine", "CD"},    {U"ten", "CD"},     {U"eleven", "CD"},   {U"twelve", "CD"},
    {U"thirteen", "CD"}, {U"fourteen", "CD"}, {U"fifteen", "CD"}, {U"sixteen", "CD"}, {U"seventeen", "CD"},
    {U"eighteen", "CD"}, {U"nineteen", "CD"}, {U"twenty", "CD"}, {U"thirty", "CD"}, {U"forty", "CD"},
    {U"fifty", "CD"},  {U"sixty", "CD"},   {U"seventy", "CD"}, {U"eighty", "CD"},   {U"ninety", "CD"},
    {U"hundred", "CD"}, {U"thousand", "CD"}, {U"million", "CD"}, {U"billion", "CD"}, {U"trillion", "CD"},
};

const char* closed_tag(sv lower) {
  for (const auto& c : kClosed)
    if (c.word == lower) return c.tag;
  return nullptr;
}

bool is_word(const SpacyToken& t) {
  for (char32_t c : t.text)
    if (uni::is_alpha(c)) return true;
  return false;
}

bool all_upper_word(sv s) {   // ALL-CAPS, at least two letters
  int letters = 0;
  for (char32_t c : s) {
    if (uni::is_alpha(c)) {
      if (!uni::is_upper(c)) return false;
      ++letters;
    }
  }
  return letters >= 2;
}

bool titlecase_word(sv s) {
  if (s.empty() || !uni::is_upper(s[0])) return false;
  for (std::size_t i = 1; i < s.size(); ++i)
    if (uni::is_upper(s[i])) return false;
  return true;
}

// A number that is neither a letter nor an ASCII digit: a digit of another script or a fullwidth one, a fraction in one
// character (U+00BD) or a circled number. The lexicon reads it, or eSpeak NG does; as punctuation it would be left out.
bool other_number(char32_t c) {
  return c >= 0x80 && (uni::is_decimal(c) || (c >= 0xBC && c <= 0xBE) || (c >= 0x2150 && c <= 0x215E) || c == 0x2189 ||
                       (c >= 0x2460 && c <= 0x2473));
}

std::string punct_tag(const std::vector<SpacyToken>& toks, std::size_t i) {
  const SpacyToken& t = toks[i];
  const sv s = t.text;
  const bool ws_before = i == 0 || !toks[i - 1].whitespace.empty() ||
                         (toks[i - 1].text.size() == 1 && contains(U"([{“‘", toks[i - 1].text[0]));
  const bool ws_after = !t.whitespace.empty() || i + 1 == toks.size();
  if (s == U"." || s == U"?" || s == U"!") return ".";
  if (s == U",") return ",";
  if (s == U"(" || s == U"{") return "-LRB-";
  if (s == U"[") return "XX";
  if (s == U")" || s == U"]" || s == U"}") return "-RRB-";
  if (s == U"“" || s == U"‘") return "``";
  if (s == U"”" || s == U"’") return "''";
  if (s == U"\"") return ws_before ? "``" : "''";
  if (s == U"'") {
    if (!ws_before && ws_after && i > 0 && !toks[i - 1].text.empty() &&
        (toks[i - 1].text.back() == U's' || toks[i - 1].text.back() == U'S'))
      return "POS";
    return ws_before ? "``" : "''";
  }
  if (s == U"-") return (ws_before || !t.whitespace.empty()) ? ":" : "HYPH";
  if (s == U"$" || s == U"£" || s == U"€" || s == U"#" || s == U"¥") return "$";
  bool all_dash = true;
  for (char32_t c : s)
    if (!contains(U":;…—–-.", c)) all_dash = false;
  if (all_dash) return ":";
  if (s == U"%") return "NN";
  if (s == U"&") return "CC";
  if (s == U"@") return "IN";
  if (s == U"°") return "NN";
  if (s == U"/" || s == U"+" || s == U"=" || s == U"*") return "SYM";
  return "";
}


constexpr std::array<sv, 19> kSkipAdverbs = {U"not", U"n't", U"n’t", U"never", U"also", U"always", U"just",
                                              U"really", U"still", U"often", U"usually", U"even", U"only",
                                              U"already", U"probably", U"sometimes", U"rarely", U"soon",
                                              U"actually"};
constexpr std::array<sv, 9> kSubjects = {U"i", U"you", U"we", U"they", U"he", U"she", U"it", U"who", U"people"};
constexpr std::array<sv, 13> kBe = {U"is", U"are", U"was", U"were", U"be", U"been", U"being", U"am", U"'s",
                                    U"'re", U"'m", U"’s", U"’re"};
constexpr std::array<sv, 14> kThatNouns = {U"morning", U"day", U"night", U"week", U"year", U"time", U"moment",
                                           U"evening", U"afternoon", U"month", U"summer", U"winter", U"way", U"one"};
constexpr std::array<sv, 7> kHave = {U"have", U"has", U"had", U"'ve", U"’ve", U"having", U"'d"};
constexpr std::array<sv, 14> kVerbPrompts = {U"do", U"does", U"did", U"please", U"let's", U"lets", U"let",
                                             U"don't", U"didn't", U"doesn't", U"ca", U"wo", U"sha", U"to"};
constexpr std::array<sv, 19> kNpStart = {U"the", U"a", U"an", U"my", U"your", U"his", U"her", U"its", U"our",
                                         U"their", U"this", U"these", U"those", U"it", U"them", U"him", U"me",
                                         U"us", U"some"};
constexpr std::array<sv, 22> kParticleVerbs = {U"come", U"came", U"comes", U"coming", U"log", U"logged",
                                               U"sign", U"signed", U"check", U"checked", U"fill", U"filled",
                                               U"take", U"took", U"give", U"gave", U"plug", U"plugged",
                                               U"piled", U"blocked", U"move", U"moved"};

bool open_class(const SpacyToken& t) { return t.tag == "XX" || t.tag == "NNP"; }

void context_rules(std::vector<SpacyToken>& toks, const std::vector<std::u32string>& low, const Lexicon* lex) {
  const std::size_t n = toks.size();
  const std::ptrdiff_t sn = static_cast<std::ptrdiff_t>(n);
  auto word_at = [&](std::ptrdiff_t k) { return k >= 0 && k < sn && is_word(toks[static_cast<std::size_t>(k)]); };
  auto is_start = [&](std::size_t i) {
    for (std::ptrdiff_t k = static_cast<std::ptrdiff_t>(i) - 1; k >= 0; --k) {
      const SpacyToken& p = toks[static_cast<std::size_t>(k)];
      if (p.tag == "." || p.tag == ":") return true;
      if (is_word(p) || p.tag == "CD") return false;
    }
    return true;
  };
  auto prev_skip = [&](std::size_t i) -> std::ptrdiff_t {   // previous token, skipping adverbs ("will not record")
    std::ptrdiff_t k = static_cast<std::ptrdiff_t>(i) - 1;
    while (k >= 0 && in(kSkipAdverbs, sv(low[static_cast<std::size_t>(k)]))) --k;
    return k;
  };
  auto low_at = [&](std::ptrdiff_t k) -> sv { return (k >= 0 && k < sn) ? sv(low[static_cast<std::size_t>(k)]) : sv(); };
  auto tag_at = [&](std::ptrdiff_t k) -> std::string_view {
    return (k >= 0 && k < sn) ? std::string_view(toks[static_cast<std::size_t>(k)].tag) : std::string_view();
  };
  for (std::size_t i = 0; i < n; ++i) {
    SpacyToken& t = toks[i];
    const std::ptrdiff_t ii = static_cast<std::ptrdiff_t>(i);
    if (!is_word(t)) {
      if (t.text == U"." && i > 0 && toks[i - 1].whitespace.empty() && word_at(ii - 1)) {
        const sv p = low[i - 1];
        if (p == U"no" && uni::is_upper(toks[i - 1].text[0]) && tag_at(ii + 1) == "CD") t.tag = "NN";
        else if (p == U"etc") t.tag = "FW";
      }
      continue;
    }
    const std::u32string& w = low[i];
    const bool start = is_start(i);
    const std::ptrdiff_t pk = ii - 1, nk = ii + 1;
    const sv prev = low_at(pk), next = low_at(nk);
    const std::string_view ptag = tag_at(pk), ntag = tag_at(nk);
    const bool next_is_end = nk >= sn || (!word_at(nk) && ntag != "CD" && ntag != "$");
    if (all_upper_word(t.text)) {
      // acronyms are NNP; shouted ordinary words get the tag of their lowercase form
      const bool upper_known = lex && lex->in_golds(t.text);
      const bool lower_known = lex && lex->in_golds(w);
      if (upper_known || !lower_known) {
        t.tag = "NNP";
        continue;
      }
    } else if (!start && uni::is_upper(t.text[0]) && t.tag == "XX") {
      t.tag = "NNP";
      continue;
    }
    if (w == U"that") {
      const bool np_next = in(kNpStart, next) || in(kSubjects, next);
      if (next == U"'s" || next == U"’s" || next_is_end || in(kThatNouns, next) || ntag == "MD") t.tag = "DT";
      else if ((start || ptag == "IN" || ptag == "TO") && !np_next) t.tag = "DT";
      else t.tag = "IN";
      continue;
    }
    if (w == U"a") {   // nothing follows for the article to belong to: the letter ("the letter a", "a, b, c", "vitamin A.")
      // At the very end it may also be a piece of a longer sentence, cut at a line break ("fitness for a" / "particular
      // purpose"): the article, unless it stands alone, is named as a letter or is a capital ("Plan A").
      const bool letter_at_end = pk < 0 || prev == U"letter" || (t.text == U"A" && !all_upper_word(toks[i - 1].text));
      if (nk >= sn ? letter_at_end : ntag == "." || ntag == "," || ntag == "-RRB-") t.tag = "NN";
      continue;
    }
    if (w == U"by") {
      if (next_is_end) t.tag = "RB";
      continue;
    }
    if (w == U"in") {
      if (in(kParticleVerbs, prev) && !in(kNpStart, next) && ntag != "CD" && ntag != "DT") t.tag = "RP";
      continue;
    }
    if (w == U"am") {
      if (ptag == "CD") t.tag = "NN";
      continue;
    }
    if (w == U"used") {
      t.tag = in(kBe, prev) ? "VBN" : "VBD";
      continue;
    }
    if (t.tag != "XX") continue;
    const std::ptrdiff_t sk = prev_skip(i);
    const sv sprev = low_at(sk);
    const std::string_view sptag = tag_at(sk);
    const bool ends_s = w.size() > 2 && w.back() == U's' && w[w.size() - 2] != U's';
    const bool ends_ed = w.size() > 3 && w.substr(w.size() - 2) == U"ed";
    if (ptag == "DT" || ptag == "PRP$" || ptag == "POS" || (ptag == "CD" && prev != U"one")) {
      t.tag = ends_s ? "NNS" : "NN";   // spaCy prefers NN in noun-noun compounds ("the bass guitar")
    } else if (sptag == "MD" || in(kVerbPrompts, sprev)) {
      t.tag = "VB";
    } else if (in(kSubjects, sprev)) {
      t.tag = ends_ed ? "VBD" : ((ends_s && (sprev == U"he" || sprev == U"she" || sprev == U"it")) ? "VBZ" : "VBP");
    } else if (in(kHave, sprev)) {
      t.tag = "VBN";
    } else if (in(kBe, sprev)) {
      t.tag = ends_ed ? "VBN" : "JJ";
    } else if ((start || ptag == "CC") && (in(kNpStart, next) || ntag == "DT")) {
      t.tag = "VB";   // imperative / coordinated verb: "Close the door", "and close it"
    } else if (w == U"read" && word_at(pk) && (open_class(toks[static_cast<std::size_t>(pk)]) || ptag == "NN")) {
      t.tag = "VBD";  // "the sign read ...", "nobody read"
    } else if (ptag == "IN") {
      t.tag = ends_s ? "NNS" : "NN";    } else if (ends_ed) {
      t.tag = "VBD";  // -ed forms reach the lexicon's VERB entries through stem_ed ("there lived")
    }
  }
}

}  // namespace

void guess_tags(std::vector<SpacyToken>& toks, const TaggerOptions& options, const Lexicon* lex) {
  const std::size_t n = toks.size();
  std::vector<std::u32string> low(n);
  for (std::size_t i = 0; i < n; ++i) low[i] = uni::lower(toks[i].text);
  // Pass 1: context-free tags.
  for (std::size_t i = 0; i < n; ++i) {
    SpacyToken& t = toks[i];
    if (!t.tag.empty()) continue;   // "_SP"
    bool any_digit = false, any_alpha = false;
    for (char32_t c : t.text) {
      if (uni::is_ascii_digit(c) || other_number(c)) any_digit = true;
      if (uni::is_alpha(c)) any_alpha = true;
    }
    if (!any_alpha && !any_digit) {
      t.tag = punct_tag(toks, i);
      if (t.tag.empty()) t.tag = "NFP";
      continue;
    }
    if (any_digit && !any_alpha) {
      t.tag = "CD";
      continue;
    }
    if (const char* c = closed_tag(low[i])) {
      t.tag = c;
      continue;
    }
    t.tag = "XX";
  }
  if (!options.heuristics) return;
  context_rules(toks, low, lex);
}

}  // namespace kokoro_sapi::g2p_en
