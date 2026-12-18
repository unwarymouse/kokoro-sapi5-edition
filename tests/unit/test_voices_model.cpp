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
    CHECK(alex->quality_label == L"Not graded");
}

TEST_CASE("labels") {
    CHECK(language_label("en-GB").find(L"English") != std::wstring::npos);
    CHECK(language_label("en-GB") != language_label("en-US"));
    CHECK(language_label("hi-IN").size() > 5);
    CHECK(language_label("xx-YY") == L"xx-YY");
    CHECK(language_label("") == L"");
    CHECK(gender_label("female") == L"Female");
    CHECK(gender_label("male") == L"Male");
    CHECK(quality_label("") == L"Not graded");
    CHECK(quality_label("C+") == L"C+");
}
