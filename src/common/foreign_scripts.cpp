// Letters of a script an English voice cannot read are named once (spec 3.4e): foreign_scripts.h.
#include "foreign_scripts.h"

#include <windows.h>

#include "text_rules.h"

namespace kokoro_sapi {
namespace {

// What a run of one letter becomes: the script's name and "letter", or the letter as written (eSpeak NG names it).
enum class Single { Named, Stays };
struct Script { const wchar_t* name; Single single; };
constexpr Script kScripts[] = {
    {L"Japanese", Single::Named},   // 0: kana
    {L"Chinese", Single::Named},    // 1: Han and bopomofo; one script with kana (same_script)
    {L"Thai", Single::Named},       {L"Lao", Single::Named},     {L"Tibetan", Single::Named},  {L"Burmese", Single::Named},
    {L"Khmer", Single::Named},      {L"Ethiopic", Single::Named}, {L"Syriac", Single::Named},  {L"Thaana", Single::Named},
    {L"Odia", Single::Named},       {L"Telugu", Single::Named},  {L"Mongolian", Single::Named},
    {L"Hebrew", Single::Stays},     {L"Arabic", Single::Stays},  {L"Cyrillic", Single::Stays}, {L"Greek", Single::Stays},
};
constexpr int kKana = 0, kHan = 1;
constexpr int kThai = 2, kLao = 3, kTibetan = 4, kBurmese = 5, kKhmer = 6, kEthiopic = 7, kSyriac = 8, kThaana = 9, kOdia = 10,
              kTelugu = 11, kMongolian = 12, kHebrew = 13, kArabic = 14, kCyrillic = 15, kGreek = 16;

// The code ranges of the scripts, in ascending order.
struct ScriptRange { char32_t first, last; int script; };
constexpr ScriptRange kRanges[] = {
    {0x0370, 0x03FF, kGreek},     {0x0400, 0x052F, kCyrillic},  {0x0590, 0x05FF, kHebrew},    {0x0600, 0x06FF, kArabic},
    {0x0700, 0x074F, kSyriac},    {0x0750, 0x077F, kArabic},    {0x0780, 0x07BF, kThaana},    {0x0B00, 0x0B7F, kOdia},
    {0x0C00, 0x0C7F, kTelugu},    {0x0E00, 0x0E7F, kThai},      {0x0E80, 0x0EFF, kLao},       {0x0F00, 0x0FFF, kTibetan},
    {0x1000, 0x109F, kBurmese},   {0x1200, 0x139F, kEthiopic},  {0x1780, 0x17FF, kKhmer},     {0x1800, 0x18AF, kMongolian},
    {0x1F00, 0x1FFF, kGreek},     {0x3005, 0x3007, kHan},       {0x3040, 0x30FF, kKana},      {0x3100, 0x312F, kHan},
    {0x31A0, 0x31BF, kHan},       {0x31F0, 0x31FF, kKana},      {0x3400, 0x4DBF, kHan},       {0x4E00, 0x9FFF, kHan},
    {0xF900, 0xFAFF, kHan},       {0xFB1D, 0xFB4F, kHebrew},    {0xFB50, 0xFDFF, kArabic},    {0xFE70, 0xFEFF, kArabic},
    {0xFF66, 0xFF9F, kKana},      {0x1B000, 0x1B16F, kKana},    {0x20000, 0x3FFFF, kHan},
};
constexpr char32_t kFirstScriptCode = 0x0370;
constexpr char32_t kFirstRomanNumeral = 0x2160, kLastRomanNumeral = 0x217F;   // I to M (1 to 12, 50, 100, 500, 1000), then the small forms
constexpr int kRomanValues[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 50, 100, 500, 1000};

// A combining mark, a joiner or a variation selector (VS1 to VS16, or VS17 to VS256, the ideographic variation
// selectors that follow a Han letter): it belongs to the letter before it and is no letter itself.
bool is_mark(char32_t cp) {
    if (cp >= 0xE0100 && cp <= 0xE01EF) return true;
    if (cp < 0x0300 || cp > 0xFFFF) return false;
    if (cp == 0x200C || cp == 0x200D || (cp >= 0xFE00 && cp <= 0xFE0F)) return true;
    const auto c = static_cast<wchar_t>(cp);
    WORD type = 0;
    return GetStringTypeW(CT_CTYPE3, &c, 1, &type) && (type & (C3_NONSPACING | C3_VOWELMARK)) != 0;
}

// The script of a letter or mark; -1 for anything else. The ranges are whole blocks, and besides letters and marks
// they hold digits of their own (Arabic-Indic, Thai, Lao, Tibetan, Burmese, Odia, Telugu), which eSpeak NG reads as
// numbers, punctuation (the Greek question mark U+037E, the Hebrew geresh U+05F3, the Arabic comma and question mark,
// the katakana middle dot U+30FB, the Ethiopic and Tibetan full stops), symbols (the baht and riel signs U+0E3F and
// U+17DB, the Greek tonos U+0384) and, at the end of the Arabic presentation block, U+FEFF (the byte order mark):
// those belong to no script, so they are left as written. A code point newer than Windows' character table has no
// class at all and is taken for a letter, as is a spacing vowel sign, which Windows classes as nothing but defined
// (U+0C02, U+103C).
int script_of(char32_t cp) {
    if (cp < kFirstScriptCode) return -1;
    for (const ScriptRange& r : kRanges) {
        if (cp < r.first) return -1;
        if (cp <= r.last) {
            if (cp <= 0xFFFF && !is_mark(cp)) {
                const auto c = static_cast<wchar_t>(cp);
                WORD type1 = 0, type3 = 0;
                GetStringTypeW(CT_CTYPE1, &c, 1, &type1);
                GetStringTypeW(CT_CTYPE3, &c, 1, &type3);
                if ((type1 & (C1_DIGIT | C1_SPACE | C1_PUNCT | C1_CNTRL)) != 0 || (type3 & C3_SYMBOL) != 0) return -1;
            }
            return r.script;
        }
    }
    return -1;
}

bool same_script(int a, int b) { return a == b || (a <= kHan && b <= kHan); }   // kana and Han are one

char32_t code_point_at(std::wstring_view t, size_t i, size_t& length) {
    const wchar_t c = t[i];
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < t.size() && t[i + 1] >= 0xDC00 && t[i + 1] <= 0xDFFF) {
        length = 2;
        return 0x10000 + ((static_cast<char32_t>(c) - 0xD800) << 10) + (static_cast<char32_t>(t[i + 1]) - 0xDC00);
    }
    length = 1;
    return c;
}

// A letter of a script that is not listed (Latin, Hangul, Devanagari): it ends a run. Beyond U+FFFF, where Windows
// classes nothing, no code point is one.
bool is_other_letter(char32_t cp) {
    if (cp > 0xFFFF) return false;
    const auto c = static_cast<wchar_t>(cp);
    if (c < 0x80) return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
    WORD type = 0;
    return GetStringTypeW(CT_CTYPE1, &c, 1, &type) && (type & C1_ALPHA) != 0 && !is_mark(cp);
}

bool is_roman_numeral(char32_t cp) { return cp >= kFirstRomanNumeral && cp <= kLastRomanNumeral; }

// `words` with one space before them when a letter or digit ends the output so far, and one after them when a letter
// or digit follows in the text.
void append_spaced(std::wstring& out, std::wstring_view words, std::wstring_view text, size_t next) {
    if (!out.empty() && is_letter_or_digit(out.back())) out += L' ';
    out += words;
    if (next < text.size() && is_letter_or_digit(text[next])) out += L' ';
}

} // namespace

