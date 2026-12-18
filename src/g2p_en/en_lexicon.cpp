#include "en_lexicon.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "en_unicode.h"
#include "en_util.h"

namespace kokoro_sapi::g2p_en {

// ------------------------------------------------------------------------------------------------ dictionary loading
namespace {

bool read_file(const std::wstring& path, std::string& out) {
  FILE* f = nullptr;
  if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
  std::fseek(f, 0, SEEK_END);
  const long n = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  if (n < 0) {
    std::fclose(f);
    return false;
  }
  out.resize(static_cast<std::size_t>(n));
  const std::size_t got = n ? std::fread(out.data(), 1, out.size(), f) : 0;
  std::fclose(f);
  return got == out.size();
}

// A small JSON reader for the shape of misaki's dictionaries: {"word": "ps" | {"TAG": "ps" | null, ...}, ...}
class JsonReader {
 public:
  explicit JsonReader(std::string_view s) : s_(s) {}
  void ws() {
    while (i_ < s_.size() && (s_[i_] == ' ' || s_[i_] == '\n' || s_[i_] == '\r' || s_[i_] == '\t')) ++i_;
  }
  bool eat(char c) {
    ws();
    if (i_ < s_.size() && s_[i_] == c) {
      ++i_;
      return true;
    }
    return false;
  }
  bool peek(char c) {
    ws();
    return i_ < s_.size() && s_[i_] == c;
  }
  bool literal(std::string_view lit) {
    ws();
    if (s_.substr(i_, lit.size()) == lit) {
      i_ += lit.size();
      return true;
    }
    return false;
  }
  // Appends the decoded UTF-8 string to `out`.
  bool string(std::string& out) {
    ws();
    if (i_ >= s_.size() || s_[i_] != '"') return false;
    ++i_;
    while (i_ < s_.size()) {
      const char c = s_[i_++];
      if (c == '"') return true;
      if (c != '\\') {
        out.push_back(c);
        continue;
      }
      if (i_ >= s_.size()) return false;
      const char e = s_[i_++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
          char32_t cp = 0;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp <= 0xDBFF && s_.substr(i_, 2) == "\\u") {
            i_ += 2;
            char32_t lo = 0;
            if (!hex4(lo)) return false;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          }
          out += uni::to_utf8(cp);
          break;
        }
        default: return false;
      }
    }
    return false;
  }
  std::size_t pos() const { return i_; }

 private:
  bool hex4(char32_t& v) {
    if (i_ + 4 > s_.size()) return false;
    v = 0;
    for (int k = 0; k < 4; ++k) {
      const char h = s_[i_++];
      v <<= 4;
      if (h >= '0' && h <= '9') v |= h - '0';
      else if (h >= 'a' && h <= 'f') v |= h - 'a' + 10;
      else if (h >= 'A' && h <= 'F') v |= h - 'A' + 10;
      else return false;
    }
    return true;
  }
  std::string_view s_;
  std::size_t i_ = 0;
};

bool ascii_only(std::string_view s) {
  for (char c : s)
    if (static_cast<unsigned char>(c) >= 0x80) return false;
  return true;
}

}  // namespace

