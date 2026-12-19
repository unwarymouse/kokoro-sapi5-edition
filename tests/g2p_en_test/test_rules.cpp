// Rule-level tests: every value in tests/fixtures/g2p/en-unit-reference.json was produced by calling the same misaki
// 0.9.4 / num2words / spaCy function directly (generate/gen_unit_reference.py). Plus hand-written checks of the tag
// guesser, the public API's threading and load behaviour, and timing figures.
#include <doctest.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <thread>

#include <json.hpp>

#include "en_lexicon.h"
#include "en_tokenizer.h"
#include "en_unicode.h"
#include "parity_data.h"

using namespace kokoro_sapi::g2p_en;
using nlohmann::json;

namespace {

const Lexicon& lexicon(bool british) {
  static Lexicon* lex[2] = {nullptr, nullptr};
  if (!lex[british]) {
    auto* l = new Lexicon();
    std::string err;
    REQUIRE_MESSAGE(l->load(g2ptest::misaki_dir(), british, err), err);
    lex[british] = l;
  }
  return *lex[british];
}

const json& reference() {
  static json j = [] {
    std::ifstream f(g2ptest::fixture_dir() + L"/en-unit-reference.json", std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return json::parse(ss.str());
  }();
  return j;
}

std::string str(const PS& p) { return p ? uni::to_utf8(*p) : std::string("<None>"); }
std::string expected_str(const json& e) { return e.is_null() ? std::string("<None>") : e.get<std::string>(); }
std::u32string u(const json& v) { return uni::from_utf8(v.get<std::string>()); }
std::optional<bool> fv(const json& v) { return v.is_null() ? std::optional<bool>() : std::optional<bool>(v.get<bool>()); }

template <typename F>
void for_kind(const char* kind, F&& f) {
  int n = 0;
  for (const auto& r : reference()) {
    if (r["kind"] != kind) continue;
    ++n;
    f(r["dialect"] == "gb", r["args"], r["expected"]);
  }
  CHECK_MESSAGE(n > 0, kind);
}

}  // namespace

TEST_CASE("stem_s / stem_ed / stem_ing") {
  for (const char* kind : {"stem_s", "stem_ed", "stem_ing"}) {
    for_kind(kind, [&](bool gb, const json& a, const json& e) {
      const Lexicon& lx = lexicon(gb);
      TokenContext ctx;
      const std::string tag = a[1].get<std::string>();
      PS got = std::string(kind) == "stem_s"    ? lx.stem_s(u(a[0]), tag, std::nullopt, &ctx)
               : std::string(kind) == "stem_ed" ? lx.stem_ed(u(a[0]), tag, std::nullopt, &ctx)
                                                : lx.stem_ing(u(a[0]), tag, 0.5, &ctx);
      CHECK_MESSAGE(str(got) == expected_str(e), kind << " " << a[0].get<std::string>() << (gb ? " gb" : " us"));
    });
  }
}

TEST_CASE("NNP letter spelling") {
  for_kind("nnp", [](bool gb, const json& a, const json& e) {
    CHECK_MESSAGE(str(lexicon(gb).get_NNP(u(a[0]))) == expected_str(e), a[0].get<std::string>());
  });
}

TEST_CASE("special cases (the/a/an/to/in/I/by/am/used/vs/symbols/abbreviations)") {
  for_kind("special", [](bool gb, const json& a, const json& e) {
    TokenContext ctx;
    ctx.future_vowel = fv(a[2]);
    const std::u32string w = u(a[0]);
    ctx.future_to = uni::lower(w) == U"used";
    CHECK_MESSAGE(str(lexicon(gb).get_special_case(w, a[1].get<std::string>(), std::nullopt, &ctx)) == expected_str(e),
                  a[0].get<std::string>() << " " << a[1].get<std::string>());
  });
}

TEST_CASE("lookup with POS-keyed entries and capitals") {
  for_kind("lookup", [](bool gb, const json& a, const json& e) {
    TokenContext ctx;
    ctx.future_vowel = fv(a[2]);
    CHECK_MESSAGE(str(lexicon(gb).lookup(u(a[0]), a[1].get<std::string>(), std::nullopt, &ctx)) == expected_str(e),
                  a[0].get<std::string>() << " " << a[1].get<std::string>() << (gb ? " gb" : " us"));
  });
}

TEST_CASE("Lexicon.__call__: capital stress, numbers, NFKC, currency") {
  for_kind("call", [](bool gb, const json& a, const json& e) {
    LexToken tk;
    tk.text = u(a[0]);
    tk.tag = a[1].get<std::string>();
    TokenContext ctx;
    ctx.future_vowel = false;
    CHECK_MESSAGE(str(lexicon(gb).call(tk, ctx)) == expected_str(e), a[0].get<std::string>() << (gb ? " gb" : " us"));
  });
  for_kind("call_currency", [](bool gb, const json& a, const json& e) {
    LexToken tk;
    tk.text = u(a[0]);
    tk.tag = "CD";
    tk.currency = u(a[1]);
    TokenContext ctx;
    ctx.future_vowel = false;
    CHECK_MESSAGE(str(lexicon(gb).call(tk, ctx)) == expected_str(e), a[0].get<std::string>() << (gb ? " gb" : " us"));
  });
}

TEST_CASE("num2words subset") {
  for_kind("cardinal", [](bool, const json& a, const json& e) { CHECK(num2words::cardinal(a[0].get<long long>()) == e.get<std::string>()); });
  for_kind("ordinal", [](bool, const json& a, const json& e) { CHECK(num2words::ordinal(a[0].get<long long>()) == e.get<std::string>()); });
  for_kind("year", [](bool, const json& a, const json& e) { CHECK(num2words::year(a[0].get<long long>()) == e.get<std::string>()); });
  for_kind("float", [](bool, const json& a, const json& e) {
    std::string out;
    CHECK(num2words::decimal(a[0].get<std::string>(), out));
    CHECK_MESSAGE(out == e.get<std::string>(), a[0].get<std::string>());
  });
}

TEST_CASE("subtokenize regex") {
  for_kind("subtokenize", [](bool, const json& a, const json& e) {
    std::vector<std::string> got;
    for (const auto& s : subtokenize(u(a[0]))) got.push_back(uni::to_utf8(s));
    CHECK_MESSAGE(got == e.get<std::vector<std::string>>(), a[0].get<std::string>());
  });
}

TEST_CASE("apply_stress") {
  for_kind("stress", [](bool, const json& a, const json& e) {
    CHECK_MESSAGE(uni::to_utf8(apply_stress(u(a[0]), a[1].get<double>())) == e.get<std::string>(),
                  a[0].get<std::string>() << " " << a[1].get<double>());
  });
}

TEST_CASE("spaCy tokenizer emulation (contractions, abbreviations, hyphens, quotes, URLs, units)") {
  for_kind("tokenize", [](bool, const json& a, const json& e) {
    std::vector<std::vector<std::string>> got;
    for (const auto& t : spacy_tokenize(u(a[0]))) got.push_back({uni::to_utf8(t.text), uni::to_utf8(t.whitespace)});
    CHECK_MESSAGE(got == e.get<std::vector<std::vector<std::string>>>(), a[0].get<std::string>());
  });
}

TEST_CASE("tag guesser: quotes, hyphens, dashes, capitals") {
  auto tags = [](const char* text) {
    auto toks = spacy_tokenize(uni::from_utf8(text));
    guess_tags(toks, {}, &lexicon(false));
    std::string s;
    for (const auto& t : toks) s += uni::to_utf8(t.text) + "/" + t.tag + " ";
    return s;
  };
  CHECK(tags("He said \"hi\" twice.") == "He/PRP said/VBP \"/`` hi/XX \"/'' twice/XX ./. ");
  CHECK(tags("the students' room") == "the/DT students/NNS '/POS room/NN ");
  CHECK(tags("a well-known fact - really") == "a/DT well/NN -/HYPH known/XX fact/XX -/: really/XX ");
  CHECK(tags("NASA and the BBC said NOT now") == "NASA/NNP and/CC the/DT BBC/NNP said/XX NOT/RB now/XX ");
  CHECK(tags("I will record a record.") == "I/PRP will/MD record/VB a/DT record/NN ./. ");
  CHECK(tags("That is what that means.") == "That/DT is/VBZ what/WP that/IN means/NNS ./. ");
}

TEST_CASE("public API: phonemize, chunks, punctuation, links") {
  const auto& g = g2ptest::g2p();
  const auto& fb = g2ptest::fake_fallback();
  CHECK(g.phonemize("Hello.", false, fb) == "həlˈO.");
  CHECK(g.phonemize("Hello.", true, fb) == "həlˈQ.");
  CHECK(g.phonemize("", false, fb).empty());
  CHECK(g.phonemize("   ", false, fb).empty());
  CHECK(g.phonemize("\xFF\xFE broken utf8", false, fb).size() > 0);   // no crash on invalid UTF-8
  // misaki markdown-style overrides: [word](/phonemes/) and [word](stress)
  CHECK(g.phonemize("[Kokoro](/kˈOkəɹO/) speaks.", false, fb).rfind("kˈOkəɹO ", 0) == 0);
  // long input is split into <= 510-symbol chunks at punctuation
  std::string longtext;
  for (int i = 0; i < 40; ++i) longtext += "The quick brown fox jumps over the lazy dog. ";
  const auto chunks = g.phonemize_chunks(longtext, false, fb);
  CHECK(chunks.size() >= 2);
  for (const auto& c : chunks) CHECK(uni::from_utf8(c).size() <= 510);
}

TEST_CASE("a lone a is the letter, before a word the article") {
  EnglishG2P g2p;
  std::string err;
  REQUIRE_MESSAGE(g2p.load(g2ptest::misaki_dir(), err), err);
  const WordFallback none = [](std::string_view, bool) { return std::string(); };
  CHECK(g2p.phonemize("a", false, none) == "\u02C8A");
  CHECK(g2p.phonemize("the letter a", false, none).ends_with(" \u02C8A"));
  CHECK(g2p.phonemize("a, b, c", false, none).starts_with("\u02C8A, "));
  CHECK(g2p.phonemize("a dog", false, none).starts_with("\u0250 "));
}

// The engine cuts the text at a line break, at a change of rate or volume and, without a clause mark, every 200 characters:
// a piece may end in the article of a noun that the next piece starts with.
TEST_CASE("an a at the end of a piece of a longer sentence stays the article") {
  EnglishG2P g2p;
  std::string err;
  REQUIRE_MESSAGE(g2p.load(g2ptest::misaki_dir(), err), err);
  const WordFallback none = [](std::string_view, bool) { return std::string(); };
  for (const char* text : {"It was a", "including the warranties of fitness for a", "FITNESS FOR A"}) {
    CAPTURE(text);
    CHECK(g2p.phonemize(text, false, none).ends_with(" \u0250"));
  }
  for (const char* text : {"A", "Plan A", "the letter a", "vitamin a.", "(see part a)"}) {
    CAPTURE(text);
    CHECK(g2p.phonemize(text, false, none).find("\u02C8A") != std::string::npos);
  }
}

TEST_CASE("thread safety: concurrent phonemize gives identical results") {
  const auto& g = g2ptest::g2p();
  const auto& fb = g2ptest::fake_fallback();
  const auto& ds = g2ptest::fixtures();
  std::vector<std::string> want;
  for (const auto& s : ds.sentences) want.push_back(g.phonemize(s.text, false, fb));
  std::vector<int> bad(8, 0);
  std::vector<std::thread> th;
  for (int t = 0; t < 8; ++t)
    th.emplace_back([&, t] {
      for (int rep = 0; rep < 3; ++rep)
        for (std::size_t i = 0; i < ds.sentences.size(); ++i)
          if (g.phonemize(ds.sentences[i].text, false, fb) != want[i]) bad[t]++;
    });
  for (auto& x : th) x.join();
  for (int b : bad) CHECK(b == 0);
}

TEST_CASE("load time, memory, throughput") {
  using clock = std::chrono::steady_clock;
  for (bool gb : {false, true}) {
    EnglishG2P g;
    std::string err;
    const auto t0 = clock::now();
    REQUIRE(g.load(g2ptest::misaki_dir(), err, gb ? EnglishG2P::Preload::gb : EnglishG2P::Preload::us));
    const double ms = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
    std::printf("lexicon load %s: %.1f ms, ~%.1f MB\n", gb ? "en-gb" : "en-us", ms, g.memory_bytes() / 1048576.0);
#ifdef NDEBUG
    CHECK(ms < 600.0);   // target < 150 ms on the development machine; generous bound against slow CI disks
#endif
  }
  const auto& g = g2ptest::g2p();
  const auto& fb = g2ptest::fake_fallback();
  const auto& ds = g2ptest::corpus();
  std::size_t chars = 0;
  const auto t0 = clock::now();
  for (const auto& s : ds.sentences) {
    chars += s.text.size();
    (void)g.phonemize(s.text, false, fb);
  }
  const double sec = std::chrono::duration<double>(clock::now() - t0).count();
  std::printf("phonemize: %zu sentences (%zu chars) in %.3f s = %.0f sentences/s, %.2f MB text/s\n",
              ds.sentences.size(), chars, sec, ds.sentences.size() / sec, chars / sec / 1e6);
}

TEST_CASE("a number in other characters than ASCII digits is not left out") {
  EnglishG2P g2p;
  std::string err;
  REQUIRE_MESSAGE(g2p.load(g2ptest::misaki_dir(), err), err);
  const WordFallback word = [](std::string_view w, bool) { return "<" + std::string(w) + ">"; };
  CHECK(g2p.phonemize("Room \uFF15 is open.", false, word) == g2p.phonemize("Room 5 is open.", false, word));
  CHECK(g2p.phonemize("the number \u0663\u0664 here", false, word) == g2p.phonemize("the number 34 here", false, word));
  CHECK(g2p.phonemize("\u2461 Open it.", false, word) == g2p.phonemize("2 Open it.", false, word));
  CHECK(g2p.phonemize("Add \u00BD cup.", false, word).find("<\u00BD>") != std::string::npos);   // eSpeak NG's
}
