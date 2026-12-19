#pragma once
#include <string>
#include <vector>
#include "voice_catalogue.h"

namespace kokoro_sapi::settings {

// One row of the Voice tab's list: a voice of the catalogue (voice_catalogue.h) with its labels for people.
struct ListedVoice {
    VoiceInfo info;
    std::wstring language_label;   // "English (United States)", or the raw tag when Windows does not know it
    std::wstring gender_label;     // "Female" / "Male"
    std::wstring quality_label;    // the grade ("A", "C+"), "Added" for a voice the user added, "\u2014" (an em dash) for another without one
};

// Every voice of the catalogue, sorted by language label, then name.
std::vector<ListedVoice> list_voices(const VoiceCatalogue& catalogue);
// The list's columns, in order; sort_voices orders by one of them (then by language, then by name), stably.
enum class VoiceColumn { name, language, gender, quality };
void sort_voices(std::vector<ListedVoice>& voices, VoiceColumn column, bool ascending);
// "en-GB" -> "English (United Kingdom)" through GetLocaleInfoEx(LOCALE_SLOCALIZEDDISPLAYNAME); unknown -> the tag.
std::wstring language_label(const std::string& tag);
std::wstring gender_label(const std::string& gender);   // "female" -> "Female", "male" -> "Male", else the text
std::wstring quality_label(const std::string& grade);   // "" -> an em dash, else the grade
// Test voice's sentence in the voice's language ("es-ES" -> a Spanish one), English for a language without one.
const std::wstring& sample_sentence(const std::string& language);
// Whether `text` is one of sample_sentence's sentences (the user has not typed one of their own).
bool is_sample_sentence(const std::wstring& text);

} // namespace kokoro_sapi::settings
