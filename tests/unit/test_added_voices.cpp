// The voices the user adds: what the catalogue finds in <install>\voices, and Add voice's and Remove voice's file work.
#include <doctest.h>
#include <windows.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>
#include <miniz.h>
#include "added_voices.h"
#include "voice_catalogue.h"
#include "voices_model.h"

using namespace kokoro_sapi;
using namespace kokoro_sapi::settings;
namespace fs = std::filesystem;

namespace {
// A folder of the test's own, deleted at both ends.
struct Scratch {
    fs::path dir;
    explicit Scratch(const wchar_t* name) : dir(fs::temp_directory_path() / L"kokoro_sapi_tests" / name) {
        fs::remove_all(dir);
        fs::create_directories(dir);
    }
    ~Scratch() { std::error_code ec; fs::remove_all(dir, ec); }
};

void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}
std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
size_t entries(const fs::path& dir) { return static_cast<size_t>(std::distance(fs::directory_iterator(dir), fs::directory_iterator())); }

std::wstring zip_of(const fs::path& path, const std::vector<std::pair<std::string, std::string>>& files) {
    mz_zip_archive zip{};
    REQUIRE(mz_zip_writer_init_heap(&zip, 0, 0));
    for (const auto& [name, text] : files) REQUIRE(mz_zip_writer_add_mem(&zip, name.c_str(), text.data(), text.size(), MZ_BEST_SPEED));
    void* data = nullptr;
    size_t size = 0;
    REQUIRE(mz_zip_writer_finalize_heap_archive(&zip, &data, &size));
    std::ofstream(path, std::ios::binary).write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    mz_free(data);
    mz_zip_writer_end(&zip);
    return path.wstring();
}

// As Add voice does it: the staged files held and hashed, then copied.
DWORD install(const fs::path& staged, const fs::path& voices) {
    StagedVoice held;
    std::wstring error;
    if (!held.hold(staged.wstring(), error)) return ERROR_FILE_NOT_FOUND;
    return install_voice(staged.wstring(), held.hashes, voices.wstring());
}

constexpr char kOneVoice[] = R"({"voices":[{"id":"af_sky","name":"Sky","language":"en-US","espeak":"en-us","gender":"female"}]})";
} // namespace

TEST_CASE("an added voice's id gives its language, gender and name") {
    const VoiceInfo v = added_voice(L"am_dagothur_kokoro", L"C:\\x");
    CHECK(v.name == L"Dagothur Kokoro");
    CHECK(v.language == "en-US");
    CHECK(v.espeak == "en-us");
    CHECK(v.gender == "male");
    CHECK(v.added());
    CHECK(added_voice(L"bf_x", L"y").espeak == "en-gb");
    CHECK(added_voice(L"bf_x", L"y").gender == "female");
    CHECK(valid_added_id(L"am_dagothur_kokoro"));
    for (const wchar_t* bad : {L"", L"am_", L"dagothur", L"ax_tom", L"jf_alpha", L"am-tom", L"am_Tom", L"am_..", L"am_a\\b", L".adding-am_tom-1"}) {
        CAPTURE(bad);
        CHECK_FALSE(valid_added_id(bad));
    }
    CHECK_FALSE(valid_added_id(L"am_" + std::wstring(62, L'a')));
    CHECK(added_voices_dir(L"C:\\Program Files\\Kokoro TTS\\model") == L"C:\\Program Files\\Kokoro TTS\\voices");
}

