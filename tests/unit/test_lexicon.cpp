#include <doctest.h>
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include "lexicon.h"
#include "paths.h"

using namespace kokoro_sapi;

namespace {
std::wstring test_lexicon_path() {
    const auto dir = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests";
    std::filesystem::create_directories(dir);
    return (dir / L"lexicon.json").wstring();
}

std::string read_all(const std::wstring& path) {
    std::ifstream in(std::filesystem::path(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_all(const std::wstring& path, const std::string& text) {
    std::ofstream(std::filesystem::path(path), std::ios::binary | std::ios::trunc) << text;
}

TextRules custom_rules() {
    TextRules r;
    r.replacements = {{L"NVDA", L"N V D A", true}, {L"café", L"caffay", false}};
    r.censor_enabled = false;
    r.censor_replacement = L"beep";
    r.censor_words = {L"darn", L"heck"};
    r.links = LinkMode::Skip;
    r.numbers = false;
    r.symbol_repeats = false;
    r.symbols = false;
    r.repeated_letters = false;
    r.long_words = false;
    r.long_word_limit = 35;
    r.bias = L"military";
    return r;
}
} // namespace

TEST_CASE("the lexicon lives in %LOCALAPPDATA%\\Kokoro TTS") {
    CHECK(lexicon_path() == join_path(join_path(local_app_data_dir(), L"Kokoro TTS"), L"lexicon.json"));
}

TEST_CASE("lexicon round trip") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    REQUIRE_MESSAGE(save_lexicon(path, custom_rules(), err), err);
    TextRules back;
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK(back == custom_rules());
    const std::string text = read_all(path);
    CHECK(text.find("\"version\": 1") != std::string::npos);
    CHECK(text.find("\"links\": \"skip\"") != std::string::npos);
    CHECK(text.find("\"from\": \"caf\xC3\xA9\"") != std::string::npos);   // UTF-8 in the file
    CHECK(text.find("\"version\"") < text.find("\"replacements\""));     // the spec's key order
    CHECK(text.find("\"censor\"") < text.find("\"links\""));
}

TEST_CASE("the symbols flag sits next to numbers, round-trips, and is on when the file does not say") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    TextRules off;
    off.symbols = false;
    REQUIRE_MESSAGE(save_lexicon(path, off, err), err);
    const std::string text = read_all(path);
    CHECK(text.find("\"symbols\": false") != std::string::npos);
    CHECK(text.find("\"numbers\": true") < text.find("\"symbols\""));   // right after "numbers"
    TextRules back;
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK_FALSE(back.symbols);
    CHECK(back == off);
    write_all(path, "{ \"version\": 1, \"links\": \"link\", \"numbers\": false }");   // a 1.0 file: no "symbols" key
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK(back.symbols);
    CHECK_FALSE(back.numbers);
    write_all(path, "{ \"symbols\": \"no\" }");   // the wrong type keeps the default
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK(back.symbols);
    DeleteFileW(path.c_str());
}

TEST_CASE("the 1.2 keys follow symbols, round-trip, are on / on / 20 when the file does not say, and the limit is clamped") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    REQUIRE_MESSAGE(save_lexicon(path, custom_rules(), err), err);
    const std::string text = read_all(path);
    CHECK(text.find("\"symbols\": false,\n  \"repeated_letters\": false,\n  \"long_words\": false,\n  \"long_word_limit\": 35,\n") !=
          std::string::npos);   // right after "symbols" (the 1.3 "bias" follows them)
    TextRules back;
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK_FALSE(back.repeated_letters);
    CHECK_FALSE(back.long_words);
    CHECK(back.long_word_limit == 35);
    write_all(path, "{ \"version\": 1, \"links\": \"link\", \"numbers\": false, \"symbols\": false }");   // a 1.1 file: no 1.2 keys
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK(back.repeated_letters);
    CHECK(back.long_words);
    CHECK(back.long_word_limit == 20);
    CHECK_FALSE(back.symbols);
    const std::pair<const char*, unsigned> limits[] = {
        {"5", 10}, {"10", 10}, {"100", 100}, {"1000", 100}, {"-5", 10}, {"18446744073709551615", 100}, {"0", 10},
        {"\"20\"", 20}, {"\"35\"", 20}, {"35.5", 20}, {"true", 20}, {"null", 20}, {"[35]", 20}, {"57", 57}};
    for (const auto& [value, expected] : limits) {
        write_all(path, std::string("{ \"long_word_limit\": ") + value + ", \"repeated_letters\": 0, \"long_words\": \"no\" }");
        REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
        CHECK_MESSAGE(back.long_word_limit == expected, value);   // integers clamped to 10..100; anything else: 20
        CHECK(back.repeated_letters);                               // wrong types keep the defaults
        CHECK(back.long_words);
    }
    DeleteFileW(path.c_str());
}

