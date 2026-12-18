// Port of misaki 0.9.4 en.G2P.__call__ (preprocess, tokenize -> fold_left -> retokenize -> right-to-left lexicon
// resolution -> merge) and kokoro 0.9.4 KPipeline.en_tokenize. Comments name the Python functions they mirror.
#include "g2p_en.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <set>

#include "en_lexicon.h"
#include "en_tokenizer.h"
#include "en_unicode.h"
#include "en_util.h"

namespace kokoro_sapi::g2p_en {
namespace {

// misaki MToken with its `_` attributes
struct MToken {
  std::u32string text;
  std::string tag;
  std::u32string whitespace;
  PS phonemes;
  bool is_head = true;
  std::optional<std::u32string> alias;
  Stress stress;
  std::optional<std::u32string> currency;
  std::string num_flags;
  bool prespace = false;
};

LexToken lex_token(const MToken& t) {
  LexToken l;
  l.text = t.text;
  l.tag = t.tag;
  l.alias = t.alias;
  l.currency = t.currency;
  l.stress = t.stress;
  l.num_flags = t.num_flags;
  l.is_head = t.is_head;
  return l;
}

bool is_apos(char32_t c) { return c == U'\'' || c == U'‘' || c == U'’'; }

// ---------------------------------------------------------------------------------------------- subtokenize
// regex.findall(r"^['‘’]+|\p{Lu}(?=\p{Lu}\p{Ll})|(?:^-)?(?:\d?[,.]?\d)+|[-_]+|['‘’]{2,}|"
//               r"\p{L}*?(?:['‘’]\p{L})*?\p{Ll}(?=\p{Lu})|\p{L}+(?:['‘’]\p{L})*|[^-_\p{L}'‘’\d]|['‘’]+$", word)
std::size_t subtoken_at(std::u32string_view w, std::size_t p) {
  const std::size_t n = w.size();
  auto L = [&](std::size_t i) { return i < n && uni::is_alpha(w[i]); };
  auto Lu = [&](std::size_t i) { return i < n && uni::is_upper(w[i]); };
  auto Ll = [&](std::size_t i) { return i < n && uni::is_lower(w[i]); };
  auto D = [&](std::size_t i) { return i < n && uni::is_decimal(w[i]); };
  auto A = [&](std::size_t i) { return i < n && is_apos(w[i]); };
  auto S = [&](std::size_t i) { return i < n && (w[i] == U',' || w[i] == U'.'); };
  // 1
  if (p == 0 && A(0)) {
    std::size_t q = 0;
    while (A(q)) ++q;
    return q;
  }
  // 2
  if (Lu(p) && Lu(p + 1) && Ll(p + 2)) return 1;
  // 3
  {
    auto group = [&](std::size_t pos) -> std::ptrdiff_t {
      if (D(pos) && S(pos + 1) && D(pos + 2)) return static_cast<std::ptrdiff_t>(pos + 3);
      if (D(pos) && D(pos + 1)) return static_cast<std::ptrdiff_t>(pos + 2);
      if (S(pos) && D(pos + 1)) return static_cast<std::ptrdiff_t>(pos + 2);
      if (D(pos)) return static_cast<std::ptrdiff_t>(pos + 1);
      return -1;
    };
    auto run = [&](std::size_t start) -> std::ptrdiff_t {
      std::ptrdiff_t pos = static_cast<std::ptrdiff_t>(start);
      int count = 0;
      for (;;) {
        const std::ptrdiff_t e = group(static_cast<std::size_t>(pos));
        if (e < 0) break;
        pos = e;
        ++count;
      }
      return count ? pos : -1;
    };
    if (p == 0 && n > 0 && w[0] == U'-') {
      const std::ptrdiff_t e = run(1);
      if (e > 0) return static_cast<std::size_t>(e);
    }
    const std::ptrdiff_t e = run(p);
    if (e > 0) return static_cast<std::size_t>(e) - p;
  }
  // 4
  if (p < n && (w[p] == U'-' || w[p] == U'_')) {
    std::size_t q = p;
    while (q < n && (w[q] == U'-' || w[q] == U'_')) ++q;
    return q - p;
  }
  // 5
  if (A(p) && A(p + 1)) {
    std::size_t q = p;
    while (A(q)) ++q;
    return q - p;
  }
  // 6: lazy \p{L}*? (?:['‘’]\p{L})*? \p{Ll} (?=\p{Lu})
  for (std::size_t a = 0;; ++a) {
    std::size_t q = p + a;
    for (;;) {
      if (Ll(q) && Lu(q + 1)) return q + 1 - p;
      if (A(q) && L(q + 1)) q += 2;
      else break;
    }
    if (!L(p + a)) break;
  }
  // 7
  if (L(p)) {
    std::size_t q = p;
    while (L(q)) ++q;
    while (A(q) && L(q + 1)) q += 2;
    return q - p;
  }
  // 8
  if (p < n && !(w[p] == U'-' || w[p] == U'_' || uni::is_alpha(w[p]) || is_apos(w[p]) || uni::is_decimal(w[p])))
    return 1;
  // 9
  if (A(p)) {
    std::size_t q = p;
    while (A(q)) ++q;
    if (q == n) return n - p;
  }
  return 0;
}

}  // namespace

std::vector<std::u32string> subtokenize(std::u32string_view w) {
  std::vector<std::u32string> out;
  std::size_t p = 0;
  while (p < w.size()) {
    const std::size_t len = subtoken_at(w, p);
    if (len) {
      out.emplace_back(w.substr(p, len));
      p += len;
    } else {
      ++p;
    }
  }
  return out;
}

namespace {

// ---------------------------------------------------------------------------------------------- merge_tokens
MToken merge_tokens(const MToken* tokens, std::size_t count, const std::optional<std::u32string>& unk) {
  std::set<double> stresses;
  std::optional<std::u32string> currency;
  for (std::size_t k = 0; k < count; ++k) {
    if (tokens[k].stress) stresses.insert(*tokens[k].stress);
    if (tokens[k].currency && (!currency || *tokens[k].currency > *currency)) currency = tokens[k].currency;
  }
  MToken m;
  if (unk) {
    std::u32string ps;
    for (std::size_t k = 0; k < count; ++k) {
      const MToken& tk = tokens[k];
      const bool has_ps = tk.phonemes && !tk.phonemes->empty();
      if (tk.prespace && !ps.empty() && !uni::is_space(ps.back()) && has_ps) ps.push_back(U' ');
      ps += tk.phonemes ? *tk.phonemes : *unk;
    }
    m.phonemes = std::move(ps);
  }
  for (std::size_t k = 0; k + 1 < count; ++k) m.text += tokens[k].text + tokens[k].whitespace;
  m.text += tokens[count - 1].text;
  // tag of the token with the largest sum(1 if c == c.lower() else 2), first one on ties
  int best = -1;
  for (std::size_t k = 0; k < count; ++k) {
    int score = 0;
    for (char32_t c : tokens[k].text) score += uni::to_lower(c) == c ? 1 : 2;
    if (score > best) {
      best = score;
      m.tag = tokens[k].tag;
    }
  }
  m.whitespace = tokens[count - 1].whitespace;
  m.is_head = tokens[0].is_head;
  if (stresses.size() == 1) m.stress = *stresses.begin();
  m.currency = currency;
  std::set<char> flags;
  for (std::size_t k = 0; k < count; ++k)
    for (char c : tokens[k].num_flags) flags.insert(c);
  m.num_flags.assign(flags.begin(), flags.end());
  m.prespace = tokens[0].prespace;
  return m;
}

// ---------------------------------------------------------------------------------------------- preprocess
struct Feature {
  enum Kind { kStress, kPhonemes, kNumFlags } kind;
  double stress = 0;
  std::u32string value;
};
struct Preprocessed {
  std::u32string text;
  std::vector<std::pair<std::size_t, std::size_t>> word_spans;   // whitespace-split "tokens" as spans in text
  std::vector<std::pair<std::size_t, Feature>> features;         // keyed by index into word_spans
};

void split_words(const std::u32string& text, std::size_t from, std::size_t to,
                 std::vector<std::pair<std::size_t, std::size_t>>& out) {
  std::size_t i = from;
  while (i < to) {
    while (i < to && uni::is_space(text[i])) ++i;
    const std::size_t s = i;
    while (i < to && !uni::is_space(text[i])) ++i;
    if (i > s) out.push_back({s, i});
  }
}

Preprocessed preprocess(std::u32string_view in) {
  Preprocessed pp;
  std::size_t b = 0;
  while (b < in.size() && uni::is_space(in[b])) ++b;
  const std::u32string_view text = in.substr(b);
  std::size_t last_end = 0, i = 0;
  auto is_digits = [](std::u32string_view s) {
    if (s.empty()) return false;
    for (char32_t c : s)
      if (!uni::is_ascii_digit(c)) return false;
    return true;
  };
  while (i < text.size()) {
    // LINK_REGEX = r'\[([^\]]+)\]\(([^\)]*)\)'
    if (text[i] != U'[') {
      ++i;
      continue;
    }
    const std::size_t close = text.find(U']', i + 1);
    if (close == std::u32string_view::npos || close == i + 1 || close + 1 >= text.size() || text[close + 1] != U'(') {
      ++i;
      continue;
    }
    const std::size_t paren = text.find(U')', close + 2);
    if (paren == std::u32string_view::npos) {
      ++i;
      continue;
    }
    const std::size_t base = pp.text.size();
    pp.text += text.substr(last_end, i - last_end);
    split_words(pp.text, base, pp.text.size(), pp.word_spans);
    const std::u32string_view f = text.substr(close + 2, paren - close - 2);
    std::optional<Feature> feat;
    const std::size_t sign = (!f.empty() && (f[0] == U'-' || f[0] == U'+')) ? 1 : 0;
    if (is_digits(f.substr(sign))) {
      double v = 0;
      for (char32_t c : f.substr(sign)) v = v * 10 + (c - U'0');
      feat = Feature{Feature::kStress, (!f.empty() && f[0] == U'-') ? -v : v, {}};
    } else if (f == U"0.5" || f == U"+0.5") {
      feat = Feature{Feature::kStress, 0.5, {}};
    } else if (f == U"-0.5") {
      feat = Feature{Feature::kStress, -0.5, {}};
    } else if (f.size() > 1 && f[0] == U'/' && f.back() == U'/') {
      std::u32string v(f.substr(1));
      while (!v.empty() && v.back() == U'/') v.pop_back();
      feat = Feature{Feature::kPhonemes, 0, v};   // '/' prefix already removed (v.lstrip('/') later)
    } else if (f.size() > 1 && f[0] == U'#' && f.back() == U'#') {
      std::u32string v(f.substr(1));
      while (!v.empty() && v.back() == U'#') v.pop_back();
      feat = Feature{Feature::kNumFlags, 0, v};
    }
    if (feat) pp.features.push_back({pp.word_spans.size(), *feat});
    const std::size_t link_start = pp.text.size();
    pp.text += text.substr(i + 1, close - i - 1);
    pp.word_spans.push_back({link_start, pp.text.size()});
    last_end = paren + 1;
    i = paren + 1;
  }
  if (last_end < text.size()) {
    const std::size_t base = pp.text.size();
    pp.text += text.substr(last_end);
    split_words(pp.text, base, pp.text.size(), pp.word_spans);
  }
  return pp;
}

// G2P.tokenize: spaCy tokens -> MTokens, then apply the link features through the character alignment.
std::vector<MToken> to_mtokens(const std::vector<SpacyToken>& doc, const Preprocessed& pp) {
  std::vector<MToken> out;
  out.reserve(doc.size());
  for (const auto& t : doc) {
    MToken m;
    m.text = t.text;
    m.tag = t.tag;
    m.whitespace = t.whitespace;
    out.push_back(std::move(m));
  }
  if (pp.features.empty()) return out;
  // spacy.training.Alignment.from_strings(words, spacy_words).y2x.data: for every spaCy token in order, the indices
  // of the whitespace words it overlaps (by character position).
  std::vector<std::size_t> data;
  std::size_t pos = 0;
  for (const auto& t : doc) {
    const std::size_t s = pos, e = pos + t.text.size();
    pos = e + t.whitespace.size();
    for (std::size_t k = 0; k < pp.word_spans.size(); ++k)
      if (pp.word_spans[k].first < e && s < pp.word_spans[k].second) data.push_back(k);
  }
  for (const auto& [k, f] : pp.features) {
    std::size_t i = 0;
    for (std::size_t j = 0; j < data.size(); ++j) {
      if (data[j] != k) continue;
      const std::size_t idx = i++;
      if (j >= out.size()) continue;
      MToken& m = out[j];
      if (f.kind == Feature::kStress) {
        m.stress = f.stress;
      } else if (f.kind == Feature::kPhonemes) {
        m.is_head = idx == 0;
        m.phonemes = idx == 0 ? f.value : std::u32string();
      } else {
        m.num_flags = uni::to_utf8(f.value);
      }
    }
  }
  return out;
}

std::vector<MToken> fold_left(std::vector<MToken> tokens) {
  std::vector<MToken> result;
  result.reserve(tokens.size());
  const std::optional<std::u32string> unk = std::u32string();
  for (auto& tk : tokens) {
    if (!result.empty() && !tk.is_head) {
      MToken pair[2] = {std::move(result.back()), std::move(tk)};
      result.back() = merge_tokens(pair, 2, unk);
    } else {
      result.push_back(std::move(tk));
    }
  }
  return result;
}

// ---------------------------------------------------------------------------------------------- retokenize
struct Word {
  bool is_list = false;
  std::vector<MToken> toks;
};

bool punct_tag(const std::string& t) {
  return t == "." || t == "," || t == "-LRB-" || t == "-RRB-" || t == "``" || t == "\"\"" || t == "''" || t == ":" ||
         t == "$" || t == "#" || t == "NFP";
}
const char32_t* punct_tag_phonemes(const std::string& t) {
  if (t == "-LRB-") return U"(";
  if (t == "-RRB-") return U")";
  if (t == "``") return U"“";
  if (t == "\"\"" || t == "''") return U"”";
  return nullptr;
}
bool currency_symbol(std::u32string_view t) { return t == U"$" || t == U"£" || t == U"€"; }

std::vector<Word> retokenize(std::vector<MToken>& tokens) {
  std::vector<Word> words;
  std::optional<std::u32string> currency;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    MToken& token = tokens[i];
    std::vector<MToken> tks;
    if (!token.alias && !token.phonemes) {
      for (auto& t : subtokenize(token.text)) {
        MToken s;
        s.text = std::move(t);
        s.tag = token.tag;
        s.num_flags = token.num_flags;
        s.stress = token.stress;
        tks.push_back(std::move(s));
      }
    }
    if (tks.empty()) tks.push_back(token);
    tks.back().whitespace = token.whitespace;
    for (std::size_t j = 0; j < tks.size(); ++j) {
      MToken& tk = tks[j];
      if (tk.alias || tk.phonemes) {
      } else if (tk.tag == "$" && currency_symbol(tk.text)) {
        currency = tk.text;
        tk.phonemes = std::u32string();
      } else if (tk.tag == ":" && (tk.text == U"-" || tk.text == U"–")) {
        tk.phonemes = std::u32string(U"—");
      } else if (punct_tag(tk.tag) && !std::all_of(tk.text.begin(), tk.text.end(), [](char32_t c) {
                   const char32_t l = uni::to_lower(c);
                   return l >= 97 && l <= 122;
                 })) {
        if (const char32_t* p = punct_tag_phonemes(tk.tag)) {
          tk.phonemes = std::u32string(p);
        } else {
          std::u32string ps;
          for (char32_t c : tk.text)
            if (contains(ph::kPuncts, c)) ps.push_back(c);
          tk.phonemes = std::move(ps);
        }
      } else if (currency) {
        if (tk.tag != "CD") currency.reset();
        else if (j + 1 == tks.size() && (i + 1 == tokens.size() || tokens[i + 1].tag != "CD")) tk.currency = currency;
      } else if (j > 0 && j + 1 < tks.size() && tk.text == U"2" && !tks[j - 1].text.empty() &&
                 !tks[j + 1].text.empty() && uni::is_alpha(tks[j - 1].text.back()) &&
                 uni::is_alpha(tks[j + 1].text.front())) {
        tk.alias = std::u32string(U"to");
      }
      if (tk.alias || tk.phonemes) {
        words.push_back({false, {tk}});
      } else if (!words.empty() && words.back().is_list && words.back().toks.back().whitespace.empty()) {
        tk.is_head = false;
        words.back().toks.push_back(tk);
      } else {
        const bool ws = !tk.whitespace.empty();
        words.push_back({!ws, {tk}});
      }
    }
  }
  for (auto& w : words)
    if (w.is_list && w.toks.size() == 1) w.is_list = false;
  return words;
}

// ---------------------------------------------------------------------------------------------- resolution
TokenContext token_context(const TokenContext& ctx, const PS& ps, const MToken& token) {
  std::optional<bool> vowel = ctx.future_vowel;
  if (ps && !ps->empty()) {
    for (char32_t c : *ps) {
      const bool v = ph::is_vowel(c), k = contains(ph::kConsonants, c), p = contains(ph::kNonQuotePuncts, c);
      if (v || k || p) {
        vowel = p ? std::optional<bool>() : std::optional<bool>(v);
        break;
      }
    }
  }
  TokenContext out;
  out.future_vowel = vowel;
  out.future_to = token.text == U"to" || token.text == U"To" || (token.text == U"TO" && (token.tag == "TO" || token.tag == "IN"));
  return out;
}

bool all_junk(std::u32string_view t) {
  for (char32_t c : t)
    if (!contains(ph::kSubtokenJunks, c)) return false;
  return true;
}

void resolve_tokens(std::vector<MToken>& tokens) {
  std::u32string text;
  for (std::size_t k = 0; k + 1 < tokens.size(); ++k) text += tokens[k].text + tokens[k].whitespace;
  text += tokens.back().text;
  bool prespace = text.find(U' ') != std::u32string::npos || text.find(U'/') != std::u32string::npos;
  if (!prespace) {
    std::set<int> kinds;
    for (char32_t c : text) {
      if (contains(ph::kSubtokenJunks, c)) continue;
      kinds.insert(uni::is_alpha(c) ? 0 : uni::is_ascii_digit(c) ? 1 : 2);
    }
    prespace = kinds.size() > 1;
  }
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    MToken& tk = tokens[i];
    if (!tk.phonemes) {
      if (i == tokens.size() - 1 && tk.text.size() == 1 && contains(ph::kNonQuotePuncts, tk.text[0]))
        tk.phonemes = tk.text;
      else if (all_junk(tk.text))
        tk.phonemes = std::u32string();
    } else if (i > 0) {
      tk.prespace = prespace;
    }
  }
  if (prespace) return;
  struct Idx {
    bool primary;
    int weight;
    std::size_t i;
    bool operator<(const Idx& o) const {
      if (primary != o.primary) return primary < o.primary;
      if (weight != o.weight) return weight < o.weight;
      return i < o.i;
    }
  };
  std::vector<Idx> indices;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const PS& p = tokens[i].phonemes;
    if (p && !p->empty()) indices.push_back({contains(*p, ph::kPrimary), stress_weight(*p), i});
  }
  if (indices.size() == 2 && tokens[indices[0].i].text.size() == 1) {
    PS& p = tokens[indices[1].i].phonemes;
    p = apply_stress(p, -0.5);
    return;
  }
  std::size_t primaries = 0;
  for (const auto& x : indices) primaries += x.primary ? 1 : 0;
  if (indices.size() < 2 || primaries <= (indices.size() + 1) / 2) return;
  std::sort(indices.begin(), indices.end());
  indices.resize(indices.size() / 2);
  for (const auto& x : indices) tokens[x.i].phonemes = apply_stress(tokens[x.i].phonemes, -0.5);
}