std::wstring name_foreign_scripts(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] < kFirstScriptCode) {   // before every script and numeral listed here: copied as a run
            size_t j = i + 1;
            while (j < text.size() && text[j] < kFirstScriptCode) ++j;
            out.append(text, i, j - i);
            i = j;
            continue;
        }
        size_t length = 0;
        const char32_t cp = code_point_at(text, i, length);
        if (is_roman_numeral(cp)) {
            append_spaced(out, std::to_wstring(kRomanValues[(cp - kFirstRomanNumeral) % 16]), text, i + length);
            i += length;
            continue;
        }
        const int script = script_of(cp);
        if (script < 0) {
            out.append(text, i, length);
            i += length;
            continue;
        }
        // The run: up to the last letter of the script before a letter of another one, a numeral or the end.
        size_t end = i, letters = 0, adjacent = 0, most_adjacent = 0;
        bool kana = false, after_letter = false;
        for (size_t j = i; j < text.size();) {
            const char32_t c = code_point_at(text, j, length);
            const int s = script_of(c);
            if (s >= 0 && same_script(s, script)) {
                kana = kana || s == kKana;
                if (!is_mark(c)) {
                    ++letters;
                    if (++adjacent > most_adjacent) most_adjacent = adjacent;
                }
                end = j + length;
                after_letter = true;
            } else if (is_mark(c)) {
                if (after_letter) end = j + length;   // a mark from outside the script's block, on the letter before it
            } else if (s >= 0 || is_roman_numeral(c) || is_other_letter(c)) {
                break;
            } else {
                adjacent = 0;
                after_letter = false;
            }
            j += length;
        }
        if (letters == 0) letters = 1;   // marks alone
        const Script& named = kScripts[script <= kHan ? (kana ? kKana : kHan) : script];
        if (named.single == Single::Stays && most_adjacent < 2) {
            out.append(text, i, end - i);   // single letters, which eSpeak NG names
        } else {
            append_spaced(out, std::wstring(named.name) + (letters == 1 ? L" letter" : L" letters"), text, end);
        }
        i = end;
    }
    return out;
}

} // namespace kokoro_sapi
