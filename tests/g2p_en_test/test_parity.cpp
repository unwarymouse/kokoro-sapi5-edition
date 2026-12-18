// Parity of the native English G2P with misaki 0.9.4 + KPipeline (reference phoneme strings), on the 156 fixture
// sentences (developed against) and the held-out corpus. Every mismatch is classified automatically:
//   (c) rule bug      : wrong even when fed the reference's own spaCy tokens and tags ("oracle" mode)
//   (b) tokenisation  : oracle mode right, our tokenizer splits the text differently from spaCy
//   (a) POS tagging   : oracle mode right, same tokens, only our guessed tags differ (heteronyms, NNP, quotes...)
//   (d) other         : recorded espeak answer missing for a word (test-data gap, not a library error)
// (c) must be zero. The full report (every mismatch) goes to g2p_en_parity_report.txt in the working directory;
// fixture mismatches are also printed.
#include <doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

#include <windows.h>

#include "parity_data.h"

#define FLOOR_FIX 94.0   // achieved 95.7
#define FLOOR_FIXD 93.0  // achieved 100 (15 sentences)
#define FLOOR_COR 95.0   // achieved 95.8-95.9
#define FLOOR_CORD 94.5  // achieved 95.7
#define FLOOR_HEL 94.5   // achieved 95.3
#define FLOOR_HELD 97.0  // achieved 98.2

using namespace g2ptest;

namespace {

std::vector<std::string> split_words(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == ' ') {
      if (!cur.empty()) out.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty()) out.push_back(cur);
  return out;
}

// LCS of phoneme words: number matched + the unmatched words of each side.
std::size_t lcs(const std::vector<std::string>& a, const std::vector<std::string>& b, std::vector<std::string>* only_a,
                std::vector<std::string>* only_b) {
  const std::size_t n = a.size(), m = b.size();
  std::vector<std::vector<std::uint16_t>> t(n + 1, std::vector<std::uint16_t>(m + 1, 0));
  for (std::size_t i = n; i-- > 0;)
    for (std::size_t j = m; j-- > 0;)
      t[i][j] = a[i] == b[j] ? static_cast<std::uint16_t>(t[i + 1][j + 1] + 1) : std::max(t[i + 1][j], t[i][j + 1]);
  std::size_t i = 0, j = 0;
  while (i < n && j < m) {
    if (a[i] == b[j]) {
      ++i;
      ++j;
    } else if (t[i + 1][j] >= t[i][j + 1]) {
      if (only_a) only_a->push_back(a[i]);
      ++i;
    } else {
      if (only_b) only_b->push_back(b[j]);
      ++j;
    }
  }
  for (; i < n; ++i)
    if (only_a) only_a->push_back(a[i]);
  for (; j < m; ++j)
    if (only_b) only_b->push_back(b[j]);
  return t[0][0];
}

std::string join(const std::vector<std::string>& v) {
  std::string s;
  for (const auto& x : v) {
    if (!s.empty()) s += ' ';
    s += x;
  }
  return s;
}

struct Stats {
  std::size_t sentences = 0, exact = 0, oracle_exact = 0, plain_exact = 0;
  std::size_t ref_words = 0, matched_words = 0;
  std::size_t cats[128] = {};
};

bool same_tokens(const std::vector<EnglishG2P::Token>& a, const std::vector<EnglishG2P::Token>& b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (a[i].text != b[i].text || a[i].whitespace != b[i].whitespace) return false;
  return true;
}

Stats run(const DataSet& ds, bool british, bool digits, std::ostream& report, bool echo) {
  const int d = british ? 1 : 0;
  const auto& g = g2p();
  const auto& fb = fake_fallback();
  Stats st;
  for (const Sentence& s : ds.sentences) {
    if (s.digits != digits) continue;
    ++st.sentences;
    const std::string& exp = s.expected[d];
    const std::size_t miss_before = fallback_misses();
    const std::string got = g.phonemize(s.text, british, fb);
    const std::string oracle = join(g.phonemize_tokens(s.spacy, british, fb));
    const auto mine = g.tokenize(s.text, british, true);
    std::vector<std::string> plain_chunks = g.phonemize_tokens(g.tokenize(s.text, british, false), british, fb);
    const bool missed = fallback_misses() != miss_before;
    if (join(plain_chunks) == exp) ++st.plain_exact;
    if (oracle == exp) ++st.oracle_exact;
    const auto ew = split_words(exp), gw = split_words(got);
    std::vector<std::string> only_e, only_g;
    st.ref_words += ew.size();
    st.matched_words += lcs(ew, gw, &only_e, &only_g);
    if (got == exp) {
      ++st.exact;
      continue;
    }
    char cat;
    if (oracle != exp) cat = missed ? 'd' : 'c';
    else if (!same_tokens(mine, s.spacy)) cat = 'b';
    else cat = 'a';
    st.cats[cat]++;
    std::ostringstream os;
    os << "[" << cat << "] " << s.id << (british ? " en-gb" : " en-us") << ": " << s.text << "\n";
    os << "    expected: " << exp << "\n    got:      " << got << "\n";
    os << "    differing words: expected {" << join(only_e) << "} got {" << join(only_g) << "}\n";
    if (cat == 'c' || cat == 'd') os << "    oracle:   " << oracle << "\n";
    if (cat == 'b') {
      os << "    spaCy tokens: ";
      for (const auto& t : s.spacy) os << "[" << t.text << "]" << (t.whitespace.empty() ? "" : " ");
      os << "\n    our tokens:   ";
      for (const auto& t : mine) os << "[" << t.text << "]" << (t.whitespace.empty() ? "" : " ");
      os << "\n";
    }
    if (cat == 'a') {
      os << "    tag differences:";
      for (std::size_t i = 0; i < mine.size(); ++i)
        if (mine[i].tag != s.spacy[i].tag) os << " " << mine[i].text << " " << s.spacy[i].tag << "->" << mine[i].tag;
      os << "\n";
    }
    for (const auto& w : only_e)
      for (const auto& rt : s.ref_tokens[d])
        if (rt.phonemes == w || (!rt.phonemes.empty() && w.find(rt.phonemes) != std::string::npos && rt.phonemes.size() > 2))
          os << "    reference token '" << rt.text << "' tag " << rt.tag << " source " << rt.source << " -> " << rt.phonemes
             << "\n";
    report << os.str();
    if (echo) std::fputs(os.str().c_str(), stdout);
  }
  return st;
}