PS call_fallback(const WordFallback& fallback, const MToken& tk, bool british) {
  if (!fallback) return std::nullopt;
  return uni::from_utf8(fallback(uni::to_utf8(tk.text), british));
}

std::vector<MToken> run_g2p(const Lexicon& lex, std::vector<MToken> tokens, const WordFallback& fallback) {
  const bool british = lex.british();
  tokens = fold_left(std::move(tokens));
  std::vector<Word> words = retokenize(tokens);
  TokenContext ctx;
  for (std::size_t wi = words.size(); wi-- > 0;) {
    Word& word = words[wi];
    if (!word.is_list) {
      MToken& w = word.toks[0];
      if (!w.phonemes) w.phonemes = lex.call(lex_token(w), ctx);
      if (!w.phonemes && fallback) w.phonemes = call_fallback(fallback, w, british);
      ctx = token_context(ctx, w.phonemes, w);
      continue;
    }
    std::vector<MToken>& w = word.toks;
    std::size_t left = 0, right = w.size();
    bool should_fallback = false;
    while (left < right) {
      bool blocked = false;
      for (std::size_t k = left; k < right; ++k)
        if (w[k].alias || w[k].phonemes) blocked = true;
      PS ps;
      MToken tk;
      if (!blocked) {
        tk = merge_tokens(w.data() + left, right - left, std::nullopt);
        ps = lex.call(lex_token(tk), ctx);
      }
      if (ps) {
        w[left].phonemes = ps;
        for (std::size_t k = left + 1; k < right; ++k) w[k].phonemes = std::u32string();
        ctx = token_context(ctx, ps, tk);
        right = left;
        left = 0;
      } else if (left + 1 < right) {
        ++left;
      } else {
        --right;
        MToken& t = w[right];
        if (!t.phonemes) {
          if (all_junk(t.text)) {
            t.phonemes = std::u32string();
          } else if (fallback) {
            should_fallback = true;
            break;
          }
        }
        left = 0;
      }
    }
    if (should_fallback) {
      const MToken tk = merge_tokens(w.data(), w.size(), std::nullopt);
      w[0].phonemes = call_fallback(fallback, tk, british);
      for (std::size_t k = 1; k < w.size(); ++k) w[k].phonemes = std::u32string();
    } else {
      resolve_tokens(w);
    }
  }
  std::vector<MToken> out;
  out.reserve(words.size());
  const std::optional<std::u32string> unk = std::u32string();
  for (auto& w : words) {
    if (w.is_list) out.push_back(merge_tokens(w.toks.data(), w.toks.size(), unk));
    else out.push_back(std::move(w.toks[0]));
  }
  for (auto& tk : out) {   // version != '2.0'
    if (tk.phonemes && !tk.phonemes->empty()) {
      std::replace(tk.phonemes->begin(), tk.phonemes->end(), U'ɾ', U'T');
      std::replace(tk.phonemes->begin(), tk.phonemes->end(), U'ʔ', U't');
    }
  }
  return out;
}