bool LexDict::load_file(const std::wstring& path, std::string& error) {
  std::string text;
  if (!read_file(path, text)) {
    error = "cannot read lexicon file";
    return false;
  }
  struct RawEntry {
    std::uint32_t key_off, key_len;
    Value value;
  };
  std::vector<RawEntry> raw;
  raw.reserve(text.size() / 30);
  keys_.clear();
  keys_.reserve(text.size() / 3);
  arena_.clear();
  arena_.reserve(text.size() / 3);
  pos_items_.clear();
  std::string tmp;
  auto add_ps = [&](const std::string& utf8, std::uint32_t& off, std::uint32_t& len) {
    off = static_cast<std::uint32_t>(arena_.size());
    arena_ += uni::from_utf8(utf8);
    len = static_cast<std::uint32_t>(arena_.size() - off);
  };
  JsonReader r(text);
  if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF) r.literal("\xEF\xBB\xBF");
  auto fail = [&](const char* what) {
    error = std::string("lexicon JSON: ") + what + " at byte " + std::to_string(r.pos());
    return false;
  };
  if (!r.eat('{')) return fail("expected '{'");
  if (!r.eat('}')) {
    for (;;) {
      RawEntry e{};
      e.key_off = static_cast<std::uint32_t>(keys_.size());
      if (!r.string(keys_)) return fail("expected key");
      e.key_len = static_cast<std::uint32_t>(keys_.size() - e.key_off);
      if (!r.eat(':')) return fail("expected ':'");
      if (r.peek('"')) {
        tmp.clear();
        if (!r.string(tmp)) return fail("bad string");
        add_ps(tmp, e.value.off, e.value.len);
      } else if (r.eat('{')) {
        e.value.is_pos = true;
        e.value.off = static_cast<std::uint32_t>(pos_items_.size());
        if (!r.eat('}')) {
          for (;;) {
            PosItem it{};
            if (!r.string(it.tag)) return fail("expected tag");
            if (!r.eat(':')) return fail("expected ':'");
            if (r.literal("null")) {
              it.has_value = false;
            } else {
              tmp.clear();
              if (!r.string(tmp)) return fail("bad tag value");
              it.has_value = true;
              add_ps(tmp, it.off, it.len);
            }
            pos_items_.push_back(std::move(it));
            if (r.eat(',')) continue;
            if (r.eat('}')) break;
            return fail("expected ',' or '}'");
          }
        }
        e.value.len = static_cast<std::uint32_t>(pos_items_.size() - e.value.off);
      } else {
        return fail("unexpected value");
      }
      raw.push_back(e);
      if (r.eat(',')) continue;
      if (r.eat('}')) break;
      return fail("expected ',' or '}'");
    }
  }
  // grow_dictionary: lowercase keys also answer Capitalized, Capitalized keys also answer lowercase; the original
  // keys win over grown ones.
  const std::size_t n_orig = raw.size();
  std::vector<std::pair<std::uint32_t, std::uint32_t>> grown_keys(n_orig, {0, 0});
  std::string grown;
  for (std::size_t k = 0; k < n_orig; ++k) {
    const std::string_view key(keys_.data() + raw[k].key_off, raw[k].key_len);
    grown.clear();
    if (ascii_only(key)) {
      std::size_t letters = 0;   // Python len() of an ASCII string is its byte length
      letters = key.size();
      if (letters < 2) continue;
      std::string lo(key), cap(key);
      for (auto& c : lo) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
      cap = lo;
      if (cap[0] >= 'a' && cap[0] <= 'z') cap[0] = static_cast<char>(cap[0] - 32);
      if (key == lo) {
        if (key != cap) grown = cap;
      } else if (key == cap) {
        grown = lo;
      }
    } else {
      const std::u32string k32 = uni::from_utf8(key);
      if (k32.size() < 2) continue;
      const std::u32string lo = uni::lower(k32);
      const std::u32string cap = uni::capitalize(lo);
      if (k32 == lo) {
        if (k32 != uni::capitalize(k32)) grown = uni::to_utf8(uni::capitalize(k32));
      } else if (k32 == cap) {
        grown = uni::to_utf8(lo);
      }
    }
    if (!grown.empty()) {
      grown_keys[k] = {static_cast<std::uint32_t>(keys_.size()), static_cast<std::uint32_t>(grown.size())};
      keys_ += grown;
    }
  }
  // keys_ is final now; views into it stay valid.
  map_.clear();
  map_.reserve(n_orig * 2);
  for (std::size_t k = 0; k < n_orig; ++k)
    map_[std::string_view(keys_.data() + raw[k].key_off, raw[k].key_len)] = raw[k].value;
  for (std::size_t k = 0; k < n_orig; ++k)
    if (grown_keys[k].second)
      map_.try_emplace(std::string_view(keys_.data() + grown_keys[k].first, grown_keys[k].second), raw[k].value);
  return true;
}

const LexDict::Value* LexDict::find_utf8(std::string_view word) const {
  auto it = map_.find(word);
  return it == map_.end() ? nullptr : &it->second;
}

const LexDict::Value* LexDict::find(std::u32string_view word) const {
  char buf[64];
  if (word.size() < sizeof buf) {
    bool ascii = true;
    for (std::size_t i = 0; i < word.size(); ++i) {
      if (word[i] >= 0x80) {
        ascii = false;
        break;
      }
      buf[i] = static_cast<char>(word[i]);
    }
    if (ascii) return find_utf8(std::string_view(buf, word.size()));
  }
  return find_utf8(uni::to_utf8(word));
}

std::size_t LexDict::memory_bytes() const {
  return keys_.capacity() + arena_.capacity() * sizeof(char32_t) + pos_items_.capacity() * sizeof(PosItem) +
         map_.size() * (sizeof(std::string_view) + sizeof(Value) + 2 * sizeof(void*)) +
         map_.bucket_count() * sizeof(void*);
}

// ------------------------------------------------------------------------------------------------ stress helpers
std::u32string apply_stress(std::u32string ps, Stress stress) {
  using namespace ph;
  auto restress = [](std::u32string p) {
    // The single stress mark at index 0 moves to just before the first vowel.
    const char32_t mark = p[0];
    std::size_t j = 0;
    while (j < p.size() && !is_vowel(p[j])) ++j;
    if (j >= p.size()) return p;   // Python raises StopIteration; callers check for a vowel first
    p.erase(0, 1);
    p.insert(p.begin() + static_cast<std::ptrdiff_t>(j - 1), mark);
    return p;
  };
  if (!stress) return ps;
  const double s = *stress;
  const bool has_primary = contains(ps, kPrimary);
  const bool has_secondary = contains(ps, kSecondary);
  const bool has_any = has_primary || has_secondary;
  auto has_vowel = [&] {
    for (char32_t c : ps)
      if (is_vowel(c)) return true;
    return false;
  };
  if (s < -1) {
    erase_all(ps, kPrimary);
    erase_all(ps, kSecondary);
    return ps;
  }
  if (s == -1 || ((s == 0 || s == -0.5) && has_primary)) {
    erase_all(ps, kSecondary);
    std::replace(ps.begin(), ps.end(), kPrimary, kSecondary);
    return ps;
  }
  if ((s == 0 || s == 0.5 || s == 1) && !has_any) {
    if (!has_vowel()) return ps;
    return restress(kSecondary + ps);
  }
  if (s >= 1 && !has_primary && has_secondary) {
    std::replace(ps.begin(), ps.end(), kSecondary, kPrimary);
    return ps;
  }
  if (s > 1 && !has_any) {
    if (!has_vowel()) return ps;
    return restress(kPrimary + ps);
  }
  return ps;
}