TEST_CASE("the catalogue lists the added voices and sees them come and go") {
    const Scratch s(L"added_catalogue");
    write(s.dir / L"model" / L"voices.json", kOneVoice);
    const std::wstring path = (s.dir / L"model" / L"voices.json").wstring();
    VoiceCatalogueCache cache;
    std::string problem;
    CHECK(cache.current(path, problem).voices.size() == 1);
    const fs::path voice = s.dir / L"voices" / L"am_tom";
    write(voice / L"am_tom.onnx", "model");
    CHECK(cache.current(path, problem).voices.size() == 1);   // half copied: not yet a voice
    write(voice / L"am_tom.bin", "style");
    const VoiceCatalogue c = cache.current(path, problem);
    REQUIRE(c.voices.size() == 2);
    REQUIRE(c.find(L"am_tom") != nullptr);
    CHECK(c.find(L"am_tom")->folder == voice.wstring());
    CHECK_FALSE(c.voices[0].added());
    CHECK(c.default_voice == L"af_sky");
    const auto listed = list_voices(c);
    CHECK(std::count_if(listed.begin(), listed.end(), [](const ListedVoice& v) { return v.quality_label == L"Added"; }) == 1);
    // Kokoro's own ids, other names and loose files are no added voices
    write(s.dir / L"voices" / L"af_sky" / L"af_sky.onnx", "x");
    write(s.dir / L"voices" / L"af_sky" / L"af_sky.bin", "x");
    write(s.dir / L"voices" / L".adding-am_tim-1" / L"am_tim.onnx", "x");
    write(s.dir / L"voices" / L"am_loose.onnx", "x");
    CHECK(cache.current(path, problem).voices.size() == 2);
    fs::remove_all(voice);
    CHECK(cache.current(path, problem).voices.size() == 1);
    CHECK(problem.empty());
}

TEST_CASE("Add voice: the voice in a zip, unpacked, installed, replaced and removed") {
    const Scratch s(L"added_zip");
    const std::wstring zip = zip_of(s.dir / L"voice \u00fc.zip", {{"am_tom/am_tom.onnx", std::string(300000, 'm')}, {"am_tom/am_tom.bin", "style"},
                                                                 {"am_tom/config.json", "{}"}, {"am_tom/am_tom.MODEL_CARD", "card"}});
    std::wstring error;
    REQUIRE(voice_in_zip(zip, error) == L"am_tom");
    const std::atomic<bool> go{false}, cancelled{true};
    const fs::path staging = s.dir / L"staging", voices = s.dir / L"voices";
    fs::create_directories(staging);
    REQUIRE_MESSAGE(unpack_voice(zip, L"am_tom", staging.wstring(), go, error), error.size());
    CHECK(read(staging / L"am_tom" / L"am_tom.onnx") == std::string(300000, 'm'));
    CHECK(entries(staging / L"am_tom") == 3);   // without config.json

    fs::create_directories(voices / L".adding-am_old-1");   // what a crash left
    CHECK(install(staging / L"am_tom", voices) == ERROR_SUCCESS);
    CHECK(read(voices / L"am_tom" / L"am_tom.bin") == "style");
    CHECK(entries(voices) == 1);
    write(staging / L"am_tom" / L"am_tom.bin", "newer");
    CHECK(install(staging / L"am_tom", voices) == ERROR_SUCCESS);
    CHECK(read(voices / L"am_tom" / L"am_tom.bin") == "newer");
    CHECK(entries(voices) == 1);
    fs::remove(staging / L"am_tom" / L"am_tom.bin");   // a copy that fails leaves the voice that was there
    CHECK(install(staging / L"am_tom", voices) == ERROR_FILE_NOT_FOUND);
    CHECK(read(voices / L"am_tom" / L"am_tom.bin") == "newer");
    CHECK(entries(voices) == 1);

    CHECK(remove_voice(L"..", voices.wstring()) == ERROR_INVALID_NAME);
    fs::create_directories(voices / L"am_tom" / L"mine");   // not only a voice's files: left alone
    CHECK(remove_voice(L"am_tom", voices.wstring()) == ERROR_DIR_NOT_EMPTY);
    CHECK(read(voices / L"am_tom" / L"am_tom.bin") == "newer");
    fs::remove(voices / L"am_tom" / L"mine");
    CHECK(remove_voice(L"am_tom", voices.wstring()) == ERROR_SUCCESS);
    CHECK(entries(voices) == 0);
    CHECK(remove_voice(L"am_tom", voices.wstring()) == ERROR_SUCCESS);   // already gone

    // Zipped again on a Mac: each file has a companion of its attributes
    CHECK(voice_in_zip(zip_of(s.dir / L"mac.zip", {{"am_tom/am_tom.onnx", "m"}, {"am_tom/am_tom.bin", "s"}, {"__MACOSX/am_tom/._am_tom.onnx", "x"},
                                                   {"__MACOSX/am_tom/._am_tom.bin", "x"}}), error) == L"am_tom");

    fs::create_directories(s.dir / L"stopped");
    CHECK_FALSE(unpack_voice(zip, L"am_tom", (s.dir / L"stopped").wstring(), cancelled, error));
    CHECK(error.empty());
}