// ---------------------------------------------------------------------------------------------- en_tokenize
std::u32string strip(std::u32string_view s) {
  std::size_t a = 0, b = s.size();
  while (a < b && uni::is_space(s[a])) ++a;
  while (b > a && uni::is_space(s[b - 1])) --b;
  return std::u32string(s.substr(a, b - a));
}

std::u32string tokens_to_ps(const std::vector<const MToken*>& tks, std::size_t from, std::size_t to) {
  std::u32string s;
  for (std::size_t k = from; k < to; ++k) {
    if (tks[k]->phonemes) s += *tks[k]->phonemes;
    if (!tks[k]->whitespace.empty()) s.push_back(U' ');
  }
  return strip(s);
}

std::size_t waterfall_last(const std::vector<const MToken*>& tks, std::size_t next_count) {
  static const std::u32string_view kWaterfall[] = {U"!.?…", U":;", U",—"};
  static const std::u32string_view kBumps[] = {U")", U"”"};
  for (auto w : kWaterfall) {
    std::optional<std::size_t> z;
    for (std::size_t i = tks.size(); i-- > 0;) {
      const PS& p = tks[i]->phonemes;
      if (p && p->size() == 1 && contains(w, (*p)[0])) {
        z = i;
        break;
      }
    }
    if (!z) continue;
    std::size_t zz = *z + 1;
    if (zz < tks.size()) {
      const PS& p = tks[zz]->phonemes;
      if (p && (*p == kBumps[0] || *p == kBumps[1])) ++zz;
    }
    if (next_count - tokens_to_ps(tks, 0, zz).size() <= 510) return zz;
  }
  return tks.size();
}