PS apply_stress(const PS& ps, Stress stress) {
  if (!ps) return std::nullopt;
  return apply_stress(*ps, stress);
}

int stress_weight(std::u32string_view ps) {
  int w = 0;
  for (char32_t c : ps) w += ph::is_diphthong(c) ? 2 : 1;
  return w;
}

// ------------------------------------------------------------------------------------------------ Lexicon
namespace {
std::string parent_tag(const std::string& tag) {
  if (tag.empty()) return tag;
  if (tag.rfind("VB", 0) == 0) return "VERB";
  if (tag.rfind("NN", 0) == 0) return "NOUN";
  if (tag.rfind("ADV", 0) == 0 || tag.rfind("RB", 0) == 0) return "ADV";
  if (tag.rfind("ADJ", 0) == 0 || tag.rfind("JJ", 0) == 0) return "ADJ";
  return tag;
}

bool lexicon_ord(char32_t c) {   // LEXICON_ORDS: ' - A-Z a-z
  return c == U'\'' || c == U'-' || (c >= U'A' && c <= U'Z') || (c >= U'a' && c <= U'z');
}
bool all_lexicon_ords(std::u32string_view w) {
  for (char32_t c : w)
    if (!lexicon_ord(c)) return false;
  return true;
}

const char32_t* symbol_word(std::u32string_view w) {   // SYMBOLS
  if (w.size() != 1) return nullptr;
  switch (w[0]) {
    case U'%': return U"percent";
    case U'&': return U"and";
    case U'+': return U"plus";
    case U'@': return U"at";
    default: return nullptr;
  }
}
const char32_t* add_symbol_word(std::u32string_view w) {   // ADD_SYMBOLS
  if (w.size() != 1) return nullptr;
  if (w[0] == U'.') return U"dot";
  if (w[0] == U'/') return U"slash";
  return nullptr;
}

bool ascii_digits(std::u32string_view w) {   // misaki is_digit: ^[0-9]+$
  if (w.empty()) return false;
  for (char32_t c : w)
    if (!uni::is_ascii_digit(c)) return false;
  return true;
}

const std::pair<const char32_t*, std::pair<const char32_t*, const char32_t*>> kCurrencies[] = {
    {U"$", {U"dollar", U"cent"}}, {U"£", {U"pound", U"pence"}}, {U"€", {U"euro", U"cent"}}};
const std::pair<const char32_t*, const char32_t*>* currency_units(const std::optional<std::u32string>& c) {
  if (!c) return nullptr;
  for (const auto& kv : kCurrencies)
    if (*c == kv.first) return &kv.second;
  return nullptr;
}

bool is_ordinal_suffix(const std::optional<std::u32string>& s) {
  return s && (*s == U"st" || *s == U"nd" || *s == U"rd" || *s == U"th");
}
}  // namespace

bool Lexicon::load(const std::wstring& dir, bool british, std::string& error) {
  british_ = british;
  std::wstring base = dir;
  if (!base.empty() && base.back() != L'\\' && base.back() != L'/') base += L'\\';
  const std::wstring prefix = british ? L"gb_" : L"us_";
  std::string err;
  if (!golds_.load_file(base + prefix + L"gold.json", err)) {
    error = (british ? "gb_gold.json: " : "us_gold.json: ") + err;
    return false;
  }
  if (!silvers_.load_file(base + prefix + L"silver.json", err)) {
    error = (british ? "gb_silver.json: " : "us_silver.json: ") + err;
    return false;
  }
  for (const char* must : {"to", "am", "used", "versus", "dollar", "point", "minus", "and"}) {
    if (!golds_.find_utf8(must)) {
      error = std::string("lexicon lacks required gold entry '") + must + "'";
      return false;
    }
  }
  return true;
}

std::u32string Lexicon::gold_string(std::string_view word, std::string_view key) const {
  const LexDict::Value* v = golds_.find_utf8(word);
  if (!v) return {};
  if (!v->is_pos) return std::u32string(golds_.str(v->off, v->len));
  const std::string_view want = key.empty() ? std::string_view("DEFAULT") : key;
  for (auto* it = golds_.pos_begin(*v); it != golds_.pos_end(*v); ++it)
    if (it->tag == want && it->has_value) return std::u32string(golds_.str(it->off, it->len));
  return {};
}

PS Lexicon::get_NNP(std::u32string_view word) const {
  std::u32string ps;
  for (char32_t c : word) {
    if (!uni::is_alpha(c)) continue;
    const char32_t up[2] = {uni::to_upper(c), 0};
    const LexDict::Value* v = golds_.find(std::u32string_view(up, 1));
    if (!v) return std::nullopt;
    if (v->is_pos) {
      bool found = false;
      for (auto* it = golds_.pos_begin(*v); it != golds_.pos_end(*v); ++it)
        if (it->tag == "DEFAULT" && it->has_value) {
          ps += golds_.str(it->off, it->len);
          found = true;
        }
      if (!found) return std::nullopt;
    } else {
      ps += golds_.str(v->off, v->len);
    }
  }
  ps = apply_stress(std::move(ps), 0.0);
  const std::size_t last = ps.rfind(ph::kSecondary);
  if (last != std::u32string::npos) ps[last] = ph::kPrimary;
  return ps;
}

