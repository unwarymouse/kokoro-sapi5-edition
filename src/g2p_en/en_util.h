#pragma once
// Small string helpers and misaki's phoneme character sets.
#include <algorithm>
#include <string>
#include <string_view>

namespace kokoro_sapi::g2p_en {

inline bool contains(std::u32string_view s, char32_t c) { return s.find(c) != std::u32string_view::npos; }
inline bool ends_with(std::u32string_view s, std::u32string_view suf) {
  return s.size() >= suf.size() && s.substr(s.size() - suf.size()) == suf;
}
inline bool starts_with(std::u32string_view s, std::u32string_view pre) {
  return s.size() >= pre.size() && s.substr(0, pre.size()) == pre;
}
inline void erase_all(std::u32string& s, char32_t c) { s.erase(std::remove(s.begin(), s.end(), c), s.end()); }
inline void replace_all(std::u32string& s, std::u32string_view from, std::u32string_view to) {
  if (from.empty()) return;
  std::size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::u32string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
}

namespace ph {
inline constexpr char32_t kPrimary = U'ˈ';     // U+02C8
inline constexpr char32_t kSecondary = U'ˌ';   // U+02CC
inline constexpr std::u32string_view kStresses = U"ˌˈ";
inline constexpr std::u32string_view kVowels = U"AIOQWYaiuæɑɒɔəɛɜɪʊʌᵻ";
inline constexpr std::u32string_view kConsonants = U"bdfhjklmnpstvwzðŋɡɹɾʃʒʤʧθ";
inline constexpr std::u32string_view kUsTaus = U"AIOWYiuæɑəɛɪɹʊʌ";
inline constexpr std::u32string_view kDiphthongs = U"AIOQWYʤʧ";
inline constexpr std::u32string_view kPuncts = U";:,.!?—…\"“”";
inline constexpr std::u32string_view kNonQuotePuncts = U";:,.!?—…";
inline constexpr std::u32string_view kSubtokenJunks = U"',-._‘’/";
inline bool is_vowel(char32_t c) { return contains(kVowels, c); }
inline bool is_diphthong(char32_t c) { return contains(kDiphthongs, c); }
}  // namespace ph

}  // namespace kokoro_sapi::g2p_en