TEST_CASE("the 1.3 bias follows long_word_limit, round-trips, is common when the file does not say or names no bias, and is lower case") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    CHECK(TextRules{}.bias == L"common");
    TextRules medical;
    medical.bias = L"medical";
    REQUIRE_MESSAGE(save_lexicon(path, medical, err), err);
    const std::string text = read_all(path);
    CHECK(text.find("\"long_word_limit\": 20,\n  \"bias\": \"medical\"\n}") != std::string::npos);   // the last key of the file
    TextRules back;
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK(back.bias == L"medical");
    CHECK(back == medical);
    const std::pair<const char*, const wchar_t*> names[] = {
        {"", L"common"}, {", \"bias\": \"Medical\"", L"medical"}, {", \"bias\": \"MILITARY\"", L"military"}, {", \"bias\": \"none\"", L"none"},
        {", \"bias\": \"nonsense\"", L"common"}, {", \"bias\": 3", L"common"}, {", \"bias\": null", L"common"}, {", \"bias\": [\"medical\"]", L"common"}};
    for (const auto& [entry, expected] : names) {
        write_all(path, std::string("{ \"version\": 1, \"links\": \"link\"") + entry + " }");   // a 1.2 file has no "bias"
        REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
        CHECK_MESSAGE(back.bias == expected, entry);
        CHECK(back.links == LinkMode::Link);
    }
    TextRules odd;
    odd.bias = L"Engineering";   // what the window never writes: the file gets the name in lower case
    REQUIRE_MESSAGE(save_lexicon(path, odd, err), err);
    CHECK(read_all(path).find("\"bias\": \"engineering\"") != std::string::npos);
    DeleteFileW(path.c_str());
}

TEST_CASE("the 1.6 roman_numerals switch follows numbers, round-trips, and is on when the file does not say") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    CHECK(TextRules{}.roman_numerals);
    TextRules off;
    off.roman_numerals = false;
    REQUIRE_MESSAGE(save_lexicon(path, off, err), err);
    const std::string text = read_all(path);
    CHECK(text.find("\"numbers\": true,\n  \"foreign_scripts\": true,\n  \"roman_numerals\": false,\n  \"symbol_repeats\"") != std::string::npos);   // after "numbers" and "foreign_scripts"
    TextRules back;
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK_FALSE(back.roman_numerals);
    CHECK(back == off);
    CHECK_FALSE(back == TextRules{});   // the switch takes part in ==, which the settings window uses to see a change
    REQUIRE_MESSAGE(save_lexicon(path, TextRules{}, err), err);
    CHECK(read_all(path).find("\"roman_numerals\": true") != std::string::npos);
    const std::pair<const char*, bool> files[] = {
        {"{ \"version\": 1, \"links\": \"link\", \"bias\": \"medical\" }", true},   // a 1.5 file: no "roman_numerals"
        {"{ \"roman_numerals\": false }", false}, {"{ \"roman_numerals\": true }", true},
        {"{ \"roman_numerals\": \"no\" }", true}, {"{ \"roman_numerals\": 0 }", true}, {"{ \"roman_numerals\": null }", true}};
    for (const auto& [file, expected] : files) {
        write_all(path, file);
        REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
        CHECK_MESSAGE(back.roman_numerals == expected, file);   // wrong types keep the default
    }
    DeleteFileW(path.c_str());
}

TEST_CASE("the 1.7 foreign_scripts switch follows numbers, round-trips, and is on when the file does not say") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    CHECK(TextRules{}.foreign_scripts);
    TextRules off;
    off.foreign_scripts = false;
    REQUIRE_MESSAGE(save_lexicon(path, off, err), err);
    CHECK(read_all(path).find("\"numbers\": true,\n  \"foreign_scripts\": false,\n  \"roman_numerals\": true,") != std::string::npos);
    TextRules back;
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK_FALSE(back.foreign_scripts);
    CHECK(back == off);
    CHECK_FALSE(back == TextRules{});   // the switch takes part in ==, which the settings window uses to see a change
    const std::pair<const char*, bool> files[] = {
        {"{ \"version\": 1, \"roman_numerals\": false, \"symbol_repeats\": false }", true},   // a 1.6 file: no "foreign_scripts"
        {"{ \"foreign_scripts\": false }", false}, {"{ \"foreign_scripts\": true }", true},
        {"{ \"foreign_scripts\": \"no\" }", true}, {"{ \"foreign_scripts\": 0 }", true}, {"{ \"foreign_scripts\": null }", true}};
    for (const auto& [file, expected] : files) {
        write_all(path, file);
        REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
        CHECK_MESSAGE(back.foreign_scripts == expected, file);   // wrong types keep the default
    }
    DeleteFileW(path.c_str());
}