PS Lexicon::get_special_case(const std::u32string& word, const std::string& tag, Stress stress,
                             const TokenContext* ctx) const {
  if (tag == "ADD") {
    if (const char32_t* w = add_symbol_word(word)) return lookup(w, {}, -0.5, ctx);
  }
  if (const char32_t* w = symbol_word(word)) return lookup(w, {}, std::nullopt, ctx);
  {
    // '.' in word.strip('.') and word.replace('.', '').isalpha() and len(max(word.split('.'), key=len)) < 3
    std::size_t a = 0, b = word.size();
    while (a < b && word[a] == U'.') ++a;
    while (b > a && word[b - 1] == U'.') --b;
    if (std::u32string_view(word).substr(a, b - a).find(U'.') != std::u32string_view::npos) {
      std::u32string nodots;
      for (char32_t c : word)
        if (c != U'.') nodots.push_back(c);
      if (uni::is_alpha_str(nodots)) {
        std::size_t longest = 0, cur = 0;
        for (char32_t c : word) {
          if (c == U'.') {
            longest = std::max(longest, cur);
            cur = 0;
          } else {
            ++cur;
          }
        }
        longest = std::max(longest, cur);
        if (longest < 3) return get_NNP(word);
      }
    }
  }
  const std::optional<bool> fv = ctx ? ctx->future_vowel : std::optional<bool>();
  if (word == U"a" || word == U"A") return tag == "DT" ? std::u32string(U"ɐ") : std::u32string(U"ˈA");
  if (word == U"am" || word == U"Am" || word == U"AM") {
    if (tag.rfind("NN", 0) == 0) return get_NNP(word);
    if (!fv.has_value() || word != U"am" || (stress && *stress > 0)) return gold_string("am");
    return std::u32string(U"ɐm");
  }
  if (word == U"an" || word == U"An" || word == U"AN") {
    if (word == U"AN" && tag.rfind("NN", 0) == 0) return get_NNP(word);
    return std::u32string(U"ɐn");
  }
  if (word == U"I" && tag == "PRP") return std::u32string(U"ˌI");
  if ((word == U"by" || word == U"By" || word == U"BY") && parent_tag(tag) == "ADV") return std::u32string(U"bˈI");
  if (word == U"to" || word == U"To" || (word == U"TO" && (tag == "TO" || tag == "IN"))) {
    if (!fv.has_value()) return gold_string("to");
    return std::u32string(*fv ? U"tʊ" : U"tə");
  }
  if (word == U"in" || word == U"In" || (word == U"IN" && tag != "NNP")) {
    const bool primary = !fv.has_value() || tag != "IN";
    return std::u32string(primary ? U"ˈɪn" : U"ɪn");
  }
  if (word == U"the" || word == U"The" || (word == U"THE" && tag == "DT"))
    return std::u32string(fv.has_value() && *fv ? U"ði" : U"ðə");
  if (tag == "IN") {
    // re.match(r'(?i)vs\.?$', word)
    if ((word.size() == 2 || (word.size() == 3 && word[2] == U'.')) && (word[0] == U'v' || word[0] == U'V') &&
        (word[1] == U's' || word[1] == U'S'))
      return lookup(U"versus", {}, std::nullopt, ctx);
  }
  if (word == U"used" || word == U"Used" || word == U"USED") {
    if ((tag == "VBD" || tag == "JJ") && ctx && ctx->future_to) return gold_string("used", "VBD");
    return gold_string("used", "DEFAULT");
  }
  return std::nullopt;
}

bool Lexicon::is_known(const std::u32string& word, const std::string& /*tag*/) const {
  if (golds_.find(word) || symbol_word(word) || silvers_.find(word)) return true;
  if (!uni::is_alpha_str(word) || !all_lexicon_ords(word)) return false;
  if (word.size() == 1) return true;
  if (uni::is_upper_str(word) && golds_.find(uni::lower(word))) return true;
  const std::u32string_view rest = std::u32string_view(word).substr(1);
  return uni::upper(rest) == rest;
}

PS Lexicon::lookup(std::u32string word, std::string tag, Stress stress, const TokenContext* ctx) const {
  bool is_nnp = false;
  if (uni::is_upper_str(word) && !golds_.find(word)) {
    word = uni::lower(word);
    is_nnp = tag == "NNP";
  }
  const LexDict* dict = &golds_;
  const LexDict::Value* v = golds_.find(word);
  if (!v && !is_nnp) {
    dict = &silvers_;
    v = silvers_.find(word);
  }
  PS ps;
  if (v) {
    if (!v->is_pos) {
      ps = std::u32string(dict->str(v->off, v->len));
    } else {
      auto has_key = [&](std::string_view k) {
        for (auto* it = dict->pos_begin(*v); it != dict->pos_end(*v); ++it)
          if (it->tag == k) return true;
        return false;
      };
      if (ctx && !ctx->future_vowel.has_value() && has_key("None")) tag = "None";
      else if (tag.empty() || !has_key(tag)) tag = parent_tag(tag);
      const LexDict::PosItem* chosen = nullptr;
      const LexDict::PosItem* def = nullptr;
      for (auto* it = dict->pos_begin(*v); it != dict->pos_end(*v); ++it) {
        if (!tag.empty() && it->tag == tag) chosen = it;
        if (it->tag == "DEFAULT") def = it;
      }
      if (!chosen) chosen = def;
      if (chosen && chosen->has_value) ps = std::u32string(dict->str(chosen->off, chosen->len));
    }
  }
  if (!ps || (is_nnp && !contains(*ps, ph::kPrimary))) {
    PS nnp = get_NNP(word);
    if (nnp) return nnp;
  }
  return apply_stress(ps, stress);
}

