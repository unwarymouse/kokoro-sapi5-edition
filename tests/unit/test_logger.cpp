#include "doctest.h"
#include <windows.h>
#include <locale.h>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include "logger.h"
#include "paths.h"
using namespace kokoro_sapi;

namespace {
std::wstring fresh_log(const wchar_t* name) {
    wchar_t temp[MAX_PATH + 1]{};
    GetTempPathW(MAX_PATH + 1, temp);
    const std::wstring path = join_path(temp, L"kokoro_sapi_tests\\logger\\") + std::to_wstring(GetCurrentProcessId()) + name;
    DeleteFileW(path.c_str());
    DeleteFileW((path + L".1").c_str());
    return path;
}

size_t count_lines(const std::wstring& path) {
    std::ifstream in(path, std::ios::binary);
    size_t n = 0;
    for (std::string line; std::getline(in, line);) ++n;
    return n;
}
} // namespace

// Every process has a Logger of its own on the same sapi.log, so nothing but the file system orders them: one Logger per
// thread here stands for one process each. Together they pass 1 MB once; the older part must be whole in .1.
TEST_CASE("logger: processes sharing a log rotate it once and lose nothing") {
    constexpr int kWriters = 8, kLines = 1000;   // about 1.4 MB
    const std::string filler(120, 'x');
    for (int round = 0; round < 5; ++round) {
        const std::wstring path = fresh_log(L"rotate.log");
        std::vector<std::thread> writers;
        for (int w = 0; w < kWriters; ++w)
            writers.emplace_back([&] {
                Logger log;
                if (!log.open(path)) return;
                for (int i = 0; i < kLines; ++i) log.log("%s", filler.c_str());
            });
        for (std::thread& t : writers) t.join();
        CHECK(count_lines(path) + count_lines(path + L".1") == static_cast<size_t>(kWriters * kLines));
        DeleteFileW(path.c_str());
        DeleteFileW((path + L".1").c_str());
    }
}

// tools/analyze_host_log.py reads the numbers back: "rtf 0.304", whatever the user's regional format. (This can fail
// only on an account whose format has a decimal comma.)
TEST_CASE("logger: numbers have a decimal point and text outside ASCII is UTF-8") {
    const std::wstring path = fresh_log(L"format.log");
    Logger log;
    REQUIRE(log.open(path));
    log.log("rtf %.3f %ls", 0.304, L"\u0939\u00e9");
    std::ifstream in(path, std::ios::binary);
    std::string line;
    REQUIRE(std::getline(in, line));
    CHECK(line.find("rtf 0.304 \xE0\xA4\xB9\xC3\xA9") != std::string::npos);
    in.close();
    DeleteFileW(path.c_str());
}