TEST_CASE("Remove voice and a replacement leave the files a linked voice folder leads to") {
    const Scratch s(L"added_link");
    const fs::path voices = s.dir / L"voices", mine = s.dir / L"mine", staged = s.dir / L"staging" / L"am_tom";
    write(staged / L"am_tom.onnx", "new");
    write(staged / L"am_tom.bin", "new");
    write(mine / L"am_tom.onnx", "my model");
    write(mine / L"notes" / L"a.txt", "my notes");
    fs::create_directories(voices);
    const auto junction = [&] {
        return _wsystem((L"mklink /J \"" + (voices / L"am_tom").wstring() + L"\" \"" + mine.wstring() + L"\" >nul").c_str()) == 0;
    };
    REQUIRE(junction());
    CHECK(remove_voice(L"am_tom", voices.wstring()) == ERROR_SUCCESS);
    CHECK(entries(voices) == 0);
    CHECK(read(mine / L"am_tom.onnx") == "my model");
    REQUIRE(junction());
    CHECK(install(staged, voices) == ERROR_SUCCESS);
    CHECK(entries(voices) == 1);
    CHECK(read(voices / L"am_tom" / L"am_tom.onnx") == "new");
    CHECK(read(mine / L"am_tom.onnx") == "my model");
    CHECK(read(mine / L"notes" / L"a.txt") == "my notes");
}

// A folder made by hand can be read-only (Explorer marks one it has customized so).
TEST_CASE("Remove voice and a replacement delete a read-only voice folder") {
    const Scratch s(L"added_read_only");
    const fs::path voices = s.dir / L"voices", staged = s.dir / L"staging" / L"am_tom";
    write(staged / L"am_tom.onnx", "new");
    write(staged / L"am_tom.bin", "new");
    for (const bool remove : {false, true}) {
        write(voices / L"am_tom" / L"am_tom.onnx", "old");
        REQUIRE(SetFileAttributesW((voices / L"am_tom" / L"am_tom.onnx").c_str(), FILE_ATTRIBUTE_READONLY));
        REQUIRE(SetFileAttributesW((voices / L"am_tom").c_str(), FILE_ATTRIBUTE_READONLY));
        CHECK((remove ? remove_voice(L"am_tom", voices.wstring()) : install(staged, voices)) == ERROR_SUCCESS);
        CHECK(entries(voices) == (remove ? 0 : 1));
    }
}

TEST_CASE("a replacement that was cut off: the old voice comes back") {
    const Scratch s(L"added_cut_off");
    const fs::path voices = s.dir / L"voices";
    write(voices / L".replacing-am_tom-123" / L"am_tom.onnx", "old");
    write(voices / L".adding-am_tom-123" / L"am_tom.onnx", "half");
    write(voices / L".replacing-am_tim-123" / L"am_tim.onnx", "old");   // its successor came: only the clean-up is missing
    write(voices / L"am_tim" / L"am_tim.onnx", "new");
    CHECK(remove_voice(L"am_other", voices.wstring()) == ERROR_SUCCESS);
    CHECK(read(voices / L"am_tom" / L"am_tom.onnx") == "old");
    CHECK(read(voices / L"am_tim" / L"am_tim.onnx") == "new");
    CHECK(entries(voices) == 2);
}