PS Lexicon::suffix_s(const PS& stem) const {
  if (!stem || stem->empty()) return std::nullopt;
  const char32_t last = stem->back();
  if (contains(U"ptkfθ", last)) return *stem + U"s";
  if (contains(U"szʃʒʧʤ", last)) return *stem + (british_ ? U"ɪz" : U"ᵻz");
  return *stem + U"z";
}

PS Lexicon::stem_s(const std::u32string& word, const std::string& tag, Stress stress, const TokenContext* ctx) const {
  if (word.size() < 3 || word.back() != U's') return std::nullopt;
  std::u32string stem;
  if (!ends_with(word, U"ss") && is_known(word.substr(0, word.size() - 1), tag)) {
    stem = word.substr(0, word.size() - 1);
  } else if ((ends_with(word, U"'s") || (word.size() > 4 && ends_with(word, U"es") && !ends_with(word, U"ies"))) &&
             is_known(word.substr(0, word.size() - 2), tag)) {
    stem = word.substr(0, word.size() - 2);
  } else if (word.size() > 4 && ends_with(word, U"ies") && is_known(word.substr(0, word.size() - 3) + U"y", tag)) {
    stem = word.substr(0, word.size() - 3) + U"y";
  } else {
    return std::nullopt;
  }
  return suffix_s(lookup(stem, tag, stress, ctx));
}

PS Lexicon::suffix_ed(const PS& stem) const {
  if (!stem || stem->empty()) return std::nullopt;
  const std::u32string& s = *stem;
  const char32_t last = s.back();
  if (contains(U"pkfθʃsʧ", last)) return s + U"t";
  if (last == U'd') return s + (british_ ? U"ɪd" : U"ᵻd");
  if (last != U't') return s + U"d";
  if (british_ || s.size() < 2) return s + U"ɪd";
  if (contains(ph::kUsTaus, s[s.size() - 2])) return s.substr(0, s.size() - 1) + U"ɾᵻd";
  return s + U"ᵻd";
}

PS Lexicon::stem_ed(const std::u32string& word, const std::string& tag, Stress stress, const TokenContext* ctx) const {
  if (word.size() < 4 || word.back() != U'd') return std::nullopt;
  std::u32string stem;
  if (!ends_with(word, U"dd") && is_known(word.substr(0, word.size() - 1), tag)) {
    stem = word.substr(0, word.size() - 1);
  } else if (word.size() > 4 && ends_with(word, U"ed") && !ends_with(word, U"eed") &&
             is_known(word.substr(0, word.size() - 2), tag)) {
    stem = word.substr(0, word.size() - 2);
  } else {
    return std::nullopt;
  }
  return suffix_ed(lookup(stem, tag, stress, ctx));
}

PS Lexicon::suffix_ing(const PS& stem) const {
  if (!stem || stem->empty()) return std::nullopt;
  const std::u32string& s = *stem;
  if (british_) {
    if (s.back() == U'ə' || s.back() == U'ː') return std::nullopt;
  } else if (s.size() > 1 && s.back() == U't' && contains(ph::kUsTaus, s[s.size() - 2])) {
    return s.substr(0, s.size() - 1) + U"ɾɪŋ";
  }
  return s + U"ɪŋ";
}

PS Lexicon::stem_ing(const std::u32string& word, const std::string& tag, Stress stress, const TokenContext* ctx) const {
  if (word.size() < 5 || !ends_with(word, U"ing")) return std::nullopt;
  std::u32string stem;
  const std::u32string base = word.substr(0, word.size() - 3);
  auto doubled = [&] {   // re.search(r'([bcdgklmnprstvxz])\1ing$|cking$', word)
    if (ends_with(word, U"cking")) return true;
    const std::size_t n = word.size();
    return n >= 5 && word[n - 4] == word[n - 5] && contains(U"bcdgklmnprstvxz", word[n - 4]);
  };
  if (word.size() > 5 && is_known(base, tag)) {
    stem = base;
  } else if (is_known(base + U"e", tag)) {
    stem = base + U"e";
  } else if (word.size() > 5 && doubled() && is_known(word.substr(0, word.size() - 4), tag)) {
    stem = word.substr(0, word.size() - 4);
  } else {
    return std::nullopt;
  }
  return suffix_ing(lookup(stem, tag, stress, ctx));
}

