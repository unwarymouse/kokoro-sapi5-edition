#include "phonemizer.h"
#include <utility>

namespace kokoro_sapi::host::phonemizer {

std::u32string to_u32(std::string_view s) {
    std::u32string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        char32_t cp = len == 1 ? c : len == 2 ? c & 0x1F : len == 3 ? c & 0x0F : c & 0x07;
        bool ok = len != 0 && i + len <= s.size();
        for (size_t k = 1; ok && k < len; ++k) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            ok = (cc & 0xC0) == 0x80;
            cp = cp << 6 | (cc & 0x3F);
        }
        // Overlong forms, surrogates and values past U+10FFFF are not UTF-8 either.
        ok = ok && !(len == 2 && cp < 0x80) && !(len == 3 && cp < 0x800) && !(len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) &&
             !(cp >= 0xD800 && cp <= 0xDFFF);
        if (!ok) {
            out.push_back(0xFFFD);
            ++i;   // one byte at a time: the next lead byte starts over
            continue;
        }
        out.push_back(cp);
        i += len;
    }
    return out;
}

std::string to_utf8(std::u32string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char32_t cp : text) {
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | cp >> 6));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | cp >> 12));
            out.push_back(static_cast<char>(0x80 | (cp >> 6 & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | cp >> 18));
            out.push_back(static_cast<char>(0x80 | (cp >> 12 & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp >> 6 & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

bool is_py_space(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x20) || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

bool is_mark(char32_t c) {
    static constexpr std::u32string_view kMarks = U";:,.!?¡¿—…\"«»“”(){}[]";
    return kMarks.find(c) != std::u32string_view::npos;
}

std::u32string py_strip(std::u32string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && is_py_space(s[b])) ++b;
    while (e > b && is_py_space(s[e - 1])) --e;
    return std::u32string(s.substr(b, e - b));
}

void replace_all(std::u32string& s, std::u32string_view from, std::u32string_view to) {
    if (from.empty()) return;
    std::u32string out;
    size_t at = 0;
    for (size_t hit; (hit = s.find(from, at)) != std::u32string::npos; at = hit + from.size()) {
        out.append(s, at, hit - at);
        out.append(to);
    }
    if (at == 0) return;   // nothing found
    out.append(s, at, std::u32string::npos);
    s = std::move(out);
}

namespace {
bool starts_with(std::u32string_view s, std::u32string_view p) { return s.substr(0, p.size()) == p; }
bool ends_with(std::u32string_view s, std::u32string_view p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }

// re.finditer(r'(\s*[marks]+\s*)+', text): [begin, end) of each match. A match starts at the first position from
// which whitespace leads to a mark and takes the whole run of whitespace and marks that follows.
std::vector<std::pair<size_t, size_t>> find_marks(const std::u32string& s) {
    std::vector<std::pair<size_t, size_t>> out;
    for (size_t i = 0; i < s.size();) {
        size_t j = i;
        while (j < s.size() && is_py_space(s[j])) ++j;
        if (j < s.size() && is_mark(s[j])) {
            size_t k = j;
            while (k < s.size() && (is_py_space(s[k]) || is_mark(s[k]))) ++k;
            out.emplace_back(i, k);
            i = k;
        } else {
            ++i;
        }
    }
    return out;
}
} // namespace

Preserved preserve(const std::u32string& text) {
    Preserved out;
    const auto matches = find_marks(text);
    if (matches.empty()) {
        if (!text.empty()) out.chunks.push_back(text);   // preserve() drops empty lines
        return out;
    }
    if (matches.size() == 1 && matches[0].first == 0 && matches[0].second == text.size()) {
        out.marks.push_back(Mark{text, 'A'});
        return out;
    }
    for (size_t k = 0; k < matches.size(); ++k) {
        Mark m{text.substr(matches[k].first, matches[k].second - matches[k].first), 'I'};
        if (k == 0 && starts_with(text, m.text)) m.position = 'B';
        else if (k + 1 == matches.size() && ends_with(text, m.text)) m.position = 'E';
        out.marks.push_back(std::move(m));
    }
    // line.split(mark): the text before its first occurrence, and the rest after it
    std::u32string line = text;
    std::vector<std::u32string> pieces;
    for (const Mark& m : out.marks) {
        const size_t at = line.find(m.text);
        if (at == std::u32string::npos) {   // cannot happen; split() would give the whole line and an empty rest
            pieces.push_back(line);
            line.clear();
            continue;
        }
        pieces.push_back(line.substr(0, at));
        line = line.substr(at + m.text.size());
    }
    pieces.push_back(line);
    for (auto& p : pieces) {
        if (!p.empty()) out.chunks.push_back(std::move(p));
    }
    return out;
}

std::vector<std::u32string> restore(std::vector<std::u32string> text, std::vector<Mark> marks) {
    // Every mark of the one line has index 0; pos counts the lines placed (as phonemizer's restore does).
    std::vector<std::u32string> out;
    size_t ti = 0, mi = 0, pos = 0;
    while (ti < text.size() || mi < marks.size()) {
        if (mi == marks.size()) {
            for (; ti < text.size(); ++ti) {
                if (!ends_with(text[ti], U" ")) text[ti] += U' ';
                out.push_back(std::move(text[ti]));
            }
        } else if (ti == text.size()) {
            std::u32string all;
            for (; mi < marks.size(); ++mi) all += marks[mi].text;
            out.push_back(std::move(all));
        } else if (pos == 0) {
            const Mark mark = std::move(marks[mi++]);
            if (ends_with(text[ti], U" ")) text[ti].pop_back();
            const std::u32string_view tail = ends_with(mark.text, U" ") ? U"" : U" ";
            if (mark.position == 'B') {
                text[ti] = mark.text + text[ti];
            } else if (mark.position == 'E') {
                out.push_back(text[ti] + mark.text + std::u32string(tail));
                ++ti;
                ++pos;
            } else if (mark.position == 'A') {
                out.push_back(mark.text + std::u32string(tail));
                ++pos;
            } else if (text.size() - ti == 1) {   // 'I' with nothing phonemized after it
                text[ti] += mark.text;
            } else {
                text[ti + 1] = text[ti] + mark.text + text[ti + 1];
                ++ti;
            }
        } else {
            out.push_back(std::move(text[ti++]));
            ++pos;
        }
    }
    return out;
}

std::u32string postprocess_line(std::u32string line, LanguageSwitch mode) {
    line = py_strip(line);
    replace_all(line, U"\n", U" ");
    replace_all(line, U"  ", U" ");
    {   // re.sub(r'_+', '_') then re.sub(r'_ ', ' ')
        std::u32string collapsed;
        for (char32_t c : line) {
            if (c == U'_' && !collapsed.empty() && collapsed.back() == U'_') continue;
            collapsed.push_back(c);
        }
        line = std::move(collapsed);
        replace_all(line, U"_ ", U" ");
    }
    if (mode == LanguageSwitch::remove_flags) {   // re.sub(r'\(.+?\)', '', line): '(' then at least one character up to ')'
        std::u32string kept;
        for (size_t i = 0; i < line.size();) {
            const size_t close = line[i] == U'(' && i + 2 <= line.size() ? line.find(U')', i + 2) : std::u32string::npos;
            if (close != std::u32string::npos) {
                i = close + 1;
            } else {
                kept.push_back(line[i++]);
            }
        }
        line = std::move(kept);
    }
    if (line.empty()) return {};
    std::u32string out;
    for (size_t at = 0;;) {   // line.split(' '), each word stripped, its ties made '^', and a space after each
        const size_t space = line.find(U' ', at);
        std::u32string word = py_strip(std::u32string_view(line).substr(at, space == std::u32string::npos ? std::u32string::npos : space - at));
        replace_all(word, U"\u0361", U"^");
        out += word;
        out += U' ';
        if (space == std::u32string::npos) break;
        at = space + 1;
    }
    return out;
}

std::optional<std::u32string> phonemize(const std::u32string& text, LanguageSwitch mode,
                                        const std::function<std::string(const std::string&)>& espeak) {
    Preserved p = preserve(text);
    std::vector<std::u32string> phonemized;
    phonemized.reserve(p.chunks.size());
    for (const std::u32string& chunk : p.chunks) phonemized.push_back(postprocess_line(to_u32(espeak(to_utf8(chunk))), mode));
    std::vector<std::u32string> lines = restore(std::move(phonemized), std::move(p.marks));
    if (lines.empty()) return std::nullopt;
    return std::move(lines.front());
}

std::u32string misaki_g2p_input(std::u32string text) {
    replace_all(text, U"«", U"\u201C");
    replace_all(text, U"»", U"\u201D");
    replace_all(text, U"(", U"«");
    replace_all(text, U")", U"»");
    return text;
}

std::u32string misaki_g2p_output(std::u32string ps) {
    // EspeakG2P.e2m, in the order sorted(self.e2m.items()) gives (by code point)
    static constexpr std::pair<std::u32string_view, std::u32string_view> kE2M[] = {
        {U"a^ɪ", U"I"}, {U"a^ʊ", U"W"}, {U"d^z", U"ʣ"}, {U"d^ʒ", U"ʤ"}, {U"e^ɪ", U"A"}, {U"o^ʊ", U"O"},
        {U"s^s", U"S"}, {U"t^s", U"ʦ"}, {U"t^ʃ", U"ʧ"}, {U"ɔ^ɪ", U"Y"}, {U"ə^ʊ", U"Q"},
    };
    for (const auto& [from, to] : kE2M) replace_all(ps, from, to);
    replace_all(ps, U"^", U"");
    replace_all(ps, U"-", U"");
    replace_all(ps, U"«", U"(");
    replace_all(ps, U"»", U")");
    return ps;
}

std::u32string misaki_fallback_output(std::u32string ps, bool british) {
    // EspeakFallback.E2M, in the order sorted(..., key=lambda kv: -len(kv[0])) gives: longest first, ties in the
    // order of the dict
    static constexpr std::pair<std::u32string_view, std::u32string_view> kE2M[] = {
        {U"ʔˌn\u0329", U"ʔn"},
        {U"ʔn\u0329", U"ʔn"}, {U"a^ɪ", U"I"}, {U"a^ʊ", U"W"}, {U"d^ʒ", U"ʤ"}, {U"e^ɪ", U"A"}, {U"t^ʃ", U"ʧ"},
        {U"ɔ^ɪ", U"Y"}, {U"ə^l", U"ᵊl"},
        {U"ʲo", U"jo"}, {U"ʲə", U"jə"},
        {U"e", U"A"}, {U"ʲ", U""}, {U"ɚ", U"əɹ"}, {U"r", U"ɹ"}, {U"x", U"k"}, {U"ç", U"k"}, {U"ɐ", U"ə"}, {U"ɬ", U"l"},
        {U"\u0303", U""},
    };
    for (const auto& [from, to] : kE2M) replace_all(ps, from, to);
    {   // re.sub(r'(\S)\u0329', r'ᵊ\1', ps).replace(chr(809), '')
        std::u32string out;
        for (size_t i = 0; i < ps.size();) {
            if (i + 1 < ps.size() && ps[i + 1] == 0x0329 && !is_py_space(ps[i])) {
                out.push_back(U'ᵊ');
                out.push_back(ps[i]);
                i += 2;
            } else {
                out.push_back(ps[i++]);
            }
        }
        ps = std::move(out);
        replace_all(ps, U"\u0329", U"");
    }
    if (british) {
        replace_all(ps, U"e^ə", U"ɛː");
        replace_all(ps, U"iə", U"ɪə");
        replace_all(ps, U"ə^ʊ", U"Q");
    } else {
        replace_all(ps, U"o^ʊ", U"O");
        replace_all(ps, U"ɜːɹ", U"ɜɹ");
        replace_all(ps, U"ɜː", U"ɜɹ");
        replace_all(ps, U"ɪə", U"iə");
        replace_all(ps, U"ː", U"");
    }
    replace_all(ps, U"o", U"ɔ");   // "for espeak < 1.52"
    replace_all(ps, U"ɾ", U"T");   // version != '2.0'
    replace_all(ps, U"ʔ", U"t");
    replace_all(ps, U"^", U"");
    return ps;
}

} // namespace kokoro_sapi::host::phonemizer