TEST_CASE("the 1.6 symbol_repeats switch comes before symbols, round-trips, and is on when the file does not say") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    CHECK(TextRules{}.symbol_repeats);
    TextRules off;
    off.symbol_repeats = false;
    REQUIRE_MESSAGE(save_lexicon(path, off, err), err);
    const std::string text = read_all(path);
    CHECK(text.find("\"roman_numerals\": true,\n  \"symbol_repeats\": false,\n  \"symbols\": true,") != std::string::npos);   // the rules' order
    TextRules back;
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK_FALSE(back.symbol_repeats);
    CHECK(back == off);
    CHECK_FALSE(back == TextRules{});   // the switch takes part in ==, which the settings window uses to see a change
    REQUIRE_MESSAGE(save_lexicon(path, TextRules{}, err), err);
    CHECK(read_all(path).find("\"symbol_repeats\": true") != std::string::npos);
    const std::pair<const char*, bool> files[] = {
        {"{ \"version\": 1, \"links\": \"link\", \"roman_numerals\": false }", true},   // a 1.5 or early 1.6 file: no "symbol_repeats"
        {"{ \"symbol_repeats\": false }", false}, {"{ \"symbol_repeats\": true }", true},
        {"{ \"symbol_repeats\": \"no\" }", true}, {"{ \"symbol_repeats\": 0 }", true}, {"{ \"symbol_repeats\": null }", true}};
    for (const auto& [file, expected] : files) {
        write_all(path, file);
        REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
        CHECK_MESSAGE(back.symbol_repeats == expected, file);   // wrong types keep the default
    }
    DeleteFileW(path.c_str());
}

TEST_CASE("default rules write the default censor list out and read back as TextRules{}") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    REQUIRE_MESSAGE(save_lexicon(path, TextRules{}, err), err);
    const std::string text = read_all(path);
    CHECK(text.find("\"words\"") != std::string::npos);
    CHECK(text.find("\"shit\"") != std::string::npos);
    TextRules back = custom_rules();   // load replaces everything
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    CHECK(back == TextRules{});
    CHECK(back.censor_words.empty());
}

TEST_CASE("missing, malformed and partial lexicon files") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    DeleteFileW(path.c_str());
    TextRules back = custom_rules();
    CHECK(load_lexicon(path, back, err));
    CHECK(back == TextRules{});
    write_all(path, "{");
    back = custom_rules();
    err.clear();
    CHECK_FALSE(load_lexicon(path, back, err));
    CHECK_FALSE(err.empty());
    CHECK(back == TextRules{});
    write_all(path, "[1, 2]");   // JSON, but not an object
    CHECK_FALSE(load_lexicon(path, back, err));
    // Unknown keys, wrong types and incomplete entries: what can be read is, the rest keeps its default.
    write_all(path, "\xEF\xBB\xBF{ // a hand-edited file\n \"future\": 1, \"links\": \"full\", \"numbers\": \"yes\","
                    " \"replacements\": [ {\"from\": \"a\", \"to\": \"b\"}, {\"to\": \"no from\"}, 7, {\"from\": \"\", \"to\": \"x\"} ],"
                    " \"censor\": { \"enabled\": false, \"words\": [\"darn\", 3, \"\"] } }");
    REQUIRE_MESSAGE(load_lexicon(path, back, err), err);
    TextRules expected;
    expected.links = LinkMode::Full;
    expected.replacements = {{L"a", L"b", true}};
    expected.censor_enabled = false;
    expected.censor_words = {L"darn"};
    CHECK(back == expected);
    DeleteFileW(path.c_str());
}