PS Lexicon::get_word(const std::u32string& word_in, const std::string& tag, Stress stress,
                     const TokenContext* ctx) const {
  PS ps = get_special_case(word_in, tag, stress, ctx);
  if (ps) return ps;
  std::u32string word = word_in;
  const std::u32string wl = uni::lower(word);
  if (word.size() > 1) {
    std::u32string noapos;
    for (char32_t c : word)
      if (c != U'\'') noapos.push_back(c);
    if (uni::is_alpha_str(noapos) && word != wl && (tag != "NNP" || word.size() > 7) && !golds_.find(word) &&
        !silvers_.find(word)) {
      const std::u32string_view rest = std::u32string_view(word).substr(1);
      if (uni::is_upper_str(word) || uni::lower(rest) == rest) {
        auto truthy = [](const PS& p) { return p && !p->empty(); };
        if (golds_.find(wl) || silvers_.find(wl) || truthy(stem_s(wl, tag, stress, ctx)) ||
            truthy(stem_ed(wl, tag, stress, ctx)) || truthy(stem_ing(wl, tag, stress, ctx)))
          word = wl;
      }
    }
  }
  if (is_known(word, tag)) return lookup(word, tag, stress, ctx);
  if (ends_with(word, U"s'")) {
    const std::u32string w2 = word.substr(0, word.size() - 2) + U"'s";
    if (is_known(w2, tag)) return lookup(w2, tag, stress, ctx);
  }
  if (ends_with(word, U"'")) {
    const std::u32string w2 = word.substr(0, word.size() - 1);
    if (is_known(w2, tag)) return lookup(w2, tag, stress, ctx);
  }
  if (PS r = stem_s(word, tag, stress, ctx)) return r;
  if (PS r = stem_ed(word, tag, stress, ctx)) return r;
  if (PS r = stem_ing(word, tag, stress ? stress : Stress(0.5), ctx)) return r;
  return std::nullopt;
}

bool Lexicon::is_number(std::u32string_view word, bool is_head) {
  bool any_digit = false;
  for (char32_t c : word)
    if (uni::is_ascii_digit(c)) any_digit = true;
  if (!any_digit) return false;
  for (const char32_t* s : {U"ing", U"'d", U"ed", U"'s", U"st", U"nd", U"rd", U"th", U"s"}) {
    const std::u32string_view sv(s);
    if (word.size() >= sv.size() && word.substr(word.size() - sv.size()) == sv) {
      word = word.substr(0, word.size() - sv.size());
      break;
    }
  }
  for (std::size_t i = 0; i < word.size(); ++i) {
    const char32_t c = word[i];
    if (!(uni::is_ascii_digit(c) || c == U',' || c == U'.' || (is_head && i == 0 && c == U'-'))) return false;
  }
  return true;
}

PS Lexicon::append_currency(const PS& ps, const std::optional<std::u32string>& currency) const {
  if (!currency || currency->empty() || !ps) return ps;
  const auto* units = currency_units(currency);
  if (!units) return ps;
  PS cur = stem_s(std::u32string(units->first) + U"s", {}, std::nullopt, nullptr);
  if (!cur || cur->empty()) return ps;
  return *ps + U" " + *cur;
}

