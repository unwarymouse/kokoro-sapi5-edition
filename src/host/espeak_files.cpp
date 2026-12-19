#include "espeak_files.h"
#include <windows.h>
#include <bcrypt.h>
#include <string_view>
#include <vector>
#include "paths.h"
#include "utf.h"

namespace kokoro_sapi::host {

namespace {
struct Known { std::wstring_view path; std::string_view sha256; };
constexpr Known kFiles[] = {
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

bool file_ok(const std::wstring& data_dir, const Known& known, bool needed, std::string& error) {
    const std::wstring path = join_path(data_dir, std::wstring(known.path));
    DWORD code = 0;
    const State state = check(path, known.sha256, code);
    if (state == State::ok || (!needed && state != State::damaged)) return true;
    if (state == State::unreadable) {
        error = "cannot read eSpeak NG's file " + to_utf8(path) + " (error " + std::to_string(code) + ")";
        return false;
    }
    error = std::string("a file of Kokoro TTS is ") + (state == State::missing ? "missing: " : "damaged: ") + to_utf8(path) +
            ". Run the Kokoro TTS setup again to repair it.";
    if (handler()) handler()(path);
    return false;
}
} // namespace

bool espeak_core_files_ok(const std::wstring& data_dir, std::string& error) {
    for (const Known& f : kFiles) {
        bool core = false;
        for (const std::wstring_view name : kCore) core = core || f.path == name;
        if (!core && f.path.ends_with(L"_dict")) continue;   // espeak_dictionary_ok's, when its language is spoken
        if (!file_ok(data_dir, f, core, error)) return false;
    }
    return true;
}

bool espeak_dictionary_ok(const std::wstring& data_dir, const std::string& language, std::string& error) {
    const std::wstring name = to_utf16(language.substr(0, language.find('-'))) + L"_dict";
    for (const Known& f : kFiles)
        if (f.path == name) return file_ok(data_dir, f, true, error);
    return true;   // no voice of the catalogue speaks it
}

void on_espeak_file_damaged(std::function<void(const std::wstring& path)> h) { handler() = std::move(h); }

} // namespace kokoro_sapi::host
