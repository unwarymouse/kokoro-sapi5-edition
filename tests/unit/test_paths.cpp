#include <doctest.h>
#include <filesystem>
#include <fstream>
#include "paths.h"

using namespace kokoro_sapi;

TEST_CASE("join, parent, module directory") {
    CHECK(join_path(L"C:\\a", L"b") == L"C:\\a\\b");
    CHECK(join_path(L"C:\\a\\", L"b") == L"C:\\a\\b");
    CHECK(parent_directory(L"C:\\a\\b\\c.dll") == L"C:\\a\\b");
    const std::wstring dir = module_directory(nullptr);   // the test exe's folder
    CHECK(directory_exists(dir));
    CHECK(dir.back() != L'\\');
}

TEST_CASE("ASCII paths pass through path_for_ansi_api unchanged") {
    CHECK(path_for_ansi_api(L"C:\\Program Files\\Kokoro TTS\\espeak-ng-data") == "C:\\Program Files\\Kokoro TTS\\espeak-ng-data");
}

TEST_CASE("a path with characters outside the ANSI code page becomes its short form") {
    const auto dir = std::filesystem::temp_directory_path() / L"kokoro_sapi_tests" / L"\u65e5\u672c\u8a9e";
    std::filesystem::create_directories(dir);
    const auto file = dir / L"\u0e2a\u0e27\u0e31\u0e2a\u0e14\u0e35.bin";
    { std::ofstream(file) << "x"; }
    // A volume with 8.3 name creation off (fsutil 8dot3name) gives no short form: nothing to check there.
    wchar_t short_form[MAX_PATH * 2] = {};
    const DWORD n = GetShortPathNameW(file.c_str(), short_form, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2 || file.wstring() == short_form) {
        MESSAGE("skipped: the temp folder's volume makes no 8.3 names");
        return;
    }
    const std::string p = path_for_ansi_api(file.wstring());
    bool all_ascii = true;
    for (unsigned char ch : p) all_ascii = all_ascii && ch < 128;
    CHECK(all_ascii);
    CHECK(std::filesystem::exists(std::filesystem::path(p)));   // the short path opens the same file
}

TEST_CASE("the host pipe is per session and per user, and names no voice") {
    const std::wstring n = host_pipe_name();
    DWORD session = 0;
    REQUIRE(ProcessIdToSessionId(GetCurrentProcessId(), &session));
    const std::wstring session_part = L"\\\\.\\pipe\\KokoroTTS.SAPI." + std::to_wstring(session) + L".";
    CHECK(n.rfind(session_part, 0) == 0);                                  // the session id first
    CHECK(n.compare(session_part.size(), 4, L"S-1-") == 0);                // then this user's SID
    CHECK(current_user_sid().rfind(L"S-1-", 0) == 0);
    CHECK(n == session_part + current_user_sid());                         // and nothing after it
    CHECK(n == host_pipe_name());
    CHECK(std::wstring(L"\\\\.\\pipe\\") + kPipePrefix == session_part.substr(0, session_part.size() - std::to_wstring(session).size() - 1));
}

TEST_CASE("the log folder is under LocalAppData\\Kokoro TTS") {
    const std::wstring dir = log_dir();
    CHECK(dir == local_app_data_dir() + L"\\Kokoro TTS\\logs");
}

TEST_CASE("bias files live under the install folder") {
    CHECK(bias_file(L"C:\\Program Files\\Kokoro TTS", L"en") == L"C:\\Program Files\\Kokoro TTS\\bias\\en.json");
}