PS Lexicon::get_number(std::u32string word, const std::optional<std::u32string>& currency, bool is_head,
                       const std::string& num_flags) const {
  // suffix = re.search(r"[a-z']+$", word)
  std::optional<std::u32string> suffix;
  {
    std::size_t k = word.size();
    while (k > 0 && ((word[k - 1] >= U'a' && word[k - 1] <= U'z') || word[k - 1] == U'\'')) --k;
    if (k < word.size()) {
      suffix = word.substr(k);
      word.resize(k);
    }
  }
  std::vector<PS> result;
  const bool flag_amp = num_flags.find('&') != std::string::npos;
  const bool flag_a = num_flags.find('a') != std::string::npos;
  const bool flag_n = num_flags.find('n') != std::string::npos;
  if (!word.empty() && word[0] == U'-') {
    result.push_back(lookup(U"minus", {}, std::nullopt, nullptr));
    word.erase(0, 1);
  }
  bool failed = false;
  auto extend_words = [&](const std::string& words, bool first) {
    // re.split(r'[^a-z]+', words)
    std::vector<std::string> splits;
    std::string cur;
    bool in_sep = false;
    for (char c : words) {
      if (c >= 'a' && c <= 'z') {
        if (in_sep) {
          splits.push_back(cur);
          cur.clear();
          in_sep = false;
        }
        cur.push_back(c);
      } else {
        in_sep = true;
      }
    }
    if (in_sep) {
      splits.push_back(cur);
      cur.clear();
    }
    splits.push_back(cur);
    for (std::size_t i = 0; i < splits.size(); ++i) {
      const std::string& w = splits[i];
      if (w != "and" || flag_amp) {
        if (first && i == 0 && splits.size() > 1 && w == "one" && flag_a) {
          result.push_back(std::u32string(U"ə"));
        } else {
          result.push_back(lookup(uni::from_utf8(w), {}, w == "point" ? Stress(-2.0) : std::nullopt, nullptr));
        }
      } else if (w == "and" && flag_n && !result.empty()) {
        if (result.back()) *result.back() += U"ən";
      }
    }
  };
  auto to_ll = [&](std::u32string_view digits, long long& v) {
    if (digits.empty() || digits.size() > 18) return false;
    v = 0;
    for (char32_t c : digits) {
      if (!uni::is_ascii_digit(c)) return false;
      v = v * 10 + (c - U'0');
    }
    return true;
  };
  auto extend_num = [&](std::u32string_view num, bool first) {   // extend_num(num, first, escape=False)
    long long v = 0;
    if (!to_ll(num, v)) {
      failed = true;
      return;
    }
    extend_words(num2words::cardinal(v), first);
  };
  auto strip_commas = [](std::u32string s) {
    s.erase(std::remove(s.begin(), s.end(), U','), s.end());
    return s;
  };
  const auto* units = currency_units(currency);
  long long v = 0;
  if (ascii_digits(word) && is_ordinal_suffix(suffix)) {
    if (!to_ll(word, v)) return std::nullopt;
    extend_words(num2words::ordinal(v), true);
  } else if (result.empty() && word.size() == 4 && !units && ascii_digits(word)) {
    to_ll(word, v);
    extend_words(num2words::year(v), true);
  } else if (!is_head && word.find(U'.') == std::u32string::npos) {
    const std::u32string num = strip_commas(word);
    if (num.empty()) return std::nullopt;   // Python: IndexError
    if (num[0] == U'0' || num.size() > 3) {
      for (char32_t d : num) extend_num(std::u32string_view(&d, 1), false);
    } else if (num.size() == 3 && !ends_with(num, U"00")) {
      extend_num(std::u32string_view(num).substr(0, 1), true);
      if (num[1] == U'0') {
        result.push_back(lookup(U"O", {}, -2.0, nullptr));
        extend_num(std::u32string_view(num).substr(2, 1), false);
      } else {
        extend_num(std::u32string_view(num).substr(1), false);
      }
    } else {
      extend_num(num, true);
    }
  } else if (std::count(word.begin(), word.end(), U'.') > 1 || !is_head) {
    bool first = true;
    const std::u32string w = strip_commas(word);
    std::size_t start = 0;
    for (;;) {
      const std::size_t dot = w.find(U'.', start);
      const std::u32string num = w.substr(start, dot == std::u32string::npos ? std::u32string::npos : dot - start);
      if (!num.empty()) {
        bool nonzero_tail = false;
        for (std::size_t k = 1; k < num.size(); ++k)
          if (num[k] != U'0') nonzero_tail = true;
        if (num[0] == U'0' || (num.size() != 2 && nonzero_tail)) {
          for (char32_t d : num) extend_num(std::u32string_view(&d, 1), false);
        } else {
          extend_num(num, first);
        }
      }
      first = false;
      if (dot == std::u32string::npos) break;
      start = dot + 1;
    }
  } else if (units && (word.find(U'.') == std::u32string::npos ||
                       (std::count(word.begin(), word.end(), U'.') == 1 &&
                        word.size() - word.find(U'.') - 1 < 3))) {   // Lexicon.is_currency
    const std::u32string w = strip_commas(word);
    const std::size_t dot = w.find(U'.');
    std::vector<std::pair<long long, const char32_t*>> pairs;
    {
      const std::u32string a = w.substr(0, dot);
      long long n = 0;
      if (!a.empty() && !to_ll(a, n)) return std::nullopt;
      pairs.push_back({n, units->first});
      if (dot != std::u32string::npos) {
        const std::u32string b = w.substr(dot + 1);
        long long c = 0;
        if (!b.empty() && !to_ll(b, c)) return std::nullopt;
        pairs.push_back({c, units->second});
      }
    }
    if (pairs.size() > 1) {
      if (pairs[1].first == 0) pairs.resize(1);
      else if (pairs[0].first == 0) pairs.erase(pairs.begin());
    }
    for (std::size_t i = 0; i < pairs.size(); ++i) {
      if (i > 0) result.push_back(lookup(U"and", {}, std::nullopt, nullptr));
      extend_words(num2words::cardinal(pairs[i].first), i == 0);
      const std::u32string unit = pairs[i].second;
      if (pairs[i].first != 1 && unit != U"pence") result.push_back(stem_s(unit + U"s", {}, std::nullopt, nullptr));
      else result.push_back(lookup(unit, {}, std::nullopt, nullptr));
    }
  } else {
    std::string words;
    if (ascii_digits(word)) {
      if (!to_ll(word, v)) return std::nullopt;
      words = num2words::cardinal(v);
    } else if (word.find(U'.') == std::u32string::npos) {
      if (!to_ll(strip_commas(word), v)) return std::nullopt;
      words = is_ordinal_suffix(suffix) ? num2words::ordinal(v) : num2words::cardinal(v);
    } else {
      const std::u32string w = strip_commas(word);
      if (w[0] == U'.') {
        words = "point";
        for (std::size_t k = 1; k < w.size(); ++k) {
          if (!uni::is_ascii_digit(w[k])) return std::nullopt;
          words += " " + num2words::cardinal(w[k] - U'0');
        }
      } else if (!num2words::decimal(uni::to_utf8(w), words)) {
        return std::nullopt;
      }
    }
    extend_words(words, true);
  }
  if (failed || result.empty()) return std::nullopt;
  std::u32string out;
  for (std::size_t i = 0; i < result.size(); ++i) {
    if (!result[i]) return std::nullopt;   // Python would raise on joining None
    if (i) out.push_back(U' ');
    out += *result[i];
  }
  if (suffix && (*suffix == U"s" || *suffix == U"'s")) return suffix_s(out);
  if (suffix && (*suffix == U"ed" || *suffix == U"'d")) return suffix_ed(out);
  if (suffix && *suffix == U"ing") return suffix_ing(out);
  return out;
}