std::vector<std::string> en_tokenize(std::vector<MToken>& tokens) {
  std::vector<std::string> chunks;
  std::vector<const MToken*> tks;
  std::size_t pcount = 0;
  for (auto& t : tokens) {
    if (!t.phonemes) t.phonemes = std::u32string();
    std::u32string next_ps = *t.phonemes + (t.whitespace.empty() ? U"" : U" ");
    std::u32string trimmed = next_ps;
    while (!trimmed.empty() && uni::is_space(trimmed.back())) trimmed.pop_back();
    const std::size_t next_pcount = pcount + trimmed.size();
    if (next_pcount > 510) {
      const std::size_t z = waterfall_last(tks, next_pcount);
      const std::u32string ps = tokens_to_ps(tks, 0, z);
      if (!ps.empty()) chunks.push_back(uni::to_utf8(ps));
      tks.erase(tks.begin(), tks.begin() + static_cast<std::ptrdiff_t>(z));
      pcount = tokens_to_ps(tks, 0, tks.size()).size();
      if (tks.empty()) {
        std::size_t a = 0;
        while (a < next_ps.size() && uni::is_space(next_ps[a])) ++a;
        next_ps.erase(0, a);
      }
    }
    tks.push_back(&t);
    pcount += next_ps.size();
  }
  if (!tks.empty()) {
    const std::u32string ps = tokens_to_ps(tks, 0, tks.size());
    if (!ps.empty()) chunks.push_back(uni::to_utf8(ps));
  }
  return chunks;
}