// Another program may hold the file for a moment (a virus scanner, a backup), its last-write time unchanged.
TEST_CASE("LexiconCache reads a file it could not open once it can") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    REQUIRE_MESSAGE(save_lexicon(path, custom_rules(), err), err);
    const HANDLE held = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(held != INVALID_HANDLE_VALUE);
    LexiconCache cache(path);
    std::string problem;
    CHECK(cache.current(problem) == TextRules{});
    CHECK_FALSE(problem.empty());
    problem.clear();
    CHECK(cache.current(problem) == TextRules{});
    CHECK(problem.empty());   // said once
    CloseHandle(held);
    CHECK(cache.current(problem) == custom_rules());
    CHECK(problem.empty());
    DeleteFileW(path.c_str());
}

TEST_CASE("save_lexicon waits for a reader to close the file") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    REQUIRE_MESSAGE(save_lexicon(path, TextRules{}, err), err);
    const HANDLE held = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);   // as the engine opens it
    REQUIRE(held != INVALID_HANDLE_VALUE);
    std::thread reader([held] { Sleep(50); CloseHandle(held); });
    CHECK_MESSAGE(save_lexicon(path, custom_rules(), err), err);
    reader.join();
    TextRules back;
    CHECK(load_lexicon(path, back, err));
    CHECK(back == custom_rules());
    DeleteFileW(path.c_str());
}

TEST_CASE("LexiconCache follows the file") {
    const std::wstring path = test_lexicon_path();
    std::string err;
    REQUIRE_MESSAGE(save_lexicon(path, custom_rules(), err), err);
    LexiconCache cache(path);
    std::string problem;
    CHECK(cache.current(problem) == custom_rules());
    CHECK(cache.current(problem) == custom_rules());
    Sleep(20);   // so the last-write time differs
    TextRules changed = custom_rules();
    changed.links = LinkMode::Full;
    REQUIRE_MESSAGE(save_lexicon(path, changed, err), err);
    CHECK(cache.current(problem) == changed);
    CHECK(problem.empty());
    Sleep(20);
    write_all(path, "{");   // malformed: the rules in use stay, and the caller hears of it once
    CHECK(cache.current(problem) == changed);
    CHECK_FALSE(problem.empty());
    problem.clear();
    CHECK(cache.current(problem) == changed);
    CHECK(problem.empty());
    DeleteFileW(path.c_str());   // gone: the defaults
    CHECK(cache.current(problem) == TextRules{});
    REQUIRE_MESSAGE(save_lexicon(path, changed, err), err);   // back again
    CHECK(cache.current(problem) == changed);
    CHECK(problem.empty());
    DeleteFileW(path.c_str());
}

TEST_CASE("save_lexicon keeps a file it cannot read as .bak") {
    const std::wstring path = test_lexicon_path();
    const std::string broken = "{ \"replacements\": [ , ] }";
    { std::ofstream out(path, std::ios::binary); out << broken; }
    std::string err;
    REQUIRE_MESSAGE(save_lexicon(path, custom_rules(), err), err);
    std::ifstream in(path + L".bak", std::ios::binary);
    CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == broken);
    in.close();
    TextRules back;
    CHECK(load_lexicon(path, back, err));
    CHECK(back == custom_rules());
    DeleteFileW((path + L".bak").c_str());
    REQUIRE(save_lexicon(path, custom_rules(), err));
    CHECK_FALSE(file_exists(path + L".bak"));   // a good file needs no copy
    DeleteFileW(path.c_str());
}

TEST_CASE("save_lexicon does not replace a file it cannot read when no .bak can be kept") {
    const std::wstring path = test_lexicon_path(), bak = path + L".bak";
    const std::string broken = "{ \"replacements\": [ , ] }";
    const auto refused = [&] {
        std::string err;
        CHECK_FALSE(save_lexicon(path, custom_rules(), err));
        CHECK(err.find(".bak") != std::string::npos);
        std::ifstream in(path, std::ios::binary);
        CHECK(std::string(std::istreambuf_iterator<char>(in), {}) == broken);
        CHECK_FALSE(file_exists(path + L".tmp"));
    };
    write_all(path, broken);
    write_all(bak, "read-only");
    SetFileAttributesW(bak.c_str(), FILE_ATTRIBUTE_READONLY);
    refused();
    SetFileAttributesW(bak.c_str(), FILE_ATTRIBUTE_NORMAL);
    const HANDLE held = CreateFileW(bak.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    refused();
    CloseHandle(held);
    DeleteFileW(bak.c_str());
    CreateDirectoryW(bak.c_str(), nullptr);
    refused();
    RemoveDirectoryW(bak.c_str());
    std::string err;
    CHECK_MESSAGE(save_lexicon(path, custom_rules(), err), err);
    CHECK(file_exists(bak));
    DeleteFileW(bak.c_str());
    DeleteFileW(path.c_str());
}