TEST_CASE("only the files that were tried are installed") {
    const Scratch s(L"added_swapped");
    const fs::path voices = s.dir / L"voices", staged = s.dir / L"staging" / L"am_tom";
    write(staged / L"am_tom.onnx", "tried");
    write(staged / L"am_tom.bin", "tried");
    std::wstring hashes, error;
    {
        StagedVoice held;
        REQUIRE(held.hold(staged.wstring(), error));
        hashes = held.hashes;
        CHECK_FALSE(MoveFileExW((staged / L"am_tom.onnx").c_str(), (staged / L"x").c_str(), 0));
        CHECK_FALSE(MoveFileExW(staged.c_str(), (s.dir / L"elsewhere").c_str(), 0));
        CHECK_FALSE(DeleteFileW((staged / L"am_tom.bin").c_str()));
    }
    write(staged / L"am_tom.bin", "swapped");
    CHECK(install_voice(staged.wstring(), hashes, voices.wstring()) == ERROR_FILE_INVALID);
    CHECK(install_voice(staged.wstring(), L"", voices.wstring()) == ERROR_INVALID_PARAMETER);
    CHECK(entries(voices) == 0);
    write(staged / L"am_tom.bin", "tried");
    CHECK(install_voice(staged.wstring(), hashes, voices.wstring()) == ERROR_SUCCESS);
}

TEST_CASE("Add voice: zips that hold no usable voice say why") {
    const Scratch s(L"added_bad_zip");
    std::wstring error;
    const auto refused = [&](const std::wstring& zip, const wchar_t* why) {
        error.clear();
        return voice_in_zip(zip, error).empty() && error.find(why) != std::wstring::npos;
    };
    write(s.dir / L"text.zip", "this is no zip");
    CHECK(refused((s.dir / L"text.zip").wstring(), L"no zip file"));
    CHECK(refused((s.dir / L"missing.zip").wstring(), L"could not be opened"));
    CHECK(refused(zip_of(s.dir / L"a.zip", {{"am_tom.onnx", "x"}}), L"no Kokoro voice"));
    CHECK(refused(zip_of(s.dir / L"b.zip", {{"am_tom.onnx", "x"}, {"am_tom.bin", "x"}, {"am_tim.onnx", "x"}, {"am_tim.bin", "x"}}), L"more than one"));
    CHECK(refused(zip_of(s.dir / L"c.zip", {{"tom.onnx", "x"}, {"tom.bin", "x"}}), L"is not one"));
    CHECK(refused(zip_of(s.dir / L"d.zip", {{"x/...onnx", "x"}, {"x/...bin", "x"}}), L"is not one"));
    // A damaged entry: its bytes do not give its CRC
    const std::string model(5000, 'q');
    const std::wstring zip = zip_of(s.dir / L"e.zip", {{"am_tom.onnx", model}, {"am_tom.bin", "x"}});
    std::string bytes = read(zip);
    bytes[45] = static_cast<char>(bytes[45] ^ 0x55);
    write(zip, bytes);
    const std::atomic<bool> go{false};
    CHECK_FALSE(unpack_voice(zip, L"am_tom", s.dir.wstring(), go, error));
    CHECK(error.find(L"damaged") != std::wstring::npos);
}

// A real voice: KOKORO_TEST_VOICE_ZIP=<zip> KOKORO_TEST_VOICE_OUT=<an empty folder to unpack it to>
TEST_CASE("Add voice: the zip the environment names is unpacked") {
    wchar_t zip[1024] = {}, out[1024] = {};
    if (!GetEnvironmentVariableW(L"KOKORO_TEST_VOICE_ZIP", zip, 1024) || !GetEnvironmentVariableW(L"KOKORO_TEST_VOICE_OUT", out, 1024)) return;
    std::wstring error;
    const std::wstring id = voice_in_zip(zip, error);
    REQUIRE_FALSE(id.empty());
    const std::atomic<bool> go{false};
    CHECK(unpack_voice(zip, id, out, go, error));
}
