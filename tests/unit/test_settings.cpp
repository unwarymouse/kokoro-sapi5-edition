#include <doctest.h>
#include "settings.h"

using namespace kokoro_sapi;
static const wchar_t* kTestKey = L"Software\\Kokoro TTS Test\\SAPI";

TEST_CASE("defaults when nothing is stored") {
    delete_user_settings(kTestKey);
    const UserSettings s = load_user_settings(kTestKey);
    CHECK(s.active_voice.empty()); CHECK(s.speed == 0);
    CHECK(s.sentence_pause_ms == 200); CHECK_FALSE(s.debug); CHECK(s.volume_boost == 100);
    CHECK(s.threads == 0);
    CHECK(s.quick_start == 1);
}

TEST_CASE("QuickStart: 0 off, 1 balanced, 2 fastest, anything else balanced; written by save") {
    delete_user_settings(kTestKey);
    const auto store = [](DWORD v) {
        return RegSetKeyValueW(HKEY_CURRENT_USER, kTestKey, L"QuickStart", REG_DWORD, &v, sizeof v) == ERROR_SUCCESS;
    };
    for (const DWORD v : {0u, 1u, 2u}) {
        REQUIRE(store(v));
        CHECK(load_user_settings(kTestKey).quick_start == static_cast<int>(v));
    }
    REQUIRE(store(7));
    CHECK(load_user_settings(kTestKey).quick_start == 1);
    UserSettings s = load_user_settings(kTestKey);
    s.quick_start = 2;
    REQUIRE(save_user_settings(s, kTestKey));
    CHECK(load_user_settings(kTestKey).quick_start == 2);
    s.quick_start = 0;
    REQUIRE(save_user_settings(s, kTestKey));
    CHECK(load_user_settings(kTestKey).quick_start == 0);
    delete_user_settings(kTestKey);
}

TEST_CASE("Threads: read when stored, 0 when over 64, never written by save") {
    delete_user_settings(kTestKey);
    const auto store = [](DWORD v) {
        return RegSetKeyValueW(HKEY_CURRENT_USER, kTestKey, L"Threads", REG_DWORD, &v, sizeof v) == ERROR_SUCCESS;
    };
    REQUIRE(store(8));
    CHECK(load_user_settings(kTestKey).threads == 8);
    REQUIRE(store(64));
    CHECK(load_user_settings(kTestKey).threads == 64);
    REQUIRE(store(65));
    CHECK(load_user_settings(kTestKey).threads == 0);
    REQUIRE(store(8));
    UserSettings s = load_user_settings(kTestKey);
    s.threads = 3;   // whatever the struct holds, save leaves the stored value alone
    REQUIRE(save_user_settings(s, kTestKey));
    CHECK(load_user_settings(kTestKey).threads == 8);
    delete_user_settings(kTestKey);
}

TEST_CASE("save and load round trip, including a negative speed") {
    UserSettings s; s.active_voice = L"bf_emma"; s.speed = -7;
    s.sentence_pause_ms = 350; s.debug = true; s.volume_boost = 150;
    REQUIRE(save_user_settings(s, kTestKey));
    const UserSettings back = load_user_settings(kTestKey);
    CHECK(back == s);
    s.speed = 20; s.active_voice.clear();
    REQUIRE(save_user_settings(s, kTestKey));
    CHECK(load_user_settings(kTestKey) == s);
    DWORD d = 0, size = sizeof d;
    REQUIRE(RegGetValueW(HKEY_CURRENT_USER, kTestKey, L"Speed", RRF_RT_REG_DWORD, nullptr, &d, &size) == ERROR_SUCCESS);
    CHECK(d == 20);
    delete_user_settings(kTestKey);
}

TEST_CASE("out-of-range values are clamped on load") {
    UserSettings s; s.speed = 50; s.sentence_pause_ms = 99999; s.volume_boost = 999;
    REQUIRE(save_user_settings(s, kTestKey));
    UserSettings back = load_user_settings(kTestKey);
    CHECK(back.speed == 20); CHECK(back.sentence_pause_ms == 5000); CHECK(back.volume_boost == 200);
    s.speed = -21;
    REQUIRE(save_user_settings(s, kTestKey));
    back = load_user_settings(kTestKey);
    CHECK(back.speed == -20);
    delete_user_settings(kTestKey);
}

TEST_CASE("machine settings: InstallDir required, DefaultVoice defaults to af_heart") {
    const wchar_t* kToken = L"Software\\Kokoro TTS Test\\Token";
    RegDeleteTreeW(HKEY_CURRENT_USER, kToken);
    CHECK_FALSE(load_machine_settings(HKEY_CURRENT_USER, kToken).has_value());
    const std::wstring dir = L"C:\\Program Files\\Kokoro TTS";
    REQUIRE(RegSetKeyValueW(HKEY_CURRENT_USER, kToken, L"InstallDir", REG_SZ, dir.c_str(),
                            static_cast<DWORD>((dir.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
    auto m = load_machine_settings(HKEY_CURRENT_USER, kToken);
    REQUIRE(m.has_value());
    CHECK(m->install_dir == dir);
    CHECK(m->default_voice == L"af_heart");
    RegDeleteTreeW(HKEY_CURRENT_USER, kToken);
}

// HKEY_CURRENT_USER is a key of this test's own while it runs: the user's real default voice is never touched.
TEST_CASE("the default Windows voice: the one before Kokoro TTS comes back") {
    HKEY hive = nullptr;
    const wchar_t* kHive = L"Software\\Kokoro TTS Test\\Hive";
    RegDeleteTreeW(HKEY_CURRENT_USER, kHive);
    REQUIRE(RegCreateKeyExW(HKEY_CURRENT_USER, kHive, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, nullptr, &hive, nullptr) == ERROR_SUCCESS);
    REQUIRE(RegOverridePredefKey(HKEY_CURRENT_USER, hive) == ERROR_SUCCESS);
    const wchar_t* kVoices = L"Software\\Microsoft\\Speech\\Voices";
    const auto set = [&](const std::wstring& id) {
        RegSetKeyValueW(HKEY_CURRENT_USER, kVoices, L"DefaultTokenId", REG_SZ, id.c_str(), static_cast<DWORD>((id.size() + 1) * sizeof(wchar_t)));
    };
    const auto get = [&] {
        wchar_t value[300]{};
        DWORD size = sizeof value;
        RegGetValueW(HKEY_CURRENT_USER, kVoices, L"DefaultTokenId", RRF_RT_REG_SZ, nullptr, value, &size);
        return std::wstring(value);
    };
    const std::wstring there = L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft";   // any key that exists
    set(there);
    CHECK(set_default_voice_to_kokoro(true));
    CHECK(default_voice_is_kokoro());
    CHECK(set_default_voice_to_kokoro(true));   // twice (an update): the first one stays remembered
    CHECK(set_default_voice_to_kokoro(false));
    CHECK(get() == there);
    set(L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Kokoro TTS Test no such voice");
    CHECK(set_default_voice_to_kokoro(true));
    CHECK(set_default_voice_to_kokoro(false));
    CHECK_FALSE(default_voice_is_set());   // that voice is gone
    set(there);
    CHECK(set_default_voice_to_kokoro(false));   // not ours: left alone
    CHECK(get() == there);
    RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
    RegCloseKey(hive);
    RegDeleteTreeW(HKEY_CURRENT_USER, kHive);
}
