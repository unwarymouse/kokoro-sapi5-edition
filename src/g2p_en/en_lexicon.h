#pragma once
// Port of misaki 0.9.4 en.Lexicon (gold + silver dictionaries, special cases, -s/-ed/-ing stemming, NNP spelling,
// numbers, capitalisation stress).
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace kokoro_sapi::g2p_en {

using PS = std::optional<std::u32string>;   // Python `str | None`
using Stress = std::optional<double>;        // Python `float | int | None`

// misaki TokenContext
struct TokenContext {
  std::optional<bool> future_vowel;
  bool future_to = false;
};

// The subset of misaki's MToken (+ its `_` underscore attributes) the lexicon reads.
struct LexToken {
  std::u32string text;
  std::string tag;                       // spaCy fine-grained PTB tag; empty = None
  std::optional<std::u32string> alias;
  std::optional<std::u32string> currency;
  Stress stress;
  std::string num_flags;
  bool is_head = true;
};

// One misaki JSON dictionary (after Lexicon.grow_dictionary). Values are either a phoneme string or a POS-keyed
// table whose values may be null.
class LexDict {
 public:
  struct PosItem {
    std::string tag;
    bool has_value;
    std::uint32_t off, len;
  };
  struct Value {
    bool is_pos = false;
    std::uint32_t off = 0, len = 0;   // phoneme string (is_pos == false) or range in pos_items_ (is_pos == true)
  };

  bool load_file(const std::wstring& path, std::string& error);
  const Value* find(std::u32string_view word) const;
  const Value* find_utf8(std::string_view word) const;
  std::u32string_view str(std::uint32_t off, std::uint32_t len) const { return {arena_.data() + off, len}; }
  const PosItem* pos_begin(const Value& v) const { return pos_items_.data() + v.off; }
  const PosItem* pos_end(const Value& v) const { return pos_items_.data() + v.off + v.len; }
  std::size_t size() const { return map_.size(); }
  std::size_t memory_bytes() const;

 private:
  std::string keys_;                         // UTF-8 key bytes (original + grown)
  std::u32string arena_;                     // phoneme strings
  std::vector<PosItem> pos_items_;
  std::unordered_map<std::string_view, Value> map_;
};

class Lexicon {
 public:
  bool load(const std::wstring& dir, bool british, std::string& error);
  bool british() const { return british_; }
  std::size_t entries() const { return golds_.size() + silvers_.size(); }
  std::size_t memory_bytes() const { return golds_.memory_bytes() + silvers_.memory_bytes(); }

  // Lexicon.__call__
  PS call(const LexToken& tk, const TokenContext& ctx) const;

  // Individual rules, public for unit tests. `tag` empty = None.
  PS get_word(const std::u32string& word, const std::string& tag, Stress stress, const TokenContext* ctx) const;
  PS lookup(std::u32string word, std::string tag, Stress stress, const TokenContext* ctx) const;
  PS get_special_case(const std::u32string& word, const std::string& tag, Stress stress, const TokenContext* ctx) const;
  PS get_NNP(std::u32string_view word) const;
  PS stem_s(const std::u32string& word, const std::string& tag, Stress stress, const TokenContext* ctx) const;
  PS stem_ed(const std::u32string& word, const std::string& tag, Stress stress, const TokenContext* ctx) const;
  PS stem_ing(const std::u32string& word, const std::string& tag, Stress stress, const TokenContext* ctx) const;
  bool is_known(const std::u32string& word, const std::string& tag) const;
  PS get_number(std::u32string word, const std::optional<std::u32string>& currency, bool is_head,
                const std::string& num_flags) const;
  PS suffix_s(const PS& stem) const;    // Lexicon._s
  PS suffix_ed(const PS& stem) const;   // Lexicon._ed
  PS suffix_ing(const PS& stem) const;  // Lexicon._ing
  static bool is_number(std::u32string_view word, bool is_head);

  bool in_golds(std::u32string_view w) const { return golds_.find(w) != nullptr; }
  bool in_silvers(std::u32string_view w) const { return silvers_.find(w) != nullptr; }

 private:
  std::u32string gold_string(std::string_view word, std::string_view key = {}) const;
  PS append_currency(const PS& ps, const std::optional<std::u32string>& currency) const;

  bool british_ = false;
  LexDict golds_, silvers_;
};

// misaki apply_stress / stress_weight
std::u32string apply_stress(std::u32string ps, Stress stress);
PS apply_stress(const PS& ps, Stress stress);
int stress_weight(std::u32string_view ps);

// Minimal num2words (lang EN, num2words 0.5.14) used by Lexicon.get_number. Words are ASCII.
namespace num2words {
std::string cardinal(long long n);
std::string ordinal(long long n);
std::string year(long long n);
// num2words(float(s)) for a decimal string "123.450" (no sign, no commas); false if it cannot be represented.
bool decimal(std::string_view s, std::string& out);
}  // namespace num2words

}  // namespace kokoro_sapi::g2p_en