PS Lexicon::call(const LexToken& tk, const TokenContext& ctx) const {
  std::u32string word = tk.alias ? *tk.alias : tk.text;
  for (auto& c : word)
    if (c == U'\u2018' || c == U'\u2019') c = U'\'';
  word = uni::nfkc(word);
  for (std::size_t i = 0; i < word.size(); ++i) {   // numeric_if_needed: Unicode digits -> ASCII
    if (word[i] >= 0x80) {
      const int d = uni::digit_value(word[i]);
      if (d >= 0) word[i] = static_cast<char32_t>(U'0' + d);
    }
  }
  Stress stress;
  if (uni::lower(word) != word) stress = uni::is_upper_str(word) ? 2.0 : 0.5;
  PS ps = get_word(word, tk.tag, stress, &ctx);
  if (ps) return apply_stress(append_currency(ps, tk.currency), tk.stress);
  if (is_number(word, tk.is_head)) return apply_stress(get_number(word, tk.currency, tk.is_head, tk.num_flags), tk.stress);
  return std::nullopt;
}

// ------------------------------------------------------------------------------------------------ num2words
namespace num2words {
namespace {
const char* const kLow[] = {"zero",    "one",     "two",       "three",    "four",     "five",    "six",
                            "seven",   "eight",   "nine",      "ten",      "eleven",   "twelve",  "thirteen",
                            "fourteen", "fifteen", "sixteen",  "seventeen", "eighteen", "nineteen"};
const char* const kTens[] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
const char* const kScales[] = {"thousand", "million", "billion", "trillion", "quadrillion", "quintillion"};

std::string below_thousand(long long n) {
  if (n < 20) return kLow[n];
  if (n < 100) {
    std::string s = kTens[n / 10];
    if (n % 10) s += std::string("-") + kLow[n % 10];
    return s;
  }
  std::string s = std::string(kLow[n / 100]) + " hundred";
  if (n % 100) s += " and " + below_thousand(n % 100);
  return s;
}
}  // namespace

std::string cardinal(long long n) {
  if (n < 0) return "minus " + cardinal(-n);
  if (n < 1000) return below_thousand(n);
  long long scale = 1000;
  int idx = 0;
  while (idx + 1 < 6 && n / scale >= 1000) {
    scale *= 1000;
    ++idx;
  }
  const long long high = n / scale, low = n % scale;
  std::string s = cardinal(high) + " " + kScales[idx];
  if (low) s += (low < 100 ? " and " : ", ") + cardinal(low);
  return s;
}

std::string ordinal(long long n) {
  std::string c = cardinal(n);
  std::size_t start = c.find_last_of(" -");
  start = start == std::string::npos ? 0 : start + 1;
  const std::string last = c.substr(start);
  static const std::pair<const char*, const char*> kOrd[] = {
      {"one", "first"}, {"two", "second"}, {"three", "third"}, {"four", "fourth"},   {"five", "fifth"},
      {"six", "sixth"}, {"seven", "seventh"}, {"eight", "eighth"}, {"nine", "ninth"}, {"ten", "tenth"},
      {"eleven", "eleventh"}, {"twelve", "twelfth"}};
  std::string repl;
  for (const auto& kv : kOrd)
    if (last == kv.first) repl = kv.second;
  if (repl.empty()) {
    repl = last;
    if (!repl.empty() && repl.back() == 'y') {
      repl.pop_back();
      repl += "ie";
    }
    repl += "th";
  }
  return c.substr(0, start) + repl;
}

std::string year(long long v) {
  std::string suffix;
  if (v < 0) {
    v = -v;
    suffix = " BC";
  }
  const long long high = v / 100, low = v % 100;
  std::string text;
  if (high == 0 || (high % 10 == 0 && low < 10) || high >= 100) {
    text = cardinal(v);
  } else {
    const std::string lowtext = low == 0 ? "hundred" : low < 10 ? "oh-" + cardinal(low) : cardinal(low);
    text = cardinal(high) + " " + lowtext;
  }
  return text + suffix;
}

bool decimal(std::string_view s, std::string& out) {
  // num2words(float(s)): the digits after the point are those of Python's repr of the double (shortest round-trip),
  // so "10.50" -> "ten point five" and long inputs are rounded to double precision first.
  for (char c : s)
    if (!((c >= '0' && c <= '9') || c == '.')) return false;
  if (std::count(s.begin(), s.end(), '.') != 1) return false;
  const double v = std::strtod(std::string(s).c_str(), nullptr);
  if (!(v >= 0) || v >= 1e16) return false;
  char buf[64];
  const auto res = std::to_chars(buf, buf + sizeof buf, v);
  if (res.ec != std::errc()) return false;
  std::string repr(buf, res.ptr);
  if (repr.find_first_of("eE") != std::string::npos) return false;   // Python would print e.g. 1e-05
  const std::size_t dot = repr.find('.');
  std::string ip = repr.substr(0, dot);
  std::string fp = dot == std::string::npos ? std::string() : repr.substr(dot + 1);
  long long iv = 0;
  for (char c : ip) iv = iv * 10 + (c - '0');
  if (fp.empty()) {
    out = cardinal(iv);
    return true;
  }
  out = cardinal(iv) + " point";
  for (char c : fp) out += std::string(" ") + kLow[c - '0'];
  return true;
}
}  // namespace num2words

}  // namespace kokoro_sapi::g2p_en