std::string join_chunks(const std::vector<std::string>& chunks) {
  std::string out;
  for (const auto& c : chunks) {
    if (!out.empty()) out.push_back(' ');
    out += c;
  }
  return out;
}

}  // namespace

// ---------------------------------------------------------------------------------------------- EnglishG2P
struct EnglishG2P::Impl {
  std::wstring dir;
  struct Dialect {
    Lexicon lex;
    std::once_flag once;
    bool ok = false;
    std::string error;
  };
  mutable Dialect us, gb;

  const Lexicon* get(bool british, std::string* error) const {
    Dialect& d = british ? gb : us;
    try {
      std::call_once(d.once, [&] {
        try {
          d.ok = d.lex.load(dir, british, d.error);
        } catch (const std::exception& e) {
          d.ok = false;
          d.error = e.what();
        }
      });
    } catch (...) {
      if (error) *error = "lexicon load failed";
      return nullptr;
    }
    if (!d.ok) {
      if (error) *error = d.error;
      return nullptr;
    }
    return &d.lex;
  }

  std::vector<std::string> chunks_from_doc(const std::vector<SpacyToken>& doc, const Preprocessed& pp, bool british,
                                           const WordFallback& fallback) const {
    const Lexicon* lex = get(british, nullptr);
    if (!lex || doc.empty()) return {};
    std::vector<MToken> out = run_g2p(*lex, to_mtokens(doc, pp), fallback);
    return en_tokenize(out);
  }
};

