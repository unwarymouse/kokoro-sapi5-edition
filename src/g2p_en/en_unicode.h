#pragma once
// Unicode helpers of the English G2P. Internally all text is UTF-32 (std::u32string) so that the port of misaki's
// character-level Python string logic stays one code point per element, exactly like Python's str.
#include <cstdint>
#include <string>
#include <string_view>

namespace kokoro_sapi::g2p_en::uni {

std::u32string from_utf8(std::string_view utf8);      // invalid sequences become U+FFFD
std::string to_utf8(std::u32string_view text);
std::string to_utf8(char32_t c);

enum Cat : std::uint8_t { kNone = 0, kLu = 1, kLl = 2, kLt = 3, kLm = 4, kLo = 5, kNd = 6, kSo = 7 };
Cat category(char32_t c);

inline bool is_alpha(char32_t c) {          // Python str.isalpha (L*)
  if (c < 0x80) return (c | 0x20) >= 'a' && (c | 0x20) <= 'z';
  const Cat k = category(c);
  return k >= kLu && k <= kLo;
}
inline bool is_upper(char32_t c) { return c < 0x80 ? (c >= 'A' && c <= 'Z') : category(c) == kLu; }  // \p{Lu}
inline bool is_lower(char32_t c) { return c < 0x80 ? (c >= 'a' && c <= 'z') : category(c) == kLl; }  // \p{Ll}
inline bool is_decimal(char32_t c) { return c < 0x80 ? (c >= '0' && c <= '9') : category(c) == kNd; } // \d (Unicode)
inline bool is_ascii_digit(char32_t c) { return c >= '0' && c <= '9'; }
inline bool is_symbol(char32_t c) { return c >= 0x80 && category(c) == kSo; }
bool is_space(char32_t c);                   // Python str.isspace

char32_t to_lower(char32_t c);               // simple 1:1 mappings (Python's full mappings differ only for a few)
char32_t to_upper(char32_t c);
std::u32string lower(std::u32string_view s);
std::u32string upper(std::u32string_view s);
std::u32string capitalize(std::u32string_view s);   // Python str.capitalize: first upper, rest lower
inline bool is_lower_str(std::u32string_view s) { return lower(s) == s; }   // Python: s == s.lower()
inline bool is_upper_str(std::u32string_view s) { return upper(s) == s; }   // Python: s == s.upper()
bool is_alpha_str(std::u32string_view s);    // Python str.isalpha: non-empty and every char a letter

// Decimal value of a Unicode digit (Nd), or -1.
int digit_value(char32_t c);

// NFKC normalisation (Windows NormalizeString). Returns the input when it is ASCII or normalisation fails.
std::u32string nfkc(std::u32string_view s);

}  // namespace kokoro_sapi::g2p_en::uni
