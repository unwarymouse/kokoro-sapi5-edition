// The voices the settings window lists (spec 3.3): the voice catalogue, with labels for people.
#include "voices_model.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <iterator>
#include <set>
#include "utf.h"

namespace kokoro_sapi::settings {

namespace {
bool iequals(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring ascii_lower(std::wstring s) {
    for (wchar_t& c : s)
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return s;
}

BOOL CALLBACK collect_locale(LPWSTR name, DWORD, LPARAM param) {
    reinterpret_cast<std::set<std::wstring>*>(param)->insert(ascii_lower(name));
    return TRUE;
}

// Every locale name Windows knows, lower case. GetLocaleInfoEx answers any well-formed tag ("Unknown Locale (xx-YY)"),
// so this list is what tells a real language from an unknown code.
const std::set<std::wstring>& known_locales() {
    static const std::set<std::wstring> names = [] {
        std::set<std::wstring> out;
        EnumSystemLocalesEx(collect_locale, LOCALE_ALL, reinterpret_cast<LPARAM>(&out), nullptr);
        return out;
    }();
    return names;
}

int compare_text(const std::wstring& a, const std::wstring& b) {
    return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE, a.c_str(), -1, b.c_str(), -1, nullptr, nullptr, 0);
}

// A grade's rank, best first: "A+" 0, "A" 1, "A-" 2, "B+" 3, ...; no grade (or one that is no grade) after them all.
int grade_rank(const std::string& grade) {
    if (grade.empty() || grade[0] < 'A' || grade[0] > 'Z') return 1000;
    const int modifier = grade.size() > 1 && grade[1] == '+' ? 0 : grade.size() > 1 && grade[1] == '-' ? 2 : 1;
    return (grade[0] - 'A') * 3 + modifier;
}

// -1, 0, 1: `a` before, with, after `b` by `column` alone.
int compare_by(const ListedVoice& a, const ListedVoice& b, VoiceColumn column) {
    const auto of = [](int result) { return result == CSTR_LESS_THAN ? -1 : result == CSTR_GREATER_THAN ? 1 : 0; };
    switch (column) {
        case VoiceColumn::name: return of(compare_text(a.info.name, b.info.name));
        case VoiceColumn::language: return of(compare_text(a.language_label, b.language_label));
        case VoiceColumn::gender: return of(compare_text(a.gender_label, b.gender_label));
        case VoiceColumn::quality: {
            const int ra = grade_rank(a.info.grade), rb = grade_rank(b.info.grade);
            return ra < rb ? -1 : ra > rb ? 1 : 0;
        }
    }
    return 0;
}
} // namespace

void sort_voices(std::vector<ListedVoice>& voices, VoiceColumn column, bool ascending) {
    std::stable_sort(voices.begin(), voices.end(), [column, ascending](const ListedVoice& a, const ListedVoice& b) {
        if (const int by = compare_by(a, b, column)) return ascending ? by < 0 : by > 0;
        if (const int by = compare_by(a, b, VoiceColumn::language)) return by < 0;   // ties: by language, then name, ascending
        return compare_by(a, b, VoiceColumn::name) < 0;
    });
}

std::vector<ListedVoice> list_voices(const VoiceCatalogue& catalogue) {
    std::vector<ListedVoice> out;
    out.reserve(catalogue.voices.size());
    for (const VoiceInfo& v : catalogue.voices)
        out.push_back(ListedVoice{v, language_label(v.language), gender_label(v.gender),
                                  v.added() ? std::wstring(L"Added") : quality_label(v.grade)});
    sort_voices(out, VoiceColumn::language, true);
    return out;
}

std::wstring language_label(const std::string& code) {
    const std::wstring raw = to_utf16(code);
    std::wstring tag = raw;
    std::replace(tag.begin(), tag.end(), L'_', L'-');
    if (tag.empty() || !known_locales().count(ascii_lower(tag))) return raw;
    const int size = GetLocaleInfoEx(tag.c_str(), LOCALE_SLOCALIZEDDISPLAYNAME, nullptr, 0);
    if (size <= 1) return raw;
    std::wstring label(static_cast<size_t>(size), L'\0');
    if (GetLocaleInfoEx(tag.c_str(), LOCALE_SLOCALIZEDDISPLAYNAME, label.data(), size) <= 1) return raw;
    label.resize(static_cast<size_t>(size - 1));
    return iequals(label, raw) || iequals(label, tag) ? raw : label;
}

std::wstring gender_label(const std::string& gender) {
    if (gender == "female") return L"Female";
    if (gender == "male") return L"Male";
    return to_utf16(gender);
}

std::wstring quality_label(const std::string& grade) { return grade.empty() ? std::wstring(L"\u2014") : to_utf16(grade); }

namespace {
struct Sample {
    const char* language;   // a primary language subtag: what the catalogue's tag starts with
    const wchar_t* sentence;
};
// One sentence per language the catalogue's voices speak (the espeak-capable ones), saying the same thing.
const Sample kSamples[] = {
    {"en", L"Hello, I am Kokoro TTS, a free neural voice for Windows."},
    {"es", L"Hola, soy Kokoro TTS, una voz neuronal gratuita para Windows."},
    {"fr", L"Bonjour, je suis Kokoro TTS, une voix neuronale gratuite pour Windows."},
    {"it", L"Ciao, sono Kokoro TTS, una voce neurale gratuita per Windows."},
    {"pt", L"Ol\u00e1, eu sou o Kokoro TTS, uma voz neural gratuita para o Windows."},
    {"hi", L"\u0928\u092e\u0938\u094d\u0924\u0947, \u092e\u0948\u0902 \u0915\u094b\u0915\u094b\u0930\u094b \u091f\u0940\u091f\u0940\u090f\u0938 "
           L"\u0939\u0942\u0901, \u0935\u093f\u0902\u0921\u094b\u091c\u093c \u0915\u0947 \u0932\u093f\u090f \u090f\u0915 "
           L"\u092e\u0941\u092b\u093c\u094d\u0924 \u0928\u094d\u092f\u0942\u0930\u0932 \u0906\u0935\u093e\u091c\u093c\u0964"},
};
} // namespace

const std::wstring& sample_sentence(const std::string& language) {
    static const std::vector<std::wstring> sentences = [] {
        std::vector<std::wstring> out;
        for (const Sample& s : kSamples) out.emplace_back(s.sentence);
        return out;
    }();
    const std::string primary = language.substr(0, language.find_first_of("-_"));
    for (size_t i = 0; i < std::size(kSamples); ++i)
        if (_stricmp(primary.c_str(), kSamples[i].language) == 0) return sentences[i];
    return sentences[0];
}

bool is_sample_sentence(const std::wstring& text) {
    return std::any_of(std::begin(kSamples), std::end(kSamples), [&text](const Sample& s) { return text == s.sentence; });
}

} // namespace kokoro_sapi::settings