EnglishG2P::EnglishG2P() : impl_(std::make_unique<Impl>()) {}
EnglishG2P::~EnglishG2P() = default;

bool EnglishG2P::load(const std::wstring& lexicon_dir, std::string& error, Preload preload) {
  try {
    impl_ = std::make_unique<Impl>();
    impl_->dir = lexicon_dir;
    if ((preload == Preload::us || preload == Preload::both) && !impl_->get(false, &error)) return false;
    if ((preload == Preload::gb || preload == Preload::both) && !impl_->get(true, &error)) return false;
    return true;
  } catch (const std::exception& e) {
    error = e.what();
    return false;
  } catch (...) {
    error = "unknown error";
    return false;
  }
}

bool EnglishG2P::ensure_loaded(bool british, std::string& error) const {
  try {
    return impl_->get(british, &error) != nullptr;
  } catch (...) {
    error = "unknown error";
    return false;
  }
}

std::vector<std::string> EnglishG2P::phonemize_chunks(std::string_view text_utf8, bool british,
                                                      const WordFallback& fallback) const {
  try {
    const Preprocessed pp = preprocess(uni::from_utf8(text_utf8));
    std::vector<SpacyToken> doc = spacy_tokenize(pp.text);
    guess_tags(doc, TaggerOptions{}, impl_->get(british, nullptr));
    return impl_->chunks_from_doc(doc, pp, british, fallback);
  } catch (...) {
    return {};
  }
}

