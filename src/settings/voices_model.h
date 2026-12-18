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
    std::wstring quality_label;    // the grade ("A", "C+"), or "Not graded"
};

// Every voice of the catalogue, sorted by language label, then name.
std::vector<ListedVoice> list_voices(const VoiceCatalogue& catalogue);
// "en-GB" -> "English (United Kingdom)" through GetLocaleInfoEx(LOCALE_SLOCALIZEDDISPLAYNAME); unknown -> the tag.
std::wstring language_label(const std::string& tag);
std::wstring gender_label(const std::string& gender);   // "female" -> "Female", "male" -> "Male", else the text
std::wstring quality_label(const std::string& grade);   // "" -> "Not graded", else the grade

} // namespace kokoro_sapi::settings
