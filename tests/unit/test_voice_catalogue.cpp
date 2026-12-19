#include <doctest.h>
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include "utf.h"
#include "voice_catalogue.h"

using namespace kokoro_sapi;

namespace {
std::wstring shipped() { return catalogue_path(std::wstring(TEST_REPO_ROOT) + L"\\data"); }
}

TEST_CASE("the shipped catalogue: 41 voices, af_heart the default, every field valid") {
    VoiceCatalogue c; std::string err;
    REQUIRE_MESSAGE(load_voice_catalogue(shipped(), c, err), err);
    CHECK(c.voices.size() == 41);
    CHECK(c.default_voice == L"af_heart");
    CHECK(c.default_voice == kDefaultVoiceId);
    CHECK(c.voices.front().id == L"af_heart");
    const std::map<char, std::pair<std::string, std::string>> by_prefix = {
        {'a', {"en-US", "en-us"}}, {'b', {"en-GB", "en-gb"}}, {'e', {"es-ES", "es"}}, {'f', {"fr-FR", "fr-fr"}},
        {'i', {"it-IT", "it"}}, {'p', {"pt-BR", "pt-br"}}, {'h', {"hi-IN", "hi"}}};
    std::map<std::string, int> per_language;
    std::set<std::wstring> ids;
    for (const VoiceInfo& v : c.voices) {
        const std::string id8 = kokoro_sapi::to_utf8(v.id);
        CAPTURE(id8);
        REQUIRE(v.id.size() > 3);
        const char prefix = static_cast<char>(v.id[0]);
        REQUIRE(by_prefix.count(prefix) == 1);
        CHECK(v.language == by_prefix.at(prefix).first);
        CHECK(v.espeak == by_prefix.at(prefix).second);
        CHECK(v.gender == (v.id[1] == L'f' ? "female" : "male"));
        CHECK(v.id[2] == L'_');
        CHECK(!v.name.empty());
        CHECK(ids.insert(v.id).second);
        ++per_language[v.language];
    }
    CHECK(per_language["en-US"] == 20);
    CHECK(per_language["en-GB"] == 8);
    CHECK(per_language["es-ES"] == 3);
    CHECK(per_language["fr-FR"] == 1);
    CHECK(per_language["it-IT"] == 2);
    CHECK(per_language["pt-BR"] == 3);
    CHECK(per_language["hi-IN"] == 4);
    const VoiceInfo* heart = c.find(L"af_heart");
    REQUIRE(heart);
    CHECK(heart->name == L"Heart"); CHECK(heart->grade == "A"); CHECK(heart->english());
    REQUIRE(c.find(L"am_adam")); CHECK(c.find(L"am_adam")->grade == "F+");
    REQUIRE(c.find(L"bf_emma")); CHECK(c.find(L"bf_emma")->language == "en-GB"); CHECK(c.find(L"bf_emma")->english());
    REQUIRE(c.find(L"ef_dora")); CHECK(c.find(L"ef_dora")->grade.empty()); CHECK_FALSE(c.find(L"ef_dora")->english());
    REQUIRE(c.find(L"ff_siwis")); CHECK(c.find(L"ff_siwis")->name == L"Siwis");
    REQUIRE(c.find(L"hm_psi")); CHECK(c.find(L"hm_psi")->espeak == "hi");
    CHECK(c.find(L"AF_HEART") == heart);   // ASCII case does not matter
    CHECK(c.find(L"af_hearts") == nullptr);
    CHECK(c.find(L"") == nullptr);
    CHECK(c.find(L"jf_alpha") == nullptr);   // Japanese and Chinese voices are not shipped
}

TEST_CASE("catalogue paths") {
    CHECK(model_dir_of(L"C:\\Program Files\\Kokoro TTS") == L"C:\\Program Files\\Kokoro TTS\\model");
    CHECK(catalogue_path(L"C:\\x\\model") == L"C:\\x\\model\\voices.json");
}

TEST_CASE("a minimal catalogue; the default falls back on the first voice; other keys are ignored") {
    VoiceCatalogue c; std::string err;
    REQUIRE_MESSAGE(parse_voice_catalogue(R"({"voices":[{"id":"bm_george","name":"George","language":"en-GB","espeak":"en-gb","gender":"male","extra":1}]})", c, err), err);
    REQUIRE(c.voices.size() == 1);
    CHECK(c.default_voice == L"bm_george");
    CHECK(c.voices[0].grade.empty());
}