std::string EnglishG2P::phonemize(std::string_view text_utf8, bool british, const WordFallback& fallback) const {
  try {
    return join_chunks(phonemize_chunks(text_utf8, british, fallback));
  } catch (...) {
    return {};
  }
}

std::vector<std::string> EnglishG2P::phonemize_tokens(const std::vector<Token>& tokens, bool british,
                                                      const WordFallback& fallback) const {
  try {
    std::vector<SpacyToken> doc;
    doc.reserve(tokens.size());
    for (const auto& t : tokens) doc.push_back({uni::from_utf8(t.text), t.tag, uni::from_utf8(t.whitespace)});
    return impl_->chunks_from_doc(doc, Preprocessed{}, british, fallback);
  } catch (...) {
    return {};
  }
}

std::vector<EnglishG2P::Token> EnglishG2P::tokenize(std::string_view text_utf8, bool british, bool tag_heuristics) const {
  std::vector<Token> out;
  try {
    const Preprocessed pp = preprocess(uni::from_utf8(text_utf8));
    std::vector<SpacyToken> doc = spacy_tokenize(pp.text);
    TaggerOptions opt;
    opt.heuristics = tag_heuristics;
    guess_tags(doc, opt, impl_->get(british, nullptr));
    for (const auto& t : doc) out.push_back({uni::to_utf8(t.text), t.tag, uni::to_utf8(t.whitespace)});
  } catch (...) {
    out.clear();
  }
  return out;
}

std::size_t EnglishG2P::memory_bytes() const {
  std::size_t n = 0;
  // only count dialects that are already loaded; do not trigger a load
  for (auto* d : {&impl_->us, &impl_->gb})
    if (d->ok) n += d->lex.memory_bytes();
  return n;
}

}  // namespace kokoro_sapi::g2p_en