double pct(std::size_t a, std::size_t b) { return b ? 100.0 * static_cast<double>(a) / static_cast<double>(b) : 100.0; }

void print(const char* label, const Stats& s) {
  std::printf("%-24s sentences %4zu  exact %5.1f%% (%zu)  words %5.2f%%  oracle-tokens exact %5.1f%%  "
              "no-tag-heuristics exact %5.1f%%  mismatches a=%zu b=%zu c=%zu d=%zu\n",
              label, s.sentences, pct(s.exact, s.sentences), s.exact, pct(s.matched_words, s.ref_words),
              pct(s.oracle_exact, s.sentences), pct(s.plain_exact, s.sentences), s.cats['a'], s.cats['b'], s.cats['c'],
              s.cats['d']);
}

std::ofstream& report_file() {
  static std::ofstream f("g2p_en_parity_report.txt", std::ios::binary);
  return f;
}

// Floors sit slightly below the rates achieved when this was written (see the comments), so a regression in the
// tokenizer, the tag guesser or the rules fails the test; categories (c) and (d) must stay empty.
void check_set(const char* name, const DataSet& ds, double floor_us, double floor_gb, double floor_digits, bool echo) {
  auto& rep = report_file();
  const Stats us = run(ds, false, false, rep, echo);
  const Stats gb = run(ds, true, false, rep, echo);
  const Stats usd = run(ds, false, true, rep, echo);
  const Stats gbd = run(ds, true, true, rep, echo);
  const std::string n(name);
  print((n + " en-us").c_str(), us);
  print((n + " en-gb").c_str(), gb);
  print((n + " en-us digits").c_str(), usd);
  print((n + " en-gb digits").c_str(), gbd);
  for (const Stats* st : {&us, &gb, &usd, &gbd}) {
    CHECK(st->cats['c'] == 0);   // rule bugs
    CHECK(st->cats['d'] == 0);   // missing recorded espeak answers
    CHECK(st->oracle_exact == st->sentences);
  }
  CHECK(pct(us.exact, us.sentences) >= floor_us);
  CHECK(pct(gb.exact, gb.sentences) >= floor_gb);
  CHECK(pct(usd.exact, usd.sentences) >= floor_digits);
  CHECK(pct(gbd.exact, gbd.sentences) >= floor_digits);
}

}  // namespace

TEST_CASE("parity: fixtures (en-us.json / en-gb.json)") { check_set("fixtures", fixtures(), FLOOR_FIX, FLOOR_FIX, FLOOR_FIXD, true); }
TEST_CASE("parity: tuning corpus") { check_set("corpus", corpus(), FLOOR_COR, FLOOR_COR, FLOOR_CORD, false); }
TEST_CASE("parity: held-out corpus") {
  check_set("heldout", heldout(), FLOOR_HEL, FLOOR_HEL, FLOOR_HELD, false);
  std::printf("fake fallback misses (full pipeline only): %zu\n", fallback_misses());
}

namespace {
}  // namespace

// Diagnostic (skipped by default; run with: g2p_en_test -tc="diagnose*" --no-skip): for every sentence where only the
// guessed tags are wrong, find which single tokens' guessed tag breaks the output when everything else is the
// reference's, and rank (word, reference tag -> guessed tag) by how often that happens.
TEST_CASE("diagnose tag culprits" * doctest::skip()) {
  std::map<std::string, std::size_t> culprits;
  const bool examples = GetEnvironmentVariableW(L"G2P_DIAG_EXAMPLES", nullptr, 0) > 0;   // print example sentences
  const auto& g = g2p();
  const auto& fb = fake_fallback();
  for (const DataSet* ds : {&fixtures(), &corpus(), &heldout()}) {
    for (int d = 0; d < 2; ++d) {
      for (const Sentence& s : ds->sentences) {
        const auto mine = g.tokenize(s.text, d == 1, true);
        if (!same_tokens(mine, s.spacy)) continue;
        if (join(g.phonemize_tokens(mine, d == 1, fb)) == s.expected[d]) continue;
        for (std::size_t k = 0; k < mine.size(); ++k) {
          if (mine[k].tag == s.spacy[k].tag) continue;
          auto toks = s.spacy;
          toks[k].tag = mine[k].tag;
          if (join(g.phonemize_tokens(toks, d == 1, fb)) != s.expected[d]) {
            const std::string key = toks[k].text + "  " + s.spacy[k].tag + "->" + mine[k].tag;
            if (culprits[key]++ < 3 && examples) std::printf("EX %s | %s\n", key.c_str(), s.text.c_str());
          }
        }
      }
    }
  }
  std::vector<std::pair<std::size_t, std::string>> v;
  for (auto& [k, n] : culprits) v.push_back({n, k});
  std::sort(v.rbegin(), v.rend());
  for (auto& [n, k] : v) std::printf("%5zu  %s\n", n, k.c_str());
}