TEST_CASE("malformed catalogues fail with a message and leave the result alone") {
    VoiceCatalogue c; std::string err;
    REQUIRE(parse_voice_catalogue(R"({"voices":[{"id":"af_heart","name":"Heart","language":"en-US","espeak":"en-us","gender":"female","grade":"A"}]})", c, err));
    const char* bad[] = {
        "{not json",
        "[]",
        R"({"voices":[]})",
        R"({"voices":{}})",
        R"({"voices":[1]})",
        R"({"voices":[{"name":"X","language":"en-US","espeak":"en-us","gender":"male"}]})",                         // no id
        R"({"voices":[{"id":"Bad Id","name":"X","language":"en-US","espeak":"en-us","gender":"male"}]})",           // id characters
        R"({"voices":[{"id":"x","language":"en-US","espeak":"en-us","gender":"male"}]})",                           // no name
        R"({"voices":[{"id":"x","name":"X","espeak":"en-us","gender":"male"}]})",                                   // no language
        R"({"voices":[{"id":"x","name":"X","language":"en-US","gender":"male"}]})",                                 // no espeak
        R"({"voices":[{"id":"x","name":"X","language":"en-US","espeak":"en-us","gender":"other"}]})",              // gender
        R"({"voices":[{"id":"x","name":"X","language":"en-US","espeak":"en-us","gender":"male","grade":3}]})",     // grade type
        R"({"voices":[{"id":"x","name":"X","language":"en-US","espeak":"en-us","gender":"male"},{"id":"x","name":"Y","language":"en-US","espeak":"en-us","gender":"male"}]})",
        R"({"default":"nobody","voices":[{"id":"x","name":"X","language":"en-US","espeak":"en-us","gender":"male"}]})",
    };
    for (const char* text : bad) {
        CAPTURE(text);
        err.clear();
        CHECK_FALSE(parse_voice_catalogue(text, c, err));
        CHECK_FALSE(err.empty());
        CHECK(c.voices.size() == 1);   // untouched
    }
    CHECK_FALSE(load_voice_catalogue(L"C:\\no\\such\\folder\\voices.json", c, err));
    CHECK(err.find("cannot open") != std::string::npos);
}

TEST_CASE("the cache reads a catalogue it could not open once it can") {
    const auto dir = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests" / L"catalogue_held";
    std::filesystem::create_directories(dir);
    const std::wstring path = (dir / L"voices.json").wstring();
    std::filesystem::copy_file(shipped(), path, std::filesystem::copy_options::overwrite_existing);
    const HANDLE held = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(held != INVALID_HANDLE_VALUE);
    VoiceCatalogueCache cache;
    std::string problem;
    CHECK(cache.current(path, problem).empty());
    CHECK_FALSE(problem.empty());
    problem.clear();
    CHECK(cache.current(path, problem).empty());
    CHECK(problem.empty());   // said once
    CloseHandle(held);
    CHECK(cache.current(path, problem).voices.size() == 41);   // its last-write time is the same
    CHECK(problem.empty());
    std::filesystem::remove_all(dir);
}

TEST_CASE("the cache re-reads a changed file and keeps the last good catalogue") {
    const auto dir = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests" / L"catalogue_cache";
    std::filesystem::create_directories(dir);
    const std::wstring path = (dir / L"voices.json").wstring();
    std::filesystem::remove(path);
    VoiceCatalogueCache cache;
    std::string problem;
    CHECK(cache.current(path, problem).empty());
    CHECK(problem.find("cannot open") != std::string::npos);
    problem.clear();
    CHECK(cache.current(path, problem).empty());
    CHECK(problem.empty());   // said once
    { std::ofstream(path, std::ios::binary) << R"({"voices":[{"id":"af_sky","name":"Sky","language":"en-US","espeak":"en-us","gender":"female"}]})"; }
    CHECK(cache.current(path, problem).default_voice == L"af_sky");
    CHECK(problem.empty());
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(2));
    { std::ofstream(path, std::ios::binary | std::ios::app) << "garbage"; }
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(4));
    CHECK(cache.current(path, problem).default_voice == L"af_sky");   // the last good one stays
    CHECK_FALSE(problem.empty());
    problem.clear();
    CHECK(cache.current(shipped(), problem).voices.size() == 41);     // another file: read afresh
    CHECK(problem.empty());
    std::filesystem::remove_all(dir);
}

TEST_CASE("a changed catalogue that is held open is read once it is free") {
    const auto dir = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests" / L"catalogue_held";
    std::filesystem::create_directories(dir);
    const std::wstring path = (dir / L"voices.json").wstring();
    std::filesystem::copy_file(shipped(), path, std::filesystem::copy_options::overwrite_existing);
    VoiceCatalogueCache cache;
    std::string problem;
    CHECK(cache.current(path, problem).voices.size() == 41);
    { std::ofstream(path, std::ios::binary) << R"({"voices":[{"id":"af_sky","name":"Sky","language":"en-US","espeak":"en-us","gender":"female"}]})"; }
    std::filesystem::last_write_time(path, std::filesystem::last_write_time(path) + std::chrono::seconds(4));
    const HANDLE held = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(held != INVALID_HANDLE_VALUE);
    CHECK(cache.current(path, problem).voices.size() == 41);
    CHECK_FALSE(problem.empty());
    problem.clear();
    CHECK(cache.current(path, problem).voices.size() == 41);
    CHECK(problem.empty());   // said once
    CloseHandle(held);
    CHECK(cache.current(path, problem).voices.size() == 1);
    std::filesystem::remove_all(dir);
}
