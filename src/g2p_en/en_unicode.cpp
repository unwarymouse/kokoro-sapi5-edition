#include "en_unicode.h"

#include <algorithm>
#include <iterator>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace kokoro_sapi::g2p_en::uni {
namespace {
struct CatRange {
  char32_t first, last;
  std::uint8_t cat;
};
struct CaseMap {
  char32_t from, to;
};
#include "unicode_tables.inc"

const CatRange* find_range(char32_t c) {
  auto it = std::upper_bound(std::begin(kCatRanges), std::end(kCatRanges), c,
                             [](char32_t v, const CatRange& r) { return v < r.first; });
  if (it == std::begin(kCatRanges)) return nullptr;
  --it;
  return c <= it->last ? &*it : nullptr;
}

char32_t map_case(const CaseMap* first, const CaseMap* last, char32_t c) {
  auto it = std::lower_bound(first, last, c, [](const CaseMap& m, char32_t v) { return m.from < v; });
  return it != last && it->from == c ? it->to : c;
}
}  // namespace

std::u32string from_utf8(std::string_view s) {
  std::u32string out;
  out.reserve(s.size());
  const auto* p = reinterpret_cast<const unsigned char*>(s.data());
  const std::size_t n = s.size();
  std::size_t i = 0;
  while (i < n) {
    const unsigned char b = p[i];
    if (b < 0x80) {
      out.push_back(b);
      ++i;
      continue;
    }
    int len = 0;
    char32_t cp = 0;
    if ((b & 0xE0) == 0xC0) { len = 2; cp = b & 0x1F; }
    else if ((b & 0xF0) == 0xE0) { len = 3; cp = b & 0x0F; }
    else if ((b & 0xF8) == 0xF0) { len = 4; cp = b & 0x07; }
    bool ok = len > 0 && i + len <= n;
    for (int k = 1; ok && k < len; ++k) {
      if ((p[i + k] & 0xC0) != 0x80) ok = false;
      else cp = (cp << 6) | (p[i + k] & 0x3F);
    }
    if (ok && ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
               (cp >= 0xD800 && cp <= 0xDFFF)))
      ok = false;
    if (!ok) {
      out.push_back(0xFFFD);
      ++i;
      continue;
    }
    out.push_back(cp);
    i += len;
  }
  return out;
}

std::string to_utf8(char32_t c) {
  std::string out;
  if (c < 0x80) {
    out.push_back(static_cast<char>(c));
  } else if (c < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (c >> 6)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
  } else if (c < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (c >> 12)));
    out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (c >> 18)));
    out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
  }
  return out;
}

std::string to_utf8(std::u32string_view s) {
  std::string out;
  out.reserve(s.size() + s.size() / 2);
  for (char32_t c : s) {
    if (c < 0x80) out.push_back(static_cast<char>(c));
    else out += to_utf8(c);
  }
  return out;
}

Cat category(char32_t c) {
  const CatRange* r = find_range(c);
  return r ? static_cast<Cat>(r->cat) : kNone;
}

bool is_space(char32_t c) {
  if (c < 0x80) return c == ' ' || (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x1F);
  return std::find(std::begin(kSpaces), std::end(kSpaces), c) != std::end(kSpaces);
}

char32_t to_lower(char32_t c) {
  if (c < 0x80) return (c >= 'A' && c <= 'Z') ? c + 32 : c;
  return map_case(std::begin(kLowerMap), std::end(kLowerMap), c);
}
char32_t to_upper(char32_t c) {
  if (c < 0x80) return (c >= 'a' && c <= 'z') ? c - 32 : c;
  return map_case(std::begin(kUpperMap), std::end(kUpperMap), c);
}

std::u32string lower(std::u32string_view s) {
  std::u32string out(s);
  for (auto& c : out) c = to_lower(c);
  return out;
}
std::u32string upper(std::u32string_view s) {
  std::u32string out(s);
  for (auto& c : out) c = to_upper(c);
  return out;
}
std::u32string capitalize(std::u32string_view s) {
  std::u32string out = lower(s);
  if (!out.empty()) out[0] = to_upper(s[0]);
  return out;
}

bool is_alpha_str(std::u32string_view s) {
  if (s.empty()) return false;
  for (char32_t c : s)
    if (!is_alpha(c)) return false;
  return true;
}

int digit_value(char32_t c) {
  if (c < 0x80) return is_ascii_digit(c) ? static_cast<int>(c - '0') : -1;
  const CatRange* r = find_range(c);
  if (!r || r->cat != kNd) return -1;
  return static_cast<int>((c - r->first) % 10);
}

std::u32string nfkc(std::u32string_view s) {
  bool ascii = true;
  for (char32_t c : s)
    if (c >= 0x80) { ascii = false; break; }
  if (ascii) return std::u32string(s);
  std::wstring w;
  w.reserve(s.size() + 4);
  for (char32_t c : s) {
    if (c >= 0x10000) {
      const char32_t v = c - 0x10000;
      w.push_back(static_cast<wchar_t>(0xD800 + (v >> 10)));
      w.push_back(static_cast<wchar_t>(0xDC00 + (v & 0x3FF)));
    } else {
      w.push_back(static_cast<wchar_t>(c));
    }
  }
  int need = NormalizeString(NormalizationKC, w.data(), static_cast<int>(w.size()), nullptr, 0);
  if (need <= 0) return std::u32string(s);
  std::wstring out;
  for (int attempt = 0; attempt < 4; ++attempt) {
    out.resize(static_cast<std::size_t>(need));
    const int got = NormalizeString(NormalizationKC, w.data(), static_cast<int>(w.size()), out.data(), need);
    if (got > 0) {
      out.resize(static_cast<std::size_t>(got));
      std::u32string r;
      r.reserve(out.size());
      for (std::size_t i = 0; i < out.size(); ++i) {
        const wchar_t u = out[i];
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < out.size() && out[i + 1] >= 0xDC00 && out[i + 1] <= 0xDFFF) {
          r.push_back(0x10000 + ((static_cast<char32_t>(u) - 0xD800) << 10) + (out[i + 1] - 0xDC00));
          ++i;
        } else {
          r.push_back(u);
        }
      }
      return r;
    }
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) break;
    need = -got;
    if (need <= 0) break;
  }
  return std::u32string(s);
}

}  // namespace kokoro_sapi::g2p_en::uni
