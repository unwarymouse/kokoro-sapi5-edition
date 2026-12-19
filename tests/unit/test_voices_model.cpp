#include <doctest.h>
#include <windows.h>
#include <algorithm>
#include <string>
#include "voices_model.h"

using namespace kokoro_sapi;
using namespace kokoro_sapi::settings;

TEST_CASE("the list shows every catalogue voice, by language label then name") {
    VoiceCatalogue c; std::string err;
    REQUIRE_MESSAGE(load_voice_catalogue(catalogue_path(std::wstring(TEST_REPO_ROOT) + L"\\data"), c, err), err);
    const auto voices = list_voices(c);
    REQUIRE(voices.size() == c.voices.size());
    for (size_t i = 1; i < voices.size(); ++i) {
        const int by_language = CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE, voices[i - 1].language_label.c_str(), -1,
                                                voices[i].language_label.c_str(), -1, nullptr, nullptr, 0);
        CHECK(by_language != CSTR_GREATER_THAN);
        if (by_language == CSTR_EQUAL)
            CHECK(CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE, voices[i - 1].info.name.c_str(), -1,
                                  voices[i].info.name.c_str(), -1, nullptr, nullptr, 0) != CSTR_GREATER_THAN);
    }
    const auto heart = std::find_if(voices.begin(), voices.end(), [](const ListedVoice& v) { return v.info.id == L"af_heart"; });
    REQUIRE(heart != voices.end());
    CHECK(heart->language_label.find(L"English") != std::wstring::npos);
    CHECK(heart->gender_label == L"Female");
    CHECK(heart->quality_label == L"A");
    const auto alex = std::find_if(voices.begin(), voices.end(), [](const ListedVoice& v) { return v.info.id == L"em_alex"; });
    REQUIRE(alex != voices.end());
    CHECK(alex->gender_label == L"Male");
    CHECK(alex->quality_label == L"\u2014");
}

TEST_CASE("labels") {
    CHECK(language_label("en-GB").find(L"English") != std::wstring::npos);
    CHECK(language_label("en-GB") != language_label("en-US"));
    CHECK(language_label("hi-IN").size() > 5);
    CHECK(language_label("xx-YY") == L"xx-YY");
    CHECK(language_label("") == L"");
    CHECK(gender_label("female") == L"Female");
    CHECK(gender_label("male") == L"Male");
    CHECK(quality_label("") == L"\u2014");
    CHECK(quality_label("C+") == L"C+");
}

TEST_CASE("the list sorts by each column, ties by language then name") {
    VoiceCatalogue c; std::string err;
    REQUIRE_MESSAGE(load_voice_catalogue(catalogue_path(std::wstring(TEST_REPO_ROOT) + L"\\data"), c, err), err);
    auto voices = list_voices(c);
    sort_voices(voices, VoiceColumn::quality, true);
    CHECK(voices.front().quality_label == L"A");
    CHECK(voices.back().info.grade.empty());   // the ungraded last
    for (size_t i = 1; i < voices.size(); ++i) {
        const std::string& a = voices[i - 1].info.grade;
        const std::string& b = voices[i].info.grade;
        if (!a.empty() && !b.empty()) CHECK(a[0] <= b[0]);
        if (a.empty()) CHECK(b.empty());
    }
    sort_voices(voices, VoiceColumn::quality, false);
    CHECK(voices.front().info.grade.empty());
    CHECK(voices.back().quality_label == L"A");
    sort_voices(voices, VoiceColumn::name, true);
    for (size_t i = 1; i < voices.size(); ++i)
        CHECK(CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE, voices[i - 1].info.name.c_str(), -1, voices[i].info.name.c_str(), -1,
                              nullptr, nullptr, 0) != CSTR_GREATER_THAN);
    sort_voices(voices, VoiceColumn::language, true);
    const auto first = list_voices(c);
    REQUIRE(voices.size() == first.size());
    for (size_t i = 0; i < voices.size(); ++i) CHECK(voices[i].info.id == first[i].info.id);
}

TEST_CASE("Test voice's sample sentence follows the voice's language") {
    CHECK(sample_sentence("en-US") == sample_sentence("en-GB"));
    CHECK(sample_sentence("en-US").starts_with(L"Hello"));
    CHECK(sample_sentence("es-ES").starts_with(L"Hola"));
    CHECK(sample_sentence("fr-FR").starts_with(L"Bonjour"));
    CHECK(sample_sentence("it-IT").starts_with(L"Ciao"));
    CHECK(sample_sentence("pt-BR").starts_with(L"Ol\u00e1"));
    CHECK(sample_sentence("hi-IN").starts_with(L"\u0928\u092e\u0938\u094d\u0924\u0947"));   // namaste
    CHECK(sample_sentence("ja-JP") == sample_sentence("en-US"));   // a language without one: English
    CHECK(sample_sentence("") == sample_sentence("en-US"));
    for (const char* language : {"en-US", "es-ES", "fr-FR", "it-IT", "pt-BR", "hi-IN"}) CHECK(is_sample_sentence(sample_sentence(language)));
    CHECK_FALSE(is_sample_sentence(L"Hello."));
    CHECK_FALSE(is_sample_sentence(L""));
}
