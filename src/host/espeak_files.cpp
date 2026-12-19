#include "espeak_files.h"
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <sstream>
#include <string_view>
#include <vector>
#include "paths.h"
#include "utf.h"

namespace kokoro_sapi::host {

namespace {
struct Known { std::wstring path; std::string sha256; };
const std::vector<Known> kFiles = {
#include "espeak_hashes.inc"
};
// With one of these missing eSpeak NG does not start, or says nothing.
constexpr std::wstring_view kCore[] = {L"phontab", L"phonindex", L"phondata", L"intonations", L"en_dict"};

std::function<void(const std::wstring&)>& handler() {
    static std::function<void(const std::wstring&)> h;
    return h;
}

enum class State { ok, missing, unreadable, damaged };

State read_file(const std::wstring& path, std::vector<unsigned char>& out, DWORD& code) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        code = GetLastError();
        return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? State::missing : State::unreadable;
    }
    LARGE_INTEGER size{};
    DWORD n = 0;
    State state = State::ok;
    if (!GetFileSizeEx(h, &size)) {
        state = State::unreadable;
    } else if (size.QuadPart > 16 * 1024 * 1024) {
        state = State::damaged;   // the largest is under 1 MB
    } else {
        out.resize(static_cast<size_t>(size.QuadPart));
        if (!out.empty() && (!ReadFile(h, out.data(), static_cast<DWORD>(out.size()), &n, nullptr) || n != out.size()))
            state = State::unreadable;
    }
    if (state == State::unreadable) code = GetLastError();
    CloseHandle(h);
    return state;
}

State check(const std::wstring& path, std::string_view sha256, DWORD& code) {
    std::vector<unsigned char> bytes;
    const State state = read_file(path, bytes, code);
    if (state != State::ok) return state;
    unsigned char hash[32]{};
    const NTSTATUS st = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()), hash, sizeof hash);
    if (st != 0) return State::ok;   // no hash to compare: not the file's fault
    constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    for (const unsigned char b : hash) { hex += kHex[b >> 4]; hex += kHex[b & 15]; }
    return hex == sha256 ? State::ok : State::damaged;
}

const Known* find_file(const std::vector<Known>& files, std::wstring_view path) {
    const auto it = std::find_if(files.begin(), files.end(), [&](const Known& f) { return f.path == path; });
    return it == files.end() ? nullptr : &*it;
}

// files.sha256; empty when there is none, or it lacks a file every language needs.
std::vector<Known> installed_files(const std::wstring& data_dir) {
    std::vector<unsigned char> bytes;
    DWORD code = 0;
    if (read_file(join_path(data_dir, L"files.sha256"), bytes, code) != State::ok) return {};
    std::vector<Known> files;
    std::istringstream lines(std::string(bytes.begin(), bytes.end()));
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > 66 && line[64] == ' ' && line[65] == ' ') files.push_back({to_utf16(line.substr(66)), line.substr(0, 64)});
    }
    for (const std::wstring_view name : kCore)
        if (!find_file(files, name)) return {};
    return files;
}

// `damaged`: the path of a damaged or missing file, for the handler.
bool file_ok(const std::wstring& data_dir, const Known& known, bool needed, std::string& error, std::wstring& damaged) {
    const std::wstring path = join_path(data_dir, known.path);
    DWORD code = 0;
    const State state = check(path, known.sha256, code);
    if (state == State::ok || (!needed && state != State::damaged)) return true;
    if (state == State::unreadable) {
        error = "cannot read eSpeak NG's file " + to_utf8(path) + " (error " + std::to_string(code) + ")";
        return false;
    }
    error = std::string("a file of Kokoro TTS is ") + (state == State::missing ? "missing: " : "damaged: ") + to_utf8(path) +
            ". Run the Kokoro TTS setup again to repair it.";
    damaged = path;
    return false;
}

bool core_files_ok(const std::wstring& data_dir, const std::vector<Known>& files, std::string& error, std::wstring& damaged) {
    for (const Known& f : files) {
        bool core = false;
        for (const std::wstring_view name : kCore) core = core || f.path == name;
        if (!core && f.path.ends_with(L"_dict")) continue;   // espeak_dictionary_ok's, when its language is spoken
        if (!file_ok(data_dir, f, core, error, damaged)) return false;
    }
    return true;
}

bool refused(const std::wstring& damaged) {
    if (!damaged.empty() && handler()) handler()(damaged);
    return false;
}
} // namespace

// All of one version, the host's or the installed list's: the phoneme tables of two do not fit each other.
bool espeak_core_files_ok(const std::wstring& data_dir, std::string& error) {
    std::wstring damaged;
    if (core_files_ok(data_dir, kFiles, error, damaged)) return true;
    const std::vector<Known> installed = installed_files(data_dir);
    if (!installed.empty()) {
        damaged.clear();
        if (core_files_ok(data_dir, installed, error, damaged)) {
            error.clear();
            return true;
        }
    }
    return refused(damaged);
}

bool espeak_dictionary_ok(const std::wstring& data_dir, const std::string& language, std::string& error) {
    const std::wstring name = to_utf16(language.substr(0, language.find('-'))) + L"_dict";
    const Known* own = find_file(kFiles, name);
    if (!own) return true;   // no voice of the catalogue speaks it
    std::wstring damaged;
    if (file_ok(data_dir, *own, true, error, damaged)) return true;
    const std::vector<Known> installed = installed_files(data_dir);
    const Known* other = find_file(installed, name);
    std::string ignored;
    std::wstring ignored_path;
    if (other && file_ok(data_dir, *other, true, ignored, ignored_path)) {
        error.clear();
        return true;
    }
    return refused(damaged);
}

void on_espeak_file_damaged(std::function<void(const std::wstring& path)> h) { handler() = std::move(h); }

} // namespace kokoro_sapi::host
