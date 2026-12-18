#include "parity_data.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>

#include <json.hpp>

namespace g2ptest {
namespace {
using nlohmann::json;

json read_json(const std::wstring& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    std::fwprintf(stderr, L"g2p_en_test: cannot open %ls\n", path.c_str());
    std::exit(2);
  }
  std::stringstream ss;
  ss << f.rdbuf();
  return json::parse(ss.str());
}

struct FallbackStore {
  std::unordered_map<std::string, std::string> map[2];
  std::atomic<std::size_t> misses{0};
  std::mutex mu;
  std::set<std::string> missed;
};

FallbackStore& store() {
  static FallbackStore s;
  return s;
}

void add_oracle_fallbacks(const json& j) {
  auto& s = store();
  const char* names[2] = {"en-us", "en-gb"};
  for (int d = 0; d < 2; ++d)
    for (auto& [k, v] : j["fallback"][names[d]].items())
      if (v.is_string()) s.map[d].emplace(k, v.get<std::string>());
}

void load_sentences(const json& j, DataSet& ds) {
  for (const auto& r : j["sentences"]) {
    Sentence s;
    s.id = r["id"].get<std::string>();
    s.text = r["text"].get<std::string>();
    s.digits = r["digits"].get<bool>();
    for (const auto& t : r["spacy"]) s.spacy.push_back({t[0].get<std::string>(), t[1].get<std::string>(), t[2].get<std::string>()});
    s.expected[0] = r["en-us"].get<std::string>();
    s.expected[1] = r["en-gb"].get<std::string>();
    ds.sentences.push_back(std::move(s));
  }
}

std::wstring env_or(const wchar_t* name, const wchar_t* fallback) {
  wchar_t* v = nullptr;
  std::size_t n = 0;
  if (_wdupenv_s(&v, &n, name) == 0 && v) {
    std::wstring s(v);
    std::free(v);
    if (!s.empty()) return s;
  }
  return fallback;
}
}  // namespace

std::wstring misaki_dir() { return env_or(L"KOKORO_MISAKI_DIR", G2P_MISAKI_DIR); }
std::wstring fixture_dir() { return env_or(L"KOKORO_G2P_FIXTURES", G2P_FIXTURE_DIR); }

const EnglishG2P& g2p() {
  static EnglishG2P* inst = [] {
    auto* g = new EnglishG2P();
    std::string err;
    if (!g->load(misaki_dir(), err, EnglishG2P::Preload::both)) {
      std::fwprintf(stderr, L"g2p_en_test: lexicons not loadable from %ls: ", misaki_dir().c_str());
      std::fprintf(stderr, "%s\n(set KOKORO_MISAKI_DIR)\n", err.c_str());
      std::exit(2);
    }
    return g;
  }();
  return *inst;
}

const DataSet& fixtures() {
  static DataSet ds = [] {
    DataSet d;
    d.name = "fixtures";
    const json oracle = read_json(fixture_dir() + L"/en-oracle-fixtures.json");
    load_sentences(oracle, d);
    add_oracle_fallbacks(oracle);
    const wchar_t* files[2] = {L"/en-us.json", L"/en-gb.json"};
    auto& s = store();
    for (int dial = 0; dial < 2; ++dial) {
      const json f = read_json(fixture_dir() + files[dial]);
      if (f.size() != d.sentences.size()) {
        std::fprintf(stderr, "g2p_en_test: fixture/oracle sentence count differs\n");
        std::exit(2);
      }
      for (std::size_t i = 0; i < f.size(); ++i) {
        const json& r = f[i];
        Sentence& sen = d.sentences[i];
        if (r["text"].get<std::string>() != sen.text || r["phonemes"].get<std::string>() != sen.expected[dial]) {
          std::fprintf(stderr, "g2p_en_test: en-oracle-fixtures.json does not match %s\n", sen.id.c_str());
          std::exit(2);
        }
        if (dial == 0) sen.id = r["id"].get<std::string>().substr(6);
        for (const auto& t : r["tokens"]) {
          RefToken rt;
          rt.text = t["text"].get<std::string>();
          rt.phonemes = t["phonemes"].is_string() ? t["phonemes"].get<std::string>() : std::string();
          rt.tag = t["tag"].get<std::string>();
          rt.source = t["source"].get<std::string>();
          sen.ref_tokens[dial].push_back(std::move(rt));
        }
        for (const auto& c : r["fallback_calls"])
          if (c["phonemes"].is_string()) s.map[dial].emplace(c["text"].get<std::string>(), c["phonemes"].get<std::string>());
      }
    }
    const json oov = read_json(fixture_dir() + L"/en-oov-words.json");
    for (const auto& w : oov) {
      const char* names[2] = {"en-us", "en-gb"};
      for (int dial = 0; dial < 2; ++dial)
        if (w[names[dial]]["fallback_phonemes"].is_string())
          s.map[dial].emplace(w["word"].get<std::string>(), w[names[dial]]["fallback_phonemes"].get<std::string>());
    }
    return d;
  }();
  return ds;
}

const DataSet& corpus() {
  static DataSet ds = [] {
    fixtures();   // fallback maps of the fixtures first
    DataSet d;
    d.name = "corpus";
    const json oracle = read_json(fixture_dir() + L"/en-oracle-corpus.json");
    load_sentences(oracle, d);
    add_oracle_fallbacks(oracle);
    return d;
  }();
  return ds;
}

const DataSet& heldout() {
  static DataSet ds = [] {
    corpus();
    DataSet d;
    d.name = "heldout";
    const json oracle = read_json(fixture_dir() + L"/en-oracle-heldout.json");
    load_sentences(oracle, d);
    add_oracle_fallbacks(oracle);
    return d;
  }();
  return ds;
}

const kokoro_sapi::g2p_en::WordFallback& fake_fallback() {
  static const kokoro_sapi::g2p_en::WordFallback fb = [](std::string_view word, bool british) -> std::string {
    auto& s = store();
    auto it = s.map[british ? 1 : 0].find(std::string(word));
    if (it != s.map[british ? 1 : 0].end()) return it->second;
    s.misses++;
    std::lock_guard<std::mutex> lock(s.mu);
    s.missed.insert(std::string(british ? "gb:" : "us:") + std::string(word));
    return {};
  };
  return fb;
}

std::size_t fallback_misses() { return store().misses.load(); }
std::vector<std::string> fallback_missed_words() {
  std::lock_guard<std::mutex> lock(store().mu);
  return {store().missed.begin(), store().missed.end()};
}

}  // namespace g2ptest
