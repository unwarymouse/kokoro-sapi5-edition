// The voices the settings window lists (spec 3.3): the voice catalogue, with labels for people.
#include "voices_model.h"
#include <windows.h>
#include <algorithm>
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
} // namespace

std::vector<ListedVoice> list_voices(const VoiceCatalogue& catalogue) {
    std::vector<ListedVoice> out;
    out.reserve(catalogue.voices.size());
    for (const VoiceInfo& v : catalogue.voices)
        out.push_back(ListedVoice{v, language_label(v.language), gender_label(v.gender), quality_label(v.grade)});
    std::stable_sort(out.begin(), out.end(), [](const ListedVoice& a, const ListedVoice& b) {
        const int by_language = compare_text(a.language_label, b.language_label);
        if (by_language != CSTR_EQUAL) return by_language == CSTR_LESS_THAN;
        return compare_text(a.info.name, b.info.name) == CSTR_LESS_THAN;
    });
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

std::wstring quality_label(const std::string& grade) { return grade.empty() ? L"Not graded" : to_utf16(grade); }

} // namespace kokoro_sapi::settings
